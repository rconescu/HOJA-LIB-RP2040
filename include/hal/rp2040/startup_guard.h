#ifndef HOJA_RP2040_STARTUP_GUARD_H
#define HOJA_RP2040_STARTUP_GUARD_H

// Optional GCU-R4K application-only containment. The installed HOJA loader
// already consumes BOOT_REQUEST_UPDATE after a watchdog reboot. Arm it before
// device initialization; a successful initial core setup and completed first
// task pass acknowledge it. This does not certify later transport health.
// No flash sector or bootloader code is changed here.

#include <stdbool.h>
#include "hal/rp2040/boot_layout.h"

typedef struct
{
    bool armed;
} rp2040_startup_guard_s;

static inline void rp2040_startup_guard_arm(rp2040_startup_guard_s *guard)
{
    boot_request_set(BOOT_REQUEST_UPDATE);
    guard->armed = true;
}

static inline void rp2040_startup_guard_ack(rp2040_startup_guard_s *guard)
{
    if (!guard->armed)
        return;

    guard->armed = false;
    // An explicit configuration-beacon request must survive its reboot.
    (void)boot_request_take(BOOT_REQUEST_UPDATE);
}

static inline bool rp2040_startup_guard_feed_allowed(const rp2040_startup_guard_s *guard)
{
    // A scheduler pass with failed core initialization must not keep a
    // structurally valid but unusable image in an endless boot loop.
    return !guard->armed;
}

static inline void rp2040_startup_guard_update(rp2040_startup_guard_s *guard)
{
    // The deliberate updater request must not be cleared by the ordinary
    // reboot path. Call the raw watchdog reboot directly after this.
    guard->armed = false;
    boot_request_set(BOOT_REQUEST_UPDATE);
}

#endif
