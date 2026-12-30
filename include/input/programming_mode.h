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

typedef enum {
    PROGRAMMING_VISUAL_IDLE,
    PROGRAMMING_VISUAL_READY,
    PROGRAMMING_VISUAL_TURBO,
    PROGRAMMING_VISUAL_RECORD_ARM,
    PROGRAMMING_VISUAL_RECORDING,
    PROGRAMMING_VISUAL_CLEAR,
    PROGRAMMING_VISUAL_REMAP,
} programming_visual_state_t;
typedef enum {
    PROGRAMMING_VISUAL_EVENT_NONE,
    PROGRAMMING_VISUAL_EVENT_ENTER,
    PROGRAMMING_VISUAL_EVENT_EXIT,
    PROGRAMMING_VISUAL_EVENT_SAVED,
    PROGRAMMING_VISUAL_EVENT_CANCEL,
    PROGRAMMING_VISUAL_EVENT_REJECTED,
    PROGRAMMING_VISUAL_EVENT_STORAGE_FAILED,
    PROGRAMMING_VISUAL_EVENT_TURBO_ENABLED,
    PROGRAMMING_VISUAL_EVENT_TURBO_DISABLED,
} programming_visual_event_t;
// Lock-free snapshot for the RGB task; face is 0..3 or 0xff for none.
programming_visual_state_t programming_mode_visual_state(uint8_t *face);
programming_visual_event_t programming_mode_take_visual_event(void);

#endif
