#include "passkey_input.h"

#include <string.h>

void gcu_passkey_input_cancel(gcu_passkey_input_t *state)
{
    if (state)
        memset(state, 0, sizeof(*state));
}

void gcu_passkey_input_start(gcu_passkey_input_t *state, uint16_t handle,
                             uint64_t now_us, uint16_t held_buttons)
{
    if (!state)
        return;
    gcu_passkey_input_cancel(state);
    state->started_us = now_us;
    state->held = held_buttons & (GCU_PASSKEY_DIGIT_MASK | GCU_PASSKEY_CANCEL_MASK);
    state->handle = handle;
    state->active = true;
}

gcu_passkey_result_t gcu_passkey_input_feed(gcu_passkey_input_t *state,
                                             uint64_t now_us, uint16_t pressed_buttons,
                                             uint16_t *terminal_handle,
                                             uint32_t *completed_passkey)
{
    if (!state || !state->active)
        return GCU_PASSKEY_CANCELED;
    if (!terminal_handle || !completed_passkey)
    {
        gcu_passkey_input_cancel(state);
        return GCU_PASSKEY_CANCELED;
    }
    if (now_us < state->started_us || now_us - state->started_us >= GCU_PASSKEY_TIMEOUT_US)
    {
        *terminal_handle = state->handle;
        gcu_passkey_input_cancel(state);
        return GCU_PASSKEY_TIMED_OUT;
    }

    pressed_buttons &= GCU_PASSKEY_DIGIT_MASK | GCU_PASSKEY_CANCEL_MASK;
    uint16_t rising = pressed_buttons & (uint16_t)~state->held;
    state->held = pressed_buttons;
    if (rising & GCU_PASSKEY_CANCEL_MASK)
    {
        *terminal_handle = state->handle;
        gcu_passkey_input_cancel(state);
        return GCU_PASSKEY_CANCELED;
    }

    uint16_t digits = rising & GCU_PASSKEY_DIGIT_MASK;
    uint16_t down_digits = pressed_buttons & GCU_PASSKEY_DIGIT_MASK;
    if (!digits || (digits & (uint16_t)(digits - 1u)) ||
        (down_digits & (uint16_t)(down_digits - 1u)))
        return GCU_PASSKEY_WAITING; // No new press, or ambiguous held/overlapping presses.
    unsigned digit = 0;
    while ((digits >>= 1u))
        ++digit;
    state->value = state->value * 10u + digit;
    if (++state->count < GCU_PASSKEY_DIGITS)
        return GCU_PASSKEY_WAITING;

    *completed_passkey = state->value;
    *terminal_handle = state->handle;
    gcu_passkey_input_cancel(state);
    return GCU_PASSKEY_COMPLETE;
}
