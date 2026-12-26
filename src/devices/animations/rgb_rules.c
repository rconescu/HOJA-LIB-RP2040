#include "devices/animations/rgb_rules.h"

#include <string.h>
#include <stdatomic.h>

#include "hal/record_hal.h"
#include "utilities/profiles.h"

#define RGB_RULES_MAGIC 0x4c555252u // RRUL, little endian
#define RGB_RULES_VERSION 2u
#define RGB_RULES_GROUP_LIMIT 32u // RGB_MAX_GROUPS in driver_define_helper.h

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t count;
    uint8_t reserved;
    rgb_rule_s rules[RGB_RULES_MAX];
} rgb_rules_record_s;

_Static_assert(sizeof(rgb_rule_s) == 16u, "RGB rule format changed");
_Static_assert(sizeof(rgb_rules_record_s) == 200u, "RGB rule record format changed");
_Static_assert(sizeof(rgb_rules_record_s) <= RECORD_HAL_PAYLOAD_MAX_LEN,
               "RGB rule record does not fit");
_Static_assert(RECORD_HAL_ID_RGB_RULES == 8u && RECORD_HAL_ID_RADIO == 7u &&
               RECORD_HAL_ID_NS2_PAIRING == 6u && RECORD_HAL_ID_CONSOLE_HOSTS == 5u,
               "legacy record IDs changed");
_Static_assert(PROFILES_COUNT <= 8u, "profile mask is too small");

static rgb_rules_s active_rules;
// Settings can publish rules from the other RP2040 core. An atomic generation
// around an ordinary struct copy would still be a C data race, so guard the
// short copy and selection. The RGB reader skips one frame if publication is
// in progress; it never stalls input or waits for a flash write.
static atomic_flag active_rules_lock = ATOMIC_FLAG_INIT;
static uint32_t extra_context;
static atomic_bool pairing_active;
static atomic_bool update_active;
static atomic_bool fault_active;
static atomic_uint_fast32_t console_context;

bool rgb_rules_valid(const rgb_rules_s *rules)
{
    if (!rules || rules->count > RGB_RULES_MAX ||
        (rules->low_battery_percent &&
         (rules->low_battery_percent < RGB_RULES_LOW_BATTERY_MIN ||
          rules->low_battery_percent > RGB_RULES_LOW_BATTERY_MAX)))
        return false;
    for (uint8_t i = 0; i < rules->count; ++i) {
        const rgb_rule_s *rule = &rules->rules[i];
        if (((rule->when_all | rule->when_none) & ~RGB_RULE_CONTEXT_ALL) ||
            (rule->when_all & rule->when_none) || rule->rgb > 0xffffffu ||
            (rule->group != RGB_RULE_ALL_GROUPS && rule->group >= RGB_RULES_GROUP_LIMIT) ||
            !rule->profile_mask || (rule->profile_mask & ~((1u << PROFILES_COUNT) - 1u)) ||
            rule->reserved)
            return false;
    }
    return true;
}

uint8_t rgb_rules_low_battery_percent(const rgb_rules_s *rules)
{
    return rules && rules->low_battery_percent ? rules->low_battery_percent :
                                                 RGB_RULES_LOW_BATTERY_DEFAULT;
}

bool rgb_rules_load(rgb_rules_s *out)
{
    if (!out)
        return false;
    uint32_t size = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_RGB_RULES, &size);
    if (!stored || size != sizeof(rgb_rules_record_s))
        return false;
    rgb_rules_record_s record;
    memcpy(&record, stored, sizeof(record));
    if (record.magic != RGB_RULES_MAGIC ||
        (record.version != 1u && record.version != RGB_RULES_VERSION) ||
        (record.version == 1u && record.reserved) ||
        (record.version == RGB_RULES_VERSION &&
         (record.reserved < RGB_RULES_LOW_BATTERY_MIN ||
          record.reserved > RGB_RULES_LOW_BATTERY_MAX)))
        return false;
    rgb_rules_s candidate = {
        .count = record.count,
        .low_battery_percent = record.version == 1u ? RGB_RULES_LOW_BATTERY_DEFAULT :
                                                       record.reserved,
    };
    memcpy(candidate.rules, record.rules, sizeof(candidate.rules));
    if (!rgb_rules_valid(&candidate))
        return false;
    *out = candidate;
    return true;
}

bool rgb_rules_save(const rgb_rules_s *rules)
{
    if (!rgb_rules_valid(rules))
        return false;
    rgb_rules_record_s record = {
        .magic = RGB_RULES_MAGIC,
        .version = RGB_RULES_VERSION,
        .count = rules->count,
        .reserved = rgb_rules_low_battery_percent(rules),
    };
    memcpy(record.rules, rules->rules, rules->count * sizeof(rgb_rule_s));
    uint32_t size = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_RGB_RULES, &size);
    if (stored && size == sizeof(record) && memcmp(stored, &record, size) == 0) {
        while (atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire)) {}
        active_rules = *rules;
        active_rules.low_battery_percent = record.reserved;
        atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
        return true;
    }
    const record_hal_part_s part = {.data = &record, .len = sizeof(record)};
    if (!record_hal_write(RECORD_HAL_ID_RGB_RULES, &part, 1))
        return false;
    while (atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire)) {}
    active_rules = *rules;
    active_rules.low_battery_percent = record.reserved;
    atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
    return true;
}

void rgb_rules_init(void)
{
    rgb_rules_s loaded;
    bool found = rgb_rules_load(&loaded);
    while (atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire)) {}
    if (found)
        active_rules = loaded;
    else
    {
        memset(&active_rules, 0, sizeof(active_rules));
        active_rules.low_battery_percent = RGB_RULES_LOW_BATTERY_DEFAULT;
    }
    atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
    extra_context = 0;
    atomic_store_explicit(&pairing_active, false, memory_order_relaxed);
    atomic_store_explicit(&update_active, false, memory_order_relaxed);
    atomic_store_explicit(&fault_active, false, memory_order_relaxed);
    atomic_store_explicit(&console_context, 0, memory_order_relaxed);
}

static bool pick_valid(const rgb_rules_s *rules, uint32_t context, uint8_t profile,
                       uint8_t group, uint32_t *rgb)
{
    int best = -1;
    for (uint8_t i = 0; i < rules->count; ++i) {
        const rgb_rule_s *rule = &rules->rules[i];
        if (!(rule->profile_mask & (1u << profile)) ||
            (rule->group != RGB_RULE_ALL_GROUPS && rule->group != group) ||
            (context & rule->when_all) != rule->when_all || (context & rule->when_none))
            continue;
        if (best < 0 || rule->priority > rules->rules[best].priority)
            best = i;
    }
    if (best < 0)
        return false;
    *rgb = rules->rules[best].rgb;
    return true;
}

bool rgb_rules_pick(const rgb_rules_s *rules, uint32_t context, uint8_t profile,
                    uint8_t group, uint32_t *rgb)
{
    if (!rgb_rules_valid(rules) || !rgb || profile >= PROFILES_COUNT || group >= RGB_RULES_GROUP_LIMIT)
        return false;
    return pick_valid(rules, context, profile, group, rgb);
}

bool rgb_rules_pick_snapshot(const rgb_rules_s *snapshot, uint32_t context,
                             uint8_t profile, uint8_t group, uint32_t *rgb)
{
    // The renderer receives this table from rgb_rules_snapshot. Keep the
    // count bound here as a last defence, without rechecking every rule.
    if (!snapshot || snapshot->count > RGB_RULES_MAX || !rgb ||
        profile >= PROFILES_COUNT || group >= RGB_RULES_GROUP_LIMIT)
        return false;
    return pick_valid(snapshot, context, profile, group, rgb);
}

bool rgb_rules_active_color(uint32_t context, uint8_t profile, uint8_t group, uint32_t *rgb)
{
    if (!rgb || profile >= PROFILES_COUNT || group >= RGB_RULES_GROUP_LIMIT ||
        atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire))
        return false;
    if (!active_rules.count) {
        atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
        return false;
    }
    bool picked = pick_valid(&active_rules, rgb_rules_live_context(context), profile, group, rgb);
    atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
    return picked;
}

bool rgb_rules_snapshot(rgb_rules_s *out)
{
    if (!out || atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire))
        return false;
    bool present = active_rules.count != 0;
    if (present)
        *out = active_rules;
    atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
    return present;
}

uint32_t rgb_rules_live_context(uint32_t base)
{
    if (atomic_load_explicit(&pairing_active, memory_order_relaxed))
        base |= RGB_RULE_CONTEXT_PAIRING;
    if (atomic_load_explicit(&update_active, memory_order_relaxed))
        base |= RGB_RULE_CONTEXT_UPDATE;
    if (atomic_load_explicit(&fault_active, memory_order_relaxed))
        base |= RGB_RULE_CONTEXT_FAULT;
    base |= (uint32_t)atomic_load_explicit(&console_context, memory_order_relaxed);
    return base | extra_context;
}

bool rgb_rules_any_active(void)
{
    if (atomic_flag_test_and_set_explicit(&active_rules_lock, memory_order_acquire))
        return false;
    bool active = active_rules.count != 0;
    atomic_flag_clear_explicit(&active_rules_lock, memory_order_release);
    return active;
}

void rgb_rules_set_context(uint32_t bits)
{
    extra_context = bits & RGB_RULE_CONTEXT_ALL;
}

uint32_t rgb_rules_get_context(void)
{
    return extra_context;
}

void rgb_rules_set_pairing_active(bool active)
{
    atomic_store_explicit(&pairing_active, active, memory_order_relaxed);
}

void rgb_rules_set_update_active(bool active)
{
    atomic_store_explicit(&update_active, active, memory_order_relaxed);
}

void rgb_rules_set_fault_active(bool active)
{
    atomic_store_explicit(&fault_active, active, memory_order_relaxed);
}

void rgb_rules_set_console_type(console_type_t type)
{
    uint32_t context = 0;
    if (type == CONSOLE_TYPE_SWITCH_1)
        context = RGB_RULE_CONTEXT_SWITCH_1;
    else if (type == CONSOLE_TYPE_SWITCH_2)
        context = RGB_RULE_CONTEXT_SWITCH_2;
    atomic_store_explicit(&console_context, context, memory_order_relaxed);
}
