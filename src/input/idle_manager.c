#include "input/idle_manager.h"
#include "input/idle_policy.h"

#if defined(GCU_IDLE_MANAGER_HOST_TEST)
#include "idle_manager_host_shim.h"
#else
#include "devices/battery.h"
#include "devices/rgb.h"

#include "hoja.h"
#include "board_config.h"
#include "transport/transport.h"
#include "utilities/settings.h"
#endif


volatile bool _reset_state = false;
bool _idle_active = false;

bool idle_manager_is_idle(void)
{
    return _idle_active;
}

// Call this for any function that should help keep
// the idle state from activating

void idle_manager_heartbeat()
{
    _reset_state = true;
}

void idle_manager_task(uint64_t timestamp)
{
    static uint64_t last_activity_us = 0;
#if defined(HOJA_GCU_R4K_DISCONNECT_TIMEOUT) && HOJA_GCU_R4K_DISCONNECT_TIMEOUT
    static uint64_t disconnected_since_us = 0;
    uint16_t shutdown_seconds = gamepad_config ?
        idle_policy_disconnected_shutdown_seconds(gamepad_config->reserved) : 0;
    battery_status_s power;
    bool eligible = shutdown_seconds && battery_init_complete() &&
        transport_current_connection() == TP_CONNSTAT_IDLE;
    if (eligible)
    {
        battery_get_status(&power);
        eligible = power.connected && !power.plugged;
    }
    if (!eligible)
        disconnected_since_us = 0;
    else if (!disconnected_since_us || timestamp < disconnected_since_us)
        disconnected_since_us = timestamp;
#endif

    if (_reset_state)
    {
        last_activity_us = timestamp;
#if defined(HOJA_GCU_R4K_DISCONNECT_TIMEOUT) && HOJA_GCU_R4K_DISCONNECT_TIMEOUT
        if (eligible) disconnected_since_us = timestamp;
#endif

        if (_idle_active)
        {
            rgb_set_idle(false);
            _idle_active = false;
        }

        _reset_state = false;
        return;
    }

    if (last_activity_us == 0)
    {
        last_activity_us = timestamp;
        return;
    }

#if defined(HOJA_GCU_R4K_DISCONNECT_TIMEOUT) && HOJA_GCU_R4K_DISCONNECT_TIMEOUT
    if (eligible && disconnected_since_us &&
        timestamp - disconnected_since_us >= (uint64_t)shutdown_seconds * 1000000u)
    {
        // Use a fresh PMIC reply before a voluntary ship request. Unknown
        // power state fails open; the independent critical battery path stays
        // authoritative. No USB, pairing or profile data is modified here.
        if (battery_peek_status(&power) && !power.plugged)
            hoja_deinit(hoja_shutdown);
        disconnected_since_us = timestamp;
        return;
    }
#endif

    // Called once per second. No flash reads, allocation or work on the
    // report path. Unknown extension bytes retain the original timeout.
    uint16_t timeout_seconds = IDLE_POLICY_DEFAULT_SECONDS;
#if defined(HOJA_GCU_R4K_IDLE_POLICY) && HOJA_GCU_R4K_IDLE_POLICY
    if (gamepad_config)
        timeout_seconds = idle_policy_seconds(gamepad_config->reserved);
#endif
    if (!_idle_active &&
        (timestamp - last_activity_us >= (uint64_t)timeout_seconds * 1000000u))
    {
        _idle_active = true;
        rgb_set_idle(true);
    }
}
