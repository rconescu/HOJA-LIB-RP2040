#include "input/programming_mode.h"

#include <stdatomic.h>
#include <string.h>
#include "input/programming_chord.h"

static programming_chord_s chord;
static atomic_bool config_request;
static atomic_bool active;
static atomic_bool intercept_enabled;

void programming_mode_reset(void)
{
    programming_chord_reset(&chord);
    atomic_store_explicit(&config_request, false, memory_order_release);
    atomic_store_explicit(&active, false, memory_order_release);
    atomic_store_explicit(&intercept_enabled, false, memory_order_release);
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
    }
    if (result.event == PROGRAMMING_CHORD_EXIT || !eligible)
        atomic_store_explicit(&active, false, memory_order_release);
    if (!eligible)
        atomic_store_explicit(&config_request, false, memory_order_release);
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
