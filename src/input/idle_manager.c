#include "input/idle_manager.h"
#include "input/idle_policy.h"

#include "devices/battery.h"
#include "devices/rgb.h"

#include "hoja.h"
#include "board_config.h"
#include "utilities/settings.h"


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

    if (_reset_state)
    {
        last_activity_us = timestamp;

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
