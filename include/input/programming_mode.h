#ifndef INPUT_PROGRAMMING_MODE_H
#define INPUT_PROGRAMMING_MODE_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

// Opt-in gesture arbitration and settings-task automation editor. The input
// core stages changes in RAM; only the settings task may persist records.
void programming_mode_sample(mapper_input_s *input, uint32_t now_us, bool eligible);
bool programming_mode_take_config_request(void);
bool programming_mode_intercepts_config(void);
bool programming_mode_active(void);
void programming_mode_reset(void);
// Called only by the settings task; never writes flash from the input core.
// Returns true when it consumed an edit (including a rejected one).
bool programming_mode_task(void);

typedef enum {
    PROGRAMMING_MODE_RESULT_NONE,
    PROGRAMMING_MODE_RESULT_SAVED,
    PROGRAMMING_MODE_RESULT_REJECTED,
    PROGRAMMING_MODE_RESULT_STORAGE_FAILED,
} programming_mode_result_t;
programming_mode_result_t programming_mode_take_result(void);

#endif
