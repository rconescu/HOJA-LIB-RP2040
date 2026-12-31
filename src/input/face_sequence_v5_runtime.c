#include "input/face_sequence_v5_runtime.h"

#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5

#include <stdatomic.h>
#include <string.h>
#include "hal/record_hal.h"
#include "input/face_sequence_v5.h"
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
#include "utilities/profiles.h"
#endif

// Storage is static because the RP2040 report-core stacks are small. The
// decoded record is startup scratch; only the bank is used during gameplay.
static macro_v5_record_s startup_record;
static macro_v5_bank_s bank;
static atomic_bool initialized;
static atomic_bool available;

void face_sequence_v5_runtime_init(void)
{
    if (atomic_exchange_explicit(&initialized, true, memory_order_acq_rel))
        return;
    uint32_t length = 0;
    const uint8_t *stored = record_hal_find(RECORD_HAL_ID_FACE_SEQUENCE, &length);
    if (!stored || length < MACRO_V5_HEADER_BYTES)
        return;
    macro_v5_mode_policy_s policy;
    macro_v5_default_policy(&policy);
    const bool valid = macro_v5_decode(stored, length, &policy, &startup_record) &&
                       macro_v5_bank_configure(&bank, &startup_record, &policy);
    memset(&startup_record, 0, sizeof(startup_record));
    atomic_store_explicit(&available, valid, memory_order_release);
}

void face_sequence_v5_runtime_apply(uint8_t core, uint8_t profile, uint8_t mode,
                                    bool connected, uint64_t now_us,
                                    mapper_input_s *mapped)
{
    if (!mapped || core >= 2 ||
        !atomic_load_explicit(&available, memory_order_acquire))
        return;
    if (mode == 0)
        connected = false;
#if defined(HOJA_GCU_R4K_HOST_PROFILE) && HOJA_GCU_R4K_HOST_PROFILE
    if (profiles_host_handoff_state() != PROFILES_HOST_HANDOFF_READY)
        connected = false;
#endif
    // Each report core owns only its slot in bank.players and last_* arrays.
    macro_v5_bank_tick(&bank, core, profile, mode, connected, now_us, mapped);
}

#endif
