#include "devices/animations/rgb_rules_config.h"

#include <stdatomic.h>
#include <string.h>

#include "devices/animations/rgb_rules.h"
#include "hal/record_hal.h"
#include "usb/webusb.h"

enum { CONTROL_IDLE, CONTROL_WRITING, CONTROL_QUEUED, CONTROL_PROCESSING };
enum { STATUS_OK, STATUS_INVALID, STATUS_BUSY, STATUS_STORE_FAILED, STATUS_INDEX };

static struct {
    atomic_uint state;
    uint8_t op;
    uint8_t index;
    rgb_rule_s rule;
    webusb_session_s session;
} pending;

static void reply(uint8_t op, uint8_t status, uint8_t index, webusb_session_s session)
{
    const uint8_t out[5] = {RGB_RULES_CONFIG_ID, RGB_RULES_CONFIG_VERSION, op, status, index};
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

void rgb_rules_config_command(const uint8_t *data, uint32_t size)
{
    rgb_rules_config_command_session(data, size, webusb_session_capture());
}

void rgb_rules_config_command_session(const uint8_t *data, uint32_t size,
                                      webusb_session_s session)
{
    if (!webusb_session_current(session)) return;
    const uint8_t op = data && size > 2 ? data[2] : 0xffu;
    const uint8_t index = data && size > 3 ? data[3] : 0xffu;
    if (!data || size < 3 || data[0] != RGB_RULES_CONFIG_ID ||
        data[1] != RGB_RULES_CONFIG_VERSION ||
        !((op == RGB_RULES_CONFIG_HEADER && size == 3) ||
          (op == RGB_RULES_CONFIG_RULE && size == 4 && index < RGB_RULES_MAX) ||
          (op == RGB_RULES_CONFIG_PUT && size == 20 && index < RGB_RULES_MAX) ||
          (op == RGB_RULES_CONFIG_DELETE && size == 4 && index < RGB_RULES_MAX) ||
          (op == RGB_RULES_CONFIG_CLEAR && size == 3) ||
          (op == RGB_RULES_CONFIG_THRESHOLD_READ && size == 3) ||
          (op == RGB_RULES_CONFIG_THRESHOLD_SET && size == 4 &&
           index >= RGB_RULES_LOW_BATTERY_MIN && index <= RGB_RULES_LOW_BATTERY_MAX)))
    {
        reply(op, STATUS_INVALID, index, session);
        return;
    }
    rgb_rule_s rule = {0};
    if (op == RGB_RULES_CONFIG_PUT)
    {
        // Wire fields are little-endian, independent of host struct layout.
        rule.when_all = (uint32_t)data[4] | (uint32_t)data[5] << 8 |
                        (uint32_t)data[6] << 16 | (uint32_t)data[7] << 24;
        rule.when_none = (uint32_t)data[8] | (uint32_t)data[9] << 8 |
                         (uint32_t)data[10] << 16 | (uint32_t)data[11] << 24;
        rule.rgb = (uint32_t)data[12] | (uint32_t)data[13] << 8 |
                   (uint32_t)data[14] << 16 | (uint32_t)data[15] << 24;
        rule.group = data[16];
        rule.priority = data[17];
        rule.profile_mask = data[18];
        rule.reserved = data[19];
        rgb_rules_s candidate = {.count = 1, .rules = {rule}};
        if (!rgb_rules_valid(&candidate))
        {
            reply(op, STATUS_INVALID, index, session);
            return;
        }
    }
    unsigned expected = CONTROL_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_WRITING,
                                                  memory_order_acq_rel, memory_order_acquire))
    {
        reply(op, STATUS_BUSY, index, session);
        return;
    }
    pending.op = op;
    pending.index = index;
    pending.rule = rule;
    pending.session = session;
    atomic_store_explicit(&pending.state, CONTROL_QUEUED, memory_order_release);
}

static void send_rule(const rgb_rule_s *rule, uint8_t index, webusb_session_s session)
{
    uint8_t out[21] = {RGB_RULES_CONFIG_ID, RGB_RULES_CONFIG_VERSION,
                       RGB_RULES_CONFIG_RULE, STATUS_OK, index};
    const uint32_t fields[3] = {rule->when_all, rule->when_none, rule->rgb};
    for (unsigned field = 0; field < 3; ++field)
        for (unsigned byte = 0; byte < 4; ++byte)
            out[5 + 4 * field + byte] = (uint8_t)(fields[field] >> (8 * byte));
    out[17] = rule->group;
    out[18] = rule->priority;
    out[19] = rule->profile_mask;
    out[20] = rule->reserved;
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

bool rgb_rules_config_task(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return false;
    const uint8_t op = pending.op;
    const uint8_t index = pending.index;
    const rgb_rule_s rule = pending.rule;
    const webusb_session_s session = pending.session;
    if (!webusb_session_current(session))
    {
        atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
        return true; // Disconnected command: neither write nor reply to a new session.
    }
    rgb_rules_s rules = {.low_battery_percent = RGB_RULES_LOW_BATTERY_DEFAULT};
    uint8_t status = STATUS_OK;
    uint32_t length = 0;
    const bool has_record = record_hal_find(RECORD_HAL_ID_RGB_RULES, &length) != NULL;
    const bool loaded = rgb_rules_load(&rules);
    if (has_record && !loaded && op != RGB_RULES_CONFIG_CLEAR)
        status = STATUS_STORE_FAILED; // Do not silently overwrite an unknown schema.
    if (status == STATUS_OK && op == RGB_RULES_CONFIG_HEADER)
    {
        const uint8_t out[5] = {RGB_RULES_CONFIG_ID, RGB_RULES_CONFIG_VERSION,
                                op, STATUS_OK, rules.count};
        (void)webusb_send_bulk_session(session, out, sizeof(out));
    }
    else if (status == STATUS_OK && op == RGB_RULES_CONFIG_RULE)
    {
        if (index >= rules.count)
            status = STATUS_INDEX;
        else
            send_rule(&rules.rules[index], index, session);
    }
    else if (status == STATUS_OK && op == RGB_RULES_CONFIG_THRESHOLD_READ)
        reply(op, STATUS_OK, rgb_rules_low_battery_percent(&rules), session);
    else if (status == STATUS_OK)
    {
        if (op == RGB_RULES_CONFIG_PUT)
        {
            if (index > rules.count)
                status = STATUS_INDEX;
            else
            {
                rules.rules[index] = rule;
                if (index == rules.count)
                    rules.count++;
            }
        }
        else if (op == RGB_RULES_CONFIG_DELETE)
        {
            if (index >= rules.count)
                status = STATUS_INDEX;
            else
            {
                for (uint8_t i = index; i + 1u < rules.count; ++i)
                    rules.rules[i] = rules.rules[i + 1u];
                rules.count--;
            }
        }
        else if (op == RGB_RULES_CONFIG_THRESHOLD_SET)
            rules.low_battery_percent = index;
        else
            rules.count = 0;
        if (!status && !webusb_session_current(session))
            status = STATUS_BUSY;
        if (!status && !rgb_rules_save(&rules))
            status = STATUS_STORE_FAILED;
    }
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    if (status || (op != RGB_RULES_CONFIG_HEADER && op != RGB_RULES_CONFIG_RULE &&
                   op != RGB_RULES_CONFIG_THRESHOLD_READ))
        reply(op, status, index, session);
    return true;
}

void rgb_rules_config_fail_pending(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&pending.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return;
    const uint8_t op = pending.op;
    const uint8_t index = pending.index;
    const webusb_session_s session = pending.session;
    atomic_store_explicit(&pending.state, CONTROL_IDLE, memory_order_release);
    reply(op, STATUS_STORE_FAILED, index, session);
}
