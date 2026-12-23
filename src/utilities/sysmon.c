#include "utilities/sysmon.h"

#include "devices/battery.h"
#include "devices/fuelgauge.h"
#include "devices/rgb.h"
#include "input/idle_manager.h"

#include "utilities/crosscore_utils.h"
#include "hoja.h"
#include "board_config.h"

// SOC (%) at or below which an unplugged device begins critical shutdown.
// Sane default of 5%; boards may override via hoja_config_s.battery_shutdown_percent.
#define SYSMON_DEFAULT_SHUTDOWN_PERCENT 5

battery_status_s _sysbattery = {.connected=false, .charging=false, .plugged=false};
fuelgauge_status_s _sysfuel = {.connected=false, .percent=100};

// Critical power shutdown function
#define CRITICAL_SHUTDOWN_TIMEOUT_US 6500 * 1000 // 6.5 seconds
static bool _shutdown_timeout_initiated;
static uint64_t _critical_deadline_us;
static bool _shutdown_lockout;
static bool _previous_pulse_set;
static rgb_s _previous_pulse;

void sysmon_init()
{
    battery_get_status(&_sysbattery);
    fuelgauge_get_status(&_sysfuel);
}

void sysmon_shutdown()
{
    _shutdown_lockout = true;
}

void sysmon_task(uint64_t timestamp)
{
    if(_shutdown_lockout) return;

    if(!battery_init_complete()) return;

#if !defined(HOJA_TRANSPORT_BT_DRIVER) && !defined(HOJA_TRANSPORT_DONGLE_DRIVER)
    // A battery but no wireless mode: off the cable there is nothing to connect to
    if(!_sysbattery.plugged)
    {
        _shutdown_lockout = true;
        hoja_deinit(hoja_shutdown);
        return;
    }
#endif

    if(_shutdown_timeout_initiated)
    {
        // A fresh PMIC reply can cancel a low-battery shutdown if external
        // power arrives during the warning. A failed read cannot cancel it.
        battery_status_s current;
        battery_update_status();
        battery_get_status(&current);
        if (current.connected && current.plugged)
        {
            _sysbattery = current;
            _shutdown_timeout_initiated = false;
            _critical_deadline_us = 0;
            if (_previous_pulse_set)
                rgb_set_pulsing(_previous_pulse);
            else
                rgb_clear_pulsing();
            rgb_set_idle(idle_manager_is_idle());
            return;
        }

        if (!_critical_deadline_us)
            _critical_deadline_us = timestamp + CRITICAL_SHUTDOWN_TIMEOUT_US;

        if(timestamp >= _critical_deadline_us)
        {
            _shutdown_lockout = true;
            hoja_deinit(hoja_shutdown);
        }

        return;
    }

    static bool flipflop = false;

    static fuelgauge_status_s tmp_fuel;

    // Flip between updating battery and fuel gauge status
    if(flipflop)
    {
        battery_status_s current;
        battery_update_status();
        battery_get_status(&current);
        if (current.connected)
        {
            if (_sysbattery.plugged && !current.plugged)
            {
                _shutdown_lockout = true;
                hoja_deinit(hoja_shutdown);
                return;
            }
            _sysbattery = current;
        }
    }
    else
    {
        fuelgauge_update_status();
        fuelgauge_get_status(&tmp_fuel);
    }
    flipflop = !flipflop;

    // PMIC and Fuel Gauge need to be present to
    // utilize the fuel gauge status
    if(_sysbattery.connected && tmp_fuel.connected)
    {
        _sysfuel = tmp_fuel;

        // Shut down at/below the configured SOC threshold. The gauge's 0%
        // already includes margin (Terminate Voltage + learned load-spike
        // delta), so a low threshold still leaves headroom for an orderly
        // shutdown.
        const hoja_config_s *cfg = hoja_config_get();
        uint8_t shutdown_percent = (cfg && cfg->battery_shutdown_percent)
                                 ? cfg->battery_shutdown_percent
                                 : SYSMON_DEFAULT_SHUTDOWN_PERCENT;

        if(_sysfuel.percent <= shutdown_percent && !_sysbattery.plugged)
        {
            sysmon_set_critical_shutdown();
        }
    }
}

void sysmon_set_critical_shutdown(void)
{
    if(_shutdown_timeout_initiated) return;

    _previous_pulse_set = rgb_get_pulsing(&_previous_pulse);
    rgb_set_idle(true);
    rgb_set_pulsing(COLOR_RED);

    _shutdown_timeout_initiated = true;
    _critical_deadline_us = 0;
}
