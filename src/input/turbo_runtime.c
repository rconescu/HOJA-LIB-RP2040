#include "input/turbo_runtime.h"

#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO

#include <stdatomic.h>
#include <string.h>

#include "hal/record_hal.h"
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
#include "utilities/profiles.h"
#endif

#define TURBO_RECORD_MAGIC 0x42525554u // TURB, little endian
#define TURBO_RECORD_HOLD_VERSION 1u
#define TURBO_RECORD_TOGGLE_VERSION 2u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    turbo_profile_s profiles[TURBO_PROFILE_COUNT];
} turbo_record_s;

_Static_assert(sizeof(turbo_profile_s) == 4u, "turbo profile format changed");
_Static_assert(sizeof(turbo_record_s) == 24u, "turbo record format changed");
_Static_assert(RECORD_HAL_ID_TURBO == 9u && RECORD_HAL_IDS >= 10u,
               "turbo record id or count changed");

static atomic_uint_fast32_t active[TURBO_PROFILE_COUNT];
static atomic_uint_fast32_t generation;
// Preserve records from newer or damaged schemas instead of silently replacing them.
static atomic_bool record_supported = true;
// Gameplay and a diagnostic transport may run on different RP2040 cores.
// Each core owns its phase state; neither ever mutates the other's state.
static turbo_state_s states[2];
static uint32_t seen_generation[2];

static uint32_t pack(const turbo_profile_s *profile)
{
    return (uint32_t)profile->face_mask | ((uint32_t)profile->duty_percent << 8) |
           ((uint32_t)profile->period_ms << 16);
}

static turbo_profile_s unpack(uint32_t value)
{
    return (turbo_profile_s){.face_mask = (uint8_t)value,
                             .duty_percent = (uint8_t)(value >> 8),
                             .period_ms = (uint16_t)(value >> 16)};
}

static bool valid(const turbo_profile_s profiles[TURBO_PROFILE_COUNT])
{
    if (!profiles)
        return false;
    for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
        if (!turbo_profile_valid(&profiles[i], i))
            return false;
    return true;
}

static bool any_toggle(const turbo_profile_s profiles[TURBO_PROFILE_COUNT])
{
    for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
        if (profiles[i].face_mask & TURBO_TOGGLE_MODE)
            return true;
    return false;
}

static void publish(const turbo_profile_s profiles[TURBO_PROFILE_COUNT])
{
    // Odd generation means an update is in progress. The input path reads at
    // most one profile and falls back to raw input on a concurrent update.
    // Total order keeps the reader from seeing a new profile word while it
    // still observes the old even generation on the other RP2040 core.
    atomic_fetch_add_explicit(&generation, 1, memory_order_seq_cst);
    for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
        atomic_store_explicit(&active[i], pack(&profiles[i]), memory_order_seq_cst);
    atomic_fetch_add_explicit(&generation, 1, memory_order_seq_cst);
}

void turbo_runtime_init(void)
{
    turbo_profile_s profiles[TURBO_PROFILE_COUNT] = {0};
    bool supported = true;
    uint32_t len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_TURBO, &len);
    if (stored && len == sizeof(turbo_record_s))
    {
        turbo_record_s record;
        memcpy(&record, stored, sizeof(record));
        if (record.magic == TURBO_RECORD_MAGIC && record.reserved == 0 &&
            valid(record.profiles) &&
            ((record.version == TURBO_RECORD_HOLD_VERSION && !any_toggle(record.profiles)) ||
             record.version == TURBO_RECORD_TOGGLE_VERSION))
            memcpy(profiles, record.profiles, sizeof(profiles));
        else
            supported = false;
    }
    else if (stored)
        supported = false;
    atomic_store_explicit(&record_supported, supported, memory_order_release);
    publish(profiles);
}

bool turbo_runtime_save(const turbo_profile_s profiles[TURBO_PROFILE_COUNT])
{
    if (!atomic_load_explicit(&record_supported, memory_order_acquire) || !valid(profiles))
        return false;
    turbo_record_s record = {.magic = TURBO_RECORD_MAGIC,
        .version = any_toggle(profiles) ? TURBO_RECORD_TOGGLE_VERSION :
                                          TURBO_RECORD_HOLD_VERSION};
    memcpy(record.profiles, profiles, sizeof(record.profiles));
    uint32_t len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_TURBO, &len);
    if (!stored || len != sizeof(record) || memcmp(stored, &record, sizeof(record)) != 0)
    {
        const record_hal_part_s part = {.data = &record, .len = sizeof(record)};
        if (!record_hal_write(RECORD_HAL_ID_TURBO, &part, 1))
            return false;
    }
    publish(profiles);
    return true;
}

bool turbo_runtime_get(turbo_profile_s profiles[TURBO_PROFILE_COUNT])
{
    if (!profiles || !atomic_load_explicit(&record_supported, memory_order_acquire))
        return false;
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        uint32_t before = atomic_load_explicit(&generation, memory_order_seq_cst);
        if (before & 1u)
            continue;
        for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
            profiles[i] = unpack((uint32_t)atomic_load_explicit(&active[i], memory_order_seq_cst));
        if (atomic_load_explicit(&generation, memory_order_seq_cst) == before)
            return true;
    }
    return false;
}

void turbo_runtime_apply(uint8_t core, uint8_t profile, bool connected, uint64_t now_us,
                         mapper_input_s *mapped)
{
    if (!mapped || core >= 2)
        return;
    turbo_state_s *state = &states[core];
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    // Do not carry an automated phase from the previous console through a
    // pending or failed profile handoff. Physical face input passes through.
    if (profiles_host_handoff_state() != PROFILES_HOST_HANDOFF_READY)
    {
        turbo_reset(state);
        return;
    }
#endif
    const uint32_t current = atomic_load_explicit(&generation, memory_order_seq_cst);
    if (current & 1u)
    {
        turbo_reset(state);
        return;
    }
    uint32_t packed = 0;
    if (profile < TURBO_PROFILE_COUNT)
        packed = (uint32_t)atomic_load_explicit(&active[profile], memory_order_seq_cst);
    if (atomic_load_explicit(&generation, memory_order_seq_cst) != current)
    {
        turbo_reset(state);
        return;
    }
    if (seen_generation[core] != current)
    {
        turbo_reset(state);
        seen_generation[core] = current;
    }
    turbo_profile_s config = unpack(packed);
    turbo_apply(state, &config, profile, connected, now_us, mapped);
}

#endif
