#ifndef INPUT_FACE_SEQUENCE_V5_CONFIG_H
#define INPUT_FACE_SEQUENCE_V5_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"

// Opt-in B5/version-5 transaction. Read-only metadata and 32-byte snapshots
// coexist with the V1-V4 commands. A complete staged write is validated and
// committed by the settings task; activation requires a normal reboot.
void face_sequence_v5_config_command(const uint8_t *data, uint32_t size,
                                     webusb_session_s session);
void face_sequence_v5_config_tick(void);
bool face_sequence_v5_config_task(void);
void face_sequence_v5_config_fail_pending(void);

#endif
