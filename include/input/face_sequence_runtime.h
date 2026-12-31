#ifndef INPUT_FACE_SEQUENCE_RUNTIME_H
#define INPUT_FACE_SEQUENCE_RUNTIME_H

#include "input/face_sequence.h"

#define FACE_SEQUENCE_PROFILE_COUNT 4u

void face_sequence_runtime_init(void);
bool face_sequence_runtime_save(const face_sequence_s sequences[FACE_SEQUENCE_PROFILE_COUNT]);
bool face_sequence_runtime_get(face_sequence_s sequences[FACE_SEQUENCE_PROFILE_COUNT]);
// A V5 record was committed. Prevent an older V4 editor from replacing its
// assignment suffix before the required reboot loads the new playback bank.
void face_sequence_runtime_lock_for_v5(void);
void face_sequence_runtime_apply(uint8_t core, uint8_t profile, bool connected,
                                 uint64_t now_us, mapper_input_s *mapped);
void face_sequence_runtime_apply_switch(uint8_t core, uint8_t profile,
                                        bool connected, uint64_t now_us,
                                        mapper_input_s *mapped);

#endif
