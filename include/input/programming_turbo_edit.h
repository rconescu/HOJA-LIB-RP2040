#ifndef INPUT_PROGRAMMING_TURBO_EDIT_H
#define INPUT_PROGRAMMING_TURBO_EDIT_H

#include <stdbool.h>
#include <stdint.h>
#include "input/turbo_runtime.h"

typedef enum {
    PROGRAMMING_TURBO_TOGGLE_FACE,
    PROGRAMMING_TURBO_RATE_FASTER,
    PROGRAMMING_TURBO_RATE_SLOWER,
    PROGRAMMING_TURBO_TOGGLE_STYLE,
    PROGRAMMING_TURBO_CLEAR,
} programming_turbo_action_t;

// Modify a copy, never the live runtime. The caller persists the complete
// record on the settings core, then publishes it only after a successful
// atomic record write. Profile zero is deliberately automation-free.
bool programming_turbo_edit(turbo_profile_s profiles[TURBO_PROFILE_COUNT],
    uint8_t profile, programming_turbo_action_t action, uint8_t face);

#endif
