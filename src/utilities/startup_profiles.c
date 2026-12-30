#include "utilities/startup_profiles.h"

bool startup_profiles_valid(startup_profiles_config_s config)
{
    if (config.magic == STARTUP_PROFILES_MAGIC)
        return (config.enabled & 0xf0u) == 0u;
    if (config.magic != STARTUP_PROFILES_MAGIC_CAPTURE || (config.enabled & 0x80u))
        return false;
    return (config.enabled & STARTUP_PROFILES_CAPTURE_ENABLE) ||
           !(config.enabled & STARTUP_PROFILES_CAPTURE_TARGET_MASK);
}

int startup_profiles_pick(startup_profiles_config_s config, uint8_t directions,
                          bool capture, bool reserved_modifier)
{
    if (!startup_profiles_valid(config) || !capture || reserved_modifier ||
        (directions & 0xf0u) != 0u ||
        (directions & (uint8_t)(directions - 1u)) != 0u ||
        (directions && !(config.enabled & directions)))
        return -1;

    if (!directions)
        return config.magic == STARTUP_PROFILES_MAGIC_CAPTURE &&
               (config.enabled & STARTUP_PROFILES_CAPTURE_ENABLE)
                   ? (config.enabled >> 5) & 3u : -1;

    for (uint8_t direction = 0u; direction < 4u; ++direction)
        if (directions & (1u << direction))
            return (config.targets >> (direction * 2u)) & 3u;
    return -1;
}
