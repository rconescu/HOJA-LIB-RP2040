#ifndef SWITCH_RECONNECT_GRACE_H
#define SWITCH_RECONNECT_GRACE_H

#include <stdbool.h>
#include <stdint.h>
#include "drivers/bluetooth/esp32_battery.h"

enum {
    SWITCH_RECONNECT_GRACE_US = 30000000u,
    SWITCH_RECONNECT_POLL_US = 250000u,
    SWITCH_RECONNECT_MIN_SOC = 15u,
};

typedef enum {
    SWITCH_RECONNECT_WAIT,
    SWITCH_RECONNECT_HANDOFF,
    SWITCH_RECONNECT_SHUTDOWN,
} switch_reconnect_action_t;

// Require a fresh, plausible battery sample before maintaining the radio.
static inline bool switch_reconnect_power_ok(bool pmic_ok, bool voltage_fresh, uint16_t mv)
{
    return pmic_ok && voltage_fresh && mv >= 3000 && mv <= 4400 &&
           esp32_battery_percent(mv) >= SWITCH_RECONNECT_MIN_SOC;
}

// Decide whether the bounded reconnect period continues or hands off.
static inline switch_reconnect_action_t switch_reconnect_action(uint32_t now, uint32_t started,
                                                                 bool other_session, bool power_ok)
{
    if (other_session)
        return SWITCH_RECONNECT_HANDOFF;
    if (!power_ok || now - started >= SWITCH_RECONNECT_GRACE_US)
        return SWITCH_RECONNECT_SHUTDOWN;
    return SWITCH_RECONNECT_WAIT;
}

#endif
