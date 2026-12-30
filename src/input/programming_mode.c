#include "input/programming_mode.h"

#include <stdatomic.h>
#include <string.h>
#include "input/programming_chord.h"
#include "utilities/profiles.h"
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
#include "input/programming_turbo_edit.h"
#endif
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
#include "input/face_sequence_runtime.h"
#include "input/programming_recorder.h"
#endif

static programming_chord_s chord;
static atomic_bool config_request;
static atomic_bool active;
static atomic_bool intercept_enabled;
// A single pending edge is enough for deliberate, human-paced editing. An
// occupied slot rejects another press instead of overwriting an older edit.
static atomic_uint edit_request;
static atomic_uint edit_result;
static atomic_uint visual_state;
static atomic_uint visual_face;
static atomic_uint visual_event;
typedef enum { REMAP_IDLE, REMAP_ARMING, REMAP_WAIT_NEUTRAL,
               REMAP_TARGET } remap_phase_t;
static remap_phase_t remap_phase;
static uint8_t remap_source;
static uint8_t remap_profile;
static uint32_t remap_at_us;
static atomic_uint remap_request;
static uint16_t previous_buttons;
static bool editor_armed;
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
typedef enum { RECORD_IDLE, RECORD_ARMING, RECORD_WAIT_NEUTRAL,
               RECORD_ACTIVE, RECORD_WAIT_RELEASE } record_phase_t;
static record_phase_t record_phase;
static bool record_clear;
static programming_recorder_s recorder;
static uint32_t record_held_at_us;
static uint8_t record_button;
static uint8_t record_modifier;
static uint8_t record_profile;
static face_sequence_s pending_sequence;
static uint8_t pending_sequence_profile;
// 0 empty, 1 input core writing, 2 ready, 3 settings core processing.
static atomic_uint pending_sequence_state;

static void record_cancel(void)
{
    programming_recorder_cancel(&recorder);
    record_phase = RECORD_IDLE;
    record_clear = false;
    atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_READY, memory_order_release);
    atomic_store_explicit(&visual_face, 0xffu, memory_order_release);
}

static bool queue_sequence(const face_sequence_s *sequence, uint8_t profile)
{
    unsigned empty = 0;
    if (!atomic_compare_exchange_strong_explicit(&pending_sequence_state,
            &empty, 1u, memory_order_acq_rel, memory_order_acquire)) {
        atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_REJECTED,
                              memory_order_release);
        atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_REJECTED,
                              memory_order_release);
        return false;
    }
    pending_sequence = *sequence;
    pending_sequence_profile = profile;
    atomic_store_explicit(&pending_sequence_state, 2u, memory_order_release);
    return true;
}

static bool record_buttons(const mapper_input_s *input, uint16_t *mask)
{
    static const unsigned codes[12] = {INPUT_CODE_SOUTH, INPUT_CODE_EAST,
        INPUT_CODE_WEST, INPUT_CODE_NORTH, INPUT_CODE_UP, INPUT_CODE_DOWN,
        INPUT_CODE_LEFT, INPUT_CODE_RIGHT, INPUT_CODE_LB, INPUT_CODE_RB,
        INPUT_CODE_LT, INPUT_CODE_RT};
    *mask = 0;
    for (unsigned i = 0; i < 12; ++i)
        if (input->presses[codes[i]]) *mask |= (uint16_t)(1u << i);
    for (unsigned code = 0; code < INPUT_CODE_MAX; ++code) {
        if (!input->presses[code]) continue;
        bool allowed = false;
        for (unsigned i = 0; i < 12; ++i)
            if (code == codes[i]) allowed = true;
        if (!allowed && code != INPUT_CODE_SHARE) return false;
    }
    return true;
}

static bool record_handle(const mapper_input_s *input, uint32_t now_us,
                          unsigned held_inputs)
{
    if (record_phase == RECORD_IDLE) {
        if (held_inputs != 2u) return false;
        // In programming mode only, Plus + L/R selects that shoulder as a
        // V4 macro trigger. The external boot L/R + Plus recovery chords run
        // before this application input handler and are unaffected.
        if (input->presses[INPUT_CODE_START] &&
            (input->presses[INPUT_CODE_LB] ^ input->presses[INPUT_CODE_RB])) {
            record_clear = false;
            record_button = input->presses[INPUT_CODE_LB] ? INPUT_CODE_LB : INPUT_CODE_RB;
            record_modifier = INPUT_CODE_START;
            record_profile = profiles_active_index();
            record_held_at_us = now_us;
            record_phase = RECORD_ARMING;
            atomic_store_explicit(&visual_face, 0xffu, memory_order_release);
            atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_RECORD_ARM,
                                  memory_order_release);
            return true;
        }
        if (!input->presses[INPUT_CODE_LB] &&
            !input->presses[INPUT_CODE_RB]) return false;
        for (uint8_t button = 0; button < 8u; ++button) {
            if (input->presses[button]) {
                record_clear = input->presses[INPUT_CODE_RB];
                record_button = button;
                record_modifier = record_clear ? INPUT_CODE_RB : INPUT_CODE_LB;
                record_profile = profiles_active_index();
                record_held_at_us = now_us;
                record_phase = RECORD_ARMING;
                atomic_store_explicit(&visual_face,
                    button < 4u ? button : 0xffu, memory_order_release);
                atomic_store_explicit(&visual_state,
                    record_clear ? PROGRAMMING_VISUAL_CLEAR : PROGRAMMING_VISUAL_RECORD_ARM,
                    memory_order_release);
                return true;
            }
        }
        return false;
    }
    if (record_phase == RECORD_ARMING) {
        if (held_inputs != 2u ||
            !input->presses[record_modifier] ||
            !input->presses[record_button]) {
            atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_CANCEL,
                                  memory_order_release);
            record_cancel();
            return true;
        }
        if ((uint32_t)(now_us - record_held_at_us) >= 1000000u) {
            if (record_clear) {
                if (record_profile != 0u) {
                    face_sequence_s empty = {0};
                    (void)queue_sequence(&empty, record_profile);
                } else
                    atomic_store_explicit(&edit_result,
                        PROGRAMMING_MODE_RESULT_REJECTED, memory_order_release);
                if (record_profile == 0u)
                    atomic_store_explicit(&visual_event,
                        PROGRAMMING_VISUAL_EVENT_REJECTED, memory_order_release);
                record_phase = RECORD_WAIT_RELEASE;
            } else
                record_phase = RECORD_WAIT_NEUTRAL;
        }
        return true;
    }
    if (record_phase == RECORD_WAIT_RELEASE) {
        if (!held_inputs) record_cancel();
        return true;
    }
    if (record_phase == RECORD_WAIT_NEUTRAL) {
        if (!held_inputs) {
            if (!programming_recorder_start(&recorder, record_profile,
                                            record_button, now_us)) {
                record_cancel();
                atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_REJECTED,
                                      memory_order_release);
                atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_REJECTED,
                                      memory_order_release);
            } else {
                (void)programming_recorder_sample(&recorder, record_profile,
                                                   0u, now_us, false);
                record_phase = RECORD_ACTIVE;
                atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_RECORDING,
                                      memory_order_release);
            }
        }
        return true;
    }
    if (input->presses[INPUT_CODE_SELECT]) {
        atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_CANCEL,
                              memory_order_release);
        record_cancel(); // Minus cancels without modifying any record.
        return true;
    }
    uint16_t output = 0;
    if (!record_buttons(input, &output) ||
        !programming_recorder_sample(&recorder, record_profile, output, now_us,
                                     input->presses[INPUT_CODE_SHARE])) {
        record_cancel();
        atomic_store_explicit(&edit_result, PROGRAMMING_MODE_RESULT_REJECTED,
                              memory_order_release);
        atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_REJECTED,
                              memory_order_release);
        return true;
    }
    if (!recorder.active) {
        (void)queue_sequence(&recorder.sequence, record_profile);
        record_cancel();
    }
    return true;
}
#endif

static void remap_cancel(void)
{
    remap_phase = REMAP_IDLE;
    atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_READY, memory_order_release);
    atomic_store_explicit(&visual_face, 0xffu, memory_order_release);
}

static bool remap_handle(const mapper_input_s *input, uint32_t now_us,
                         unsigned held_inputs)
{
    if (remap_phase == REMAP_IDLE) {
        if (held_inputs != 2u || !input->presses[INPUT_CODE_SHARE]) return false;
        for (uint8_t source = 0; source <= INPUT_CODE_RB; ++source) {
            if (!input->presses[source]) continue;
            remap_source = source;
            remap_profile = profiles_active_index();
            remap_at_us = now_us;
            remap_phase = REMAP_ARMING;
            atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_REMAP,
                                  memory_order_release);
            atomic_store_explicit(&visual_face,
                source < 4u ? source : 0xffu, memory_order_release);
            return true;
        }
        return false;
    }
    if (remap_phase == REMAP_ARMING) {
        if (held_inputs != 2u || !input->presses[INPUT_CODE_SHARE] ||
            !input->presses[remap_source]) {
            remap_cancel();
            atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_CANCEL,
                                  memory_order_release);
        } else if ((uint32_t)(now_us - remap_at_us) >= 1000000u)
            remap_phase = REMAP_WAIT_NEUTRAL;
        return true;
    }
    if (remap_phase == REMAP_WAIT_NEUTRAL) {
        if (!held_inputs) {
            remap_phase = REMAP_TARGET;
            remap_at_us = now_us;
        }
        return true;
    }
    if ((uint32_t)(now_us - remap_at_us) > 3000000u ||
        input->presses[INPUT_CODE_SELECT]) {
        remap_cancel();
        atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_CANCEL,
                              memory_order_release);
        return true;
    }
    if (!held_inputs) return true;
    if (held_inputs == 1u) {
        for (uint8_t target = 0; target <= INPUT_CODE_RB; ++target) {
            if (!input->presses[target]) continue;
            const unsigned encoded = (unsigned)(remap_source + 1u) |
                ((unsigned)target << 8) | ((unsigned)remap_profile << 16);
            unsigned empty = 0;
            if (!atomic_compare_exchange_strong_explicit(&remap_request,
                    &empty, encoded, memory_order_acq_rel,
                    memory_order_acquire))
                atomic_store_explicit(&visual_event,
                    PROGRAMMING_VISUAL_EVENT_REJECTED, memory_order_release);
            remap_cancel();
            return true;
        }
    }
    remap_cancel();
    atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_REJECTED,
                          memory_order_release);
    return true;
}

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
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
    record_cancel();
    atomic_store_explicit(&pending_sequence_state, 0u, memory_order_release);
#endif
    atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_IDLE, memory_order_release);
    atomic_store_explicit(&visual_face, 0xffu, memory_order_release);
    atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_NONE, memory_order_release);
    remap_phase = REMAP_IDLE;
    atomic_store_explicit(&remap_request, 0u, memory_order_release);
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
        remap_cancel();
        atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_READY, memory_order_release);
        atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_ENTER,
                              memory_order_release);
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
        record_cancel();
#endif
    }
    if (result.event == PROGRAMMING_CHORD_EXIT || !eligible) {
        atomic_store_explicit(&active, false, memory_order_release);
        atomic_store_explicit(&edit_request, 0, memory_order_release);
        editor_armed = false;
        remap_cancel();
        atomic_store_explicit(&remap_request, 0u, memory_order_release);
        if (result.event == PROGRAMMING_CHORD_EXIT)
            atomic_store_explicit(&visual_event, PROGRAMMING_VISUAL_EVENT_EXIT,
                                  memory_order_release);
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
        record_cancel();
        unsigned ready = 2u;
        (void)atomic_compare_exchange_strong_explicit(&pending_sequence_state,
            &ready, 0u, memory_order_acq_rel, memory_order_acquire);
#endif
        atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_IDLE, memory_order_release);
        atomic_store_explicit(&visual_face, 0xffu, memory_order_release);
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
            if (remap_phase != REMAP_IDLE && remap_handle(input, now_us, held_inputs)) {
                previous_buttons = now_buttons;
                memset(input, 0, sizeof(*input));
                return;
            }
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
            if (record_handle(input, now_us, held_inputs)) {
                previous_buttons = now_buttons;
                memset(input, 0, sizeof(*input));
                return;
            }
#endif
            if (remap_handle(input, now_us, held_inputs)) {
                previous_buttons = now_buttons;
                memset(input, 0, sizeof(*input));
                return;
            }
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
            const uint16_t rising = now_buttons & (uint16_t)~previous_buttons;
            if (held_inputs == 1u && rising && !(rising & (rising - 1u)) &&
                now_buttons == rising) {
                unsigned button = 0;
                while (!(rising & (uint16_t)(1u << button))) ++button;
                // Face toggles, Up/Down changes period, Capture changes style.
                unsigned encoded = button < 4u ? (1u | (button << 8)) :
                    button == 4u ? 2u : button == 5u ? 3u : 4u;
                encoded |= (unsigned)profiles_active_index() << 16;
                atomic_store_explicit(&visual_state, PROGRAMMING_VISUAL_TURBO,
                                      memory_order_release);
                atomic_store_explicit(&visual_face,
                    button < 4u ? button : 0xffu, memory_order_release);
                unsigned empty = 0;
                atomic_compare_exchange_strong_explicit(&edit_request, &empty,
                    encoded, memory_order_acq_rel, memory_order_acquire);
            }
#endif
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
    const unsigned remap = atomic_exchange_explicit(&remap_request, 0u,
                                                    memory_order_acq_rel);
    if (remap) {
        programming_mode_result_t status = PROGRAMMING_MODE_RESULT_REJECTED;
        if (atomic_load_explicit(&active, memory_order_acquire) &&
            (uint8_t)(remap >> 16) == profiles_active_index()) {
            const profiles_remap_result_t result = profiles_programming_remap(
                (uint8_t)(remap >> 16), (uint8_t)((remap & 0xffu) - 1u),
                (uint8_t)(remap >> 8));
            status = result == PROFILES_REMAP_SAVED ? PROGRAMMING_MODE_RESULT_SAVED :
                result == PROFILES_REMAP_STORAGE_FAILED ?
                    PROGRAMMING_MODE_RESULT_STORAGE_FAILED : PROGRAMMING_MODE_RESULT_REJECTED;
        }
        atomic_store_explicit(&edit_result, status, memory_order_release);
        atomic_store_explicit(&visual_event,
            status == PROGRAMMING_MODE_RESULT_SAVED ? PROGRAMMING_VISUAL_EVENT_SAVED :
            status == PROGRAMMING_MODE_RESULT_STORAGE_FAILED ?
                PROGRAMMING_VISUAL_EVENT_STORAGE_FAILED : PROGRAMMING_VISUAL_EVENT_REJECTED,
            memory_order_release);
        return true;
    }
    const unsigned encoded = atomic_exchange_explicit(&edit_request, 0,
                                                       memory_order_acq_rel);
    if (!encoded) {
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
        unsigned ready = 2u;
        if (!atomic_compare_exchange_strong_explicit(&pending_sequence_state,
                &ready, 3u, memory_order_acq_rel, memory_order_acquire))
            return false;
        face_sequence_s all[FACE_SEQUENCE_PROFILE_COUNT];
        const uint8_t profile = pending_sequence_profile;
        face_sequence_s staged = pending_sequence;
        programming_mode_result_t result = PROGRAMMING_MODE_RESULT_REJECTED;
        bool mapped_trigger = face_sequence_valid(&staged, profile);
        if (staged.count && mapped_trigger) {
            const uint8_t source = staged.reserved == FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT ?
                (uint8_t)__builtin_ctz((unsigned)staged.trigger_mask) : staged.trigger_mask;
            uint8_t output_bit = 0;
            mapped_trigger = profiles_programming_macro_trigger(profile, source, &output_bit);
            if (mapped_trigger) {
                staged.reserved = output_bit < 4u ? FACE_SEQUENCE_SINGLE_TRIGGER_FORMAT :
                    FACE_SEQUENCE_BUTTON_TRIGGER_FORMAT;
                staged.trigger_mask = output_bit < 4u ? (uint8_t)(1u << output_bit) :
                    output_bit;
            }
        }
        if (atomic_load_explicit(&active, memory_order_acquire) &&
            profile == profiles_active_index() &&
            mapped_trigger && face_sequence_valid(&staged, profile) &&
            face_sequence_runtime_get(all)) {
            all[profile] = staged;
            result = face_sequence_runtime_save(all) ? PROGRAMMING_MODE_RESULT_SAVED :
                                                       PROGRAMMING_MODE_RESULT_STORAGE_FAILED;
        }
        atomic_store_explicit(&pending_sequence_state, 0u, memory_order_release);
        atomic_store_explicit(&edit_result, result, memory_order_release);
        atomic_store_explicit(&visual_event,
            result == PROGRAMMING_MODE_RESULT_SAVED ? PROGRAMMING_VISUAL_EVENT_SAVED :
            result == PROGRAMMING_MODE_RESULT_STORAGE_FAILED ?
                PROGRAMMING_VISUAL_EVENT_STORAGE_FAILED : PROGRAMMING_VISUAL_EVENT_REJECTED,
            memory_order_release);
        return true;
#else
        return false;
#endif
    }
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
    const programming_mode_result_t status = (programming_mode_result_t)
        atomic_load_explicit(&edit_result, memory_order_acquire);
    programming_visual_event_t feedback =
        status == PROGRAMMING_MODE_RESULT_SAVED ? PROGRAMMING_VISUAL_EVENT_SAVED :
        status == PROGRAMMING_MODE_RESULT_STORAGE_FAILED ?
            PROGRAMMING_VISUAL_EVENT_STORAGE_FAILED : PROGRAMMING_VISUAL_EVENT_REJECTED;
    if (status == PROGRAMMING_MODE_RESULT_SAVED &&
        action == PROGRAMMING_TURBO_TOGGLE_FACE && (encoded >> 8 & 0xffu) < 4u)
        feedback = (profiles[requested_profile].face_mask &
                    (1u << ((encoded >> 8) & 0xffu))) ?
            PROGRAMMING_VISUAL_EVENT_TURBO_ENABLED :
            PROGRAMMING_VISUAL_EVENT_TURBO_DISABLED;
    atomic_store_explicit(&visual_event,
                          feedback, memory_order_release);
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

programming_visual_state_t programming_mode_visual_state(uint8_t *face)
{
    if (face)
        *face = (uint8_t)atomic_load_explicit(&visual_face, memory_order_acquire);
    return (programming_visual_state_t)atomic_load_explicit(&visual_state,
                                                             memory_order_acquire);
}

programming_visual_event_t programming_mode_take_visual_event(void)
{
    return (programming_visual_event_t)atomic_exchange_explicit(&visual_event,
        PROGRAMMING_VISUAL_EVENT_NONE, memory_order_acq_rel);
}
