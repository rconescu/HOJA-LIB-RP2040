#include "utilities/profiles.h"

#include <stddef.h>
#include <string.h>
#if (defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE) || \
    (defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE)
#include <stdatomic.h>
#endif

#include "hal/record_hal.h"
#include "input/imu.h"
#include "usb/webusb.h"
#include "utilities/settings.h"
#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
#include "input/programming_mode.h"
#include "input/mapper.h"
#include "cores/cores.h"
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
#include "utilities/crc32.h"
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
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
#include "input/face_sequence_v5_config.h"
#endif
#if (defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE) || \
    (defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL)
#include "utilities/console_hosts.h"
#endif

#define PROFILES_RECORD_GLOBAL 0u
#define PROFILES_RECORD_FIRST  1u // Profile n is record 1 + n

// A failed write is tried again on the next run (record_hal moves on to another sector). This many
// in a row stop the writing, and fail the app's request, until the next save or request.
#define PROFILES_WRITE_TRIES 3u

// WEBUSB_ID_PROFILE requests and replies (profiles.h)
#define PROFILES_REQUEST_FROM_AT  3u // COPY's source
#define PROFILES_REQUEST_NAME_AT  4u // RENAME's name
#define PROFILES_REPLY_HEADER_LEN 6u

// The bytes from one field of a struct to another, both included
#define PROFILES_SPAN(type, first, last) \
    (offsetof(type, last) + sizeof(((type *)0)->last) - offsetof(type, first))

// The profile's parts of the blocks, each one stretch of bytes: from the left stick's angle map to the
// right stick's curve, from motion on/off to the per-mode mask, haptic strength and trigger rumble
#define PROFILES_ANALOG_AT  offsetof(analogConfig_s, joy_config_l)
#define PROFILES_ANALOG_LEN PROFILES_SPAN(analogConfig_s, joy_config_l, r_exp_scaler)
#define PROFILES_IMU_AT     offsetof(imuConfig_s, imu_disabled)
#define PROFILES_IMU_LEN    PROFILES_SPAN(imuConfig_s, imu_disabled, imu_mode_disable_mask)
#define PROFILES_HAPTIC_AT  offsetof(hapticConfig_s, haptic_strength)
#define PROFILES_HAPTIC_LEN PROFILES_SPAN(hapticConfig_s, haptic_strength, haptic_triggers)

typedef struct __attribute__((packed))
{
    uint8_t active;
    uint8_t reserved[3];
} profiles_global_head_s; // The global record: this, then all of live_settings

// A profile's record
typedef struct __attribute__((packed))
{
    uint8_t name[PROFILES_NAME_LEN];
    uint8_t analog[PROFILES_ANALOG_LEN];
    uint8_t imu[PROFILES_IMU_LEN];
    uint8_t haptic[PROFILES_HAPTIC_LEN];
    uint8_t rgb[RGB_CFB_SIZE];
    uint8_t input[INPUT_CFB_SIZE];
} profile_s;

// One of the profile's stretches of a block
typedef struct
{
    cfg_block_t block;
    uint8_t *live; // In live_settings
    uint16_t at;   // In profile_s
    uint16_t len;
} profiles_slice_s;

// The app's request, run from the task
typedef struct
{
    bool waiting;                    // Not answered yet
    bool automatic;                  // Connection-owned switch: never answer an app
    webusb_session_s session;         // Delayed app reply belongs to this link only
    uint32_t host_epoch;             // Reject a link that ended before apply
    profiles_op_t op;
    uint8_t profile;
    uint8_t source;                  // COPY's source, else the profile itself
    bool apply;                      // source's stored profile goes live (SWITCH, COPY into the active)
    bool write;                      // profile's record, from source (RENAME, COPY into another)
    uint8_t name[PROFILES_NAME_LEN]; // The name the record takes
} profiles_request_s;

typedef enum
{
    PROFILES_STEP_IDLE, // Nothing waits
    PROFILES_STEP_WROTE,
    PROFILES_STEP_FAILED,
} profiles_step_t;

static const profiles_slice_s _profiles_slices[] = {
    {CFG_BLOCK_ANALOG, &live_settings.analog_configuration_block[PROFILES_ANALOG_AT],
     offsetof(profile_s, analog), PROFILES_ANALOG_LEN},
    {CFG_BLOCK_IMU, &live_settings.imu_configuration_block[PROFILES_IMU_AT], offsetof(profile_s, imu),
     PROFILES_IMU_LEN},
    {CFG_BLOCK_HAPTIC, &live_settings.haptic_configuration_block[PROFILES_HAPTIC_AT],
     offsetof(profile_s, haptic), PROFILES_HAPTIC_LEN},
    {CFG_BLOCK_RGB, live_settings.rgb_configuration_block, offsetof(profile_s, rgb), RGB_CFB_SIZE},
    {CFG_BLOCK_INPUT, live_settings.input_configuration_block, offsetof(profile_s, input), INPUT_CFB_SIZE},
};
#define PROFILES_SLICES    (sizeof(_profiles_slices) / sizeof(_profiles_slices[0]))
#define PROFILES_PARTS_LEN (1u + PROFILES_SLICES) // The name, then the slices

_Static_assert(PROFILES_RECORD_FIRST + PROFILES_COUNT <= RECORD_HAL_ID_CONSOLE_HOSTS,
               "profiles must not occupy the console host record");
_Static_assert(PROFILES_COUNT <= 8u, "a bit per profile in _profiles_dirty_mask");
_Static_assert(PROFILES_PARTS_LEN <= RECORD_HAL_PARTS_MAX, "a profile's record in one write");
_Static_assert(sizeof(profile_s) <= RECORD_HAL_PAYLOAD_MAX_LEN, "a profile fills more than its record");
#if defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
_Static_assert(sizeof(profile_s) <= 255u * 32u, "profile snapshot part index overflow");
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
_Static_assert(sizeof(profile_s) <= 255u * 32u, "profile restore part index overflow");
#endif
_Static_assert(sizeof(profiles_global_head_s) + sizeof(settings_live_s) <= RECORD_HAL_PAYLOAD_MAX_LEN,
               "the global settings fill more than their record");
_Static_assert(sizeof(startup_profiles_config_s) == 3u, "startup chord header must remain three bytes");

static bool _profiles_ready = false;
static bool _profiles_save_reply_pending;
static webusb_session_s _profiles_save_session;
static uint8_t _profiles_active = 0;
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
static startup_profiles_config_s _profiles_startup_config;
// A valid startup selection becomes the next power-on default only after the
// existing profile task has durably written the global record.
static uint8_t _profiles_startup_durable_active;
// A boot shortcut's desired value is separate from the last verified record.
// PROFILES_COUNT means there is no pending selection.
static uint8_t _profiles_startup_pending_active = PROFILES_COUNT;
static bool _profiles_startup_pending;
static webusb_session_s _profiles_startup_session;
static uint8_t _profiles_startup_wire_version;
#endif
static uint8_t _profiles_names[PROFILES_COUNT][PROFILES_NAME_LEN];
static uint8_t _profiles_dirty_mask = 0; // Profiles to store from the live settings (bit per profile)
static bool _profiles_global_dirty = false;
static uint8_t _profiles_tries = 0; // Failed writes in a row
// Settings from older firmware: the global record to store first, then the saved profiles to convert
static bool _profiles_upgrade_global = false;
static uint8_t _profiles_upgrade_mask = 0;
static profiles_request_s _profiles_request;
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
// One SRAM staging buffer, never an XIP pointer or a write from WebUSB.
// The task-loop counter bounds an abandoned transaction even if no app reply
// arrives. All operations run on the same settings core as profiles_task.
#define PROFILES_RESTORE_TTL_TICKS 2000u // 32 s at the 16 ms profile task interval
typedef enum {RESTORE_IDLE, RESTORE_RECEIVING, RESTORE_QUEUED} restore_state_t;
static struct {
    restore_state_t state;
    uint8_t profile;
    uint8_t next_part;
    uint32_t token;
    uint32_t old_crc;
    uint32_t new_crc;
    uint32_t expires;
    webusb_session_s session;
    profile_s staged;
} _profiles_restore;
static uint32_t _profiles_restore_tick;
#endif
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
// High bits are a connection epoch, low byte is profile+1 or zero. A single
// atomic word prevents a disconnect from erasing a newer host's request.
static atomic_uint _profiles_host_request;
// The task publishes READY only after the requested live settings are fully
// applied. An epoch mismatch means a newer connection has not been handled.
static atomic_uint _profiles_host_result;
// A zero-target request may be either consumed (still applying) or canceled.
static atomic_uint _profiles_host_canceled_epoch;
static atomic_uint _profiles_manual_active;
#endif
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
static atomic_bool _profiles_switch_capture_pending;
static bool _profiles_switch_capture_ready;
static atomic_uint _profiles_switch_capture_status;
#endif

uint8_t profiles_active_index(void)
{
    return _profiles_active;
}

// --- Records ---

static const profile_s *_profiles_stored(uint8_t profile)
{
    uint32_t len = 0;
    const uint8_t *p = record_hal_find((uint16_t)(PROFILES_RECORD_FIRST + profile), &len);
    return (p && (len == sizeof(profile_s))) ? (const profile_s *)p : NULL;
}

#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
static bool _profiles_live_matches_stored(uint8_t profile)
{
    const profile_s *stored = _profiles_stored(profile);
    if (!stored)
        return false;
    for (uint8_t i = 0; i < PROFILES_SLICES; ++i)
    {
        const profiles_slice_s *slice = &_profiles_slices[i];
        if (memcmp(slice->live, (const uint8_t *)stored + slice->at, slice->len) != 0)
            return false;
    }
    return true;
}
#endif

// A stored profile's slices into the live settings. Running, what reads each block takes it up.
static void _profiles_load(const profile_s *p, bool running)
{
    for (uint8_t i = 0; i < PROFILES_SLICES; i++)
    {
        const profiles_slice_s *s = &_profiles_slices[i];
        memcpy(s->live, (const uint8_t *)p + s->at, s->len);
        if (running)
            settings_reinit_block(s->block);
    }
}

// profile's record under name: the slices from the live settings when source is the active profile,
// else from source's stored record
static bool _profiles_write(uint8_t profile, const uint8_t *name, uint8_t source)
{
    const profile_s *stored = NULL;
    if (source != _profiles_active)
    {
        stored = _profiles_stored(source);
        if (!stored)
            return false;
    }

    record_hal_part_s parts[PROFILES_PARTS_LEN];
    parts[0] = (record_hal_part_s){.data = name, .len = PROFILES_NAME_LEN};
    for (uint8_t i = 0; i < PROFILES_SLICES; i++)
    {
        const profiles_slice_s *s = &_profiles_slices[i];
        parts[1u + i] = (record_hal_part_s){
            .data = stored ? (const uint8_t *)stored + s->at : s->live,
            .len = s->len,
        };
    }
    return record_hal_write((uint16_t)(PROFILES_RECORD_FIRST + profile), parts, PROFILES_PARTS_LEN);
}

static bool _profiles_write_global(void)
{
    profiles_global_head_s head = {.active = _profiles_active};
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    head.active = _profiles_startup_pending_active < PROFILES_COUNT ?
        _profiles_startup_pending_active : _profiles_startup_durable_active;
    memcpy(head.reserved, &_profiles_startup_config, sizeof(_profiles_startup_config));
#endif
    const record_hal_part_s parts[] = {
        {.data = &head, .len = sizeof(head)},
        {.data = &live_settings, .len = sizeof(settings_live_s)},
    };
    return record_hal_write(PROFILES_RECORD_GLOBAL, parts, (uint8_t)(sizeof(parts) / sizeof(parts[0])));
}

// The next record waiting: the profiles stored from the live settings, then the request's own, then
// the global record
static bool _profiles_write_upgraded(uint8_t profile);

static profiles_step_t _profiles_write_next(void)
{
    profiles_request_s *r = &_profiles_request;

    if (_profiles_upgrade_global)
    {
        if (!_profiles_write_global())
            return PROFILES_STEP_FAILED;
        _profiles_upgrade_global = false;
        return PROFILES_STEP_WROTE;
    }

    if (_profiles_upgrade_mask)
    {
        const uint8_t profile = (uint8_t)__builtin_ctz(_profiles_upgrade_mask);
        if (!_profiles_write_upgraded(profile))
            return PROFILES_STEP_FAILED;
        _profiles_upgrade_mask &= (uint8_t)~(1u << profile);
        return PROFILES_STEP_WROTE;
    }

    if (_profiles_dirty_mask)
    {
        const uint8_t profile = (uint8_t)__builtin_ctz(_profiles_dirty_mask);
        if (!_profiles_write(profile, _profiles_names[profile], _profiles_active))
            return PROFILES_STEP_FAILED;
        _profiles_dirty_mask &= (uint8_t)~(1u << profile);
        return PROFILES_STEP_WROTE;
    }

    if (r->write)
    {
        if (!_profiles_write(r->profile, r->name, r->source))
            return PROFILES_STEP_FAILED;
        memcpy(_profiles_names[r->profile], r->name, PROFILES_NAME_LEN);
        r->write = false;
        return PROFILES_STEP_WROTE;
    }

    if (_profiles_global_dirty)
    {
        if (!_profiles_write_global())
            return PROFILES_STEP_FAILED;
        _profiles_global_dirty = false;
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        if (_profiles_startup_pending_active < PROFILES_COUNT)
        {
            _profiles_startup_durable_active = _profiles_startup_pending_active;
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
            atomic_store_explicit(&_profiles_manual_active,
                                  _profiles_startup_pending_active, memory_order_release);
#endif
            _profiles_startup_pending_active = PROFILES_COUNT;
        }
#endif
        return PROFILES_STEP_WROTE;
    }
    return PROFILES_STEP_IDLE;
}

// --- The app's requests ---

static void _profiles_reply(profiles_op_t op, uint8_t profile, bool done,
                            webusb_session_s session)
{
    uint8_t reply[PROFILES_REPLY_HEADER_LEN + PROFILES_NAME_LEN] = {0};
    reply[0] = WEBUSB_ID_PROFILE;
    reply[1] = (uint8_t)op;
    reply[2] = done ? 1u : 0u;
    reply[3] = _profiles_ready ? PROFILES_COUNT : 0u;
    reply[4] = _profiles_active;
    reply[5] = profile;
    if (_profiles_ready && (profile < PROFILES_COUNT))
        memcpy(&reply[PROFILES_REPLY_HEADER_LEN], _profiles_names[profile], PROFILES_NAME_LEN);
    (void)webusb_send_bulk_session(session, reply, sizeof(reply));
}

static void _profiles_answer(bool done)
{
    profiles_request_s *r = &_profiles_request;
    if (!r->waiting && !r->automatic)
        return;
    if (r->waiting)
        _profiles_reply(r->op, r->profile, done, r->session);
    memset(r, 0, sizeof(*r));
}

// The app's request, set to run from the task. False when it can't be done.
static bool _profiles_request_set(profiles_op_t op, uint8_t profile, const uint8_t *data, uint32_t size)
{
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    if (_profiles_startup_pending)
        return false;
#endif
    profiles_request_s *r = &_profiles_request;
    *r = (profiles_request_s){.op = op, .profile = profile, .source = profile};
    memcpy(r->name, _profiles_names[profile], PROFILES_NAME_LEN);

    switch (op)
    {
        case PROFILES_OP_SWITCH:
            // The profile left is stored first
            if (profile != _profiles_active)
            {
                _profiles_dirty_mask |= (uint8_t)(1u << _profiles_active);
                r->apply = true;
            }
            break;

        case PROFILES_OP_RENAME:
        {
            // No name clears it (the app names it then)
            if (size < PROFILES_REQUEST_NAME_AT)
                return false;
            const uint32_t len = size - PROFILES_REQUEST_NAME_AT;
            memset(r->name, 0, PROFILES_NAME_LEN);
            memcpy(r->name, &data[PROFILES_REQUEST_NAME_AT],
                   (len < PROFILES_NAME_LEN) ? len : PROFILES_NAME_LEN);
            r->write = true;
            break;
        }

        case PROFILES_OP_COPY:
            if ((size <= PROFILES_REQUEST_FROM_AT) || (data[PROFILES_REQUEST_FROM_AT] >= PROFILES_COUNT) ||
                (data[PROFILES_REQUEST_FROM_AT] == profile))
                return false;
            r->source = data[PROFILES_REQUEST_FROM_AT];
            // Into the active profile: it takes over now, as a switch would
            r->apply = (profile == _profiles_active);
            r->write = !r->apply;
            break;

        default:
            return false;
    }

    r->waiting = true;
    _profiles_tries = 0;
    return true;
}

// The request's source goes live once nothing waits to be stored from the live settings (the
// profile a switch leaves, first). False when it has no record.
static bool _profiles_request_apply(void)
{
    profiles_request_s *r = &_profiles_request;
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (r->automatic &&
        (atomic_load_explicit(&_profiles_host_request, memory_order_acquire) & ~0xffu) !=
            r->host_epoch)
        return false; // Disconnected or a different host connected before apply.
#endif
    const profile_s *p = _profiles_stored(r->source);
    if (!p)
        return false;

    _profiles_load(p, true);
    r->apply = false;
    if (r->op == PROFILES_OP_SWITCH)
    {
        _profiles_active = r->profile;
        if (!r->automatic)
        {
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
            _profiles_startup_pending_active = PROFILES_COUNT;
            _profiles_startup_durable_active = r->profile;
#endif
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
            atomic_store_explicit(&_profiles_manual_active, r->profile, memory_order_release);
#endif
            _profiles_global_dirty = true; // Automatic selection is per-host, not a durable manual choice.
        }
    }
    else
    {
        // A copy into the active profile is stored from what is now live, under its own name
        _profiles_dirty_mask |= (uint8_t)(1u << _profiles_active);
    }
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (r->automatic)
        atomic_store_explicit(&_profiles_host_result,
                              r->host_epoch | PROFILES_HOST_HANDOFF_READY,
                              memory_order_release);
#endif
    return true;
}

static bool _profiles_pending(void)
{
    const profiles_request_s *r = &_profiles_request;
    return _profiles_dirty_mask || _profiles_global_dirty || r->apply || r->write || _profiles_upgrade_global ||
           _profiles_upgrade_mask;
}

#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
static bool _programming_remap_button(uint8_t code)
{
    // Face, D-pad and L/R are digital on this board. HOME, Power, Plus,
    // Minus, Capture and both trigger sensors remain reserved or calibrated.
    return code <= INPUT_CODE_RB;
}

bool profiles_programming_macro_trigger(uint8_t profile, uint8_t source,
    uint8_t *output_bit)
{
    if (!output_bit || !_profiles_ready || profile != _profiles_active ||
        source > INPUT_CODE_RB || !input_config ||
        input_config->input_config_version != CFG_BLOCK_INPUT_VERSION ||
        core_current_reportformat() != CORE_REPORTFORMAT_SWPRO)
        return false;
    const inputConfigSlot_s *slot = &input_config->input_profile_switch[source];
    // Do not guess the behavior of analog, disabled or manufacturer-defined
    // advanced routes. Digital trigger stages need their own suppression.
    if (slot->output_mode != 0u || slot->output_code < SWITCH_CODE_A ||
        slot->output_code > SWITCH_CODE_R)
        return false;
    *output_bit = (uint8_t)slot->output_code;
    return true;
}

profiles_remap_result_t profiles_programming_remap(uint8_t profile,
    uint8_t source, uint8_t target)
{
    if (!_profiles_ready || _profiles_tries >= PROFILES_WRITE_TRIES ||
        _profiles_pending() || _profiles_request.waiting ||
        !_programming_remap_button(source) ||
        !_programming_remap_button(target) ||
        profile != _profiles_active || !input_config ||
        input_config->input_config_version != CFG_BLOCK_INPUT_VERSION ||
        core_current_reportformat() != CORE_REPORTFORMAT_SWPRO)
        return PROFILES_REMAP_REJECTED;
    const int8_t output = mapper_default_switch_output((mapper_input_code_t)target);
    if (output < SWITCH_CODE_A || output > SWITCH_CODE_R)
        return PROFILES_REMAP_REJECTED;
    inputConfigSlot_s *slot = &input_config->input_profile_switch[source];
    if (slot->output_mode != 0u) // Preserve advanced manufacturer mappings.
        return PROFILES_REMAP_REJECTED;
    if (slot->output_code == output)
        return PROFILES_REMAP_SAVED; // No flash wear for an unchanged mapping.
    const int8_t old = slot->output_code;
    slot->output_code = output;
    // A profile record is atomic. On failed storage, undo the live edit;
    // other profiles, other controller modes and the global record are intact.
    if (!_profiles_write(profile, _profiles_names[profile], profile)) {
        slot->output_code = old;
        return PROFILES_REMAP_STORAGE_FAILED;
    }
    return PROFILES_REMAP_SAVED;
}
#endif

#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
static uint32_t _profiles_restore_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void _profiles_restore_reply(uint8_t op, uint8_t status, uint8_t profile,
                                    uint8_t next_part, uint32_t token,
                                    webusb_session_s session)
{
    uint8_t out[10] = {0xB7u, 1u, op, status, profile, next_part};
    for (uint8_t i = 0; i < 4u; ++i)
        out[6u + i] = (uint8_t)(token >> (8u * i));
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

static bool _profiles_restore_session_matches(webusb_session_s session)
{
    return webusb_session_current(session) &&
        _profiles_restore.session.generation == session.generation &&
        _profiles_restore.session.sink == session.sink;
}

static bool _profiles_restore_current(uint8_t profile, uint32_t *crc,
                                      const uint8_t **bytes)
{
    uint32_t len = 0;
    const uint8_t *current = record_hal_find_with_crc(
        (uint16_t)(PROFILES_RECORD_FIRST + profile), &len, crc);
    if (!current || len != sizeof(profile_s))
        return false;
    if (bytes)
        *bytes = current;
    return true;
}

// Called only after ordinary HHL profile/global writes have finished. The
// previous whole record survives a torn flash write in record_hal.
static void _profiles_restore_task(void)
{
    const uint8_t profile = _profiles_restore.profile;
    const uint32_t token = _profiles_restore.token;
    const webusb_session_s session = _profiles_restore.session;
    if (!_profiles_restore_session_matches(session))
    {
        _profiles_restore.state = RESTORE_IDLE;
        return;
    }
    uint32_t crc = 0;
    const uint8_t *current = NULL;
    uint8_t status = 0;
    if (profile == _profiles_active || _profiles_request.waiting ||
        _profiles_request.automatic || _profiles_save_reply_pending ||
        !_profiles_restore_current(profile, &crc, &current) ||
        crc != _profiles_restore.old_crc)
        status = 3u; // The target changed after staging.
    else if (memcmp(current, &_profiles_restore.staged, sizeof(profile_s)) != 0)
    {
        const record_hal_part_s part = {
            .data = &_profiles_restore.staged, .len = sizeof(profile_s),
        };
        if (!_profiles_restore_session_matches(session) ||
            !record_hal_write((uint16_t)(PROFILES_RECORD_FIRST + profile), &part, 1u) ||
            !_profiles_restore_current(profile, &crc, &current) ||
            crc != _profiles_restore.new_crc ||
            memcmp(current, &_profiles_restore.staged, sizeof(profile_s)) != 0)
            status = 5u; // Inspect the durable record before retrying.
    }
    if (!status)
        memcpy(_profiles_names[profile], _profiles_restore.staged.name, PROFILES_NAME_LEN);
    _profiles_restore.state = RESTORE_IDLE;
    _profiles_restore_reply(2u, status, profile, 0u, token, session);
}
#endif

// --- Settings from older firmware ---

// Where a profile's gyro sensitivity sits in its record
#define PROFILES_GYRO_SENS_AT (offsetof(profile_s, imu) + offsetof(imuConfig_s, imu_gyro_sensitivity) - PROFILES_IMU_AT)

// The motion settings' version lives only in the global record, but every saved profile keeps its own
// gyro sensitivity. When the live settings come up from an older version, every saved profile's
// sensitivity is brought along. Flash can't be written this early, so the profile task does it before
// anything else: the global record first, at the new version, then the profiles. A power cut before
// the global record is stored repeats the whole thing next time; one after it leaves the profiles not
// yet written as they were (turning a little fast), never converted twice.
static void _profiles_upgrade_imu(void)
{
    imuConfig_s *live = (imuConfig_s *)&live_settings.imu_configuration_block;
    if ((live->imu_config_version == CFG_BLOCK_IMU_VERSION) || !imu_config_upgrade(live))
        return;

    _profiles_upgrade_global = true;
    for (uint8_t i = 0; i < PROFILES_COUNT; i++)
    {
        if (_profiles_stored(i))
            _profiles_upgrade_mask |= (uint8_t)(1u << i);
    }
}

// A saved profile's record again, its gyro sensitivity converted
static bool _profiles_write_upgraded(uint8_t profile)
{
    const profile_s *stored = _profiles_stored(profile);
    if (!stored)
        return true;

    static profile_s upgraded;
    memcpy(&upgraded, stored, sizeof(upgraded));
    imu_gyro_sensitivity_upgrade(((uint8_t *)&upgraded) + PROFILES_GYRO_SENS_AT);
    const record_hal_part_s part = {.data = (const uint8_t *)&upgraded, .len = sizeof(upgraded)};
    return record_hal_write((uint16_t)(PROFILES_RECORD_FIRST + profile), &part, 1);
}

// --- Public ---

void profiles_init(void)
{
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    _profiles_startup_config = (startup_profiles_config_s){0};
    _profiles_startup_pending = false;
    _profiles_startup_pending_active = PROFILES_COUNT;
    _profiles_startup_wire_version = 1u;
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
    memset(&_profiles_restore, 0, sizeof(_profiles_restore));
    _profiles_restore_tick = 0;
#endif
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    atomic_store_explicit(&_profiles_host_request, 0u, memory_order_relaxed);
    atomic_store_explicit(&_profiles_host_result, PROFILES_HOST_HANDOFF_READY,
                          memory_order_relaxed);
    atomic_store_explicit(&_profiles_host_canceled_epoch, 0u, memory_order_relaxed);
#endif
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
    _profiles_switch_capture_pending = false;
    _profiles_switch_capture_ready = false;
    _profiles_switch_capture_status = PROFILES_PAIR_CAPTURE_IDLE;
#endif
    _profiles_ready = record_hal_init();
    if (!_profiles_ready)
        return;

    uint32_t len = 0;
    const uint8_t *global = record_hal_find(PROFILES_RECORD_GLOBAL, &len);
    if (global && (len == sizeof(profiles_global_head_s) + sizeof(settings_live_s)))
    {
        const profiles_global_head_s *head = (const profiles_global_head_s *)global;
        _profiles_active = (head->active < PROFILES_COUNT) ? head->active : 0;
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        _profiles_startup_durable_active = _profiles_active;
#endif
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        memcpy(&_profiles_startup_config, head->reserved, sizeof(_profiles_startup_config));
        if (!startup_profiles_valid(_profiles_startup_config))
            _profiles_startup_config = (startup_profiles_config_s){0};
#endif
        memcpy(&live_settings, &global[sizeof(profiles_global_head_s)], sizeof(settings_live_s));
    }
    else
    {
        // No global record (the first boot with profiles): the settings page as it was becomes it
        _profiles_active = 0;
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        _profiles_startup_durable_active = 0u;
#endif
        _profiles_global_dirty = true;
    }
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    atomic_store_explicit(&_profiles_manual_active, _profiles_active, memory_order_release);
#endif

    // A profile without a record (the first boot, or a power cut before it was written) starts as a
    // copy of the active one, unnamed
    memset(_profiles_names, 0, sizeof(_profiles_names));
    for (uint8_t i = 0; i < PROFILES_COUNT; i++)
    {
        const profile_s *p = _profiles_stored(i);
        if (p)
            memcpy(_profiles_names[i], p->name, PROFILES_NAME_LEN);
        else
            _profiles_dirty_mask |= (uint8_t)(1u << i);
    }

#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    // The global header can survive a damaged or missing selected profile.
    // Use slot zero's known record (or the legacy live settings if absent)
    // rather than starting with an uninitialised selected slot.
    if (_profiles_active && !_profiles_stored(_profiles_active))
    {
        _profiles_active = 0u;
        _profiles_startup_durable_active = 0u;
        _profiles_global_dirty = true;
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
        atomic_store_explicit(&_profiles_manual_active, 0u, memory_order_release);
#endif
    }
#endif

    const profile_s *active = _profiles_stored(_profiles_active);
    if (active)
        _profiles_load(active, false);

    _profiles_upgrade_imu();
}

#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
bool profiles_startup_select(uint8_t directions, bool capture, bool reserved_modifier)
{
    const int target = startup_profiles_pick(_profiles_startup_config, directions,
                                             capture, reserved_modifier);
    if (!_profiles_ready || target < 0 || target >= PROFILES_COUNT)
        return false;
    const profile_s *stored = _profiles_stored((uint8_t)target);
    if (!stored)
        return false;
    if ((uint8_t)target != _profiles_active)
    {
        _profiles_load(stored, false); // Before mapper/radio initialization; no flash write.
        _profiles_active = (uint8_t)target;
    }
    if ((uint8_t)target != _profiles_startup_durable_active)
    {
        _profiles_startup_pending_active = (uint8_t)target;
        _profiles_global_dirty = true; // The task owns flash; never write in the boot scanner.
        _profiles_tries = 0;
    }
    return true;
}

static void _profiles_startup_reply(uint8_t version, uint8_t op, uint8_t status,
                                    webusb_session_s session)
{
    const uint8_t out[7] = {WEBUSB_ID_GCU_STARTUP_PROFILES, version, op, status,
                            version == 1u
                                ? (_profiles_startup_config.enabled & 0x0fu)
                                : _profiles_startup_config.enabled,
                            _profiles_startup_config.targets, _profiles_active};
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

void profiles_startup_webusb_session(const uint8_t *data, uint32_t size,
                                     webusb_session_s session)
{
    if (!data || size < 3u || data[0] != WEBUSB_ID_GCU_STARTUP_PROFILES ||
        (data[1] != 1u && data[1] != 2u) || !webusb_session_current(session))
        return;
    const uint8_t op = data[2];
    if (op == 0u && size == 3u)
    {
        _profiles_startup_reply(data[1], op,
                                _profiles_ready && !_profiles_startup_pending ? 0u : 1u,
                                session);
        return;
    }
    if (op != 1u || size != 7u)
        return;
    if (!_profiles_ready || _profiles_active != _profiles_startup_durable_active ||
        (data[5] & (data[1] == 1u ? 0xf0u : 0x80u)) != 0u ||
        data[3] != _profiles_startup_config.enabled ||
        data[4] != _profiles_startup_config.targets ||
        _profiles_startup_pending || _profiles_pending() ||
        _profiles_request.waiting || _profiles_request.automatic ||
        _profiles_save_reply_pending)
    {
        _profiles_startup_reply(data[1], op, 1u, session);
        return;
    }
    const startup_profiles_config_s next = {
        data[1] == 1u ? STARTUP_PROFILES_MAGIC : STARTUP_PROFILES_MAGIC_CAPTURE,
        data[5], data[6]};
    if (!startup_profiles_valid(next))
    {
        _profiles_startup_reply(data[1], op, 1u, session);
        return;
    }
    if (next.enabled == _profiles_startup_config.enabled &&
        next.targets == _profiles_startup_config.targets)
    {
        _profiles_startup_reply(data[1], op, 0u, session);
        return;
    }
    _profiles_startup_config = next;
    _profiles_startup_session = session;
    _profiles_startup_wire_version = data[1];
    _profiles_startup_pending = true;
    _profiles_global_dirty = true; // profiles_task is the sole record writer.
    _profiles_tries = 0;
}

static void _profiles_startup_finish(bool success)
{
    if (!_profiles_startup_pending)
        return;
    if (!success)
    {
        uint32_t len = 0;
        const uint8_t *record = record_hal_find(PROFILES_RECORD_GLOBAL, &len);
        _profiles_startup_config = (startup_profiles_config_s){0};
        if (record && len == sizeof(profiles_global_head_s) + sizeof(settings_live_s))
        {
            const profiles_global_head_s *head = (const profiles_global_head_s *)record;
            memcpy(&_profiles_startup_config, head->reserved, sizeof(_profiles_startup_config));
            if (!startup_profiles_valid(_profiles_startup_config))
                _profiles_startup_config = (startup_profiles_config_s){0};
        }
        _profiles_global_dirty = false;
    }
    _profiles_startup_reply(_profiles_startup_wire_version, 1u,
                            success ? 0u : 2u, _profiles_startup_session);
    _profiles_startup_pending = false;
}
#endif

bool profiles_save(void)
{
    if (!_profiles_ready)
        return false;
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    if (_profiles_startup_pending)
        return false; // Do not merge an unrelated HHL SAVE_ALL into this record transaction.
#endif
    _profiles_dirty_mask |= (uint8_t)(1u << _profiles_active);
    _profiles_global_dirty = true;
    _profiles_tries = 0;
    return true;
}

void profiles_queue_host_profile(uint8_t profile)
{
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (profile >= PROFILES_COUNT)
        return;
    unsigned prior = atomic_load_explicit(&_profiles_host_request, memory_order_relaxed);
    unsigned next;
    do {
        next = ((prior + 0x100u) & ~0xffu) | (profile + 1u);
    } while (!atomic_compare_exchange_weak_explicit(&_profiles_host_request, &prior, next,
                                                     memory_order_release, memory_order_relaxed));
#else
    (void)profile;
#endif
}

void profiles_queue_manual_profile(void)
{
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    profiles_queue_host_profile((uint8_t)atomic_load_explicit(&_profiles_manual_active,
                                                               memory_order_acquire));
#endif
}

void profiles_cancel_host_profile(void)
{
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    unsigned prior = atomic_load_explicit(&_profiles_host_request, memory_order_relaxed);
    unsigned next;
    do {
        next = (prior + 0x100u) & ~0xffu;
    } while (!atomic_compare_exchange_weak_explicit(&_profiles_host_request, &prior, next,
                                                     memory_order_release, memory_order_relaxed));
    atomic_store_explicit(&_profiles_host_canceled_epoch, next, memory_order_release);
#endif
}

profiles_host_handoff_state_t profiles_host_handoff_state(void)
{
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    const unsigned request = atomic_load_explicit(&_profiles_host_request,
                                                  memory_order_acquire);
    // Consumption also clears the low byte while the task applies a profile.
    // Release only a zero-target epoch explicitly canceled by disconnect.
    if (!(request & 0xffu) &&
        atomic_load_explicit(&_profiles_host_canceled_epoch,
                             memory_order_acquire) == request)
        return PROFILES_HOST_HANDOFF_READY;
    const unsigned result = atomic_load_explicit(&_profiles_host_result,
                                                 memory_order_acquire);
    if ((request & ~0xffu) != (result & ~0xffu))
        return PROFILES_HOST_HANDOFF_PENDING;
    if ((result & 0xffu) == PROFILES_HOST_HANDOFF_FAILED)
        return PROFILES_HOST_HANDOFF_FAILED;
    return (request & 0xffu) ? PROFILES_HOST_HANDOFF_PENDING :
                              PROFILES_HOST_HANDOFF_READY;
#else
    return PROFILES_HOST_HANDOFF_READY;
#endif
}

void profiles_queue_switch_pair_capture(void)
{
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
    // The callback can run on the other RP2040 core. Publish the status
    // before the task sees the request; the record write remains in the task.
    _profiles_switch_capture_status = _profiles_ready ? PROFILES_PAIR_CAPTURE_QUEUED :
                                                       PROFILES_PAIR_CAPTURE_STORAGE_UNAVAILABLE;
    atomic_store_explicit(&_profiles_switch_capture_pending, _profiles_ready, memory_order_release);
#endif
}

profiles_pair_capture_status_t profiles_switch_pair_capture_status(void)
{
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
    return (profiles_pair_capture_status_t)atomic_load_explicit(
        &_profiles_switch_capture_status, memory_order_acquire);
#else
    return PROFILES_PAIR_CAPTURE_IDLE;
#endif
}

bool profiles_save_with_reply(void)
{
    return profiles_save_with_reply_session(webusb_session_capture());
}

bool profiles_save_with_reply_session(webusb_session_s session)
{
    if (!webusb_session_current(session))
        return false;
    if (!profiles_save())
        return false;

    _profiles_save_session = session;
    _profiles_save_reply_pending = true;
    return true;
}

static void _profiles_answer_save(bool done)
{
    if (!_profiles_save_reply_pending)
        return;

    _profiles_save_reply_pending = false;
    webusb_command_confirm_cb_session(_profiles_save_session, CFG_BLOCK_GAMEPAD,
                                      GAMEPAD_CMD_SAVE_ALL, done, NULL, 0);
}

void profiles_task(uint64_t now_us)
{
    (void)now_us;
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
    face_sequence_v5_config_tick();
#endif
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    // A later connection may retry after a previous storage failure. Only
    // this settings-core task changes the non-atomic write retry counter.
    if (_profiles_tries >= PROFILES_WRITE_TRIES)
    {
        const unsigned request = atomic_load_explicit(&_profiles_host_request,
                                                      memory_order_acquire);
        const unsigned result = atomic_load_explicit(&_profiles_host_result,
                                                     memory_order_acquire);
        if ((request & ~0xffu) != (result & ~0xffu) && (request & 0xffu))
            _profiles_tries = 0;
    }
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
    ++_profiles_restore_tick;
    if (_profiles_restore.state != RESTORE_IDLE &&
        (!_profiles_restore_session_matches(_profiles_restore.session) ||
         (int32_t)(_profiles_restore_tick - _profiles_restore.expires) >= 0))
        _profiles_restore.state = RESTORE_IDLE;
#endif
    if (!_profiles_ready || (_profiles_tries >= PROFILES_WRITE_TRIES))
    {
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
        if (!_profiles_ready)
        {
            const unsigned request = atomic_load_explicit(&_profiles_host_request,
                                                          memory_order_acquire);
            if (request & 0xffu)
                atomic_store_explicit(&_profiles_host_result,
                                      (request & ~0xffu) | PROFILES_HOST_HANDOFF_FAILED,
                                      memory_order_release);
        }
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
        if (_profiles_restore.state == RESTORE_QUEUED)
        {
            _profiles_restore_reply(2u, 5u, _profiles_restore.profile, 0u,
                                    _profiles_restore.token, _profiles_restore.session);
            _profiles_restore.state = RESTORE_IDLE;
        }
#endif
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
        rgb_rules_config_fail_pending();
#endif
#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL
        console_hosts_control_fail_pending();
#endif
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
        turbo_config_fail_pending();
#endif
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
        face_sequence_config_fail_pending();
#endif
        return;
    }

#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
    // One atomic automation record per tick only when no profile write or app
    // request is pending. This never runs on the input/report core.
    if (!_profiles_pending() && !_profiles_request.waiting &&
        programming_mode_task()) return;
#endif

#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (!_profiles_request.waiting && !_profiles_request.automatic && !_profiles_pending()
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
        && !_profiles_switch_capture_ready
#endif
    )
    {
        unsigned prior = atomic_load_explicit(&_profiles_host_request, memory_order_acquire);
        while ((prior & 0xffu) != 0)
        {
            const unsigned consumed = prior & ~0xffu;
            if (atomic_compare_exchange_weak_explicit(&_profiles_host_request, &prior, consumed,
                                                       memory_order_acq_rel, memory_order_acquire))
            {
                const uint8_t target = (uint8_t)((prior & 0xffu) - 1u);
                if (target < PROFILES_COUNT && target != _profiles_active &&
                    _profiles_request_set(PROFILES_OP_SWITCH, target, NULL, 0))
                {
                    // An ordinary HHL switch always saves the profile it
                    // leaves. Avoid that flash write if nothing was edited.
                    if (_profiles_live_matches_stored(_profiles_active))
                        _profiles_dirty_mask &= (uint8_t)~(1u << _profiles_active);
                    _profiles_request.waiting = false;
                    _profiles_request.automatic = true;
                    _profiles_request.host_epoch = consumed;
                }
                else if (target == _profiles_active)
                    atomic_store_explicit(&_profiles_host_result,
                                          consumed | PROFILES_HOST_HANDOFF_READY,
                                          memory_order_release);
                else
                    atomic_store_explicit(&_profiles_host_result,
                                          consumed | PROFILES_HOST_HANDOFF_FAILED,
                                          memory_order_release);
                break;
            }
        }
    }
#endif

#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
    // Write at most one record in a task run. The HHL global settings record
    // must be durable before we copy its pair into the optional ID 5 record.
    if (_profiles_switch_capture_ready && !_profiles_pending())
    {
        _profiles_switch_capture_ready = false;
        bool saved = gamepad_config && switchpair_config &&
                     console_hosts_remember_classic(gamepad_config->host_mac_switch,
                                                    switchpair_config->link_key,
                                                    _profiles_active);
        _profiles_switch_capture_status = saved ? PROFILES_PAIR_CAPTURE_SAVED :
                                                  PROFILES_PAIR_CAPTURE_FAILED;
        return;
    }
#endif

    if (_profiles_request.apply && !_profiles_dirty_mask && !_profiles_upgrade_global && !_profiles_upgrade_mask &&
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        _profiles_startup_pending_active >= PROFILES_COUNT &&
#endif
        !_profiles_request_apply())
    {
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
        if (_profiles_request.automatic)
            atomic_store_explicit(&_profiles_host_result,
                                  _profiles_request.host_epoch | PROFILES_HOST_HANDOFF_FAILED,
                                  memory_order_release);
#endif
        _profiles_answer(false);
        return;
    }

    profiles_step_t step = _profiles_write_next();
    switch (step)
    {
        case PROFILES_STEP_FAILED:
            if (++_profiles_tries >= PROFILES_WRITE_TRIES)
            {
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
                const unsigned request = atomic_load_explicit(&_profiles_host_request,
                                                              memory_order_acquire);
                atomic_store_explicit(&_profiles_host_result,
                                      (request & ~0xffu) | PROFILES_HOST_HANDOFF_FAILED,
                                      memory_order_release);
#endif
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
                if (_profiles_switch_capture_pending || _profiles_switch_capture_ready)
                    _profiles_switch_capture_status = PROFILES_PAIR_CAPTURE_HHL_SAVE_FAILED;
                atomic_store_explicit(&_profiles_switch_capture_pending, false, memory_order_release);
                _profiles_switch_capture_ready = false;
#endif
                _profiles_answer(false);
                _profiles_answer_save(false);
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
                _profiles_startup_finish(false);
#endif
            }
            return;

        case PROFILES_STEP_WROTE:
            _profiles_tries = 0;
            break;

        default:
            break;
    }

    if (!_profiles_pending())
    {
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
        if (atomic_exchange_explicit(&_profiles_switch_capture_pending, false, memory_order_acq_rel))
        {
            _profiles_switch_capture_ready = true;
        }
#endif
        _profiles_answer(true);
        _profiles_answer_save(true);
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
        _profiles_startup_finish(true);
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
        if (step == PROFILES_STEP_IDLE && _profiles_restore.state == RESTORE_QUEUED)
        {
            _profiles_restore_task();
            return; // At most one record-store write per settings tick.
        }
#endif
#if (defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES) || \
    (defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL) || \
    (defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO) || \
    (defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE)
        if (step == PROFILES_STEP_IDLE
#if defined(HOJA_GCU_R4K_HOST_CAPTURE) && HOJA_GCU_R4K_HOST_CAPTURE
            && !_profiles_switch_capture_ready
#endif
        )
        {
            bool optional_processed = false;
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
            optional_processed = rgb_rules_config_task();
#endif
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
            if (!optional_processed)
                optional_processed = turbo_config_task();
#endif
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
            if (!optional_processed)
                optional_processed = face_sequence_config_task();
#endif
#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL
            // At most one optional record write per settings tick.
            if (!optional_processed)
                console_hosts_control_task();
#endif
            (void)optional_processed;
        }
#endif
    }
}

void profiles_webusb(const uint8_t *data, uint32_t size)
{
    profiles_webusb_session(data, size, webusb_session_capture());
}

void profiles_webusb_session(const uint8_t *data, uint32_t size,
                             webusb_session_s session)
{
    if (!webusb_session_current(session))
        return;
    const profiles_op_t op = (size > 1) ? (profiles_op_t)data[1] : PROFILES_OP_INFO;
    const uint8_t profile = (size > 2) ? data[2] : 0;
    bool done = false;

    if (_profiles_ready && (profile < PROFILES_COUNT))
    {
        if (op == PROFILES_OP_INFO)
            done = true;
        else if (!_profiles_request.waiting && !_profiles_request.automatic &&
                 _profiles_request_set(op, profile, data, size))
        {
            _profiles_request.session = session;
            return; // Answered from the task once stored
        }
    }
    _profiles_reply(op, profile, done, session);
}

#if defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
// Request [B6, version=1, profile, part], where part FF is metadata. Replies
// carry the whole-record CRC on every part so a reader can reject a record
// replaced during transfer. An owner app must also compare two complete passes.
void profiles_snapshot_webusb(const uint8_t *data, uint32_t size)
{
    profiles_snapshot_webusb_session(data, size, webusb_session_capture());
}

void profiles_snapshot_webusb_session(const uint8_t *data, uint32_t size,
                                      webusb_session_s session)
{
    if (!data || size != 4 || data[0] != PROFILES_SNAPSHOT_ID || data[1] != 1u ||
        data[2] >= PROFILES_COUNT)
        return;
    if (!webusb_session_current(session))
        return;

    const uint8_t index = data[2];
    const uint8_t part = data[3];
    uint32_t len = 0;
    uint32_t checksum = 0;
    const uint8_t *profile = record_hal_find_with_crc(
        (uint16_t)(PROFILES_RECORD_FIRST + index), &len, &checksum);
    // Status 1 means unavailable or an unsupported record size. Never expose
    // an arbitrary record or fall back to live RAM for an inactive profile.
    const bool valid = _profiles_ready && profile && len == sizeof(profile_s);
    uint8_t out[64] = {PROFILES_SNAPSHOT_ID, 1u, index, part, valid ? 0u : 1u};
    if (!valid)
    {
        (void)webusb_send_bulk_session(session, out, 11u);
        return;
    }

    if (part == 0xFFu)
    {
        out[5] = (uint8_t)len;
        out[6] = (uint8_t)(len >> 8);
        out[7] = (uint8_t)checksum;
        out[8] = (uint8_t)(checksum >> 8);
        out[9] = (uint8_t)(checksum >> 16);
        out[10] = (uint8_t)(checksum >> 24);
        (void)webusb_send_bulk_session(session, out, 11u);
        return;
    }

    const uint32_t offset = (uint32_t)part * 32u;
    if (offset >= len)
    {
        out[4] = 2u; // Invalid part, with no payload.
        (void)webusb_send_bulk_session(session, out, 11u);
        return;
    }
    const uint8_t count = (uint8_t)((len - offset < 32u) ? len - offset : 32u);
    out[5] = count;
    out[6] = (uint8_t)checksum;
    out[7] = (uint8_t)(checksum >> 8);
    out[8] = (uint8_t)(checksum >> 16);
    out[9] = (uint8_t)(checksum >> 24);
    memcpy(&out[10], &profile[offset], count);
    (void)webusb_send_bulk_session(session, out, (uint16_t)(10u + count));
}
#endif

#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
// Private, opt-in inactive-profile restore. The app must bind its archive to
// this firmware pair/device and re-read the current record before BEGIN. The
// firmware independently checks the current CRC again at BEGIN and COMMIT.
void profiles_restore_webusb(const uint8_t *data, uint32_t size)
{
    profiles_restore_webusb_session(data, size, webusb_session_capture());
}

void profiles_restore_webusb_session(const uint8_t *data, uint32_t size,
                                     webusb_session_s session)
{
    if (!data || size < 8u || data[0] != 0xB7u || data[1] != 1u ||
        data[3] >= PROFILES_COUNT)
        return;
    const uint8_t op = data[2];
    const uint8_t profile = data[3];
    const uint32_t token = _profiles_restore_u32(&data[4]);
    if (!webusb_session_current(session))
        return;
    if (_profiles_restore.state != RESTORE_IDLE &&
        !_profiles_restore_session_matches(_profiles_restore.session))
        _profiles_restore.state = RESTORE_IDLE;
    uint8_t status = 1u; // Invalid request or unavailable record.
    uint8_t next_part = 0u;

    if (op == 0u && size == 18u && token != 0u)
    {
        uint32_t crc = 0;
        const uint16_t len = (uint16_t)data[8] | ((uint16_t)data[9] << 8);
        if (_profiles_restore.state != RESTORE_IDLE)
            status = 2u; // Another transaction is active.
        else if (_profiles_ready && profile != _profiles_active &&
                 !_profiles_pending() && !_profiles_request.waiting &&
                 !_profiles_request.automatic && !_profiles_save_reply_pending &&
                 _profiles_tries < PROFILES_WRITE_TRIES &&
                 len == sizeof(profile_s) &&
                 _profiles_restore_current(profile, &crc, NULL) &&
                 crc == _profiles_restore_u32(&data[10]))
        {
            _profiles_restore.state = RESTORE_RECEIVING;
            _profiles_restore.profile = profile;
            _profiles_restore.token = token;
            _profiles_restore.old_crc = crc;
            _profiles_restore.new_crc = _profiles_restore_u32(&data[14]);
            _profiles_restore.next_part = 0u;
            _profiles_restore.session = session;
            _profiles_restore.expires = _profiles_restore_tick + PROFILES_RESTORE_TTL_TICKS;
            status = 0u;
        }
    }
    else if (op == 1u && size >= 11u && size <= 42u &&
             _profiles_restore.state == RESTORE_RECEIVING &&
             _profiles_restore.profile == profile && _profiles_restore.token == token &&
             _profiles_restore_session_matches(session))
    {
        const uint8_t part = data[8];
        const uint32_t offset = (uint32_t)part * 32u;
        const uint8_t count = data[9];
        const uint8_t expected = (uint8_t)(offset < sizeof(profile_s) ?
            (sizeof(profile_s) - offset < 32u ? sizeof(profile_s) - offset : 32u) : 0u);
        if (part == _profiles_restore.next_part && count == expected &&
            count > 0u && size == (uint32_t)(10u + count))
        {
            memcpy((uint8_t *)&_profiles_restore.staged + offset, &data[10], count);
            ++_profiles_restore.next_part;
            _profiles_restore.expires = _profiles_restore_tick + PROFILES_RESTORE_TTL_TICKS;
            status = 0u;
            next_part = _profiles_restore.next_part;
        }
        else
            status = 3u; // Missing, repeated or malformed part.
    }
    else if (op == 2u && size == 8u &&
             _profiles_restore.state == RESTORE_RECEIVING &&
             _profiles_restore.profile == profile && _profiles_restore.token == token &&
             _profiles_restore_session_matches(session))
    {
        if ((uint32_t)_profiles_restore.next_part * 32u < sizeof(profile_s))
            status = 3u;
        else if (crc32_compute((const uint8_t *)&_profiles_restore.staged,
                               sizeof(profile_s)) != _profiles_restore.new_crc)
            status = 4u;
        else
        {
            _profiles_restore.state = RESTORE_QUEUED;
            _profiles_restore.expires = _profiles_restore_tick + PROFILES_RESTORE_TTL_TICKS;
            return; // Task replies only after a durable write and readback.
        }
    }
    else if (op == 3u && size == 8u &&
             _profiles_restore.state != RESTORE_IDLE &&
             _profiles_restore.profile == profile && _profiles_restore.token == token &&
             _profiles_restore_session_matches(session))
    {
        _profiles_restore.state = RESTORE_IDLE;
        status = 0u;
    }
    _profiles_restore_reply(op, status, profile, next_part, token, session);
}
#endif
