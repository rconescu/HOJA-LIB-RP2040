#ifndef INPUT_TURBO_RUNTIME_H
#define INPUT_TURBO_RUNTIME_H

#include "input/turbo.h"

#define TURBO_PROFILE_COUNT 4u

// Missing, corrupt or unsupported records leave automation disabled. The
// first HHL profile cannot enable turbo. A save is explicit and belongs on
// the configuration task core, never the report/input path.
void turbo_runtime_init(void);
bool turbo_runtime_save(const turbo_profile_s profiles[TURBO_PROFILE_COUNT]);
// Returns a coherent snapshot or false while a concurrent publication is in progress.
bool turbo_runtime_get(turbo_profile_s profiles[TURBO_PROFILE_COUNT]);
void turbo_runtime_apply(uint8_t core, uint8_t profile, bool connected, uint64_t now_us,
                         mapper_input_s *mapped);

#endif
