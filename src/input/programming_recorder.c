#include "input/programming_recorder.h"

#include <string.h>

void programming_recorder_cancel(programming_recorder_s *state)
{
    if (state) memset(state, 0, sizeof(*state));
}

bool programming_recorder_start(programming_recorder_s *state,
    uint8_t profile, uint8_t trigger_bit, uint32_t now_us)
{
    if (!state || profile == 0u || profile >= 4u || trigger_bit >= 10u)
        return false;
    programming_recorder_cancel(state);
    state->sequence.trigger_mask = trigger_bit < 4u ?
        (uint8_t)(1u << trigger_bit) : trigger_bit;
    state->sequence.reserved = trigger_bit < 4u ?
        FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT : FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT;
    state->started_us = now_us;
    state->last_edge_us = now_us;
    state->active = true;
    state->first_sample = true;
    return true;
}

bool programming_recorder_sample(programming_recorder_s *state,
    uint8_t profile, uint16_t output_mask, uint32_t now_us, bool finish)
{
    if (!state || !state->active || profile == 0u || profile >= 4u ||
        (output_mask & ~FACE_SEQUENCE_SWITCH_OUTPUT_MASK) ||
        (output_mask & 0x30u) == 0x30u ||
        (output_mask & 0xc0u) == 0xc0u ||
        (uint32_t)(now_us - state->started_us) >
            FACE_SEQUENCE_MAX_TOTAL_MS * 1000u) {
        programming_recorder_cancel(state);
        return false;
    }
    if (state->first_sample) {
        if (finish) {
            programming_recorder_cancel(state);
            return false;
        }
        state->first_sample = false;
        state->current_mask = output_mask;
        state->last_edge_us = now_us;
        return true;
    }
    if (!finish && output_mask == state->current_mask) return true;
    const uint32_t duration_ms = (uint32_t)(now_us - state->last_edge_us) / 1000u;
    if (duration_ms < 20u || duration_ms > 500u ||
        state->sequence.count >= FACE_SEQUENCE_MAX_STEPS) {
        programming_recorder_cancel(state);
        return false;
    }
    face_sequence_step_s *step = &state->sequence.steps[state->sequence.count++];
    step->face_mask = (uint8_t)state->current_mask;
    step->reserved = (uint8_t)(state->current_mask >> 8);
    step->duration_ms = (uint16_t)duration_ms;
    state->last_edge_us = now_us;
    state->current_mask = output_mask;
    if (finish) {
        const bool valid = face_sequence_valid(&state->sequence, profile);
        state->active = false;
        if (!valid) programming_recorder_cancel(state);
        return valid;
    }
    return true;
}
