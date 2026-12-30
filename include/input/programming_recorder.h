#ifndef INPUT_PROGRAMMING_RECORDER_H
#define INPUT_PROGRAMMING_RECORDER_H

#include <stdbool.h>
#include <stdint.h>
#include "input/face_sequence.h"

typedef struct {
    face_sequence_s sequence;
    uint32_t started_us;
    uint32_t last_edge_us;
    uint16_t current_mask;
    bool active;
    bool first_sample;
} programming_recorder_s;

// RAM-only builder for one bounded Switch-safe V3/V4 sequence. The caller owns
// gesture recognition and persists only a successful completed value.
bool programming_recorder_start(programming_recorder_s *state,
    uint8_t profile, uint8_t trigger_bit, uint32_t now_us);
bool programming_recorder_sample(programming_recorder_s *state,
    uint8_t profile, uint16_t output_mask, uint32_t now_us, bool finish);
void programming_recorder_cancel(programming_recorder_s *state);

#endif
