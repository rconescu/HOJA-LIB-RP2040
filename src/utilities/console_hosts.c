#include "utilities/console_hosts.h"

#include <string.h>

#include "hal/record_hal.h"
#include "utilities/profiles.h"
#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL
#include <stdatomic.h>
#include "usb/webusb.h"
#endif

#define CONSOLE_HOSTS_MAGIC 0x54534F48u // HOST, little endian
#define CONSOLE_HOSTS_VERSION 1u

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint8_t count;
    uint8_t selected;
    console_host_s hosts[CONSOLE_HOSTS_MAX];
} console_hosts_record_s;

_Static_assert(sizeof(console_host_s) == 28u, "console host record size changed");
_Static_assert(sizeof(console_hosts_record_s) == 120u, "console host database format changed");
_Static_assert(sizeof(console_hosts_record_s) <= RECORD_HAL_PAYLOAD_MAX_LEN,
               "console host database does not fit");
_Static_assert(RECORD_HAL_ID_CONSOLE_HOSTS == 5u, "console host record id changed");

static bool _console_hosts_valid_bytes(const uint8_t *value, uint8_t len)
{
    bool any_nonzero = false;
    bool any_not_erased = false;
    for (uint8_t i = 0; i < len; ++i)
    {
        any_nonzero |= value[i] != 0;
        any_not_erased |= value[i] != 0xFFu;
    }
    return any_nonzero && any_not_erased;
}

static bool _console_hosts_valid(const console_hosts_s *db)
{
    if (!db || db->count > CONSOLE_HOSTS_MAX ||
        (db->selected != CONSOLE_HOSTS_AUTO && db->selected >= db->count))
        return false;

    for (uint8_t i = 0; i < db->count; ++i)
    {
        const console_host_s *host = &db->hosts[i];
        if (!_console_hosts_valid_bytes(host->host_mac, sizeof(host->host_mac)) ||
            !_console_hosts_valid_bytes(host->link_key, sizeof(host->link_key)) ||
            host->console_type > CONSOLE_TYPE_SWITCH_2 || host->wake > CONSOLE_WAKE_SWITCH_2 ||
            host->profile >= PROFILES_COUNT || host->priority >= CONSOLE_HOSTS_MAX ||
            host->confirmation > CONSOLE_CONFIRM_PROTOCOL || host->reserved != 0 ||
            (host->console_type == CONSOLE_TYPE_UNKNOWN && host->confirmation != CONSOLE_CONFIRM_NONE) ||
            (host->console_type != CONSOLE_TYPE_UNKNOWN && host->confirmation == CONSOLE_CONFIRM_NONE) ||
            (host->wake != CONSOLE_WAKE_NONE && host->wake != host->console_type))
            return false;
        for (uint8_t prior = 0; prior < i; ++prior)
            if (memcmp(host->host_mac, db->hosts[prior].host_mac, sizeof(host->host_mac)) == 0)
                return false;
    }
    return true;
}

bool console_hosts_load(console_hosts_s *out)
{
    if (!out)
        return false;
    uint32_t len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_CONSOLE_HOSTS, &len);
    if (!stored || len != sizeof(console_hosts_record_s))
        return false;

    console_hosts_record_s record;
    memcpy(&record, stored, sizeof(record));
    if (record.magic != CONSOLE_HOSTS_MAGIC || record.version != CONSOLE_HOSTS_VERSION)
        return false;
    console_hosts_s candidate = {.count = record.count, .selected = record.selected};
    memcpy(candidate.hosts, record.hosts, sizeof(candidate.hosts));
    if (!_console_hosts_valid(&candidate))
        return false;
    *out = candidate;
    return true;
}

bool console_hosts_save(const console_hosts_s *hosts)
{
    if (!_console_hosts_valid(hosts))
        return false;
    console_hosts_record_s record = {
        .magic = CONSOLE_HOSTS_MAGIC,
        .version = CONSOLE_HOSTS_VERSION,
        .count = hosts->count,
        .selected = hosts->selected,
    };
    memcpy(record.hosts, hosts->hosts, hosts->count * sizeof(console_host_s));
    uint32_t stored_len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_CONSOLE_HOSTS, &stored_len);
    if (stored && stored_len == sizeof(record) && memcmp(stored, &record, sizeof(record)) == 0)
        return true;
    const record_hal_part_s part = {.data = &record, .len = sizeof(record)};
    return record_hal_write(RECORD_HAL_ID_CONSOLE_HOSTS, &part, 1);
}

bool console_hosts_remember_classic(const uint8_t host_mac[6], const uint8_t link_key[16],
                                    uint8_t profile)
{
    if (!host_mac || !link_key || profile >= PROFILES_COUNT ||
        !_console_hosts_valid_bytes(host_mac, 6) || !_console_hosts_valid_bytes(link_key, 16))
        return false;

    console_hosts_s db = {.selected = CONSOLE_HOSTS_AUTO};
    if (record_hal_find(RECORD_HAL_ID_CONSOLE_HOSTS, NULL) && !console_hosts_load(&db))
        return false; // Preserve a corrupt or future-version record for recovery.

    uint8_t index = 0;
    while (index < db.count && memcmp(db.hosts[index].host_mac, host_mac, 6) != 0)
        ++index;
    if (index == db.count)
    {
        if (db.count == CONSOLE_HOSTS_MAX)
            return false;
        ++db.count;
        db.hosts[index].priority = index;
        db.hosts[index].profile = profile;
    }
    else if (memcmp(db.hosts[index].link_key, link_key, 16) != 0)
    {
        db.hosts[index].console_type = CONSOLE_TYPE_UNKNOWN;
        db.hosts[index].wake = CONSOLE_WAKE_NONE;
        db.hosts[index].confirmation = CONSOLE_CONFIRM_NONE;
    }
    memcpy(db.hosts[index].host_mac, host_mac, 6);
    memcpy(db.hosts[index].link_key, link_key, 16);
    // A re-pair must not overwrite the profile the owner assigned to an
    // existing console. The argument is only the initial profile for a new
    // host; replacing a key separately revokes wake confirmation above.
    // Learning a bond must not silently turn automatic selection into a
    // persistent manual override, nor replace an owner's existing override.
    return console_hosts_save(&db);
}

static int _console_hosts_find(const console_hosts_s *db, const uint8_t host_mac[6])
{
    if (!host_mac)
        return -1;
    for (uint8_t i = 0; i < db->count; ++i)
        if (memcmp(db->hosts[i].host_mac, host_mac, 6) == 0)
            return i;
    return -1;
}

bool console_hosts_confirm(const uint8_t host_mac[6], console_type_t type,
                           console_confirm_t evidence, console_wake_t wake)
{
    if (!host_mac || (type != CONSOLE_TYPE_SWITCH_1 && type != CONSOLE_TYPE_SWITCH_2) ||
        evidence < CONSOLE_CONFIRM_OWNER || evidence > CONSOLE_CONFIRM_PROTOCOL ||
        (wake != CONSOLE_WAKE_NONE && wake != (console_wake_t)type))
        return false;
    console_hosts_s db;
    if (!console_hosts_load(&db))
        return false;
    int index = _console_hosts_find(&db, host_mac);
    if (index < 0)
        return false;
    const console_host_s *existing = &db.hosts[index];
    if (existing->console_type == type && existing->confirmation > evidence)
        evidence = (console_confirm_t)existing->confirmation;
    else if (existing->console_type != CONSOLE_TYPE_UNKNOWN &&
             existing->console_type != type && existing->confirmation > evidence)
        return false; // Clear a stronger conflicting classification explicitly.
    db.hosts[index].console_type = type;
    db.hosts[index].confirmation = evidence;
    db.hosts[index].wake = wake;
    return console_hosts_save(&db);
}

bool console_hosts_select(uint8_t selected)
{
    console_hosts_s db;
    if (!console_hosts_load(&db) ||
        (selected != CONSOLE_HOSTS_AUTO && selected >= db.count))
        return false;
    db.selected = selected;
    return console_hosts_save(&db);
}

bool console_hosts_forget_classic(const uint8_t host_mac[6])
{
    console_hosts_s db;
    if (!console_hosts_load(&db))
        return false;
    int index = _console_hosts_find(&db, host_mac);
    if (index < 0)
        return false;
    for (uint8_t i = (uint8_t)index; i + 1 < db.count; ++i)
        db.hosts[i] = db.hosts[i + 1];
    memset(&db.hosts[--db.count], 0, sizeof(db.hosts[0]));
    if (db.selected == (uint8_t)index)
        db.selected = CONSOLE_HOSTS_AUTO;
    else if (db.selected != CONSOLE_HOSTS_AUTO && db.selected > (uint8_t)index)
        --db.selected;
    return console_hosts_save(&db);
}

bool console_hosts_forget_legacy_preflight(const uint8_t host_mac[6])
{
    if (!host_mac)
        return false;
    console_hosts_s db;
    if (!console_hosts_load(&db))
        return true; // This firmware cannot use an absent or invalid ID 5 record.
    if (_console_hosts_find(&db, host_mac) < 0)
        return true;
    return console_hosts_forget_classic(host_mac);
}

int console_hosts_pick(const console_hosts_s *hosts, const bool available[CONSOLE_HOSTS_MAX])
{
    if (!_console_hosts_valid(hosts) || !available)
        return -1;
    if (hosts->selected != CONSOLE_HOSTS_AUTO)
        return available[hosts->selected] ? hosts->selected : -1;

    int best = -1;
    for (uint8_t i = 0; i < hosts->count; ++i)
        if (available[i] && (best < 0 || hosts->hosts[i].priority < hosts->hosts[best].priority))
            best = i;
    return best;
}

uint8_t console_hosts_plan_attempts(const console_hosts_s *hosts,
                                    const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                    console_host_s out[CONSOLE_HOSTS_ATTEMPTS_MAX])
{
    if (!out)
        return 0;
    memset(out, 0, sizeof(console_host_s) * CONSOLE_HOSTS_ATTEMPTS_MAX);

    const bool legacy_mac_present = legacy_mac && _console_hosts_valid_bytes(legacy_mac, 6);
    const bool legacy_valid = legacy_mac_present && legacy_key &&
                              _console_hosts_valid_bytes(legacy_key, 16);
    const bool db_valid = _console_hosts_valid(hosts);
    if (db_valid && hosts->selected != CONSOLE_HOSTS_AUTO)
    {
        const console_host_s *chosen = &hosts->hosts[hosts->selected];
        // A manufacturer re-pair to the same address invalidates the old key.
        if (legacy_mac_present && memcmp(chosen->host_mac, legacy_mac, 6) == 0 &&
            (!legacy_valid || memcmp(chosen->link_key, legacy_key, 16) != 0))
            return 0;
        out[0] = *chosen;
        return 1;
    }

    uint8_t count = 0;
    if (legacy_valid)
    {
        console_host_s active = {.profile = 0};
        memcpy(active.host_mac, legacy_mac, 6);
        memcpy(active.link_key, legacy_key, 16);
        if (db_valid)
        {
            int match = _console_hosts_find(hosts, legacy_mac);
            if (match >= 0 && memcmp(hosts->hosts[match].link_key, legacy_key, 16) == 0)
                active = hosts->hosts[match];
        }
        out[count++] = active;
    }

    if (!db_valid)
        return count;

    bool used[CONSOLE_HOSTS_MAX] = {false};
    for (uint8_t i = 0; i < hosts->count; ++i)
    {
        int best = -1;
        for (uint8_t j = 0; j < hosts->count; ++j)
        {
            if (used[j])
                continue;
            if (best < 0 || hosts->hosts[j].priority < hosts->hosts[best].priority)
                best = j;
        }
        if (best < 0)
            break;
        used[best] = true;
        const console_host_s *candidate = &hosts->hosts[best];
        // A differing or damaged manufacturer pair must not resurrect a
        // stale database key for the same console address.
        if (legacy_mac_present && memcmp(candidate->host_mac, legacy_mac, 6) == 0)
            continue;
        out[count++] = *candidate;
    }
    return count;
}

bool console_hosts_match_connected(const console_hosts_s *hosts,
                                   const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                   const uint8_t connected_mac[6], const uint8_t connected_key[16],
                                   console_host_s *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof(*out));
    if (!connected_mac || !connected_key ||
        !_console_hosts_valid_bytes(connected_mac, 6) ||
        !_console_hosts_valid_bytes(connected_key, 16))
        return false;

    console_host_s attempts[CONSOLE_HOSTS_ATTEMPTS_MAX];
    const uint8_t count = console_hosts_plan_attempts(hosts, legacy_mac, legacy_key, attempts);
    bool found = false;
    for (uint8_t i = 0; i < count; ++i)
    {
        if (memcmp(attempts[i].host_mac, connected_mac, 6) == 0 &&
            memcmp(attempts[i].link_key, connected_key, 16) == 0)
        {
            *out = attempts[i];
            found = true;
            break;
        }
    }
    memset(attempts, 0, sizeof(attempts));
    return found;
}

bool console_hosts_legacy_pair_write_allowed(const console_hosts_s *hosts,
                                             const uint8_t legacy_mac[6],
                                             const uint8_t candidate_mac[6],
                                             bool explicit_pairing)
{
    if (!candidate_mac || !_console_hosts_valid_bytes(candidate_mac, 6))
        return false;
    if (explicit_pairing || !_console_hosts_valid(hosts) || !legacy_mac ||
        !_console_hosts_valid_bytes(legacy_mac, 6))
        return true;
    return memcmp(legacy_mac, candidate_mac, 6) == 0;
}

bool console_hosts_legacy_wake_allowed(const console_hosts_s *hosts,
                                       const uint8_t legacy_mac[6], const uint8_t legacy_key[16],
                                       const uint8_t active_mac[6], const uint8_t active_key[16])
{
    if (!legacy_mac || !legacy_key || !_console_hosts_valid_bytes(legacy_mac, 6) ||
        !_console_hosts_valid_bytes(legacy_key, 16))
        return false;

    // A completed gameplay session is stronger evidence than a saved owner
    // preference. A changed bond must not authorize the old wake identity.
    if (active_mac || active_key)
    {
        if (!active_mac || !active_key ||
            memcmp(active_mac, legacy_mac, 6) != 0 ||
            memcmp(active_key, legacy_key, 16) != 0)
            return false;
    }

    if (_console_hosts_valid(hosts) && hosts->selected == CONSOLE_HOSTS_AUTO)
    {
        int index = _console_hosts_find(hosts, legacy_mac);
        if (index >= 0 &&
            memcmp(hosts->hosts[index].link_key, legacy_key, 16) == 0 &&
            hosts->hosts[index].confirmation != CONSOLE_CONFIRM_NONE)
            return hosts->hosts[index].console_type == CONSOLE_TYPE_SWITCH_2 &&
                   hosts->hosts[index].wake == CONSOLE_WAKE_SWITCH_2;
    }

    if (_console_hosts_valid(hosts) && hosts->selected != CONSOLE_HOSTS_AUTO)
    {
        console_host_s chosen[CONSOLE_HOSTS_ATTEMPTS_MAX];
        bool allowed = console_hosts_plan_attempts(hosts, legacy_mac, legacy_key, chosen) == 1 &&
                       memcmp(chosen[0].host_mac, legacy_mac, 6) == 0 &&
                       memcmp(chosen[0].link_key, legacy_key, 16) == 0 &&
                       chosen[0].console_type == CONSOLE_TYPE_SWITCH_2 &&
                       chosen[0].wake == CONSOLE_WAKE_SWITCH_2 &&
                       chosen[0].confirmation != CONSOLE_CONFIRM_NONE;
        memset(chosen, 0, sizeof(chosen));
        return allowed;
    }
    return true;
}

bool console_hosts_is_secondary_bond(const console_hosts_s *hosts,
                                     const uint8_t legacy_mac[6],
                                     const uint8_t connected_mac[6],
                                     const uint8_t connected_key[16])
{
    if (!_console_hosts_valid(hosts) || !connected_mac || !connected_key ||
        !_console_hosts_valid_bytes(connected_mac, 6) ||
        !_console_hosts_valid_bytes(connected_key, 16) ||
        (legacy_mac && memcmp(legacy_mac, connected_mac, 6) == 0))
        return false;
    int index = _console_hosts_find(hosts, connected_mac);
    return index >= 0 && memcmp(hosts->hosts[index].link_key, connected_key, 16) == 0;
}

console_type_t console_hosts_confirmed_type_for_bond(const console_hosts_s *hosts,
                                                      const uint8_t legacy_mac[6],
                                                      const uint8_t legacy_key[16],
                                                      const uint8_t connected_mac[6],
                                                      const uint8_t connected_key[16])
{
    if (!_console_hosts_valid(hosts) || !connected_mac || !connected_key)
        return CONSOLE_TYPE_UNKNOWN;
    int index = _console_hosts_find(hosts, connected_mac);
    if (index < 0)
        return CONSOLE_TYPE_UNKNOWN;
    const console_host_s *host = &hosts->hosts[index];
    if (host->confirmation == CONSOLE_CONFIRM_NONE ||
        memcmp(host->link_key, connected_key, sizeof(host->link_key)) != 0)
        return CONSOLE_TYPE_UNKNOWN;
    if (legacy_mac && memcmp(legacy_mac, connected_mac, 6) == 0 &&
        (!legacy_key || memcmp(legacy_key, connected_key, sizeof(host->link_key)) != 0))
        return CONSOLE_TYPE_UNKNOWN;
    return (console_type_t)host->console_type;
}

bool console_hosts_confirmed_profile_for_bond(const console_hosts_s *hosts,
                                               const uint8_t legacy_mac[6],
                                               const uint8_t legacy_key[16],
                                               const uint8_t connected_mac[6],
                                               const uint8_t connected_key[16],
                                               uint8_t *out)
{
    if (!out || console_hosts_confirmed_type_for_bond(hosts, legacy_mac, legacy_key,
                                                       connected_mac, connected_key) ==
                    CONSOLE_TYPE_UNKNOWN)
        return false;
    const int index = _console_hosts_find(hosts, connected_mac);
    if (index < 0) // Defensive: the confirmed-type check already found this address.
        return false;
    *out = hosts->hosts[index].profile;
    return true;
}

bool console_hosts_config_reply(uint8_t index, uint8_t out[CONSOLE_HOSTS_CONFIG_REPLY_LEN])
{
    if (!out)
        return false;

    memset(out, 0, CONSOLE_HOSTS_CONFIG_REPLY_LEN);
    out[0] = CONSOLE_HOSTS_CONFIG_ID;
    out[1] = CONSOLE_HOSTS_CONFIG_VERSION;
    out[5] = index;

    console_hosts_s db;
    if (!console_hosts_load(&db))
    {
        out[2] = 1;
        return true;
    }

    out[3] = db.count;
    out[4] = db.selected;
    if (index == CONSOLE_HOSTS_CONFIG_HEADER_ONLY)
        return true;
    if (index >= db.count)
    {
        out[2] = 2;
        return true;
    }

    const console_host_s *host = &db.hosts[index];
    memcpy(&out[6], host->host_mac, sizeof(host->host_mac));
    out[12] = host->console_type;
    out[13] = host->wake;
    out[14] = host->profile;
    out[15] = host->priority;
    out[16] = host->confirmation;
    return true;
}

#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL
enum { CONTROL_IDLE, CONTROL_WRITING, CONTROL_QUEUED, CONTROL_PROCESSING };
static struct {
    atomic_uint state;
    uint8_t op;
    uint8_t index;
    uint8_t value;
    uint8_t wake;
    uint8_t expected_mac[6];
    bool guarded;
    webusb_session_s session;
} control;

static void _console_hosts_control_reply(uint8_t op, uint8_t index, uint8_t status,
                                         webusb_session_s session)
{
    const uint8_t reply[5] = {CONSOLE_HOSTS_CONTROL_ID, CONSOLE_HOSTS_CONTROL_VERSION,
                              op, status, index};
    (void)webusb_send_bulk_session(session, reply, sizeof(reply));
}

void console_hosts_control_command(const uint8_t *data, uint32_t size)
{
    console_hosts_control_command_session(data, size, webusb_session_capture());
}

void console_hosts_control_command_session(const uint8_t *data, uint32_t size,
                                           webusb_session_s session)
{
    if (!webusb_session_current(session)) return;
    // Read-only capability probe for clients that have B1 metadata but must
    // not assume the separately optional B2 write handler is installed.
    if (data && size == 4u && data[0] == CONSOLE_HOSTS_CONTROL_ID &&
        data[1] == CONSOLE_HOSTS_CONTROL_VERSION && data[2] == 0u &&
        data[3] == CONSOLE_HOSTS_AUTO)
    {
        _console_hosts_control_reply(0u, CONSOLE_HOSTS_AUTO, 0u, session);
        return;
    }
    uint8_t op = size > 2 && data ? data[2] : 0xFFu;
    uint8_t index = size > 3 && data ? data[3] : CONSOLE_HOSTS_AUTO;
    if (!data || size < 4 || data[0] != CONSOLE_HOSTS_CONTROL_ID ||
        data[1] != CONSOLE_HOSTS_CONTROL_VERSION ||
        !((op == CONSOLE_HOSTS_CONTROL_SELECT &&
           ((index == CONSOLE_HOSTS_AUTO && size == 4) ||
            (index < CONSOLE_HOSTS_MAX && size == 10))) ||
          (op == CONSOLE_HOSTS_CONTROL_CONFIRM && (size == 6 || size == 12) &&
           (data[4] == CONSOLE_TYPE_SWITCH_1 || data[4] == CONSOLE_TYPE_SWITCH_2) &&
           (data[5] == CONSOLE_WAKE_NONE || data[5] == data[4])) ||
          (op == CONSOLE_HOSTS_CONTROL_PROFILE && (size == 5 || size == 11) &&
           data[4] < PROFILES_COUNT) ||
          (op == CONSOLE_HOSTS_CONTROL_CLEAR_CONFIRM && size == 10) ||
          (op == CONSOLE_HOSTS_CONTROL_PRIORITY && size == 11 &&
           data[4] < CONSOLE_HOSTS_MAX)))
    {
        _console_hosts_control_reply(op, index, 1, session);
        return;
    }
    unsigned expected = CONTROL_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&control.state, &expected, CONTROL_WRITING,
                                                  memory_order_acq_rel, memory_order_acquire))
    {
        _console_hosts_control_reply(op, index, 2, session);
        return;
    }
    control.op = op;
    control.index = index;
    control.value = size > 4 ? data[4] : 0;
    control.wake = size > 5 ? data[5] : 0;
    control.guarded = (op == CONSOLE_HOSTS_CONTROL_SELECT && index != CONSOLE_HOSTS_AUTO) ||
                      (op == CONSOLE_HOSTS_CONTROL_CONFIRM && size == 12) ||
                      (op == CONSOLE_HOSTS_CONTROL_PROFILE && size == 11) ||
                      op == CONSOLE_HOSTS_CONTROL_CLEAR_CONFIRM ||
                      op == CONSOLE_HOSTS_CONTROL_PRIORITY;
    if (control.guarded)
    {
        const uint8_t mac_offset = op == CONSOLE_HOSTS_CONTROL_SELECT ? 4u :
                                   op == CONSOLE_HOSTS_CONTROL_CONFIRM ? 6u :
                                   op == CONSOLE_HOSTS_CONTROL_CLEAR_CONFIRM ? 4u : 5u;
        memcpy(control.expected_mac, data + mac_offset, sizeof(control.expected_mac));
    }
    control.session = session;
    atomic_store_explicit(&control.state, CONTROL_QUEUED, memory_order_release);
}

void console_hosts_control_task(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&control.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return;
    const uint8_t op = control.op;
    const uint8_t index = control.index;
    const uint8_t value = control.value;
    const uint8_t wake = control.wake;
    const bool guarded = control.guarded;
    uint8_t expected_mac[6];
    if (guarded)
        memcpy(expected_mac, control.expected_mac, sizeof(expected_mac));
    const webusb_session_s session = control.session;
    if (!webusb_session_current(session))
    {
        atomic_store_explicit(&control.state, CONTROL_IDLE, memory_order_release);
        return;
    }

    console_hosts_s db;
    uint8_t status = 0;
    if (!console_hosts_load(&db))
        status = 3;
    else if (op == CONSOLE_HOSTS_CONTROL_SELECT)
    {
        if (index != CONSOLE_HOSTS_AUTO && index >= db.count)
            status = 4;
        else if (guarded && memcmp(db.hosts[index].host_mac, expected_mac, 6) != 0)
            status = 5; // A manual slot changed while this request was queued.
        else
            db.selected = index;
    }
    else if (index >= db.count)
        status = 4;
    else if (guarded && memcmp(db.hosts[index].host_mac, expected_mac, 6) != 0)
        status = 5; // Slot changed after the owner's read: no record write.
    else if (op == CONSOLE_HOSTS_CONTROL_CONFIRM)
    {
        if (db.hosts[index].console_type != CONSOLE_TYPE_UNKNOWN &&
            db.hosts[index].console_type != value &&
            db.hosts[index].confirmation > CONSOLE_CONFIRM_OWNER)
            status = 6; // A stronger conflicting type needs explicit clear first.
        // Updating a wake preference for the same verified console must not
        // downgrade stronger USB or protocol evidence to owner-only evidence.
        if (!status)
        {
            if (db.hosts[index].console_type != value ||
                db.hosts[index].confirmation == CONSOLE_CONFIRM_NONE)
                db.hosts[index].confirmation = CONSOLE_CONFIRM_OWNER;
            db.hosts[index].console_type = value;
            db.hosts[index].wake = wake;
        }
    }
    else if (op == CONSOLE_HOSTS_CONTROL_PROFILE)
        db.hosts[index].profile = value;
    else if (op == CONSOLE_HOSTS_CONTROL_PRIORITY)
        db.hosts[index].priority = value;
    else if (op == CONSOLE_HOSTS_CONTROL_CLEAR_CONFIRM)
    {
        // Undo an owner classification without forgetting the legitimate bond.
        db.hosts[index].console_type = CONSOLE_TYPE_UNKNOWN;
        db.hosts[index].wake = CONSOLE_WAKE_NONE;
        db.hosts[index].confirmation = CONSOLE_CONFIRM_NONE;
    }

    if (!status && !webusb_session_current(session))
        status = 2;
    if (!status && !console_hosts_save(&db))
        status = 3;
    atomic_store_explicit(&control.state, CONTROL_IDLE, memory_order_release);
    _console_hosts_control_reply(op, index, status, session);
}

void console_hosts_control_fail_pending(void)
{
    unsigned expected = CONTROL_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&control.state, &expected, CONTROL_PROCESSING,
                                                  memory_order_acq_rel, memory_order_acquire))
        return;
    const uint8_t op = control.op;
    const uint8_t index = control.index;
    const webusb_session_s session = control.session;
    atomic_store_explicit(&control.state, CONTROL_IDLE, memory_order_release);
    _console_hosts_control_reply(op, index, 3, session);
}
#endif
