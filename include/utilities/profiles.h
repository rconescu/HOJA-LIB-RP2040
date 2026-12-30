#ifndef UTILITIES_PROFILES_H
#define UTILITIES_PROFILES_H

// Settings profiles, on boards with a record store (record_hal.h). A profile is how the player wants
// the controller to behave: notch and angle tables, deadzones and the stick curve, remaps, RGB, motion
// sensitivity and per-mode on/off, haptic strength, and its name. Everything that describes this
// physical controller stays global: calibration, identity, pairings, default modes, the user name.
//
// live_settings stays the one RAM view: the global settings with the active profile's parts in place.
// The app reads and writes blocks as always, editing the active profile; a save stores both. Whenever
// the active profile's record is written (a save, a rename, a switch away from it) it is written from
// the live settings, unsaved edits included; a switch stores the global settings too. Firmware from
// before profiles keeps to the old settings page, so its changes don't carry back to this firmware.
//
// The app switches, renames and copies profiles over WebUSB (WEBUSB_ID_PROFILE); the controller itself
// has no way to switch. Packets: [id][op][profile][from (COPY)][name 24 (RENAME)], answered once
// stored: [id][op][1 done, 0 not][profile count, 0 without profiles][active profile][profile][name 24]
//   op 0 INFO    one profile's name (empty: the app names it), answered at once
//   op 1 SWITCH  the active profile (the one switched away from is stored first)
//   op 2 RENAME
//   op 3 COPY    from another profile into this one (it keeps its name)
// One request at a time: another while one waits is answered not done.

#include <stdbool.h>
#include <stdint.h>
#include "usb/webusb.h"
#include "utilities/startup_profiles.h"

#define PROFILES_COUNT    4u
#define PROFILES_NAME_LEN 24u

// profiles_task's interval in the task loop. Each run writes at most one record.
#define PROFILES_TASK_INTERVAL_US 16000u

typedef enum
{
    PROFILES_OP_INFO = 0,
    PROFILES_OP_SWITCH = 1,
    PROFILES_OP_RENAME = 2,
    PROFILES_OP_COPY = 3,
} profiles_op_t;

// From settings_init, once live_settings holds the old settings page: replaces it with the global
// record and the active profile, or (the first boot with profiles) makes those from it
void profiles_init(void);

// The current settings profile, for optional per-profile features.
uint8_t profiles_active_index(void);

#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
typedef enum {
    PROFILES_REMAP_REJECTED,
    PROFILES_REMAP_SAVED,
    PROFILES_REMAP_STORAGE_FAILED,
} profiles_remap_result_t;
// Settings-task only. Updates one atomic active-profile record after the
// programming gesture has consumed both physical input edges.
profiles_remap_result_t profiles_programming_remap(uint8_t profile,
    uint8_t source, uint8_t target);
// Settings-task only. Resolve a physical face/D-pad input to its current
// Switch-safe digital output; advanced/analog mappings are not macro targets.
bool profiles_programming_macro_trigger(uint8_t profile, uint8_t source,
    uint8_t *output_bit);
#endif

#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
// Capture + one D-pad direction at boot. The recovery, pairing and manual mode
// combinations take precedence; a missing saved profile leaves boot unchanged.
bool profiles_startup_select(uint8_t directions, bool capture, bool reserved_modifier);
void profiles_startup_webusb_session(const uint8_t *data, uint32_t size,
                                     webusb_session_s session);
#endif

// Optional GCU handoff from a confirmed Classic connection. The callback never
// writes flash or changes live settings; profiles_task applies the request.
void profiles_queue_host_profile(uint8_t profile);
void profiles_queue_manual_profile(void);
void profiles_cancel_host_profile(void);
typedef enum {
    PROFILES_HOST_HANDOFF_READY = 0,
    PROFILES_HOST_HANDOFF_PENDING = 1,
    PROFILES_HOST_HANDOFF_FAILED = 2,
} profiles_host_handoff_state_t;
// Read by the Bluetooth report producer. PENDING suppresses reports until the
// settings task applies the selected profile; a FAILED handoff makes the
// optional Bluetooth report producer shut down before using the prior profile.
profiles_host_handoff_state_t profiles_host_handoff_state(void);

// settings_commit_blocks: true when the profiles store took the save (the global record and the
// active profile are written from the task)
bool profiles_save(void);

// A configuration-app save replies only after the pending records are stored.
bool profiles_save_with_reply(void);
bool profiles_save_with_reply_session(webusb_session_s session);

// From the task loop: writes one waiting record a run, and answers the app's request once stored
void profiles_task(uint64_t now_us);

// GCU opt-in: remember the HHL Switch pair in ID 5 after its global record
// has been written by profiles_task. Never write ID 5 from a USB/HCI callback.
void profiles_queue_switch_pair_capture(void);
typedef enum {
    PROFILES_PAIR_CAPTURE_IDLE = 0,
    PROFILES_PAIR_CAPTURE_QUEUED = 1,
    PROFILES_PAIR_CAPTURE_SAVED = 2,
    PROFILES_PAIR_CAPTURE_FAILED = 3,
    PROFILES_PAIR_CAPTURE_HHL_SAVE_FAILED = 4,
    PROFILES_PAIR_CAPTURE_STORAGE_UNAVAILABLE = 5,
} profiles_pair_capture_status_t;
profiles_pair_capture_status_t profiles_switch_pair_capture_status(void);

// WEBUSB_ID_PROFILE, from the task loop's core (as every WebUSB transport calls it). INFO is
// answered here; the others from profiles_task.
void profiles_webusb(const uint8_t *data, uint32_t size);
void profiles_webusb_session(const uint8_t *data, uint32_t size,
                             webusb_session_s session);

#if defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
// GCU-only read-only access to the four durable profile records. This does not
// switch the live profile or include the global pairing/calibration record.
#define PROFILES_SNAPSHOT_ID 0xB6u
void profiles_snapshot_webusb(const uint8_t *data, uint32_t size);
void profiles_snapshot_webusb_session(const uint8_t *data, uint32_t size,
                                      webusb_session_s session);
#endif

#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE
// GCU-only SRAM-staged restoration of one inactive saved profile. COMMIT is
// queued to profiles_task; this WebUSB handler never writes flash directly.
void profiles_restore_webusb(const uint8_t *data, uint32_t size);
void profiles_restore_webusb_session(const uint8_t *data, uint32_t size,
                                     webusb_session_s session);
#endif

#endif
