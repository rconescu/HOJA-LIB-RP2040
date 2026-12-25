#ifndef INPUT_FACE_SEQUENCE_H
#define INPUT_FACE_SEQUENCE_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

#define FACE_SEQUENCE_MAX_STEPS 8u
#define FACE_SEQUENCE_MASK 0x0fu
#define FACE_SEQUENCE_MAX_TOTAL_MS 2000u

typedef struct {
    uint8_t face_mask;
    uint8_t reserved;
    uint16_t duration_ms;
} face_sequence_step_s;

typedef struct {
    uint8_t trigger_mask;
    uint8_t count;
    uint16_t reserved;
    face_sequence_step_s steps[FACE_SEQUENCE_MAX_STEPS];
} face_sequence_s;

typedef struct {
    uint64_t started_us;
    uint64_t last_us;
    uint8_t profile;
    bool connected;
    bool active;
    bool rearm_required;
    bool consumed;
} face_sequence_state_s;

// Profile zero and an empty sequence are always ordinary input.
bool face_sequence_valid(const face_sequence_s *sequence, uint8_t profile);
void face_sequence_reset(face_sequence_state_s *state);
// Hold the configured two-face chord to play at most two seconds of face-only
// output. Releasing the chord, another face press, disconnect, a profile
// change or time reversal cancels immediately. System inputs remain untouched.
void face_sequence_apply(face_sequence_state_s *state, const face_sequence_s *sequence,
                         uint8_t profile, bool connected, uint64_t now_us,
                         mapper_input_s *mapped);

#endif
