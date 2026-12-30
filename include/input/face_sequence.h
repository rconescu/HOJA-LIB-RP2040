#ifndef INPUT_FACE_SEQUENCE_H
#define INPUT_FACE_SEQUENCE_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

#define FACE_SEQUENCE_MAX_STEPS 8u
#define FACE_SEQUENCE_MASK 0x0fu
#define FACE_SEQUENCE_MAX_TOTAL_MS 2000u
#define FACE_SEQUENCE_SWITCH_OUTPUT_MASK 0x0fffu
#define FACE_SEQUENCE_EXTENDED_FORMAT 2u
// V3 retains the same 36-byte record and Switch-safe outputs, but allows a
// single face trigger for on-controller assignment. Older formats keep their
// original two-face chord rule.
#define FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT 3u
// V4 uses trigger_mask as a compact bit index (0..9), not a bitset. Analog
// ZL/ZR travel is excluded until suppression of both trigger stages is
// qualified. The 36-byte record and Switch-safe outputs stay unchanged.
#define FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT 4u

// Switch output bits are compact, but the mapped input enum has an analog
// trigger slot between digital ZL and ZR.
static inline unsigned face_sequence_output_code(unsigned bit)
{
    return bit == 11u ? INPUT_CODE_RT : bit;
}

typedef struct {
    uint8_t face_mask;
    uint8_t reserved; // Extended format: high byte of Switch output mask.
    uint16_t duration_ms;
} face_sequence_step_s;

typedef struct {
    uint8_t trigger_mask; // V4: Switch output bit index, otherwise face bitset.
    uint8_t count;
    uint16_t reserved; // 0: legacy, 2: extended, 3: face, 4: button trigger.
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
// Extended profiles can output A/B/X/Y, D-pad, L/R and ZL/ZR in Switch mode.
// V3 single-face and V4 face/D-pad triggers with face/D-pad-only steps also
// work in formats whose mapped slots 0-7 match Switch. Shoulder/trigger
// outputs and triggers remain Switch-only.
void face_sequence_apply_switch(face_sequence_state_s *state,
                                const face_sequence_s *sequence, uint8_t profile,
                                bool connected, uint64_t now_us,
                                mapper_input_s *mapped);

#endif
