#ifndef UTILITIES_STARTUP_PROFILES_H
#define UTILITIES_STARTUP_PROFILES_H

#include <stdbool.h>
#include <stdint.h>

// Optional GCU-R4K global-record header bytes. Old records have zero reserved
// bytes and therefore leave startup selection disabled. Directions are ordered
// Up, Right, Down, Left; each enabled direction selects one of four profiles.
#define STARTUP_PROFILES_MAGIC 0xC7u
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
