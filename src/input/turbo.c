#include "input/turbo.h"

#include <string.h>

bool turbo_profile_valid(const turbo_profile_s *config, uint8_t profile)
{
    if (!config || profile >= 4 || (config->face_mask & ~TURBO_FACE_MASK) ||
        (profile == 0 && config->face_mask))
        return false;
    if (!config->face_mask)
        return config->period_ms == 0 && config->duty_percent == 0;
    return config->period_ms >= 40 && config->period_ms <= 250 &&
           config->duty_percent >= 25 && config->duty_percent <= 75;
}

void turbo_reset(turbo_state_s *state)
{
    if (!state)
        return;
    memset(state, 0, sizeof(*state));
    state->profile = 0xffu;
}

void turbo_apply(turbo_state_s *state, const turbo_profile_s *config,
                 uint8_t profile, bool connected, uint64_t now_us,
                 mapper_input_s *mapped)
{
    if (!state || !mapped)
        return;
    uint8_t down = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (mapped->presses[i])
            down |= (uint8_t)(1u << i);
    if (!connected || state->profile != profile || !state->connected)
    {
        state->held_mask = 0;
        state->expired_mask = 0;
        state->release_required_mask |= down;
        state->profile = profile;
        state->connected = connected;
    }
    state->release_required_mask &= down;
    state->held_mask &= down;
    state->output_on_mask &= down;
    state->expired_mask &= down;
    if (!connected || !turbo_profile_valid(config, profile) || !config->face_mask)
        return;

    const uint64_t period_us = (uint64_t)config->period_ms * 1000u;
    const uint64_t on_us = period_us * config->duty_percent / 100u;
    for (unsigned i = 0; i < 4; ++i)
    {
        const uint8_t bit = (uint8_t)(1u << i);
        if (!(down & bit) || !(config->face_mask & bit) ||
            (state->release_required_mask & bit) || (state->expired_mask & bit))
            continue;
        if (!(state->held_mask & bit))
        {
            state->held_mask |= bit;
            state->output_on_mask |= bit;
            state->started_us[i] = now_us;
            state->next_edge_us[i] = now_us + on_us;
        }
        uint64_t elapsed = now_us - state->started_us[i];
        if (elapsed >= TURBO_MAX_RUN_US)
        {
            // A long hold reverts to ordinary input until release.
            state->expired_mask |= bit;
            continue;
        }
        // The normal report path only compares the next edge. If several
        // transitions were missed, calculate the current phase once and
        // schedule the next edge without iterating through missed cycles.
        if (now_us >= state->next_edge_us[i])
        {
            const uint32_t phase = (uint32_t)elapsed % (uint32_t)period_us;
            const uint64_t cycle_start = now_us - phase;
            if (phase < on_us)
            {
                state->output_on_mask |= bit;
                state->next_edge_us[i] = cycle_start + on_us;
            }
            else
            {
                state->output_on_mask &= (uint8_t)~bit;
                state->next_edge_us[i] = cycle_start + period_us;
            }
        }
        if (!(state->output_on_mask & bit))
        {
            mapped->presses[i] = false;
            mapped->inputs[i] = 0;
        }
    }
}
