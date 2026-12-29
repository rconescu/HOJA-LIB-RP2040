#include "input/turbo_config.h"

#include <stdatomic.h>

#include "input/turbo_runtime.h"
#include "usb/webusb.h"

enum { CONTROL_IDLE, CONTROL_WRITING, CONTROL_QUEUED, CONTROL_PROCESSING };
enum { STATUS_OK, STATUS_INVALID, STATUS_BUSY, STATUS_STORE_FAILED };

static struct {
    atomic_uint state;
    uint8_t profile;
    turbo_profile_s value;
    webusb_session_s session;
} pending;

static void reply(uint8_t op, uint8_t status, uint8_t profile, webusb_session_s session)
{
    const uint8_t out[5] = {TURBO_CONFIG_ID, TURBO_CONFIG_VERSION, op, status, profile};
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

void turbo_config_command(const uint8_t *data, uint32_t size)
{
    turbo_config_command_session(data, size, webusb_session_capture());
}

void turbo_config_command_session(const uint8_t *data, uint32_t size,
                                  webusb_session_s session)
{
    if (!webusb_session_current(session)) return;
    const uint8_t op = data && size > 2 ? data[2] : 0xffu;
    if (!data || size < 3 || data[0] != TURBO_CONFIG_ID ||
        data[1] != TURBO_CONFIG_VERSION)
    {
        reply(op, STATUS_INVALID, 0xffu, session);
        return;
    }
    if (op == TURBO_CONFIG_CAPABILITIES && size == 3)
    {
        const uint8_t out[5] = {TURBO_CONFIG_ID, TURBO_CONFIG_VERSION,
                                TURBO_CONFIG_CAPABILITIES, STATUS_OK, TURBO_TOGGLE_MODE};
        (void)webusb_send_bulk_session(session, out, sizeof(out));
        return;
    }
    if (op == TURBO_CONFIG_READ && size == 3)
    {
        turbo_profile_s profiles[TURBO_PROFILE_COUNT];
        if (!turbo_runtime_get(profiles))
        {
            reply(op, STATUS_BUSY, 0xffu, session);
            return;
        }
        uint8_t out[4 + 4 * TURBO_PROFILE_COUNT] = {
            TURBO_CONFIG_ID, TURBO_CONFIG_VERSION, TURBO_CONFIG_READ, STATUS_OK};
        for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
        {
            const unsigned at = 4u + 4u * i;
            out[at] = profiles[i].face_mask;
            out[at + 1u] = profiles[i].duty_percent;
            out[at + 2u] = (uint8_t)profiles[i].period_ms;
            out[at + 3u] = (uint8_t)(profiles[i].period_ms >> 8);
        }
        (void)webusb_send_bulk_session(session, out, sizeof(out));
        return;
    }
    if (op != TURBO_CONFIG_SET || size != 8)
    {
        reply(op, STATUS_INVALID, 0xffu, session);
        return;
    }
    const uint8_t profile = data[3];
    const turbo_profile_s value = {
        .face_mask = data[4], .duty_percent = data[5],
        .period_ms = (uint16_t)data[6] | ((uint16_t)data[7] << 8)};
    if (!turbo_profile_valid(&value, profile))
    {
        reply(op, STATUS_INVALID, profile, session);
        return;
    }
    unsigned expected = CONTROL_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_WRITING,
                                                  memory_order_acq_rel, memory_order_acquire))
    {
        reply(op, STATUS_BUSY, profile, session);
        return;
    }
    pending.profile = profile;
    pending.value = value;
    pending.session = session;
    atomic_store_explicit(&pending.state, CONTROL_QUEUED, memory_order_release);
}

bool turbo_config_task(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return false;
    const uint8_t profile = pending.profile;
    const webusb_session_s session = pending.session;
    if (!webusb_session_current(session))
    {
        atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
        return true;
    }
    turbo_profile_s profiles[TURBO_PROFILE_COUNT];
    uint8_t status = STATUS_OK;
    if (!turbo_runtime_get(profiles))
        status = STATUS_BUSY;
    else
    {
        profiles[profile] = pending.value;
        if (!webusb_session_current(session))
            status = STATUS_BUSY;
        else if (!turbo_runtime_save(profiles))
            status = STATUS_STORE_FAILED;
    }
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    reply(TURBO_CONFIG_SET, status, profile, session);
    return true;
}

void turbo_config_fail_pending(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return;
    const uint8_t profile = pending.profile;
    const webusb_session_s session = pending.session;
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    reply(TURBO_CONFIG_SET, STATUS_STORE_FAILED, profile, session);
}
