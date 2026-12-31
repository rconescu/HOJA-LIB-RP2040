#ifndef INPUT_FACE_SEQUENCE_CONFIG_H
#define INPUT_FACE_SEQUENCE_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"

// Optional extension on the existing local USB/authenticated BLE transport.
// Commands never change the nine manufacturer configuration blocks.
#define FACE_SEQUENCE_CONFIG_ID 0xB5u
#define FACE_SEQUENCE_CONFIG_VERSION 1u
#define FACE_SEQUENCE_CONFIG_EXTENDED_VERSION 2u
#define FACE_SEQUENCE_CONFIG_SINGLE_TRIGGER_VERSION 3u
#define FACE_SEQUENCE_CONFIG_BUTTON_TRIGGER_VERSION 4u
#define FACE_SEQUENCE_CONFIG_READ 0u
#define FACE_SEQUENCE_CONFIG_SET 1u
#define FACE_SEQUENCE_CONFIG_V5_VERSION 5u
#define FACE_SEQUENCE_CONFIG_V5_META 2u
#define FACE_SEQUENCE_CONFIG_V5_CHUNK 3u
#define FACE_SEQUENCE_CONFIG_V5_BEGIN 4u
#define FACE_SEQUENCE_CONFIG_V5_PART 5u
#define FACE_SEQUENCE_CONFIG_V5_COMMIT 6u
#define FACE_SEQUENCE_CONFIG_V5_CANCEL 7u

void face_sequence_config_command(const uint8_t *data, uint32_t size);
void face_sequence_config_command_session(const uint8_t *data, uint32_t size,
                                          webusb_session_s session);
bool face_sequence_config_task(void);
void face_sequence_config_fail_pending(void);

#endif
