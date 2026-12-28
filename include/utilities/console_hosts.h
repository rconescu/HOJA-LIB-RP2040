#ifndef UTILITIES_CONSOLE_HOSTS_H
#define UTILITIES_CONSOLE_HOSTS_H

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"

// Classic hosts are separate from the manufacturer's active Switch pair and the native Switch 2 bond.
// A console type is never inferred from its address. Only a confirmed type permits a wake strategy.
#define CONSOLE_HOSTS_MAX 4u
#define CONSOLE_HOSTS_AUTO 0xFFu

typedef enum
{
    CONSOLE_TYPE_UNKNOWN = 0,
    CONSOLE_TYPE_SWITCH_1 = 1,
    CONSOLE_TYPE_SWITCH_2 = 2,
} console_type_t;

typedef enum
{
    CONSOLE_WAKE_NONE = 0,
    CONSOLE_WAKE_SWITCH_1 = 1,
    CONSOLE_WAKE_SWITCH_2 = 2,
} console_wake_t;

typedef enum
{
    CONSOLE_CONFIRM_NONE = 0,
    CONSOLE_CONFIRM_OWNER = 1,
    CONSOLE_CONFIRM_USB = 2,
    CONSOLE_CONFIRM_PROTOCOL = 3,
} console_confirm_t;

typedef struct
{
    uint8_t host_mac[6];
    uint8_t link_key[16];
    uint8_t console_type; // console_type_t; on-flash size must remain one byte
    uint8_t wake;         // console_wake_t
    uint8_t profile;      // Existing HOJA profile, 0..PROFILES_COUNT-1
    uint8_t priority;     // Lower value is tried first in automatic mode
    uint8_t confirmation; // console_confirm_t; never inferred from an address prefix
    uint8_t reserved;
} console_host_s;

typedef struct
{
    uint8_t count;
    uint8_t selected; // CONSOLE_HOSTS_AUTO or an index for manual override
    console_host_s hosts[CONSOLE_HOSTS_MAX];
} console_hosts_s;

// Load the versioned, CRC-protected record. False leaves out unchanged.
bool console_hosts_load(console_hosts_s *out);

// Validate and save a complete replacement atomically. A failed write retains the previous record.
// This API never writes the manufacturer's global settings or the native Switch 2 pairing record.
bool console_hosts_save(const console_hosts_s *hosts);

// Capture a completed Classic pairing without guessing its console type. Re-pairing the same
// address with a new key clears the old type and wake authorization. Never evicts another host.
// Preserves automatic selection or the owner's existing manual override.
// Call from the task loop, not an interrupt or USB/radio callback that cannot tolerate flash writes.
bool console_hosts_remember_classic(const uint8_t host_mac[6], const uint8_t link_key[16],
                                    uint8_t profile);

// A trusted owner action or verified protocol/USB identity may confirm the console type.
// USB pairing by itself is not proof of Switch 1 versus Switch 2. The caller must supply
// the evidence; this function never infers type from the address or link key.
// Weaker evidence cannot replace a conflicting verified type or downgrade a
// same-type confirmation. Explicit clear is required before owner correction.
bool console_hosts_confirm(const uint8_t host_mac[6], console_type_t type,
                           console_confirm_t evidence, console_wake_t wake);

// Manual override or automatic preference. A missing/corrupt record is never replaced.
bool console_hosts_select(uint8_t selected);

// Remove a host and its saved Classic key from this database. The caller must separately
// forget the radio bond and the manufacturer's active pairing if either refers to this host.
bool console_hosts_forget_classic(const uint8_t host_mac[6]);

// Manufacturer FORGET_HOST precondition. Missing or invalid ID 5 data cannot
// authorize a runtime host, so it does not block the manufacturer command.
// A valid matching record must be removed successfully before HHL clears its
// slot or the radio bond; false leaves those operations to the caller.
bool console_hosts_forget_legacy_preflight(const uint8_t host_mac[6]);

// Choose a host among available entries. Manual selection never silently falls back.
// Returns -1 if no eligible host exists.
int console_hosts_pick(const console_hosts_s *hosts, const bool available[CONSOLE_HOSTS_MAX]);

// Pure connection-attempt plan. The manufacturer's current pair is attempted
// first in automatic mode; other saved hosts follow by priority. A manual
// override attempts only the selected entry. If the manufacturer's slot has
// the same MAC but a different key, that database entry is stale and never
// authorizes a console-specific wake. No radio or flash operation occurs here.
#define CONSOLE_HOSTS_ATTEMPTS_MAX (CONSOLE_HOSTS_MAX + 1u)
uint8_t console_hosts_plan_attempts(const console_hosts_s *hosts,
                                    const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                    console_host_s out[CONSOLE_HOSTS_ATTEMPTS_MAX]);

// Resolve the host that actually connected, using its authenticated Classic
// bond. A manual override accepts only its selected host. Unknown or changed
// bonds never inherit an earlier host for link-loss reconnection.
bool console_hosts_match_connected(const console_hosts_s *hosts,
                                   const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                   const uint8_t connected_mac[6], const uint8_t connected_key[16],
                                   console_host_s *out);

// With a valid optional database and an existing HHL Switch pair, only an
// explicit pairing session or that same console may replace the legacy pair.
// Missing/invalid optional storage leaves the manufacturer policy intact.
bool console_hosts_legacy_pair_write_allowed(const console_hosts_s *hosts,
                                             const uint8_t legacy_mac[6],
                                             const uint8_t candidate_mac[6],
                                             bool explicit_pairing);

// The existing native Switch 2 wake pairing belongs to the manufacturer's
// active Classic host. Until a separate native pairing can be associated with
// each saved host, never send that wake while a different host was selected or
// last connected. A null active pair means startup before a gameplay link.
bool console_hosts_legacy_wake_allowed(const console_hosts_s *hosts,
                                       const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                       const uint8_t active_mac[6], const uint8_t active_key[16]);

// A connected Classic address may be a secondary saved console. Only an
// exact database MAC and link-key match identifies a saved secondary host.
// The separate legacy-pair write policy also blocks unknown background hosts
// while valid optional storage exists.
bool console_hosts_is_secondary_bond(const console_hosts_s *hosts,
                                     const uint8_t legacy_mac[6],
                                     const uint8_t connected_mac[6],
                                     const uint8_t connected_key[16]);

// Exact saved address/key plus explicit confirmation is required before a
// connected host may be described as Switch 1 or Switch 2. A changed HHL key
// for the same address invalidates stale database identity.
console_type_t console_hosts_confirmed_type_for_bond(const console_hosts_s *hosts,
                                                      const uint8_t legacy_mac[6],
                                                      const uint8_t legacy_key[16],
                                                      const uint8_t connected_mac[6],
                                                      const uint8_t connected_key[16]);

// Associated profile only for the same exact, explicitly confirmed bond.
// False leaves out unchanged; unknown hosts never select a profile.
bool console_hosts_confirmed_profile_for_bond(const console_hosts_s *hosts,
                                               const uint8_t legacy_mac[6],
                                               const uint8_t legacy_key[16],
                                               const uint8_t connected_mac[6],
                                               const uint8_t connected_key[16],
                                               uint8_t *out);

// Read-only version 1 configuration reply. Request: [0xB1, 1, index], where
// index 0xFF requests only the header. Reply is 17 bytes, zero padded:
// [id, version, status, count, selected, index, MAC(6), type, wake, profile,
//  priority, confirmation]. No Classic link key is ever returned.
// Status: 0 success, 1 absent/invalid database, 2 index out of range.
#define CONSOLE_HOSTS_CONFIG_ID 0xB1u
#define CONSOLE_HOSTS_CONFIG_VERSION 1u
#define CONSOLE_HOSTS_CONFIG_HEADER_ONLY 0xFFu
#define CONSOLE_HOSTS_CONFIG_CAPTURE_STATUS 0xFEu
#define CONSOLE_HOSTS_CONFIG_REPLY_LEN 17u
bool console_hosts_config_reply(uint8_t index, uint8_t out[CONSOLE_HOSTS_CONFIG_REPLY_LEN]);

// Opt-in configuration control, carried by the existing USB configuration
// channel or authenticated BLE configuration session. Command 0xB2 version 1:
// [id, version, op, index, ...]. SELECT (op 1) uses four bytes for automatic
// selection, or ten bytes with the expected host MAC for manual selection.
// A stale manual row is rejected before the record write. CONFIRM (op 2)
// includes type and wake (6 bytes); PROFILE (op 3) includes profile (5 bytes).
// PRIORITY (op 5) includes priority and expected host MAC (11 bytes).
// A five-byte reply [id, version, op, status, index] follows the task write.
// No Classic key is sent. HHL config blocks and their commands are unchanged.
#define CONSOLE_HOSTS_CONTROL_ID 0xB2u
#define CONSOLE_HOSTS_CONTROL_VERSION 1u
#define CONSOLE_HOSTS_CONTROL_SELECT 1u
#define CONSOLE_HOSTS_CONTROL_CONFIRM 2u
#define CONSOLE_HOSTS_CONTROL_PROFILE 3u
#define CONSOLE_HOSTS_CONTROL_CLEAR_CONFIRM 4u
#define CONSOLE_HOSTS_CONTROL_PRIORITY 5u
void console_hosts_control_command(const uint8_t *data, uint32_t size);
void console_hosts_control_command_session(const uint8_t *data, uint32_t size,
                                           webusb_session_s session);
void console_hosts_control_task(void);
void console_hosts_control_fail_pending(void);

#endif
