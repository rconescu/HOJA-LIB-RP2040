#include "input/programming_chord.h"

#define PROGRAMMING_CHORD_HOLD_US 3000000u

void programming_chord_reset(programming_chord_s *state)
{
    if (state) {
        state->phase = PROGRAMMING_CHORD_IDLE;
        state->pressed_at_us = 0;
        state->suppress_until_release = false;
        state->short_config_candidate = false;
    }
}

programming_chord_result_s programming_chord_step(programming_chord_s *state,
    uint32_t now_us, bool plus, bool minus, bool other, bool eligible)
{
    programming_chord_result_s result = {0};
    if (!state) return result;
    if (!eligible) {
        programming_chord_reset(state);
        return result;
    }
    const bool exact = plus && minus && !other;
    switch (state->phase) {
    case PROGRAMMING_CHORD_IDLE:
        if (exact) {
            state->phase = PROGRAMMING_CHORD_ENTERING;
            state->pressed_at_us = now_us;
            result.suppress_chord = true;
        }
        break;
    case PROGRAMMING_CHORD_ENTERING:
        result.suppress_chord = true;
        if (!exact) {
            state->phase = PROGRAMMING_CHORD_RELEASE;
            state->suppress_until_release = false;
            state->short_config_candidate = !other;
        }
        else if ((uint32_t)(now_us - state->pressed_at_us) >= PROGRAMMING_CHORD_HOLD_US) {
            // A continuous six-second hold is only one gesture. Require a
            // complete release before the separate exit hold can begin.
            state->phase = PROGRAMMING_CHORD_ACTIVE_RELEASE;
            result.event = PROGRAMMING_CHORD_ENTER;
            result.suppress_all = true;
        }
        break;
    case PROGRAMMING_CHORD_ACTIVE_RELEASE:
        result.suppress_all = true;
        if (!plus && !minus)
            state->phase = PROGRAMMING_CHORD_ACTIVE;
        break;
    case PROGRAMMING_CHORD_ACTIVE:
        result.suppress_all = true;
        if (exact) {
            state->phase = PROGRAMMING_CHORD_EXITING;
            state->pressed_at_us = now_us;
        }
        break;
    case PROGRAMMING_CHORD_EXITING:
        result.suppress_all = true;
        if (!exact)
            state->phase = PROGRAMMING_CHORD_ACTIVE;
        else if ((uint32_t)(now_us - state->pressed_at_us) >= PROGRAMMING_CHORD_HOLD_US) {
            state->phase = PROGRAMMING_CHORD_RELEASE;
            state->suppress_until_release = true;
            result.event = PROGRAMMING_CHORD_EXIT;
        }
        break;
    case PROGRAMMING_CHORD_RELEASE:
        result.suppress_chord = true;
        result.suppress_all = state->suppress_until_release;
        if (other) state->short_config_candidate = false;
        if (!plus && !minus) {
            if (state->short_config_candidate)
                result.event = PROGRAMMING_CHORD_CONFIG;
            state->phase = PROGRAMMING_CHORD_IDLE;
            state->suppress_until_release = false;
            state->short_config_candidate = false;
        }
        break;
    default:
        programming_chord_reset(state);
        break;
    }
    return result;
}
