#ifndef INPUT_FACE_SEQUENCE_CONFIG_H
#define INPUT_FACE_SEQUENCE_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

// Optional extension on the existing local USB/authenticated BLE transport.
// Commands never change the nine manufacturer configuration blocks.
#define FACE_SEQUENCE_CONFIG_ID 0xB5u
#define FACE_SEQUENCE_CONFIG_VERSION 1u
#define FACE_SEQUENCE_CONFIG_READ 0u
#define FACE_SEQUENCE_CONFIG_SET 1u

void face_sequence_config_command(const uint8_t *data, uint32_t size);
bool face_sequence_config_task(void);
void face_sequence_config_fail_pending(void);

#endif
