#include "input/face_sequence.h"

#include <string.h>

#define FACE_SEQUENCE_DIGITAL_MAX 0x0fffu

bool face_sequence_valid(const face_sequence_s *sequence, uint8_t profile)
{
    if (!sequence || profile >= 4 || sequence->reserved)
        return false;
    if (sequence->count == 0 && sequence->trigger_mask)
        return false;
    if (sequence->count && (profile == 0 || sequence->count > FACE_SEQUENCE_MAX_STEPS ||
        (sequence->trigger_mask & ~FACE_SEQUENCE_MASK) ||
        __builtin_popcount((unsigned)sequence->trigger_mask) != 2))
        return false;
    uint32_t total_ms = 0;
    for (uint8_t i = 0; i < sequence->count; ++i) {
        const face_sequence_step_s *step = &sequence->steps[i];
        if (step->reserved || (step->face_mask & ~FACE_SEQUENCE_MASK) ||
            step->duration_ms < 20 || step->duration_ms > 500)
            return false;
        total_ms += step->duration_ms;
    }
    for (uint8_t i = sequence->count; i < FACE_SEQUENCE_MAX_STEPS; ++i) {
        const face_sequence_step_s *step = &sequence->steps[i];
        if (step->face_mask || step->reserved || step->duration_ms)
            return false;
    }
    return total_ms <= FACE_SEQUENCE_MAX_TOTAL_MS;
}

void face_sequence_reset(face_sequence_state_s *state)
{
    if (!state)
        return;
    memset(state, 0, sizeof(*state));
    state->profile = 0xffu;
}

void face_sequence_apply(face_sequence_state_s *state, const face_sequence_s *sequence,
                         uint8_t profile, bool connected, uint64_t now_us,
                         mapper_input_s *mapped)
{
    if (!state || !mapped)
        return;
    uint8_t down = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (mapped->presses[i])
            down |= (uint8_t)(1u << i);
    if (!connected || state->profile != profile || !state->connected ||
        now_us < state->last_us) {
        state->active = false;
        state->rearm_required = true;
        state->consumed = false;
    }
    state->profile = profile;
    state->connected = connected;
    state->last_us = now_us;
    if (!connected || !face_sequence_valid(sequence, profile) || !sequence->count) {
        state->active = false;
        state->rearm_required = true;
        state->consumed = false;
        return;
    }

    const uint8_t trigger = sequence->trigger_mask;
    if (!(down & trigger)) {
        state->rearm_required = false;
        state->consumed = false;
    }
    if ((down & trigger) != trigger || (down & ~trigger)) {
        state->active = false;
        state->consumed = false;
        return;
    }
    if (!state->active && !state->rearm_required) {
        state->active = true;
        state->consumed = true;
        state->started_us = now_us;
        state->rearm_required = true;
    }
    if (!state->active && !state->consumed)
        return;

    uint64_t elapsed_ms = state->active ? (now_us - state->started_us) / 1000u :
                          FACE_SEQUENCE_MAX_TOTAL_MS;
    uint32_t end_ms = 0;
    uint8_t output = 0;
    for (uint8_t i = 0; i < sequence->count; ++i) {
        end_ms += sequence->steps[i].duration_ms;
        if (elapsed_ms < end_ms) {
            output = sequence->steps[i].face_mask;
            break;
        }
    }
    if (elapsed_ms >= end_ms) {
        state->active = false;
        output = 0;
    }
    // The trigger is the only physical face input that this opt-in engine
    // suppresses. Other mapped inputs are never changed.
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t bit = (uint8_t)(1u << i);
        if (!(trigger & bit) && !(output & bit))
            continue;
        mapped->presses[i] = (output & bit) != 0;
        mapped->inputs[i] = (output & bit) ? FACE_SEQUENCE_DIGITAL_MAX : 0;
    }
}
