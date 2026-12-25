#ifndef DRIVERS_BLUETOOTH_ESP32_HCI_COMMAND_H
#define DRIVERS_BLUETOOTH_ESP32_HCI_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

// HCI event packets here exclude the H4 type byte. A late or unrelated
// completion must not satisfy the watchdog for the oldest outstanding command.
static inline bool esp32_hci_command_answered(const uint8_t *event, uint16_t len,
                                               uint16_t pending_opcode)
{
    if (!event || len < 5 || len < (uint16_t)(event[1] + 2u))
        return false;

    uint16_t offset;
    if (event[0] == 0x0e) { // Command Complete: [num packets, opcode LE, ...]
        if (event[1] < 3)
            return false;
        offset = 3;
    } else if (event[0] == 0x0f) { // Command Status: [status, num packets, opcode LE]
        if (event[1] < 4)
            return false;
        offset = 4;
    } else {
        return false;
    }
    return (uint16_t)(event[offset] | (event[offset + 1u] << 8)) == pending_opcode;
}

#endif
