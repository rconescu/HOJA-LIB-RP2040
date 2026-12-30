#ifndef UTILITIES_STARTUP_PROFILES_H
#define UTILITIES_STARTUP_PROFILES_H

#include <stdbool.h>
#include <stdint.h>

// Optional GCU-R4K global-record header bytes. Old records have zero reserved
// bytes and therefore leave startup selection disabled. Directions are ordered
// Up, Right, Down, Left; each enabled direction selects one of four profiles.
// C8 extends the same three bytes: enabled bit 4 activates Capture alone at
// startup (Power is latched by the PMIC); bits 5-6 select its profile. C7
// remains readable for existing optional-source records.
#define STARTUP_PROFILES_MAGIC 0xC7u
#define STARTUP_PROFILES_MAGIC_CAPTURE 0xC8u
#define STARTUP_PROFILES_CAPTURE_ENABLE 0x10u
#define STARTUP_PROFILES_CAPTURE_TARGET_MASK 0x60u
typedef struct {
    uint8_t magic;
    uint8_t enabled;
    uint8_t targets;
} startup_profiles_config_s;

bool startup_profiles_valid(startup_profiles_config_s config);
// Returns -1 unless Capture and exactly one configured D-pad direction are
// held and no reserved boot/sync modifier is present.
int startup_profiles_pick(startup_profiles_config_s config, uint8_t directions,
                          bool capture, bool reserved_modifier);

#endif
