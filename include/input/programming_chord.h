#ifndef INPUT_PROGRAMMING_CHORD_H
#define INPUT_PROGRAMMING_CHORD_H

#include <stdbool.h>
#include <stdint.h>

// Physical Plus and Minus only. This state is RAM-only and starts inactive
// after every boot. The caller must suppress the chord before it reaches a
// gameplay mapper, and suppress every gameplay input while active.
typedef enum {
    PROGRAMMING_CHORD_IDLE,
    PROGRAMMING_CHORD_ENTERING,
    PROGRAMMING_CHORD_ACTIVE_RELEASE,
    PROGRAMMING_CHORD_ACTIVE,
    PROGRAMMING_CHORD_EXITING,
    PROGRAMMING_CHORD_RELEASE,
} programming_chord_phase_t;

typedef enum {
    PROGRAMMING_CHORD_NONE,
    PROGRAMMING_CHORD_CONFIG,
    PROGRAMMING_CHORD_ENTER,
    PROGRAMMING_CHORD_EXIT,
} programming_chord_event_t;

typedef struct {
    programming_chord_phase_t phase;
    uint32_t pressed_at_us;
    bool suppress_until_release;
    bool short_config_candidate;
} programming_chord_s;

typedef struct {
    programming_chord_event_t event;
    bool suppress_chord;
    bool suppress_all;
} programming_chord_result_s;

void programming_chord_reset(programming_chord_s *state);
// `other` includes Power, HOME, recovery modifiers and every other physical
// button. A changed/invalid mode calls with eligible=false and clears state.
programming_chord_result_s programming_chord_step(programming_chord_s *state,
    uint32_t now_us, bool plus, bool minus, bool other, bool eligible);

#endif
