#ifndef DEVICES_ANIMATIONS_RGB_RULES_CONFIG_H
#define DEVICES_ANIMATIONS_RGB_RULES_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"

// Optional GCU extension on the existing USB/authenticated BLE configuration
// transport. Every operation is serialized by the settings task.
#define RGB_RULES_CONFIG_ID 0xB4u
#define RGB_RULES_CONFIG_VERSION 1u
#define RGB_RULES_CONFIG_HEADER 0u
#define RGB_RULES_CONFIG_RULE 1u
#define RGB_RULES_CONFIG_PUT 2u
#define RGB_RULES_CONFIG_DELETE 3u
#define RGB_RULES_CONFIG_CLEAR 4u
#define RGB_RULES_CONFIG_THRESHOLD_READ 5u
#define RGB_RULES_CONFIG_THRESHOLD_SET 6u

void rgb_rules_config_command(const uint8_t *data, uint32_t size);
void rgb_rules_config_command_session(const uint8_t *data, uint32_t size,
                                      webusb_session_s session);
bool rgb_rules_config_task(void);
void rgb_rules_config_fail_pending(void);

#endif
