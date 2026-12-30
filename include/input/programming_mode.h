#ifndef INPUT_PROGRAMMING_MODE_H
#define INPUT_PROGRAMMING_MODE_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

// Opt-in gesture arbitration. No editor or flash writer is enabled yet.
void programming_mode_sample(mapper_input_s *input, uint32_t now_us, bool eligible);
bool programming_mode_take_config_request(void);
bool programming_mode_intercepts_config(void);
bool programming_mode_active(void);
void programming_mode_reset(void);

#endif
