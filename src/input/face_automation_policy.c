#include "input/face_automation_policy.h"

#include "input_shared_types.h"

// Optional automation uses the common mapped face/D-pad slots 0-7. Wii and
// N64 assign different meanings to the face slots, so leave them untouched.
bool face_automation_supported(core_reportformat_t format)
{
    _Static_assert(SWITCH_CODE_A == 0 && SWITCH_CODE_Y == 3 &&
                   GAMECUBE_CODE_A == 0 && GAMECUBE_CODE_Y == 3 &&
                   SNES_CODE_A == 0 && SNES_CODE_Y == 3 &&
                   XINPUT_CODE_A == 0 && XINPUT_CODE_Y == 3 &&
                   SINPUT_CODE_SOUTH == 0 && SINPUT_CODE_NORTH == 3,
                   "face automation output layout changed");
    _Static_assert(SWITCH_CODE_UP == 4 && SWITCH_CODE_RIGHT == 7 &&
                   GAMECUBE_CODE_UP == 4 && GAMECUBE_CODE_RIGHT == 7 &&
                   SNES_CODE_UP == 4 && SNES_CODE_RIGHT == 7 &&
                   XINPUT_CODE_UP == 4 && XINPUT_CODE_RIGHT == 7 &&
                   SINPUT_CODE_UP == 4 && SINPUT_CODE_RIGHT == 7,
                   "D-pad automation output layout changed");
    switch (format) {
        case CORE_REPORTFORMAT_SWPRO:
        case CORE_REPORTFORMAT_GAMECUBE:
        case CORE_REPORTFORMAT_SLIPPI:
        case CORE_REPORTFORMAT_SNES:
        case CORE_REPORTFORMAT_XINPUT:
        case CORE_REPORTFORMAT_SINPUT:
            return true;
        default:
            return false;
    }
}
