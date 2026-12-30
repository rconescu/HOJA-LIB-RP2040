#include "devices/animations/anm_handler.h"
#include "devices/animations/anm_utility.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "hoja.h"

#include "board_config.h"
#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
#include "input/programming_mode.h"
#include "hal/sys_hal.h"
#include "devices/battery.h"
#include "devices/fuelgauge.h"
#endif
#if defined(HOJA_GCU_R4K_OUTPUT_RGB) && HOJA_GCU_R4K_OUTPUT_RGB
#include "output_rgb_render.h"
#include "output_rgb_state.h"
#include "hal/sys_hal.h"
#include "devices/battery.h"
#include "devices/fuelgauge.h"
#endif
#if defined(HOJA_GCU_R4K_RGB_TELEMETRY) && HOJA_GCU_R4K_RGB_TELEMETRY
#include "rgb_telemetry.h"
#endif

#include "devices/rgb.h"
#include "hal/rgb_hal.h"

#include "transport/transport.h"
#include "cores/cores.h"

#include "utilities/settings.h"

#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
#include "devices/animations/rgb_rules.h"
#include "devices/battery.h"
#include "devices/fuelgauge.h"
#include "utilities/boot.h"
#include "utilities/profiles.h"
#endif

// Primary animation modes
#include "devices/animations/anm_none.h"
#include "devices/animations/anm_authentic.h"
#include "devices/animations/anm_breathe.h"
#include "devices/animations/anm_fairy.h"
#include "devices/animations/anm_rainbow.h"
#include "devices/animations/anm_react.h"
#include "devices/animations/anm_shutdown.h"
#include "devices/animations/anm_idle.h"

// Player LED animation modes
#include "devices/animations/ply_chase.h"
#include "devices/animations/ply_blink.h"
#include "devices/animations/ply_idle.h"
#include "devices/animations/ply_shutdown.h"

// Overrides
#include "devices/animations/or_flash.h"
#include "devices/animations/or_indicate.h"

#include "devices/animations/rgb_modes.h"
#include "utilities/autodetect.h"
#include "transport/transport_dongle.h"

#if defined(HOJA_RGB_DRIVER) && (HOJA_RGB_DRIVER > 0)

#define ALL_LEDS_SIZE (sizeof(uint32_t) * RGB_DRIVER_LED_COUNT)

#define FADE_LENGTH_MS 500
#define FADE_LENGTH_FRAMES  ((FADE_LENGTH_MS*1000) / RGB_TASK_INTERVAL)
#define FADE_STEP_FIXED     RGB_FLOAT_TO_FIXED(1.0f / FADE_LENGTH_FRAMES)

typedef bool (*rgb_anim_fn)(rgb_s *);
typedef void (*rgb_anim_stop_fn)(void);

rgb_anim_fn         _ani_main_fn = NULL;
rgb_anim_fn         _ani_fn_get_state = NULL;
rgb_anim_stop_fn    _ani_fn_stop = NULL;
rgb_anim_fn         _ani_override_fn = NULL;
rgb_anim_stop_fn    _ani_override_stop_fn = NULL;

typedef enum 
{
    RGB_OVERRIDE_FLASH,
    RGB_OVERRIDE_INDICATE,
    RGB_OVERRIDE_SHUTDOWN,
} rgb_override_t;

uint32_t _fade_progress  = 0;

rgb_s    _fade_start[RGB_DRIVER_LED_COUNT]   = {0};
rgb_s    _fade_end[RGB_DRIVER_LED_COUNT]     = {0};

rgb_s    _current_ani_leds[RGB_DRIVER_LED_COUNT] = {0};
rgb_s    _adjusted_ani_leds[RGB_DRIVER_LED_COUNT] = {0};


uint16_t _anim_brightness = 0;

// Brightness changes (the wireless cap after Auto picks a wireless mode, the config app) ramp over
// the same time as a color fade instead of jumping
static uint16_t _anim_brightness_target = 0;
static uint16_t _anim_brightness_step = 1;

static void _anm_brightness_set(uint16_t brightness)
{
    static bool first = true;
    _anim_brightness_target = brightness;

    // The first setting applies at once: the LEDs fade in from dark anyway
    if(first)
    {
        first = false;
        _anim_brightness = brightness;
        return;
    }

    const uint32_t delta = (brightness > _anim_brightness) ? (brightness - _anim_brightness) : (_anim_brightness - brightness);
    const uint32_t step = (delta * FADE_STEP_FIXED) / RGB_FADE_FIXED_MULT;
    _anim_brightness_step = (step > 0) ? (uint16_t)step : 1;
}

static void _anm_brightness_tick(void)
{
    if(_anim_brightness < _anim_brightness_target)
    {
        const uint32_t next = _anim_brightness + _anim_brightness_step;
        _anim_brightness = (next > _anim_brightness_target) ? _anim_brightness_target : (uint16_t)next;
    }
    else if(_anim_brightness > _anim_brightness_target)
    {
        _anim_brightness = (_anim_brightness - _anim_brightness_target > _anim_brightness_step)
                         ? (uint16_t)(_anim_brightness - _anim_brightness_step)
                         : _anim_brightness_target;
    }
}
uint32_t _anim_speed = 0;
int _current_mode = -1;

bool _fade = false;
void _ani_queue_fade_start()
{
    memcpy(_fade_start, _current_ani_leds, ALL_LEDS_SIZE);
    _ani_fn_get_state(_fade_end);
    _fade_progress = 0;
    _fade = true;

    static bool first_boot = true;
    if(first_boot)
    {
        first_boot = false;

        // On first boot, fade the notification LED up from black — except in
        // Authentic mode, where get_state already placed the user-config color.
        if(rgb_config->rgb_mode != RGB_ANIM_AUTHENTIC)
        {
            const hoja_rgb_cfg_s *rcfg = &hoja_config_get()->rgb;
            if(rcfg->notification_group_index >= 0)
            {
                for(int i = 0; i < rcfg->notification_group_size && i < RGB_MAX_LEDS_PER_GROUP; i++)
                {
                    int8_t group_idx = rgb_led_groups[rcfg->notification_group_index][i];
                    if(group_idx >= 0)
                        _fade_end[group_idx].color = 0;
                }
            }
        }
    }
}

bool _ani_queue_fade_handler()
{
    // Write the state of the current mode to our fade start
    // This allows our current main mode to keep operating
    // even during a transition

    for(int i = 0; i < RGB_DRIVER_LED_COUNT; i++)
    {
        _current_ani_leds[i].color = anm_utility_blend(&(_fade_start[i]), &(_fade_end[i]), _fade_progress);
    }

    _fade_progress += FADE_STEP_FIXED;
    if(_fade_progress>=RGB_FADE_FIXED_MULT)
    {
        _fade_progress = 0;
        memcpy(_current_ani_leds, _fade_end, ALL_LEDS_SIZE);
        return true;
    }

    return false;
}

bool _rgb_shutting_down = false;

void anm_handler_shutdown(callback_t cb)
{
    _rgb_shutting_down = true;
    anm_shutdown_set_cb(cb);
    _ani_main_fn = anm_shutdown_handler;
    _ani_fn_get_state = anm_shutdown_get_state;
    _ani_queue_fade_start();
}

void anm_handler_setup_mode(uint8_t rgb_mode, uint16_t brightness, uint32_t animation_time_ms)
{
    if(_rgb_shutting_down) return;
    
    _anim_speed = animation_time_ms;
    anm_utility_set_time_ms(animation_time_ms);

    _anm_brightness_set(brightness);

    _current_mode = rgb_mode;

    switch(rgb_mode)
    {
        case RGB_ANIM_AUTHENTIC:
            _ani_main_fn = anm_authentic_handler;
            _ani_fn_get_state = anm_authentic_get_state;
        break;

        case RGB_ANIM_NONE:
            _ani_main_fn = anm_none_handler;
            _ani_fn_get_state = anm_none_get_state;
        break;

        case RGB_ANIM_RAINBOW:
            _ani_main_fn = anm_rainbow_handler;
            _ani_fn_get_state = anm_rainbow_get_state;
        break;

        case RGB_ANIM_REACT:
            _ani_main_fn = anm_react_handler;
            _ani_fn_get_state = anm_react_get_state;
        break;

        case RGB_ANIM_FAIRY:
            _ani_main_fn = anm_fairy_handler;
            _ani_fn_get_state = anm_fairy_get_state;
        break;

        case RGB_ANIM_IDLE:
            _ani_main_fn = anm_idle_handler;
            _ani_fn_get_state = anm_idle_get_state;
        break;

        default:
            _ani_main_fn = anm_none_handler;
            _ani_fn_get_state = anm_none_get_state;
        break;
    }

    _ani_queue_fade_start();
}

void _notification_manager(rgb_s *output)
{
    const hoja_rgb_cfg_s *rcfg = &hoja_config_get()->rgb;
    if(rcfg->notification_group_index < 0) return;

    const int8_t notif_group = rcfg->notification_group_index;
    uint8_t notif_size = rcfg->notification_group_size;
    if(notif_size > RGB_MAX_LEDS_PER_GROUP) notif_size = RGB_MAX_LEDS_PER_GROUP;

    rgb_s notif_leds[RGB_MAX_LEDS_PER_GROUP] = {0};

    // Get the current notif LEDs
    for(int i = 0; i < notif_size; i++)
    {
        uint8_t this_idx = rgb_led_groups[notif_group][i];
        notif_leds[i] = output[this_idx];
    }

    rgb_s ss_color;
    rgb_s pulse_color;
    if(rgb_get_notification(&ss_color))
    {
        if(ply_blink_handler_ss(notif_leds, notif_size, ss_color))
        {
            rgb_clear_notification();
        }
    }
    else if(rgb_get_pulsing(&pulse_color))
    {
        if(ply_blink_handler(notif_leds, notif_size, pulse_color))
        {

        }
    }

    // Write the player LED colors to the output
    for(int i = 0; i < notif_size; i++)
    {
        uint8_t this_idx = rgb_led_groups[notif_group][i];
        output[this_idx] = notif_leds[i];
    }
}

#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
// Local indication runs at the RGB frame rate, never in the input/report path.
// It uses the configured physical LED groups and yields to all manufacturer
// notifications, power warnings and connection animations.
static void _anm_programming_overlay(rgb_s *output, uint32_t now_us,
                                     bool available)
{
    static programming_visual_event_t recent_event;
    static uint32_t event_at_us;
    const programming_visual_event_t next = programming_mode_take_visual_event();
    if (next != PROGRAMMING_VISUAL_EVENT_NONE) {
        recent_event = next;
        event_at_us = now_us;
    }
    uint8_t face = 0xffu;
    const programming_visual_state_t state = programming_mode_visual_state(&face);
    const uint32_t age = (uint32_t)(now_us - event_at_us);
    if (age >= 600000u) recent_event = PROGRAMMING_VISUAL_EVENT_NONE;
    if (state == PROGRAMMING_VISUAL_IDLE &&
        recent_event == PROGRAMMING_VISUAL_EVENT_NONE) return;
    if (!available) return;

    const hoja_config_s *board = hoja_config_get();
    if (!board || transport_current_connection() != TP_CONNSTAT_CONNECTED)
        return;
    const hoja_rgb_cfg_s *layout = &board->rgb;
    rgb_s pending;
    if (rgb_get_notification(&pending) || rgb_get_pulsing(&pending)) return;
    battery_status_s power = {0};
    fuelgauge_status_s gauge = {0};
    battery_get_status(&power);
    fuelgauge_get_status(&gauge);
    if (power.charging || (gauge.connected && gauge.percent <= 20u)) return;
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
    if (rgb_rules_live_context(0u) & (RGB_RULE_CONTEXT_PAIRING |
            RGB_RULE_CONTEXT_UPDATE | RGB_RULE_CONTEXT_FAULT |
            RGB_RULE_CONTEXT_STANDBY)) return;
#endif
    rgb_s color = COLOR_CYAN;
    bool lit = ((now_us / 450000u) & 1u) == 0u;
    if (state == PROGRAMMING_VISUAL_TURBO) color = COLOR_GREEN;
    if (state == PROGRAMMING_VISUAL_RECORD_ARM ||
        state == PROGRAMMING_VISUAL_RECORDING) {
        color = COLOR_PURPLE;
        lit = state == PROGRAMMING_VISUAL_RECORD_ARM ||
              ((now_us / 140000u) & 1u) == 0u;
    }
    if (state == PROGRAMMING_VISUAL_CLEAR) {
        color = COLOR_CYAN;
        lit = ((now_us / 140000u) & 1u) == 0u;
    }
    if (state == PROGRAMMING_VISUAL_REMAP) {
        color = COLOR_CYAN;
        lit = ((now_us / 140000u) & 1u) == 0u;
    }
    if (recent_event != PROGRAMMING_VISUAL_EVENT_NONE) {
        lit = ((age / 100000u) & 1u) == 0u;
        switch (recent_event) {
        case PROGRAMMING_VISUAL_EVENT_SAVED: color = COLOR_GREEN; break;
        case PROGRAMMING_VISUAL_EVENT_TURBO_ENABLED: color = COLOR_GREEN; break;
        case PROGRAMMING_VISUAL_EVENT_TURBO_DISABLED: color = COLOR_CYAN; break;
        case PROGRAMMING_VISUAL_EVENT_REJECTED:
        case PROGRAMMING_VISUAL_EVENT_STORAGE_FAILED: color = COLOR_RED; break;
        case PROGRAMMING_VISUAL_EVENT_CANCEL: color = COLOR_PURPLE; break;
        case PROGRAMMING_VISUAL_EVENT_EXIT: color = COLOR_BLUE; break;
        default: color = COLOR_CYAN; break;
        }
    }
    const int8_t status = layout->notification_group_index;
    if (status >= 0 && status < RGB_MAX_GROUPS) {
        for (unsigned i = 0; i < layout->notification_group_size &&
                             i < RGB_MAX_LEDS_PER_GROUP; ++i) {
            const int8_t led = rgb_led_groups[status][i];
            if (led >= 0 && led < RGB_DRIVER_LED_COUNT)
                output[led] = lit ? color : COLOR_BLACK;
        }
    }
    if (face >= 4u || state == PROGRAMMING_VISUAL_IDLE) return;
    for (unsigned i = 0; i < layout->key_mapping_count &&
                         i < RGB_MAX_KEY_MAPPINGS; ++i) {
        if (layout->key_mappings[i].input != (mapper_input_code_t)face)
            continue;
        const uint8_t group = layout->key_mappings[i].group;
        if (group >= RGB_MAX_GROUPS || group == (uint8_t)status) break;
        for (unsigned j = 0; j < RGB_MAX_LEDS_PER_GROUP; ++j) {
            const int8_t led = rgb_led_groups[group][j];
            if (led >= 0 && led < RGB_DRIVER_LED_COUNT)
                output[led] = lit ? color : COLOR_BLACK;
        }
        break;
    }
}
#endif

// The LEDs that show the player: the player group (4-LED chase), else the notification group (blink)
static bool _player_leds_get(int8_t *group_idx, uint8_t *count, bool *use_chase)
{
    const hoja_rgb_cfg_s *rcfg = &hoja_config_get()->rgb;

    if(rcfg->player_group_index >= 0)
    {
        *group_idx = rcfg->player_group_index;
        *count     = RGB_PLAYER_GROUP_SIZE;
        *use_chase = true;
    }
    else if(rcfg->notification_group_index >= 0)
    {
        *group_idx = rcfg->notification_group_index;
        *count     = rcfg->notification_group_size;
        *use_chase = false;
    }
    else return false;

    if(*count > RGB_MAX_LEDS_PER_GROUP) *count = RGB_MAX_LEDS_PER_GROUP;
    return true;
}

// Plays the connecting animation (chase or blink) in color on the player LEDs
static void _player_connecting_draw(rgb_s *output, rgb_s color)
{
    int8_t  player_group_idx;
    uint8_t player_leds_count;
    bool    use_chase;
    if(!_player_leds_get(&player_group_idx, &player_leds_count, &use_chase)) return;

    // Not connecting while the config app holds the radio: steady white says the app is linked
    if (rgb_get_app_link())
    {
        for (int i = 0; i < player_leds_count; i++)
            output[rgb_led_groups[player_group_idx][i]] = COLOR_WHITE;
        return;
    }

    rgb_s player_leds[RGB_MAX_LEDS_PER_GROUP] = {0};
    for(int i = 0; i < player_leds_count; i++)
        player_leds[i] = output[rgb_led_groups[player_group_idx][i]];

    if(use_chase)
        ply_chase_handler(player_leds, color);
    else
        ply_blink_handler(player_leds, player_leds_count, color);

    for(int i = 0; i < player_leds_count; i++)
        output[rgb_led_groups[player_group_idx][i]] = player_leds[i];
}

void _player_connection_manager(rgb_s *output) 
{
    switch(transport_current_connection())
    {
        case TP_CONNSTAT_IDLE:
        case TP_CONNSTAT_UNDEFINED:
            _player_connecting_draw(output, core_current_color_get());
        break;

        default:
        {
            int8_t  player_group_idx;
            uint8_t player_leds_count;
            bool    use_chase;
            if(!_player_leds_get(&player_group_idx, &player_leds_count, &use_chase)) return;

            // Reactive mode can leave player LEDs black if the player group
            // is not actively driven by input. Seed player LEDs with the
            // configured player-group color before applying the player mask.
            rgb_s player_leds[RGB_MAX_LEDS_PER_GROUP] = {0};
            for(int i = 0; i < player_leds_count; i++)
            {
                player_leds[i] = rgb_colors_safe[player_group_idx];
            }
            ply_idle_handler(player_leds, transport_current_player_number());

            for(int i = 0; i < player_leds_count; i++)
                output[rgb_led_groups[player_group_idx][i]] = player_leds[i];
        }
        break;
    }  
}

volatile bool _anm_idle_active = false;
void anm_set_idle_enable(bool enable)
{
    static int store_mode = 0;
    static int store_bright = 0;
    
    if(enable && !_anm_idle_active)
    {
        store_mode = _current_mode;
        store_bright = _anim_brightness_target;
        // The idle glow dims the LEDs, never brightens them past the user's setting
        const uint16_t idle_bright = (uint16_t)(500u * RGB_BRIGHTNESS_SUBSTEPS);
        anm_handler_setup_mode(RGB_ANIM_IDLE, (store_bright < idle_bright) ? (uint16_t)store_bright : idle_bright,
                               _anim_speed);
        _anm_idle_active = true;

    }
    else if (!enable && _anm_idle_active)
    {
        anm_handler_setup_mode(store_mode, store_bright, _anim_speed);
        _anm_idle_active = false;
    }
}

// Auto mode, or following the dongle: every LED shows the player LED color until the mode is
// confirmed, with the player LEDs playing the connecting animation. The mode's own lighting keeps
// running underneath (static modes only draw once), then fades in. The config app connected while Auto
// waits for it (on external power) keeps it, with steady white player LEDs: the mode underneath is only
// the one Auto was trying when it paused.
static rgb_s _anm_hold_leds[RGB_DRIVER_LED_COUNT] = {0};

// While connecting, something has to show the controller is on: a player or notification color too
// dark to see (black, or a board without either group) shows a neutral white instead, and it plays
// at least as bright as the 5% setting, but never brighter than the user's setting above that. The
// user's colors return once connected.
#define ANM_CONNECTING_DARK            0x30u
#define ANM_CONNECTING_MIN_SETTING     0.05f

// The connecting minimum fades in and out with the hold, so the brightness slides between it and the
// user's setting instead of jumping
static uint16_t _anm_hold_min_tick(bool hold)
{
    static uint16_t min = 0;
    static uint16_t shown = 0;
    if (!min)
        min = rgb_brightness_from_setting(ANM_CONNECTING_MIN_SETTING);

    uint32_t step = ((uint32_t)min * FADE_STEP_FIXED) / RGB_FADE_FIXED_MULT;
    step = step ? step : 1u;
    if (hold)
        shown = ((uint32_t)shown + step > min) ? min : (uint16_t)(shown + step);
    else
        shown = (shown > step) ? (uint16_t)(shown - step) : 0u;
    return shown;
}

static rgb_s _anm_connecting_color(rgb_s color)
{
    if (color.r < ANM_CONNECTING_DARK && color.g < ANM_CONNECTING_DARK && color.b < ANM_CONNECTING_DARK)
        return COLOR_WHITE;
    return color;
}

static bool _anm_auto_hold(void)
{
    static bool holding = false;

    if(!autodetect_pending() && !transport_dongle_choosing())
    {
        if(holding)
        {
            holding = false;
            memcpy(_fade_start, _anm_hold_leds, ALL_LEDS_SIZE);
            // A mode change mid-hold queues its own fade: keep its target, not the colors on the way
            if(!_fade)
                memcpy(_fade_end, _current_ani_leds, ALL_LEDS_SIZE);
            _fade_progress = 0;
            _fade = true;
        }
        return false;
    }

    const hoja_rgb_cfg_s *rcfg = &hoja_config_get()->rgb;
    const int8_t group = (rcfg->player_group_index >= 0) ? rcfg->player_group_index : rcfg->notification_group_index;
    rgb_s color = _anm_connecting_color((group >= 0) ? rgb_colors_safe[group] : COLOR_WHITE);

    // Fades in from dark, the same way the modes fade
    static uint32_t fade_in_progress = 0;
    rgb_s dark = {0};
    rgb_s shown = {.color = anm_utility_blend(&dark, &color, fade_in_progress)};
    for(int i = 0; i < RGB_DRIVER_LED_COUNT; i++)
        _anm_hold_leds[i] = shown;

    // The player LEDs show it's still connecting
    _player_connecting_draw(_anm_hold_leds, shown);

    if(fade_in_progress < RGB_FADE_FIXED_MULT)
    {
        fade_in_progress += FADE_STEP_FIXED;
        if(fade_in_progress > RGB_FADE_FIXED_MULT)
            fade_in_progress = RGB_FADE_FIXED_MULT;
    }

    holding = true;
    return true;
}

#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
static uint32_t _anm_rules_context(uint8_t low_battery_percent)
{
    uint32_t context = 0;
    if (transport_current_connection() == TP_CONNSTAT_CONNECTED)
        context |= RGB_RULE_CONTEXT_CONNECTED;
    const boot_info_s *boot = boot_get_info();
    if (boot && boot->transport == GAMEPAD_TRANSPORT_BLUETOOTH)
        context |= RGB_RULE_CONTEXT_BLUETOOTH;
    battery_status_s battery = {0};
    battery_get_status(&battery); // Cached snapshot; no PMIC I2C on the RGB task.
    if (battery.connected && battery.charging)
        context |= RGB_RULE_CONTEXT_CHARGING;
    if (battery.plugged)
        context |= RGB_RULE_CONTEXT_EXTERNAL_POWER;
    fuelgauge_status_s gauge = {0};
    fuelgauge_get_status(&gauge); // Cached snapshot; no ADC read on the RGB task.
    if (gauge.connected && gauge.percent <= low_battery_percent)
        context |= RGB_RULE_CONTEXT_BATTERY_LOW;
    return context;
}

static void _anm_rules_apply(rgb_s *output)
{
    rgb_rules_s rules;
    if (!rgb_rules_snapshot(&rules))
        return;
    const hoja_rgb_cfg_s *layout = &hoja_config_get()->rgb;
    bool protected_led[RGB_DRIVER_LED_COUNT] = {0};
    const int8_t status_groups[] = {layout->player_group_index, layout->notification_group_index};
    for (unsigned status = 0; status < 2; ++status) {
        int8_t group = status_groups[status];
        if (group < 0 || group >= rgb_group_count)
            continue;
        for (unsigned led = 0; led < RGB_MAX_LEDS_PER_GROUP; ++led) {
            int8_t index = rgb_led_groups[group][led];
            if (index >= 0 && index < RGB_DRIVER_LED_COUNT)
                protected_led[index] = true;
        }
    }
    const uint32_t context = rgb_rules_live_context(
        _anm_rules_context(rgb_rules_low_battery_percent(&rules)));
    const uint8_t profile = profiles_active_index();
    for (uint8_t group = 0; group < rgb_group_count; ++group) {
        uint32_t color;
        if (!rgb_rules_pick_snapshot(&rules, context, profile, group, &color))
            continue;
        for (unsigned led = 0; led < RGB_MAX_LEDS_PER_GROUP; ++led) {
            int8_t index = rgb_led_groups[group][led];
            if (index >= 0 && index < RGB_DRIVER_LED_COUNT && !protected_led[index]) {
                output[index].r = (uint8_t)(color >> 16);
                output[index].g = (uint8_t)(color >> 8);
                output[index].b = (uint8_t)color;
            }
        }
    }
}
#endif

// Call this once per frame
void anm_handler_tick()
{
    // Only compile this function if we have our driver update function
    #if defined(HOJA_RGB_DRIVER) && (HOJA_RGB_DRIVER>0)
    const bool hold = _anm_auto_hold();

    if(_fade)
    {
        if(_ani_queue_fade_handler(_current_ani_leds))
        {
            _fade = false;
        }
    }
    else if(_ani_main_fn != NULL)
    {
        _ani_main_fn(_current_ani_leds);
    }

    if(!_rgb_shutting_down)
    {
        #if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
        // User rules change only the background. Auto, idle, shutdown and manufacturer status
        // indications retain their own animations and higher visual priority.
        if (!_anm_idle_active && !hold)
            _anm_rules_apply(_current_ani_leds);
        #endif
        // While Auto holds, the hold plays the connecting animation itself (they share its state)
        if(!_anm_idle_active && !hold)
            _player_connection_manager(_current_ani_leds);

#if defined(HOJA_GCU_R4K_GRIP_VISUAL) && HOJA_GCU_R4K_GRIP_VISUAL
        // Auto-mode's separate connecting frame is sent in place of the
        // normal frame below. Keep an outstanding one-shot diagnostic visible
        // on that frame as well; otherwise a missed startup mode can hide the
        // very cue that identifies it. Ordinary pulsing is unchanged.
        if (hold)
        {
            rgb_s pending;
            if (rgb_get_notification(&pending))
                _notification_manager(_anm_hold_leds);
        }
        else
            _notification_manager(_current_ani_leds);
#else
        _notification_manager(_current_ani_leds);
#endif
    }

#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
    _anm_programming_overlay(_current_ani_leds, (uint32_t)sys_hal_now_us(),
                              !_rgb_shutting_down && !_anm_idle_active && !hold);
#endif

    // Process brightness/gamma
    _anm_brightness_tick();
    uint16_t brightness = _anim_brightness;
    const uint16_t hold_min = _anm_hold_min_tick(hold);
    if (brightness < hold_min)
        brightness = hold_min;
    #if (RGB_DRIVER_OUTPUT_FRAMES > 1)
    // Straight into the frames the LED driver plays in turn
    anm_utility_process(hold ? _anm_hold_leds : _current_ani_leds, RGB_DRIVER_FRAMES(), brightness);
    #else
    anm_utility_process(hold ? _anm_hold_leds : _current_ani_leds, _adjusted_ani_leds, brightness);

#if defined(HOJA_GCU_R4K_OUTPUT_RGB) && HOJA_GCU_R4K_OUTPUT_RGB
    // The output effect is never allowed to obscure connecting, idle,
    // shutdown, low-battery or charging indications. Status/Power LED is
    // excluded by the board-specific renderer in every case.
    if (!_rgb_shutting_down && !_anm_idle_active && !hold && rgb_config &&
#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
        !programming_mode_active() &&
#endif
        transport_current_connection() == TP_CONNSTAT_CONNECTED)
    {
        battery_status_s power = {0};
        fuelgauge_status_s gauge = {0};
        battery_get_status(&power);
        fuelgauge_get_status(&gauge);
        uint8_t warning_percent = 20u;
        bool priority_status = false;
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
        rgb_rules_s output_rules;
        if (rgb_rules_snapshot(&output_rules))
            warning_percent = rgb_rules_low_battery_percent(&output_rules);
        priority_status = (rgb_rules_live_context(0u) &
            (RGB_RULE_CONTEXT_PAIRING | RGB_RULE_CONTEXT_UPDATE |
             RGB_RULE_CONTEXT_FAULT | RGB_RULE_CONTEXT_STANDBY)) != 0u;
#endif
        if (!power.charging && !priority_status &&
            !(gauge.connected && gauge.percent <= warning_percent))
            gcu_output_rgb_render(_adjusted_ani_leds, (uint32_t)sys_hal_now_us(),
                                  rgb_config->reserved);
        else
            (void)gcu_output_rgb_take_rises(); // Never replay a masked press later.
    }
    else
        (void)gcu_output_rgb_take_rises();
#endif

    RGB_DRIVER_UPDATE(_adjusted_ani_leds);
    #if defined(HOJA_GCU_R4K_RGB_TELEMETRY) && HOJA_GCU_R4K_RGB_TELEMETRY
    gcu_rgb_telemetry_publish(_adjusted_ani_leds);
    #endif
    #endif
    #endif
}

void ani_setup_override(rgb_override_t override, uint32_t *parameters)
{
    
}

#endif
