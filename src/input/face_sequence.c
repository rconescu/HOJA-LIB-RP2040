#include "input/face_sequence.h"

#include <string.h>

#define FACE_SEQUENCE_DIGITAL_MAX 0x0fffu

bool face_sequence_valid(const face_sequence_s *sequence, uint8_t profile)
{
    if (!sequence || profile >= 4 ||
        (sequence->reserved && sequence->reserved != FACE_SEQUENCE_EXTENDED_FORMAT &&
         sequence->reserved != FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT &&
         sequence->reserved != FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT))
        return false;
    if (sequence->count == 0 && (sequence->trigger_mask || sequence->reserved))
        return false;
    if (sequence->count && (profile == 0 || sequence->count > FACE_SEQUENCE_MAX_STEPS ||
        (sequence->reserved == FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT ?
            sequence->trigger_mask >= 10u :
            (sequence->trigger_mask & ~FACE_SEQUENCE_MASK) ||
            __builtin_popcount((unsigned)sequence->trigger_mask) !=
                (sequence->reserved == FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT ? 1 : 2))))
        return false;
    uint32_t total_ms = 0;
    for (uint8_t i = 0; i < sequence->count; ++i) {
        const face_sequence_step_s *step = &sequence->steps[i];
        uint16_t output = (uint16_t)step->face_mask |
                          ((uint16_t)step->reserved << 8);
        if (step->duration_ms < 20 || step->duration_ms > 500)
            return false;
        if (sequence->reserved >= FACE_SEQUENCE_EXTENDED_FORMAT) {
            // The D-pad cannot press opposing directions in one report.
            if ((output & ~FACE_SEQUENCE_SWITCH_OUTPUT_MASK) ||
                (output & (1u << 4) && output & (1u << 5)) ||
                (output & (1u << 6) && output & (1u << 7)))
                return false;
        }
        else if (step->reserved || (step->face_mask & ~FACE_SEQUENCE_MASK))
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

static void apply(face_sequence_state_s *state, const face_sequence_s *sequence,
                  uint8_t profile, bool connected, bool switch_mode,
                  uint64_t now_us, mapper_input_s *mapped)
{
    if (!state || !mapped)
        return;
    uint16_t down = 0;
    const unsigned input_count = sequence &&
        sequence->reserved == FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT ? 12u : 4u;
    for (unsigned i = 0; i < input_count; ++i)
        if (mapped->presses[face_sequence_output_code(i)])
            down |= (uint16_t)(1u << i);
    if (!connected || state->profile != profile || !state->connected ||
        now_us < state->last_us) {
        state->active = false;
        state->rearm_required = true;
        state->consumed = false;
    }
    state->profile = profile;
    state->connected = connected;
    state->last_us = now_us;
    // These mapped output slots have the same face/D-pad meaning in the
    // supported non-Switch report formats. Shoulder slots do not: GameCube
    // assigns Start/Z at 8/9, so retain the Switch-only boundary there.
    bool shared_extended = !switch_mode && sequence &&
        (sequence->reserved == FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT ||
         (sequence->reserved == FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT &&
          sequence->trigger_mask < 8u));
    if (shared_extended)
        for (uint8_t i = 0; i < sequence->count && i < FACE_SEQUENCE_MAX_STEPS; ++i)
            if (sequence->steps[i].reserved)
                shared_extended = false;
    if (!connected || !face_sequence_valid(sequence, profile) || !sequence->count ||
        (sequence->reserved >= FACE_SEQUENCE_EXTENDED_FORMAT && !switch_mode &&
         !shared_extended)) {
        state->active = false;
        state->rearm_required = true;
        state->consumed = false;
        return;
    }

    const uint16_t trigger = sequence->reserved == FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT ?
        (uint16_t)(1u << sequence->trigger_mask) : sequence->trigger_mask;
    if (!(down & trigger)) {
        state->rearm_required = false;
        state->consumed = false;
    }
    bool other_input = false;
    if (sequence->reserved >= FACE_SEQUENCE_EXTENDED_FORMAT) {
        if (shared_extended) {
            // The six report formats share only slots 0-7. Scan every other
            // mapped output for cancellation. V3 only sampled face inputs
            // above, so its D-pad slots must also be included here.
            const unsigned first_other =
                sequence->reserved == FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT ? 8u : 4u;
            for (unsigned i = first_other; i < INPUT_CODE_MAX; ++i)
                other_input |= mapped->presses[i] || mapped->inputs[i] != 0;
        }
        else if (sequence->reserved != FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT)
            for (unsigned i = 4; i < 12; ++i)
                other_input |= mapped->presses[face_sequence_output_code(i)];
        // System controls and analog trigger travel cancel, but are never
        // suppressed or generated by a recorded sequence.
        other_input |= mapped->presses[INPUT_CODE_LT_ANALOG] ||
                       mapped->presses[INPUT_CODE_RT_ANALOG];
        for (unsigned i = INPUT_CODE_START; i <= INPUT_CODE_SHARE; ++i)
            other_input |= mapped->presses[i];
    }
    if ((down & trigger) != trigger || (down & ~trigger) || other_input) {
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
    uint16_t output = 0;
    for (uint8_t i = 0; i < sequence->count; ++i) {
        end_ms += sequence->steps[i].duration_ms;
        if (elapsed_ms < end_ms) {
            output = (uint16_t)sequence->steps[i].face_mask |
                     ((uint16_t)sequence->steps[i].reserved << 8);
            break;
        }
    }
    if (elapsed_ms >= end_ms) {
        state->active = false;
        output = 0;
    }
    // Only the trigger and explicit outputs are changed. Other mapped input
    // and all system/recovery controls retain their physical state.
    const unsigned outputs = sequence->reserved >= FACE_SEQUENCE_EXTENDED_FORMAT ? 12u : 4u;
    for (unsigned i = 0; i < outputs; ++i) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (!(trigger & bit) && !(output & bit))
            continue;
        const unsigned code = face_sequence_output_code(i);
        mapped->presses[code] = (output & bit) != 0;
        mapped->inputs[code] = (output & bit) ? FACE_SEQUENCE_DIGITAL_MAX : 0;
    }
}

void face_sequence_apply(face_sequence_state_s *state, const face_sequence_s *sequence,
                         uint8_t profile, bool connected, uint64_t now_us,
                         mapper_input_s *mapped)
{
    apply(state, sequence, profile, connected, false, now_us, mapped);
}

void face_sequence_apply_switch(face_sequence_state_s *state,
                                const face_sequence_s *sequence, uint8_t profile,
                                bool connected, uint64_t now_us,
                                mapper_input_s *mapped)
{
    apply(state, sequence, profile, connected, true, now_us, mapped);
}
