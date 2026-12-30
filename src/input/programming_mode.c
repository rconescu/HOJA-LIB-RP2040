#include "input/programming_mode.h"

#include <stdatomic.h>
#include <string.h>
#include "input/programming_chord.h"
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
#include "input/programming_turbo_edit.h"
#include "utilities/profiles.h"
#endif

static programming_chord_s chord;
static atomic_bool config_request;
static atomic_bool active;
static atomic_bool intercept_enabled;
// A single pending edge is enough for deliberate, human-paced editing. An
// occupied slot rejects another press instead of overwriting an older edit.
static atomic_uint edit_request;
static atomic_uint edit_result;
static uint16_t previous_buttons;
static bool editor_armed;

static uint16_t digital_buttons(const mapper_input_s *input)
{
    uint16_t mask = 0;
    const unsigned codes[] = {INPUT_CODE_SOUTH, INPUT_CODE_EAST, INPUT_CODE_WEST,
        INPUT_CODE_NORTH, INPUT_CODE_UP, INPUT_CODE_DOWN, INPUT_CODE_SHARE};
    for (unsigned i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i)
        if (input->presses[codes[i]]) mask |= (uint16_t)(1u << i);
    return mask;
}

void programming_mode_reset(void)
{
    programming_chord_reset(&chord);
    atomic_store_explicit(&config_request, false, memory_order_release);
    atomic_store_explicit(&active, false, memory_order_release);
    atomic_store_explicit(&intercept_enabled, false, memory_order_release);
    atomic_store_explicit(&edit_request, 0, memory_order_release);
    atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_NONE, memory_order_release);
    previous_buttons = 0;
    editor_armed = false;
}

void programming_mode_sample(mapper_input_s *input, uint32_t now_us, bool eligible)
{
    if (!input) return;
    atomic_store_explicit(&intercept_enabled, eligible, memory_order_release);
    bool other = false;
    for (unsigned code = 0; code < INPUT_CODE_MAX; ++code)
        if (code != INPUT_CODE_START && code != INPUT_CODE_SELECT && input->presses[code]) {
            other = true;
            break;
        }
    const programming_chord_result_s result = programming_chord_step(
        &chord, now_us, input->presses[INPUT_CODE_START],
        input->presses[INPUT_CODE_SELECT], other, eligible);
    if (result.event == PROGRAMMING_CHORD_CONFIG)
        atomic_store_explicit(&config_request, true, memory_order_release);
    if (result.event == PROGRAMMING_CHORD_ENTER) {
        atomic_store_explicit(&config_request, false, memory_order_release);
        atomic_store_explicit(&active, true, memory_order_release);
        previous_buttons = 0;
        editor_armed = false;
    }
    if (result.event == PROGRAMMING_CHORD_EXIT || !eligible) {
        atomic_store_explicit(&active, false, memory_order_release);
        atomic_store_explicit(&edit_request, 0, memory_order_release);
        editor_armed = false;
    }
    if (!eligible)
        atomic_store_explicit(&config_request, false, memory_order_release);
    if (result.suppress_all) {
        const uint16_t now_buttons = digital_buttons(input);
        unsigned held_inputs = 0;
        for (unsigned code = 0; code < INPUT_CODE_MAX; ++code)
            held_inputs += input->presses[code] ? 1u : 0u;
        // The entry chord and any held face button must be released before
        // editing begins. A simultaneous multi-button press is rejected.
        if (!editor_armed) {
            if (!held_inputs) editor_armed = true;
        } else if (atomic_load_explicit(&active, memory_order_acquire)) {
            const uint16_t rising = now_buttons & (uint16_t)~previous_buttons;
            if (held_inputs == 1u && rising && !(rising & (rising - 1u)) &&
                now_buttons == rising) {
                unsigned button = 0;
                while (!(rising & (uint16_t)(1u << button))) ++button;
                // Face toggles, Up/Down changes period, Capture changes style.
                unsigned encoded = button < 4u ? (1u | (button << 8)) :
                    button == 4u ? 2u : button == 5u ? 3u : 4u;
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
                encoded |= (unsigned)profiles_active_index() << 16;
#endif
                unsigned empty = 0;
                atomic_compare_exchange_strong_explicit(&edit_request, &empty,
                    encoded, memory_order_acq_rel, memory_order_acquire);
            }
        }
        previous_buttons = now_buttons;
    }
    if (result.suppress_all)
        memset(input, 0, sizeof(*input));
    else if (result.suppress_chord) {
        input->presses[INPUT_CODE_START] = false;
        input->presses[INPUT_CODE_SELECT] = false;
        input->inputs[INPUT_CODE_START] = 0;
        input->inputs[INPUT_CODE_SELECT] = 0;
    }
}

bool programming_mode_take_config_request(void)
{
    return atomic_exchange_explicit(&config_request, false, memory_order_acq_rel);
}

bool programming_mode_active(void)
{
    return atomic_load_explicit(&active, memory_order_acquire);
}

bool programming_mode_intercepts_config(void)
{
    return atomic_load_explicit(&intercept_enabled, memory_order_acquire);
}

bool programming_mode_task(void)
{
    const unsigned encoded = atomic_exchange_explicit(&edit_request, 0,
                                                       memory_order_acq_rel);
    if (!encoded) return false;
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
    if (!atomic_load_explicit(&active, memory_order_acquire)) return true;
    turbo_profile_s profiles[TURBO_PROFILE_COUNT];
    const unsigned kind = encoded & 0xffu;
    const programming_turbo_action_t action = kind == 1u ? PROGRAMMING_TURBO_TOGGLE_FACE :
        kind == 2u ? PROGRAMMING_TURBO_RATE_FASTER :
        kind == 3u ? PROGRAMMING_TURBO_RATE_SLOWER : PROGRAMMING_TURBO_TOGGLE_STYLE;
    const uint8_t requested_profile = (uint8_t)(encoded >> 16);
    if (requested_profile != profiles_active_index() ||
        !turbo_runtime_get(profiles) ||
        !programming_turbo_edit(profiles, requested_profile, action,
                                (uint8_t)(encoded >> 8)))
        atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_REJECTED,
                              memory_order_release);
    else
        atomic_store_explicit(&edit_result,
            turbo_runtime_save(profiles) ? PROGRAMMING_MODE_RESULT_SAVED :
                                           PROGRAMMING_MODE_RESULT_STORAGE_FAILED,
            memory_order_release);
#else
    (void)encoded;
    atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_REJECTED,
                          memory_order_release);
#endif
    return true;
}

programming_mode_result_t programming_mode_take_result(void)
{
    return (programming_mode_result_t)atomic_exchange_explicit(&edit_result,
        PROGRAMMING_MODE_RESULT_NONE, memory_order_acq_rel);
}
