#ifndef UTILITIES_POWERON_WAKE_DISPATCH_H
#define UTILITIES_POWERON_WAKE_DISPATCH_H

#include <stdbool.h>
#include <stdint.h>

// Auto can start in a retro mode before selecting its wireless host. Dispatch
// only when the boot selection reaches Switch Bluetooth, once per power cycle.
// The board hook independently checks the enrolled host and battery safety.
static inline bool poweron_wake_dispatch_take(bool *attempted, bool switch_mode,
                                              bool bluetooth, bool pairing, uint16_t flags)
{
    if (!attempted || *attempted || !switch_mode || !bluetooth || pairing || flags)
        return false;

    *attempted = true;
    return true;
}

#endif
