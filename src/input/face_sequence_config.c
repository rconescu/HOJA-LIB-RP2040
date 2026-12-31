#include "input/face_sequence_config.h"

#include <stdatomic.h>

#include "input/face_sequence_runtime.h"
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
#include "input/face_sequence_v5_config.h"
#endif
#include "usb/webusb.h"

enum { CONTROL_IDLE, CONTROL_WRITING, CONTROL_QUEUED, CONTROL_PROCESSING };
enum { STATUS_OK, STATUS_INVALID, STATUS_BUSY, STATUS_STORE_FAILED };

static struct {
    atomic_uint state;
    uint8_t version;
    uint8_t profile;
    face_sequence_s value;
    webusb_session_s session;
} pending;

static void reply(uint8_t version, uint8_t op, uint8_t status,
                  uint8_t profile, webusb_session_s session)
{
    const uint8_t out[5] = {FACE_SEQUENCE_CONFIG_ID, version,
                            op, status, profile};
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

static face_sequence_s decode(const uint8_t *data)
{
    face_sequence_s value = {.trigger_mask = data[0], .count = data[1],
        .reserved = (uint16_t)data[2] | ((uint16_t)data[3] << 8)};
    for (unsigned i = 0; i < FACE_SEQUENCE_MAX_STEPS; ++i) {
        const unsigned at = 4u + 4u * i;
        value.steps[i].face_mask = data[at];
        value.steps[i].reserved = data[at + 1u];
        value.steps[i].duration_ms = (uint16_t)data[at + 2u] |
                                     ((uint16_t)data[at + 3u] << 8);
    }
    return value;
}

static void encode(uint8_t *data, const face_sequence_s *value)
{
    data[0] = value->trigger_mask;
    data[1] = value->count;
    data[2] = (uint8_t)value->reserved;
    data[3] = (uint8_t)(value->reserved >> 8);
    for (unsigned i = 0; i < FACE_SEQUENCE_MAX_STEPS; ++i) {
        const unsigned at = 4u + 4u * i;
        data[at] = value->steps[i].face_mask;
        data[at + 1u] = value->steps[i].reserved;
        data[at + 2u] = (uint8_t)value->steps[i].duration_ms;
        data[at + 3u] = (uint8_t)(value->steps[i].duration_ms >> 8);
    }
}

void face_sequence_config_command(const uint8_t *data, uint32_t size)
{
    face_sequence_config_command_session(data, size, webusb_session_capture());
}

void face_sequence_config_command_session(const uint8_t *data, uint32_t size,
                                          webusb_session_s session)
{
    if (!webusb_session_current(session)) return;
    const uint8_t op = data && size > 2 ? data[2] : 0xffu;
    const uint8_t profile = data && size > 3 ? data[3] : 0xffu;
    const uint8_t version = data && size > 1 ? data[1] : 0xffu;
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
    if (version == FACE_SEQUENCE_CONFIG_V5_VERSION) {
        face_sequence_v5_config_command(data, size, session);
        return;
    }
#endif
    if (!data || size < 4 || data[0] != FACE_SEQUENCE_CONFIG_ID ||
        (version != FACE_SEQUENCE_CONFIG_VERSION &&
         version != FACE_SEQUENCE_CONFIG_EXTENDED_VERSION &&
         version != FACE_SEQUENCE_CONFIG_SINGLE_TRIGGER_VERSION &&
         version != FACE_SEQUENCE_CONFIG_BUTTON_TRIGGER_VERSION) ||
        profile >= FACE_SEQUENCE_PROFILE_COUNT) {
        reply(version, op, STATUS_INVALID, profile, session);
        return;
    }
    if (op == FACE_SEQUENCE_CONFIG_READ && size == 4) {
        face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT];
        if (!face_sequence_runtime_get(profiles)) {
            reply(version, op, STATUS_STORE_FAILED, profile, session);
            return;
        }
        if ((version == FACE_SEQUENCE_CONFIG_VERSION && profiles[profile].reserved) ||
            (version < profiles[profile].reserved && profiles[profile].reserved)) {
            reply(version, op, STATUS_INVALID, profile, session);
            return;
        }
        uint8_t out[5u + sizeof(face_sequence_s)] = {
            FACE_SEQUENCE_CONFIG_ID, version,
            FACE_SEQUENCE_CONFIG_READ, STATUS_OK, profile};
        encode(&out[5], &profiles[profile]);
        (void)webusb_send_bulk_session(session, out, sizeof(out));
        return;
    }
    if (op != FACE_SEQUENCE_CONFIG_SET || size != 4u + sizeof(face_sequence_s)) {
        reply(version, op, STATUS_INVALID, profile, session);
        return;
    }
    face_sequence_s value = decode(&data[4]);
    if (!face_sequence_valid(&value, profile) ||
        (version == FACE_SEQUENCE_CONFIG_VERSION && value.reserved) ||
        (version < value.reserved && value.reserved)) {
        reply(version, op, STATUS_INVALID, profile, session);
        return;
    }
    unsigned expected = CONTROL_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_WRITING,
                                                  memory_order_acq_rel, memory_order_acquire)) {
        reply(version, op, STATUS_BUSY, profile, session);
        return;
    }
    pending.profile = profile;
    pending.version = version;
    pending.value = value;
    pending.session = session;
    atomic_store_explicit(&pending.state, CONTROL_QUEUED, memory_order_release);
}

bool face_sequence_config_task(void)
{
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
    if (face_sequence_v5_config_task())
        return true;
#endif
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return false;
    const uint8_t profile = pending.profile;
    const uint8_t version = pending.version;
    const webusb_session_s session = pending.session;
    if (!webusb_session_current(session)) {
        atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
        return true;
    }
    face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT];
    uint8_t status = STATUS_OK;
    if (!face_sequence_runtime_get(profiles))
        status = STATUS_STORE_FAILED;
    else {
        profiles[profile] = pending.value;
        if (!webusb_session_current(session))
            status = STATUS_BUSY;
        else if (!face_sequence_runtime_save(profiles))
            status = STATUS_STORE_FAILED;
    }
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    reply(version, FACE_SEQUENCE_CONFIG_SET, status, profile, session);
    return true;
}

void face_sequence_config_fail_pending(void)
{
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5
    face_sequence_v5_config_fail_pending();
#endif
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return;
    const uint8_t profile = pending.profile;
    const uint8_t version = pending.version;
    const webusb_session_s session = pending.session;
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    reply(version, FACE_SEQUENCE_CONFIG_SET, STATUS_STORE_FAILED, profile, session);
}
