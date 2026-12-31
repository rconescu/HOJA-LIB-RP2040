#ifndef INPUT_FACE_SEQUENCE_V5_RUNTIME_H
#define INPUT_FACE_SEQUENCE_V5_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>
#include "input_shared_types.h"

// V5 assignments are loaded once at startup. A future V5 writer must reboot
// after committing its record; live bank mutation across report cores is not
// supported by this opt-in runtime.
void face_sequence_v5_runtime_init(void);
void face_sequence_v5_runtime_apply(uint8_t core, uint8_t profile, uint8_t mode,
                                    bool connected, uint64_t now_us,
                                    mapper_input_s *mapped);

#endif
