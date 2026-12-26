#ifndef DEVICES_ANIMATIONS_RGB_RULES_H
#define DEVICES_ANIMATIONS_RGB_RULES_H

#include <stdbool.h>
#include <stdint.h>
#include "utilities/console_hosts.h"

#define RGB_RULES_MAX 12u
#define RGB_RULES_LOW_BATTERY_DEFAULT 20u
#define RGB_RULES_LOW_BATTERY_MIN 5u
#define RGB_RULES_LOW_BATTERY_MAX 50u
#define RGB_RULE_ALL_GROUPS 0xffu
#define RGB_RULE_CONTEXT_CONNECTED      (1u << 0)
#define RGB_RULE_CONTEXT_BLUETOOTH      (1u << 1)
#define RGB_RULE_CONTEXT_CHARGING       (1u << 2)
#define RGB_RULE_CONTEXT_EXTERNAL_POWER (1u << 3)
#define RGB_RULE_CONTEXT_BATTERY_LOW    (1u << 4)
#define RGB_RULE_CONTEXT_PAIRING        (1u << 5)
#define RGB_RULE_CONTEXT_STANDBY        (1u << 6)
#define RGB_RULE_CONTEXT_UPDATE         (1u << 7)
#define RGB_RULE_CONTEXT_FAULT          (1u << 8)
#define RGB_RULE_CONTEXT_SWITCH_1       (1u << 9)
#define RGB_RULE_CONTEXT_SWITCH_2       (1u << 10)
#define RGB_RULE_CONTEXT_ALL            ((1u << 11) - 1u)

typedef struct {
    uint32_t when_all;
    uint32_t when_none;
    uint32_t rgb; // 0x00RRGGBB, independent of physical LED channel order
    uint8_t group; // 0..RGB_MAX_GROUPS-1 or RGB_RULE_ALL_GROUPS
    uint8_t priority; // Highest matching priority wins; equal priority keeps first rule
    uint8_t profile_mask; // One bit per existing HOJA profile
    uint8_t reserved;
} rgb_rule_s;

typedef struct {
    uint8_t count;
    // Zero in a source-initialized rule set means the legacy 20% default.
    // This controls lighting only, never low-voltage shutdown.
    uint8_t low_battery_percent;
    rgb_rule_s rules[RGB_RULES_MAX];
} rgb_rules_s;

uint8_t rgb_rules_low_battery_percent(const rgb_rules_s *rules);

// Optional, versioned record ID 8. Missing/corrupt data results in no rules; save is explicit
// and must run in the configuration task, never in the animation or input task.
void rgb_rules_init(void);
bool rgb_rules_load(rgb_rules_s *out);
bool rgb_rules_save(const rgb_rules_s *rules);
bool rgb_rules_valid(const rgb_rules_s *rules);

// Pure selection path used once per group per RGB frame. The caller renders only non-status
// groups, then applies the manufacturer's player/notification overlays afterward.
bool rgb_rules_pick(const rgb_rules_s *rules, uint32_t context, uint8_t profile,
                    uint8_t group, uint32_t *rgb);
// For a rule table returned by rgb_rules_snapshot only. Saved records and
// configuration input are validated before publication; the renderer should
// not repeat that full validation for every LED group in the same frame.
bool rgb_rules_pick_snapshot(const rgb_rules_s *snapshot, uint32_t context,
                             uint8_t profile, uint8_t group, uint32_t *rgb);
bool rgb_rules_active_color(uint32_t context, uint8_t profile, uint8_t group, uint32_t *rgb);
bool rgb_rules_any_active(void);
// Capture one consistent rule table and volatile context per RGB frame. A
// concurrent publication makes the frame use its ordinary manufacturer mode.
bool rgb_rules_snapshot(rgb_rules_s *out);
uint32_t rgb_rules_live_context(uint32_t base);

// Additional states are supplied from a single task core. Reserved states remain off until
// a producer supplies confirmed console identity or an explicit pairing/update/fault event.
void rgb_rules_set_context(uint32_t bits);
uint32_t rgb_rules_get_context(void);

// Pairing is produced by the Bluetooth task and consumed by the RGB task.
// This volatile event does not write the saved rule record.
void rgb_rules_set_pairing_active(bool active);
void rgb_rules_set_update_active(bool active);
// A detected radio transport fault may be displayed briefly during recovery.
// This is volatile and does not alter the saved RGB rule record.
void rgb_rules_set_fault_active(bool active);
// From the Bluetooth session callback. Unknown/unconfirmed identities clear
// both console bits; this never infers type from an address prefix.
void rgb_rules_set_console_type(console_type_t type);

#endif
