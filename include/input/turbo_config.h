#ifndef INPUT_TURBO_CONFIG_H
#define INPUT_TURBO_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"

// Opt-in extension to the existing USB or authenticated BLE configuration
// channel. This does not alter any HHL command or configuration block.
#define TURBO_CONFIG_ID 0xB3u
#define TURBO_CONFIG_VERSION 1u
#define TURBO_CONFIG_READ 0u
#define TURBO_CONFIG_SET 1u
#define TURBO_CONFIG_CAPABILITIES 2u

void turbo_config_command(const uint8_t *data, uint32_t size);
void turbo_config_command_session(const uint8_t *data, uint32_t size,
                                  webusb_session_s session);
// Called only from the settings task, when no HHL record write is pending.
// True if a queued command was processed, so another optional record is not
// written during the same settings tick.
bool turbo_config_task(void);
void turbo_config_fail_pending(void);

#endif
