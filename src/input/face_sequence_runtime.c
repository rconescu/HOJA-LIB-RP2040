#include "input/face_sequence_runtime.h"

#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE

#include <stdatomic.h>
#include <string.h>
#include "hal/record_hal.h"
#include "input/face_sequence_v5.h"
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
#include "utilities/profiles.h"
#endif

#define FACE_SEQUENCE_RECORD_MAGIC 0x51534546u // FESQ, little endian
#define FACE_SEQUENCE_RECORD_VERSION 1u
#define FACE_SEQUENCE_RECORD_EXTENDED_VERSION 2u
#define FACE_SEQUENCE_RECORD_SINGLE_TRIGGER_VERSION 3u
#define FACE_SEQUENCE_RECORD_BUTTON_TRIGGER_VERSION 4u
#define FACE_SEQUENCE_WORDS (sizeof(face_sequence_s) / sizeof(uint32_t))

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT];
} face_sequence_record_s;

_Static_assert(sizeof(face_sequence_s) == 36u, "face sequence format changed");
_Static_assert(sizeof(face_sequence_record_s) == 152u, "face sequence record changed");
_Static_assert(RECORD_HAL_ID_FACE_SEQUENCE == 10u && RECORD_HAL_IDS == 11u,
               "face sequence record id or count changed");

static atomic_uint_fast32_t active[FACE_SEQUENCE_PROFILE_COUNT][FACE_SEQUENCE_WORDS];
static atomic_uint_fast32_t generation;
static atomic_bool record_supported = true;
static atomic_bool record_writable = true;
static face_sequence_state_s states[2];
static uint32_t seen_generation[2];
static uint8_t cached_profile[2] = {0xffu, 0xffu};
// Each report core alone owns its cached profile. A writer publishes the
// atomic words behind generation, but ordinary reports only read generation.
static face_sequence_s cached_sequence[2];

static bool all_valid(const face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT])
{
    if (!profiles)
        return false;
    for (uint8_t i = 0; i < FACE_SEQUENCE_PROFILE_COUNT; ++i)
        if (!face_sequence_valid(&profiles[i], i))
            return false;
    return true;
}

static uint16_t required_record_version(const face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT])
{
    uint16_t version = FACE_SEQUENCE_RECORD_VERSION;
    for (unsigned i = 0; i < FACE_SEQUENCE_PROFILE_COUNT; ++i)
        if (profiles[i].reserved > version)
            version = profiles[i].reserved;
    return version;
}

static void publish(const face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT])
{
    atomic_fetch_add_explicit(&generation, 1, memory_order_seq_cst);
    for (unsigned i = 0; i < FACE_SEQUENCE_PROFILE_COUNT; ++i) {
        uint32_t words[FACE_SEQUENCE_WORDS];
        memcpy(words, &profiles[i], sizeof(words));
        for (unsigned j = 0; j < FACE_SEQUENCE_WORDS; ++j)
            atomic_store_explicit(&active[i][j], words[j], memory_order_seq_cst);
    }
    atomic_fetch_add_explicit(&generation, 1, memory_order_seq_cst);
}

void face_sequence_runtime_init(void)
{
    face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT] = {0};
    bool supported = true;
    bool writable = true;
    uint32_t len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_FACE_SEQUENCE, &len);
    if (stored && len == sizeof(face_sequence_record_s)) {
        face_sequence_record_s record;
        memcpy(&record, stored, sizeof(record));
        if (record.magic == FACE_SEQUENCE_RECORD_MAGIC && !record.reserved &&
            (record.version == FACE_SEQUENCE_RECORD_VERSION ||
             record.version == FACE_SEQUENCE_RECORD_EXTENDED_VERSION ||
             record.version == FACE_SEQUENCE_RECORD_SINGLE_TRIGGER_VERSION ||
             record.version == FACE_SEQUENCE_RECORD_BUTTON_TRIGGER_VERSION) &&
            all_valid(record.profiles) &&
            record.version >= required_record_version(record.profiles))
            memcpy(profiles, record.profiles, sizeof(profiles));
        else
            supported = false;
    }
    else if (stored) {
        // A valid V5 record retains the exact legacy prefix. Keep those
        // bounded macros available during rollback, but never save through
        // the V4 editor: that would discard the V5 assignments.
        macro_v5_mode_policy_s policy;
        macro_v5_default_policy(&policy);
        supported = macro_v5_read_legacy(stored, len, &policy, profiles);
        writable = false;
    }
    atomic_store_explicit(&record_writable, writable, memory_order_release);
    atomic_store_explicit(&record_supported, supported, memory_order_release);
    publish(profiles);
}

bool face_sequence_runtime_save(const face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT])
{
    if (!atomic_load_explicit(&record_supported, memory_order_acquire) ||
        !atomic_load_explicit(&record_writable, memory_order_acquire) ||
        !all_valid(profiles))
        return false;
    face_sequence_record_s record = {.magic = FACE_SEQUENCE_RECORD_MAGIC,
        .version = required_record_version(profiles)};
    memcpy(record.profiles, profiles, sizeof(record.profiles));
    uint32_t len = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_FACE_SEQUENCE, &len);
    if (!stored || len != sizeof(record) || memcmp(stored, &record, len) != 0) {
        const record_hal_part_s part = {.data = &record, .len = sizeof(record)};
        if (!record_hal_write(RECORD_HAL_ID_FACE_SEQUENCE, &part, 1))
            return false;
    }
    publish(profiles);
    return true;
}

void face_sequence_runtime_lock_for_v5(void)
{
    atomic_store_explicit(&record_writable, false, memory_order_release);
}

bool face_sequence_runtime_get(face_sequence_s profiles[FACE_SEQUENCE_PROFILE_COUNT])
{
    if (!profiles || !atomic_load_explicit(&record_supported, memory_order_acquire))
        return false;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        uint32_t before = atomic_load_explicit(&generation, memory_order_seq_cst);
        if (before & 1u)
            continue;
        for (unsigned i = 0; i < FACE_SEQUENCE_PROFILE_COUNT; ++i) {
            uint32_t words[FACE_SEQUENCE_WORDS];
            for (unsigned j = 0; j < FACE_SEQUENCE_WORDS; ++j)
                words[j] = (uint32_t)atomic_load_explicit(&active[i][j], memory_order_seq_cst);
            memcpy(&profiles[i], words, sizeof(words));
        }
        if (atomic_load_explicit(&generation, memory_order_seq_cst) == before)
            return true;
    }
    return false;
}

static void runtime_apply(uint8_t core, uint8_t profile, bool connected,
                          bool switch_mode, uint64_t now_us, mapper_input_s *mapped)
{
    if (!mapped || core >= 2)
        return;
    face_sequence_state_s *state = &states[core];
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (profiles_host_handoff_state() != PROFILES_HOST_HANDOFF_READY) {
        face_sequence_reset(state);
        return;
    }
#endif
    uint32_t before = atomic_load_explicit(&generation, memory_order_seq_cst);
    if (before & 1u) {
        face_sequence_reset(state);
        return;
    }
    if (seen_generation[core] != before || cached_profile[core] != profile) {
        face_sequence_s sequence = {0};
        if (profile < FACE_SEQUENCE_PROFILE_COUNT) {
            uint32_t words[FACE_SEQUENCE_WORDS];
            for (unsigned i = 0; i < FACE_SEQUENCE_WORDS; ++i)
                words[i] = (uint32_t)atomic_load_explicit(&active[profile][i], memory_order_seq_cst);
            memcpy(&sequence, words, sizeof(words));
        }
        if (atomic_load_explicit(&generation, memory_order_seq_cst) != before) {
            face_sequence_reset(state);
            return;
        }
        cached_sequence[core] = sequence;
        cached_profile[core] = profile;
        seen_generation[core] = before;
        face_sequence_reset(state);
    }
    else if (atomic_load_explicit(&generation, memory_order_seq_cst) != before) {
        face_sequence_reset(state);
        return;
    }
    if (!cached_sequence[core].count) {
        face_sequence_apply(state, &cached_sequence[core], profile, connected, now_us, mapped);
        return;
    }
    const unsigned outputs = cached_sequence[core].reserved >= FACE_SEQUENCE_EXTENDED_FORMAT ? 12u : 4u;
    uint16_t original_inputs[12];
    bool original_presses[12];
    for (unsigned i = 0; i < outputs; ++i) {
        const unsigned code = face_sequence_output_code(i);
        original_inputs[i] = mapped->inputs[code];
        original_presses[i] = mapped->presses[code];
    }
    if (switch_mode)
        face_sequence_apply_switch(state, &cached_sequence[core], profile, connected, now_us, mapped);
    else
        face_sequence_apply(state, &cached_sequence[core], profile, connected, now_us, mapped);
    if (atomic_load_explicit(&generation, memory_order_seq_cst) != before) {
        // Publication overlapped the report. Restore the pre-sequence mapped
        // face output, including any physical turbo phase, and rearm on release.
        for (unsigned i = 0; i < outputs; ++i) {
            const unsigned code = face_sequence_output_code(i);
            mapped->inputs[code] = original_inputs[i];
            mapped->presses[code] = original_presses[i];
        }
        face_sequence_reset(state);
    }
}

void face_sequence_runtime_apply(uint8_t core, uint8_t profile, bool connected,
                                 uint64_t now_us, mapper_input_s *mapped)
{
    runtime_apply(core, profile, connected, false, now_us, mapped);
}

void face_sequence_runtime_apply_switch(uint8_t core, uint8_t profile,
                                        bool connected, uint64_t now_us,
                                        mapper_input_s *mapped)
{
    runtime_apply(core, profile, connected, true, now_us, mapped);
}

#endif
