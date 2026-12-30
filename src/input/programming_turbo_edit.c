#include "input/programming_turbo_edit.h"

#include <string.h>

#define PROGRAMMING_DEFAULT_PERIOD_MS 100u
#define PROGRAMMING_DEFAULT_DUTY_PERCENT 50u
#define PROGRAMMING_PERIOD_STEP_MS 20u

bool programming_turbo_edit(turbo_profile_s profiles[TURBO_PROFILE_COUNT],
    uint8_t profile, programming_turbo_action_t action, uint8_t face)
{
    if (!profiles || profile == 0u || profile >= TURBO_PROFILE_COUNT)
        return false;
    for (uint8_t i = 0; i < TURBO_PROFILE_COUNT; ++i)
        if (!turbo_profile_valid(&profiles[i], i))
            return false; // Never save over an unsupported or damaged record.

    turbo_profile_s next = profiles[profile];
    switch (action) {
    case PROGRAMMING_TURBO_TOGGLE_FACE:
        if (face >= 4u) return false;
        next.face_mask ^= (uint8_t)(1u << face);
        if (next.face_mask & TURBO_FACE_MASK) {
            if (!next.period_ms) next.period_ms = PROGRAMMING_DEFAULT_PERIOD_MS;
            if (!next.duty_percent) next.duty_percent = PROGRAMMING_DEFAULT_DUTY_PERCENT;
        } else {
            next = (turbo_profile_s){0};
        }
        break;
    case PROGRAMMING_TURBO_RATE_FASTER:
        if (!(next.face_mask & TURBO_FACE_MASK) || next.period_ms <= 40u)
            return false;
        next.period_ms = next.period_ms - PROGRAMMING_PERIOD_STEP_MS < 40u ?
            40u : (uint16_t)(next.period_ms - PROGRAMMING_PERIOD_STEP_MS);
        break;
    case PROGRAMMING_TURBO_RATE_SLOWER:
        if (!(next.face_mask & TURBO_FACE_MASK) || next.period_ms >= 250u)
            return false;
        next.period_ms = next.period_ms + PROGRAMMING_PERIOD_STEP_MS > 250u ?
            250u : (uint16_t)(next.period_ms + PROGRAMMING_PERIOD_STEP_MS);
        break;
    case PROGRAMMING_TURBO_TOGGLE_STYLE:
        if (!(next.face_mask & TURBO_FACE_MASK)) return false;
        next.face_mask ^= TURBO_TOGGLE_MODE;
        break;
    case PROGRAMMING_TURBO_CLEAR:
        next = (turbo_profile_s){0};
        break;
    default:
        return false;
    }
    if (!turbo_profile_valid(&next, profile) ||
        memcmp(&next, &profiles[profile], sizeof(next)) == 0)
        return false;
    profiles[profile] = next;
    return true;
}
