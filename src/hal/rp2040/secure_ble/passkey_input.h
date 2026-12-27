#ifndef GCU_SECURE_BLE_PASSKEY_INPUT_H
#define GCU_SECURE_BLE_PASSKEY_INPUT_H

#include <stdbool.h>
#include <stdint.h>

// Experimental input component for FLOSS SMP keyboard-only pairing. Bits 0-9
// represent decimal digits; bit 10 is an explicit cancel control. The caller
// maps physical buttons and sends the result to floss_smp_passkey_reply().
#define GCU_PASSKEY_DIGITS 6u
#define GCU_PASSKEY_TIMEOUT_US 25000000u
#define GCU_PASSKEY_DIGIT_MASK 0x03FFu
#define GCU_PASSKEY_CANCEL_MASK 0x0400u

typedef enum {
    GCU_PASSKEY_WAITING = 0,
    GCU_PASSKEY_COMPLETE,
    GCU_PASSKEY_CANCELED,
    GCU_PASSKEY_TIMED_OUT,
} gcu_passkey_result_t;

typedef struct {
    uint64_t started_us;
    uint32_t value;
    uint16_t held;
    uint16_t handle;
    uint8_t count;
    bool active;
} gcu_passkey_input_t;

void gcu_passkey_input_start(gcu_passkey_input_t *state, uint16_t handle,
                             uint64_t now_us, uint16_t held_buttons);
gcu_passkey_result_t gcu_passkey_input_feed(gcu_passkey_input_t *state,
                                             uint64_t now_us, uint16_t pressed_buttons,
                                             uint16_t *terminal_handle,
                                             uint32_t *completed_passkey);
void gcu_passkey_input_cancel(gcu_passkey_input_t *state);

#endif
