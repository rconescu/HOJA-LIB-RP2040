#include "devices/haptics.h"
#include "utilities/interval.h"

#include <string.h>

#include "devices_shared_types.h"
#include "board_config.h"
#include "utilities/settings.h"

#if defined(HOJA_HAPTICS_DRIVER) && (HOJA_HAPTICS_DRIVER==HAPTICS_DRIVER_LRA_HAL)
#include "hal/lra_hal.h"
#elif defined(HOJA_HAPTICS_DRIVER) && (HOJA_HAPTICS_DRIVER==HAPTICS_DRIVER_ERM_HAL)
#include "hal/erm_hal.h"
#endif

#include "usb/webusb.h"
#include "utilities/pcm.h"

volatile uint32_t _haptic_test_remaining = 0;
webreport_cmd_confirm_t _test_cb = NULL;
static webusb_session_s _test_reply_session;

void haptic_config_cmd(haptic_cmd_t cmd, webreport_cmd_confirm_t cb)
{
    haptic_config_cmd_session(cmd, cb, webusb_session_capture());
}

void haptic_config_cmd_session(haptic_cmd_t cmd, webreport_cmd_confirm_t cb,
                               webusb_session_s session)
{
    if (!webusb_session_current(session)) return;
    switch(cmd)
    {
        default:
        break;

        case HAPTIC_CMD_TEST_STRENGTH:
        _haptic_test_remaining = (1000000) / 8000;
        _test_cb = cb;
        if (cb == webusb_command_confirm_cb)
            _test_reply_session = session;
        break;
    }
}

// The host's rumble waits while the test buzz plays: a console sends its (often silent) rumble with
// every report and would cut the buzz up, now that the app can run a test while one is connected
void haptics_set_ns_hd(ns_haptics_packet_raw_s *in)
{
    if (_haptic_test_remaining > 0)
        return;

    haptic_packet_s translated = {0};

    pcm_ns_to_fp(in, &translated);

    #if defined(HOJA_HAPTICS_PUSH_AMFM)
    HOJA_HAPTICS_PUSH_AMFM(&translated);
    #endif
}

void haptics_set_hd(haptic_packet_s *packet)
{
    if (_haptic_test_remaining > 0)
        return;

    #if defined(HOJA_HAPTICS_PUSH_AMFM)
    HOJA_HAPTICS_PUSH_AMFM(packet);
    #endif
}

void haptics_set_std(uint8_t amplitude, bool brake)
{
    if (_haptic_test_remaining > 0)
        return;

    #if defined(HOJA_HAPTICS_SET_STD)
    HOJA_HAPTICS_SET_STD(amplitude, brake);
    #endif
}

bool haptics_init() 
{
    if(haptic_config->haptic_config_version != CFG_BLOCK_HAPTIC_VERSION)
    {
        haptic_config->haptic_config_version = CFG_BLOCK_HAPTIC_VERSION;
        haptic_config->haptic_strength = 255;
        haptic_config->haptic_triggers = 1;
    }

    // Initialize the haptics
    //switch_haptics_init();

    #if defined(HOJA_HAPTICS_INIT)
    return HOJA_HAPTICS_INIT(haptic_config->haptic_strength);
    #endif
}

void haptics_stop() 
{
    #if defined(HOJA_HAPTICS_STOP)
    HOJA_HAPTICS_STOP();
    #endif
}

void haptics_task(uint64_t timestamp)
{
    #if defined(HOJA_HAPTICS_TASK)
    HOJA_HAPTICS_TASK(timestamp);
    #endif

    if(_haptic_test_remaining > 0)
    {
        static interval_s interval = {0};
        if(interval_run(timestamp, 8000, &interval))
        {
            #if defined(HOJA_HAPTICS_SET_STD)
            HOJA_HAPTICS_SET_STD(255, false);
            #endif
            _haptic_test_remaining--;
            if(!_haptic_test_remaining)
            {
                #if defined(HOJA_HAPTICS_SET_STD)
                HOJA_HAPTICS_SET_STD(0, false);
                #endif
                webreport_cmd_confirm_t done = _test_cb;
                _test_cb = NULL;
                if (done == webusb_command_confirm_cb)
                    webusb_command_confirm_cb_session(_test_reply_session, CFG_BLOCK_HAPTIC,
                                                      HAPTIC_CMD_TEST_STRENGTH, true, NULL, 0);
                else if (done)
                    done(CFG_BLOCK_HAPTIC, HAPTIC_CMD_TEST_STRENGTH, true, NULL, 0);
            }
        }
    }
}
