#ifndef INPUT_TURBO_H
#define INPUT_TURBO_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

// Face outputs 0..3 are the only eligible codes. System buttons, triggers,
// sticks and manufacturer macros cannot be automated by this engine.
#define TURBO_FACE_MASK 0x0fu
#define TURBO_MAX_RUN_US 30000000ull

typedef struct {
    uint8_t face_mask;
    uint8_t duty_percent;
    uint16_t period_ms;
} turbo_profile_s;

typedef struct {
    uint64_t started_us[4];
    uint64_t next_edge_us[4];
    uint8_t held_mask;
    uint8_t output_on_mask;
    uint8_t release_required_mask;
    uint8_t expired_mask;
    uint8_t profile;
    bool connected;
} turbo_state_s;

// Profile index zero is always automation-free. Enabled profiles use a bounded
// 4..25 Hz period and a bounded 25..75 percent duty cycle.
bool turbo_profile_valid(const turbo_profile_s *config, uint8_t profile);
void turbo_reset(turbo_state_s *state);
// Mutates only eligible face output bits. Disabled/disconnected operation
// leaves ordinary physical input intact. A held button must be released after
// a disconnect or profile switch before turbo can begin again.
void turbo_apply(turbo_state_s *state, const turbo_profile_s *config,
                 uint8_t profile, bool connected, uint64_t now_us,
                 mapper_input_s *mapped);

#endif
