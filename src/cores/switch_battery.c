#include "board_config.h"

#if defined(HOJA_SWITCH_BATTERY_TELEMETRY)

#include "devices/battery.h"
#include "devices/fuelgauge.h"
#include "ns_lib.h"

#if defined(HOJA_NS2)
#include "ns2_lib.h"
#endif

typedef struct
{
    bool external;
    bool charging;
    uint8_t percent;
} switch_battery_s;

static switch_battery_s _switch_battery_status(void)
{
    battery_status_s battery = {0};
    fuelgauge_status_s gauge = {0};
    battery_get_status(&battery);
    fuelgauge_get_status(&gauge);

    bool has_pack = battery_pack_state() != BATTERY_PACK_ABSENT;
    bool available = has_pack && gauge.display_available;
    switch_battery_s status = {
        .external = battery.connected ? battery.plugged : !available,
        .charging = has_pack && battery.connected && battery.plugged && battery.charging,
        // Both protocols lack an unknown-level encoding. Preserve the original
        // fallback when the radio has no sample or no battery is fitted.
        .percent = available ? gauge.display_percent : 100u,
    };
    return status;
}

void ns_api_hook_get_powerstatus(ns_powerstatus_s *out)
{
    if (!out)
        return;

    switch_battery_s status = _switch_battery_status();
    out->power_source = status.external ? NS_POWERSRC_EXTERNAL : NS_POWERSRC_BATTERY;
    out->charging_status = status.charging ? NS_CHARGING_ACTIVE : NS_CHARGING_IDLE;

    if (status.percent >= 75u)
        out->battery_level = NS_BATLVL_FULL;
    else if (status.percent >= 25u)
        out->battery_level = NS_BATLVL_MED;
    // Leave room for the display deadband before the existing 5% shutdown.
    else if (status.percent >= 9u)
        out->battery_level = NS_BATLVL_LOW;
    else
        out->battery_level = NS_BATLVL_CRITICAL;
}

#if defined(HOJA_NS2)
void ns2_api_hook_get_powerstatus(ns2_powerstatus_s *out)
{
    if (!out)
        return;

    switch_battery_s status = _switch_battery_status();
    out->power_source = status.external ? NS2_POWERSRC_EXTERNAL : NS2_POWERSRC_BATTERY;
    out->charging_status = status.charging ? NS2_CHARGING_ACTIVE : NS2_CHARGING_IDLE;
    out->battery_level = (status.percent * 9u + 50u) / 100u;
}
#endif

#endif
