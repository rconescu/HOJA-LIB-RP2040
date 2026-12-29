#include "usb/webusb.h"
#include "utilities/interval.h"
#include "input_shared_types.h"
#if defined(HOJA_GCU_R4K_RGB_TELEMETRY) && HOJA_GCU_R4K_RGB_TELEMETRY
#include "rgb_telemetry.h"
#endif

#include "utilities/settings.h"
#include "utilities/static_config.h"
#include "utilities/profiles.h"
#include "utilities/crc32.h"
#include "utilities/bench_log.h"
#if defined(HOJA_GCU_R4K_GRIP_TRACE) && HOJA_GCU_R4K_GRIP_TRACE
#include "grip_trace.h"
#endif
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
#include "devices/animations/rgb_rules_config.h"
#endif
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
#include "input/turbo_config.h"
#endif
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
#include "input/face_sequence_config.h"
#endif
#if (defined(HOJA_GCU_R4K_HOST_CONFIG) && HOJA_GCU_R4K_HOST_CONFIG) || \
    (defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL)
#include "utilities/console_hosts.h"
#endif

#include "input/analog.h"
#include "input/imu.h"
#include "input/hover.h"
#include "input/snapback/snapback_capture.h"
#include "devices/battery.h"
#include "devices/fuelgauge.h"

#include "hoja.h"

#include "input/mapper.h"

#include "hhl_tusb.h"

#include <stdatomic.h>

#include "hoja_bsp.h"
#include "hal/sys_hal.h"

// The app's live input isn't a report to the game: the game's own reports keep the task cycle and the
// report rate
static const webusb_sink_s _webusb_usb_sink = {
    .send       = hhl_tusb_webusb_report_send,
    .send_input = hhl_tusb_webusb_report_send,
    .ready      = hhl_tusb_webusb_report_ready_blocking,
};

static _Atomic(const webusb_sink_s *) _webusb_sink = &_webusb_usb_sink;
// Even while stable; odd only during a transport-task ownership change.
static atomic_uint _webusb_sink_generation = 2u;

// Every sink belongs to one core: USB's to the core that runs the task loop, the dongle's and BLE's
// to the core that set them. A packet from the other core (the stick processing's snapback capture,
// a command finished there) waits here, and that core's task loop sends it (webusb_send_rawinput):
// TinyUSB and the radio stacks aren't safe to call from both cores.
#define WEBUSB_DEFERRED_LEN 4
static uint8_t _webusb_deferred[WEBUSB_DEFERRED_LEN][64];
static uint8_t _webusb_deferred_size[WEBUSB_DEFERRED_LEN];
static webusb_session_s _webusb_deferred_session[WEBUSB_DEFERRED_LEN];
static uint8_t _webusb_deferred_head = 0;
static uint8_t _webusb_deferred_tail = 0;
static atomic_flag _webusb_deferred_lock = ATOMIC_FLAG_INIT;

// Both processors' task and callback paths can produce a reply. Keep the
// critical section short and bounded; never call a transport with it held.
static bool _webusb_deferred_lock_enter(uint32_t *irq)
{
    *irq = sys_hal_irq_save();
    for (unsigned attempt = 0; attempt < 128u; ++attempt)
        if (!atomic_flag_test_and_set_explicit(&_webusb_deferred_lock,
                                                memory_order_acquire))
            return true;
    sys_hal_irq_restore(*irq);
    return false;
}

static void _webusb_deferred_lock_leave(uint32_t irq)
{
    atomic_flag_clear_explicit(&_webusb_deferred_lock, memory_order_release);
    sys_hal_irq_restore(irq);
}
// The task loop's core (hoja.c _hoja_task_1), where TinyUSB runs
#if HOJA_BSP_CORES > 1
#define WEBUSB_USB_CORE 1u
#else
#define WEBUSB_USB_CORE 0u
#endif
static atomic_uint _webusb_sink_core = WEBUSB_USB_CORE;

// The even generation is the session identity. A setter atomically claims it
// by making it odd before touching the sink, so a conditional close cannot
// overwrite a newer transport that arrived after its check.
static uint32_t _webusb_sink_claim(void)
{
    uint32_t prior;
    for (;;) {
        prior = atomic_load_explicit(&_webusb_sink_generation, memory_order_acquire);
        if (prior & 1u)
            continue;
        uint32_t expected = prior;
        if (atomic_compare_exchange_weak_explicit(&_webusb_sink_generation,
                &expected, prior + 1u, memory_order_acq_rel, memory_order_acquire))
            return prior;
    }
}

static void _webusb_sink_replace_claimed(uint32_t prior, const webusb_sink_s *sink)
{
    // A session ended or began elsewhere: the game gets its input back
    mapper_hold_game_inputs(false);
    atomic_store_explicit(&_webusb_sink, sink ? sink : &_webusb_usb_sink,
                          memory_order_release);
    atomic_store_explicit(&_webusb_sink_core,
                          sink ? sys_hal_core_num() : WEBUSB_USB_CORE,
                          memory_order_release);
    uint32_t irq;
    if (_webusb_deferred_lock_enter(&irq))
    {
        _webusb_deferred_tail = _webusb_deferred_head;
        _webusb_deferred_lock_leave(irq);
    }
    // If another core held the queue for the bounded lock attempt, stale
    // entries still carry their old session and are discarded on drain.
    atomic_store_explicit(&_webusb_sink_generation, prior + 2u, memory_order_release);
}

void webusb_set_sink(const webusb_sink_s *sink)
{
    uint32_t irq = sys_hal_irq_save();
    uint32_t prior = _webusb_sink_claim();
    _webusb_sink_replace_claimed(prior, sink);
    sys_hal_irq_restore(irq);
}

const webusb_sink_s *webusb_get_sink(void)
{
    const webusb_sink_s *sink = atomic_load_explicit(&_webusb_sink, memory_order_acquire);
    return (sink == &_webusb_usb_sink) ? NULL : sink;
}

webusb_session_s webusb_session_capture(void)
{
    for (unsigned attempt = 0; attempt < 16u; ++attempt)
    {
        uint32_t before = atomic_load_explicit(&_webusb_sink_generation,
                                                memory_order_acquire);
        if (before & 1u)
            continue;
        const webusb_sink_s *sink = webusb_get_sink();
        uint32_t after = atomic_load_explicit(&_webusb_sink_generation,
                                               memory_order_acquire);
        if (before == after)
            return (webusb_session_s){sink, after};
    }
    return (webusb_session_s){NULL, 0};
}

bool webusb_session_current(webusb_session_s session)
{
    return session.generation && !(session.generation & 1u) &&
        session.generation == atomic_load_explicit(&_webusb_sink_generation,
                                                    memory_order_acquire) &&
        session.sink == webusb_get_sink();
}

bool webusb_set_sink_if_session(webusb_session_s expected,
                                const webusb_sink_s *replacement)
{
    if (!expected.generation || (expected.generation & 1u))
        return false;
    uint32_t irq = sys_hal_irq_save();
    uint32_t prior = expected.generation;
    bool claimed = atomic_compare_exchange_strong_explicit(&_webusb_sink_generation,
        &prior, expected.generation + 1u, memory_order_acq_rel, memory_order_acquire);
    bool matched = claimed && expected.sink == webusb_get_sink();
    if (matched)
        _webusb_sink_replace_claimed(expected.generation, replacement);
    else if (claimed)
        atomic_store_explicit(&_webusb_sink_generation, expected.generation,
                              memory_order_release);
    sys_hal_irq_restore(irq);
    return matched;
}

bool webusb_set_sink_if_current(const webusb_sink_s *expected,
                                const webusb_sink_s *replacement)
{
    // Sink changes originate in the transport task. A delayed disconnect
    // from an older owner must leave a newer transport's session intact.
    uint32_t irq = sys_hal_irq_save();
    uint32_t prior = _webusb_sink_claim();
    bool matched = webusb_get_sink() == expected;
    if (matched)
        _webusb_sink_replace_claimed(prior, replacement);
    else
        atomic_store_explicit(&_webusb_sink_generation, prior, memory_order_release);
    sys_hal_irq_restore(irq);
    return matched;
}

uint8_t _webusb_focused_hover = 0;
uint8_t _webusb_report_mode = WEBUSB_INPUT_RAW;

static atomic_bool _ready_to_go = false;
// A stream may stop and restart while the same transport session remains.
// Cached transport readiness must not survive that boundary.
static atomic_uint _webusb_stream_epoch = 1u;

static void _webusb_mark_unready(void)
{
    if(!_ready_to_go)
        return;

    atomic_fetch_add_explicit(&_webusb_stream_epoch, 1u, memory_order_acq_rel);
    _ready_to_go = false;
    mapper_webusb_remap_preview_end();
}

bool webusb_outputting_check()
{
    return _ready_to_go;
}

void webusb_stream_stop(void)
{
    _webusb_mark_unready();
}

// Can be used to block until webUSB
// is clear and ready to send output data
// Set timeout to value greater than zero.
static bool webusb_ready_blocking(const webusb_sink_s *sink, int timeout)
{
    return sink->ready && sink->ready(timeout);
}


static bool _webusb_defer(const uint8_t *data, uint16_t size,
                          webusb_session_s session)
{
    uint32_t irq;
    if (!_webusb_deferred_lock_enter(&irq))
        return false;
    bool queued = false;
    uint8_t next = (uint8_t)((_webusb_deferred_head + 1u) % WEBUSB_DEFERRED_LEN);
    if (webusb_session_current(session) && next != _webusb_deferred_tail &&
        size <= 64u)
    {
        memcpy(_webusb_deferred[_webusb_deferred_head], data, size);
        _webusb_deferred_size[_webusb_deferred_head] = (uint8_t)size;
        _webusb_deferred_session[_webusb_deferred_head] = session;
        _webusb_deferred_head = next;
        queued = true;
    }
    _webusb_deferred_lock_leave(irq);
    return queued;
}

static void _webusb_send_deferred(void)
{
    for (;;)
    {
        uint32_t irq;
        if (!_webusb_deferred_lock_enter(&irq))
            return;
        if (_webusb_deferred_tail == _webusb_deferred_head)
        {
            _webusb_deferred_lock_leave(irq);
            return;
        }
        uint8_t i = _webusb_deferred_tail;
        uint8_t data[64];
        const uint8_t size = _webusb_deferred_size[i];
        const webusb_session_s session = _webusb_deferred_session[i];
        memcpy(data, _webusb_deferred[i], size);
        _webusb_deferred_tail = (uint8_t)((i + 1u) % WEBUSB_DEFERRED_LEN);
        _webusb_deferred_lock_leave(irq);
        if (webusb_session_current(session))
        {
            // Use the captured sink, not the global pointer: a handoff after
            // the check must not route an old reply into the new transport.
            const webusb_sink_s *sink = session.sink ? session.sink : &_webusb_usb_sink;
#if defined(HOJA_WEBUSB_TEST) && HOJA_WEBUSB_TEST
            extern void webusb_test_before_deferred_send(void);
            webusb_test_before_deferred_send();
#endif
            if (!webusb_session_current(session))
                continue;
            bool sent = sink->send_session ?
                sink->send_session(session, data, size) : sink->send(data, size);
            if (!sent && webusb_session_current(session))
                _webusb_mark_unready();
        }
    }
}

void webusb_drain_replies(void) { _webusb_send_deferred(); }

bool webusb_send_bulk_session(webusb_session_s session,
                              const uint8_t *data, uint16_t size)
{
    if (!_ready_to_go || !webusb_session_current(session) || !data || size > 64u)
        return false;

    if (sys_hal_core_num() != atomic_load_explicit(&_webusb_sink_core,
                                                    memory_order_acquire))
        return _webusb_defer(data, size, session);

    const webusb_sink_s *sink = session.sink ? session.sink : &_webusb_usb_sink;
    if (!webusb_session_current(session))
        return false;
#if defined(HOJA_WEBUSB_TEST) && HOJA_WEBUSB_TEST
    extern void webusb_test_before_direct_send(void);
    webusb_test_before_direct_send();
#endif
    // A transport may claim the sink while the sender is preparing the
    // packet. In particular, the USB sink has no session-aware callback.
    // Do not submit a reply that became stale before this final call.
    if (!webusb_session_current(session))
        return false;
    bool sent = sink->send_session ?
        sink->send_session(session, data, size) : sink->send(data, size);
    if (!sent)
    {
        if (webusb_session_current(session))
            _webusb_mark_unready();
        return false;
    }
    return true;
}

void webusb_send_bulk(const uint8_t *data, uint16_t size)
{
    (void)webusb_send_bulk_session(webusb_session_capture(), data, size);
}

#define CLAMP_0_255(value) ((value) < 0 ? 0 : ((value) > 255 ? 255 : (value)))
void webusb_send_rawinput(uint64_t timestamp)
{
    static interval_s interval_ready = {0};
    static interval_s interval = {0};
    static imu_data_s imu = {0};

    static bool ready = false;
    static webusb_session_s ready_session = {0};
    static uint32_t ready_epoch = 0;

    if(!_ready_to_go)
    {
        ready = false;
        return;
    }

    webusb_drain_replies();
    const uint32_t stream_epoch = atomic_load_explicit(&_webusb_stream_epoch,
                                                        memory_order_acquire);
    webusb_session_s session = webusb_session_capture();
    const webusb_sink_s *sink = session.sink ? session.sink : &_webusb_usb_sink;
    if (!webusb_session_current(session) ||
        (!sink->send_input && !sink->send_input_session))
        return;

    if (!ready || ready_epoch != stream_epoch ||
        !webusb_session_current(ready_session))
    {
        ready = false;
        if(webusb_ready_blocking(sink, 256) && webusb_session_current(session))
        {
            ready = true;
            ready_session = session;
            ready_epoch = stream_epoch;
        }
        else if (webusb_session_current(session))
            _webusb_mark_unready();
    }

    if (interval_run(timestamp, 8000, &interval) && ready)
    {
        static uint8_t webusb_input_report[64] = {0};

        // Charge status
        static battery_status_s batstat = {0};
        static fuelgauge_status_s fgstat = {0};

        battery_get_status(&batstat);
        fuelgauge_get_status(&fgstat);

        webusb_input_report[1] = (uint8_t)batstat.charging | ((uint8_t)batstat.charging_done << 1);
        webusb_input_report[2] = fgstat.percent;

        static imu_data_s imu = {0};
        imu_access_safe(&imu);
        memcpy(&webusb_input_report[3], &imu.ax, 2);
        memcpy(&webusb_input_report[5], &imu.ay, 2);
        memcpy(&webusb_input_report[7], &imu.az, 2);

        memcpy(&webusb_input_report[9], &imu.gx, 2);
        memcpy(&webusb_input_report[11], &imu.gy, 2);
        memcpy(&webusb_input_report[13], &imu.gz, 2);

        analog_data_s joysticks;
        switch(_webusb_report_mode)
        {
            default:
            case WEBUSB_INPUT_RAW:
                webusb_input_report[0] = WEBUSB_INPUT_RAW;

                mapper_input_s mapper = mapper_get_translated_input();
                analog_access_safe(&joysticks, ANALOG_ACCESS_DEADZONE_DATA);

                // One value is focused and we get the full uint16_t value
                uint16_t focused_val = mapper.inputs[_webusb_focused_hover] | (mapper.presses[_webusb_focused_hover] ? 0x8000 : 0);
                webusb_input_report[15] = (focused_val & 0xFF00) >> 8;
                webusb_input_report[16] = (focused_val & 0xFF); 

                // Remainder of values are downsampled to 8 bits
                for(int i = 0; i < MAPPER_INPUT_COUNT; i++)
                {
                    uint16_t truncated = mapper.inputs[i] > 4095 ? 4095 : mapper.inputs[i];
                    uint8_t press_state = (mapper.presses[i] ? 0x80 : 0);
                    uint8_t scaled = ((truncated>> 5) & 0x7F) | press_state;
                    webusb_input_report[17+i] = scaled;
                }
            break;

            case WEBUSB_INPUT_JOYSTICKS:
                webusb_input_report[0] = WEBUSB_INPUT_JOYSTICKS;

                analog_access_safe(&joysticks, ANALOG_ACCESS_SNAPBACK_DATA);
                uint16_t lx = (uint16_t) (joysticks.lx + 2048);
                uint16_t ly = (uint16_t) (joysticks.ly + 2048);
                uint16_t rx = (uint16_t) (joysticks.rx + 2048);
                uint16_t ry = (uint16_t) (joysticks.ry + 2048);
                webusb_input_report[15] = (lx & 0xFF00) >> 8;
                webusb_input_report[16] = (lx & 0xFF);       
                webusb_input_report[17] = (ly & 0xFF00) >> 8;
                webusb_input_report[18] = (ly & 0xFF);       
                webusb_input_report[19] = (rx & 0xFF00) >> 8;
                webusb_input_report[20] = (rx & 0xFF);       
                webusb_input_report[21] = (ry & 0xFF00) >> 8;
                webusb_input_report[22] = (ry & 0xFF);

                analog_access_safe(&joysticks, ANALOG_ACCESS_DEADZONE_DATA);
                lx = (uint16_t) (joysticks.lx + 2048);
                ly = (uint16_t) (joysticks.ly + 2048);
                rx = (uint16_t) (joysticks.rx + 2048);
                ry = (uint16_t) (joysticks.ry + 2048);
                webusb_input_report[23] = (lx & 0xFF00) >> 8;
                webusb_input_report[24] = (lx & 0xFF);
                webusb_input_report[25] = (ly & 0xFF00) >> 8;
                webusb_input_report[26] = (ly & 0xFF);
                webusb_input_report[27] = (rx & 0xFF00) >> 8;
                webusb_input_report[28] = (rx & 0xFF);
                webusb_input_report[29] = (ry & 0xFF00) >> 8;
                webusb_input_report[30] = (ry & 0xFF);
            break;
        }

#if defined(HOJA_WEBUSB_TEST) && HOJA_WEBUSB_TEST
        extern void webusb_test_before_input_send(void);
        webusb_test_before_input_send();
#endif
        // A transport handoff can occur while constructing this report.
        // Never dereference the new sink through the old session's check.
        if (webusb_session_current(session) && _ready_to_go &&
            atomic_load_explicit(&_webusb_stream_epoch, memory_order_acquire) == stream_epoch)
        {
            bool sent = sink->send_input_session ?
                sink->send_input_session(session, webusb_input_report, 64) :
                sink->send_input(webusb_input_report, 64);
            if (!sent && webusb_session_current(session))
                _webusb_mark_unready();
        }

        ready = false;
    }
}

void webusb_command_confirm_cb_session(webusb_session_s session, uint8_t config_block,
                                       uint8_t cmd, bool success, uint8_t *data, uint32_t size)
{
    uint8_t cmd_confirm_buffer[64] = {0x00};
    if (size > sizeof(cmd_confirm_buffer) - 4 || (size && !data))
        return;

    cmd_confirm_buffer[0] = WEBUSB_ID_CONFIG_COMMAND;
    cmd_confirm_buffer[1] = config_block;
    cmd_confirm_buffer[2] = cmd;
    cmd_confirm_buffer[3] = success;

    if(data) 
        memcpy(&cmd_confirm_buffer[4], data, size);

    (void)webusb_send_bulk_session(session, cmd_confirm_buffer, 4+size);
}

void webusb_command_confirm_cb(uint8_t config_block, uint8_t cmd, bool success,
                               uint8_t *data, uint32_t size)
{
    webusb_command_confirm_cb_session(webusb_session_capture(), config_block,
                                      cmd, success, data, size);
}

void webusb_command_confirm_owned(webreport_cmd_confirm_t cb, webusb_session_s session,
                                  uint8_t config_block, uint8_t cmd, bool success,
                                  uint8_t *data, uint32_t size)
{
    if (cb == webusb_command_confirm_cb)
        webusb_command_confirm_cb_session(session, config_block, cmd,
                                          success, data, size);
    else if (cb)
        cb(config_block, cmd, success, data, size);
}

// The app keeps the blocks it read before and reads again only those whose CRC32 changed. Two
// packets: [id][0 config blocks][count][CRC32 LE...] and [id][1 static blocks][count][CRC32 LE...],
// each block's CRC over exactly the bytes a read of it sends (static blocks refreshed first).
static void _webusb_send_read_chunk(const uint8_t *data, uint16_t size,
                                    void *context)
{
    const webusb_session_s source = *(const webusb_session_s *)context;
    (void)webusb_send_bulk_session(source, data, size);
}

static void _webusb_send_fingerprints(webusb_session_s source)
{
    uint8_t out[64];
    for (uint8_t kind = 0; kind < 2; kind++)
    {
        memset(out, 0, sizeof(out));
        uint8_t count = (kind == 0) ? (uint8_t)CFG_BLOCK_MAX : (uint8_t)STATIC_BLOCK_MAX;
        out[0] = WEBUSB_ID_BLOCK_FINGERPRINTS;
        out[1] = kind;
        out[2] = count;
        for (uint8_t i = 0; i < count && (3u + 4u * (i + 1u)) <= sizeof(out); i++)
        {
            uint8_t *bytes = NULL;
            uint32_t len = 0;
            bool known = (kind == 0) ? settings_config_block_bytes((cfg_block_t)i, &bytes, &len)
                                     : static_config_block_bytes((static_block_t)i, &bytes, &len);
            uint32_t crc = known ? crc32_compute(bytes, len) : 0;
            memcpy(&out[3u + 4u * i], &crc, 4);
        }
        // Both halves belong to one request. If the first was refused after
        // a transport handoff, the second is not useful to the new owner.
        if (!webusb_send_bulk_session(source, out, sizeof(out)))
            return;
    }
}

bool webusb_command_handler_session(webusb_session_s source,
                                    uint8_t *data, uint32_t size)
{
    // A queued command from a disconnected radio or an active USB endpoint
    // must not run through another session's global reply sink.
    if (!webusb_session_current(source) || !data || size == 0)
        return false;

    // The app's motion view wants standard IMU data. Through the dongle or BLE a game may be using
    // the IMU in another mode (a Switch's quaternions), so leave it be.
    if (!_ready_to_go && (_webusb_sink == &_webusb_usb_sink))
    {
        imu_set_read_mode(IMU_MODE_STANDARD);
    }

    _ready_to_go = true;
    mapper_app_heard();
#if defined(HOJA_WEBUSB_TEST) && HOJA_WEBUSB_TEST
    extern void webusb_test_before_command_dispatch(void);
    webusb_test_before_command_dispatch();
#endif
    switch(data[0])
    {
        case WEBUSB_ID_READ_CONFIG_BLOCK:
            if (size >= 2)
                settings_return_config_block_ctx(data[1], _webusb_send_read_chunk,
                                                 &source);
        break;

        case WEBUSB_ID_WRITE_CONFIG_BLOCK:
            if (size >= 4)
                settings_write_config_block_session(data[1], data, size, source);
        break;

        case WEBUSB_ID_READ_STATIC_BLOCK:
            if (size >= 2)
                static_config_read_block_ctx(data[1], _webusb_send_read_chunk,
                                             &source);
        break;

        case WEBUSB_ID_CONFIG_COMMAND:
            if (size >= 3)
                settings_config_command_session(data[1], data[2],
                                                size > 3 ? data[3] : 0xFF, source);
        break;

        case WEBUSB_ID_BLOCK_FINGERPRINTS:
            _webusb_send_fingerprints(source);
        break;

        case WEBUSB_ID_PROFILE:
            profiles_webusb_session(data, size, source);
        break;

#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        case WEBUSB_ID_GCU_STARTUP_PROFILES:
            profiles_startup_webusb_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_RGB_TELEMETRY) && HOJA_GCU_R4K_RGB_TELEMETRY
        case WEBUSB_ID_GCU_RGB_TELEMETRY:
        {
            if (size != 3u || data[1] != GCU_RGB_TELEMETRY_VERSION || data[2] != 0u)
                return false;
            uint8_t out[GCU_RGB_TELEMETRY_REPLY_SIZE];
            gcu_rgb_telemetry_arm();
            gcu_rgb_telemetry_reply(out);
            (void)webusb_send_bulk_session(source, out, sizeof(out));
        }
        break;
#endif

#if defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
        case PROFILES_SNAPSHOT_ID:
            profiles_snapshot_webusb_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
        case 0xB7u:
            profiles_restore_webusb_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
        case RGB_RULES_CONFIG_ID:
            rgb_rules_config_command_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
        case TURBO_CONFIG_ID:
            turbo_config_command_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
        case FACE_SEQUENCE_CONFIG_ID:
            face_sequence_config_command_session(data, size, source);
        break;
#endif

#if defined(HOJA_GCU_R4K_HOST_CONFIG)
        case WEBUSB_ID_CONSOLE_HOSTS:
            // An explicit, authenticated BLE configuration session or the
            // existing USB configuration channel reaches this dispatcher.
            // Reject trailing bytes so a future write opcode cannot be
            // mistaken for this read-only protocol version.
            if (size == 3 && data[1] == CONSOLE_HOSTS_CONFIG_VERSION)
            {
                uint8_t out[CONSOLE_HOSTS_CONFIG_REPLY_LEN] = {0};
                if (data[2] == CONSOLE_HOSTS_CONFIG_CAPTURE_STATUS)
                {
                    out[0] = CONSOLE_HOSTS_CONFIG_ID;
                    out[1] = CONSOLE_HOSTS_CONFIG_VERSION;
                    out[5] = CONSOLE_HOSTS_CONFIG_CAPTURE_STATUS;
                    out[6] = (uint8_t)profiles_switch_pair_capture_status();
                    (void)webusb_send_bulk_session(source, out, sizeof(out));
                }
                else if (console_hosts_config_reply(data[2], out))
                    (void)webusb_send_bulk_session(source, out, sizeof(out));
            }
        break;
#endif

#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL
        case CONSOLE_HOSTS_CONTROL_ID:
            console_hosts_control_command_session(data, size, source);
        break;
#endif

        case WEBUSB_ID_INPUT_COMMAND:
            if (size < 3)
                break;
            switch(data[1])
            {
                case 0:
                // Change reporting mode
                _webusb_report_mode = data[2];
                break;

                case 1:
                // Change focused input ID
                if (data[2] < MAPPER_INPUT_COUNT)
                    _webusb_focused_hover = data[2];
                break;

                case 2:
                // Record a stick coming back from a push: 0 left, 1 right, 0xFF stops
                snapback_capture_arm(data[2]);
                break;
            }
        break;

        case WEBUSB_LEGACY_SET_BOOTLOADER:
            // Do nothing
        break;

#if defined(HOJA_BENCH_LOG)
        case WEBUSB_ID_BENCH_LOG:
        {
            // [id][length][text]
            uint8_t out[64] = {WEBUSB_ID_BENCH_LOG};
            out[1] = (uint8_t)bench_log_read(&out[2], sizeof(out) - 2);
            (void)webusb_send_bulk_session(source, out, sizeof(out));
        }
        break;
#endif

#if defined(HOJA_GCU_R4K_GRIP_TRACE) && HOJA_GCU_R4K_GRIP_TRACE
        case WEBUSB_ID_GCU_GRIP_TRACE:
        {
            // Read only, and tied to the requesting transport session.
            if (size != 2) return false;
            uint8_t out[64];
            if (!gcu_grip_trace_page(data[1], out)) return false;
            webusb_send_bulk_session(source, out, sizeof(out));
        }
        break;
#endif

        case WEBUSB_LEGACY_GET_FW_VERSION:
            // Do nothing
        break;
    }
    return true;
}

bool webusb_command_handler_owned(const webusb_sink_s *source_sink,
                                  uint8_t *data, uint32_t size)
{
    if (source_sink != webusb_get_sink())
        return false;
    return webusb_command_handler_session(webusb_session_capture(), data, size);
}

void webusb_command_handler(uint8_t *data, uint32_t size)
{
    (void)webusb_command_handler_owned(NULL, data, size);
}

void webusb_version_read(uint8_t type)
{
    (void) type;
}

// Read out all configuration blocks
void webusb_settings_read()
{
    webusb_session_s source = webusb_session_capture();
    // Read all config blocks
    for(int i = 0; i < CFG_BLOCK_MAX; i++)
    {
        if (!webusb_session_current(source))
            return;
        settings_return_config_block_ctx(i, _webusb_send_read_chunk, &source);
    }
}
