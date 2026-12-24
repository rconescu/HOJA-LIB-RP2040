#ifndef DRIVERS_BLUETOOTH_ESP32_BATTERY_H
#define DRIVERS_BLUETOOTH_ESP32_BATTERY_H

#include <stdbool.h>
#include <stdint.h>
#include "drivers/bluetooth/hlink.h"

// Return a compatible HCI bridge version from its HELLO response, or zero.
static inline uint16_t esp32_battery_bridge_version(const uint8_t *message, uint16_t len)
{
    if (!message || len != 4 || message[0] != HLINK_CTRL_HELLO_RSP ||
        message[1] != HLINK_PROTOCOL_VERSION)
        return 0;

    uint16_t version = ((uint16_t)message[2] << 8) | message[3];
    return version >= 0xB000 && version != 0xFFFF ? version : 0;
}

// Convert a measured single-cell voltage to an approximate display percentage.
static inline uint8_t esp32_battery_percent(uint16_t mv)
{
    static const uint16_t curve[][2] = {
        {4150, 100}, {4050, 90}, {3970, 80}, {3900, 70}, {3840, 60}, {3790, 50},
        {3750, 40}, {3710, 30}, {3670, 20}, {3600, 10}, {3450, 5}, {3300, 0},
    };

    if (mv >= curve[0][0])
        return 100;

    for (unsigned int i = 1; i < sizeof(curve) / sizeof(curve[0]); i++)
    {
        if (mv >= curve[i][0])
        {
            uint16_t low_mv = curve[i][0], high_mv = curve[i - 1][0];
            uint16_t low_percent = curve[i][1], high_percent = curve[i - 1][1];
            return low_percent + ((uint32_t)(mv - low_mv) *
                   (high_percent - low_percent)) / (high_mv - low_mv);
        }
    }
    return 0;
}

typedef struct
{
    bool initialized;
    uint8_t previous;
    uint8_t older;
    uint8_t percent;
} esp32_battery_display_s;

// Add a voltage sample; false leaves the previous display value unchanged.
static inline bool esp32_battery_display_add(esp32_battery_display_s *display, uint16_t mv)
{
    if (!display)
        return false;
    // Reject missing or implausible single-cell readings. This affects display only.
    if (mv < 3000 || mv > 4400)
        return false;

    uint8_t sample = esp32_battery_percent(mv);
    if (!display->initialized)
    {
        *display = (esp32_battery_display_s){true, sample, sample, sample};
        return true;
    }

    // The bridge sends one sample per second. A median of three suppresses an
    // isolated excursion and a three-point deadband keeps the gauge from flickering.
    uint8_t lowest = display->previous < display->older ? display->previous : display->older;
    uint8_t highest = display->previous > display->older ? display->previous : display->older;
    uint8_t median = sample < lowest ? lowest : (sample > highest ? highest : sample);
    display->older = display->previous;
    display->previous = sample;
    int change = (int)median - display->percent;
    if (change >= 3 || change <= -3)
        display->percent = median;

    return true;
}

#endif
