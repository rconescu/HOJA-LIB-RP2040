#include "utilities/startup_profiles.h"

bool startup_profiles_valid(startup_profiles_config_s config)
{
    return config.magic == STARTUP_PROFILES_MAGIC && (config.enabled & 0xf0u) == 0u;
}

int startup_profiles_pick(startup_profiles_config_s config, uint8_t directions,
                          bool capture, bool reserved_modifier)
{
    if (!startup_profiles_valid(config) || !capture || reserved_modifier ||
        directions == 0u || (directions & 0xf0u) != 0u ||
        (directions & (uint8_t)(directions - 1u)) != 0u ||
        !(config.enabled & directions))
        return -1;

    for (uint8_t direction = 0u; direction < 4u; ++direction)
        if (directions & (1u << direction))
            return (config.targets >> (direction * 2u)) & 3u;
    return -1;
}
