#ifndef HOJA_IDLE_POLICY_H
#define HOJA_IDLE_POLICY_H

#include <stdint.h>

// The existing gamepadConfig_s.reserved[11] carries this optional extension.
// All-zero/unknown data keeps the manufacturer's five-minute lighting idle.
// Battery shutdown, ship mode and powered standby do not use this value.
#define IDLE_POLICY_DEFAULT_SECONDS 300u

static inline uint16_t idle_policy_seconds(const uint8_t reserved[11])
{
    if (!reserved || reserved[0] != 'G' || reserved[1] != 'I' ||
        reserved[2] != 'D' || reserved[3] != '1' ||
        reserved[8] || reserved[9] || reserved[10])
        return IDLE_POLICY_DEFAULT_SECONDS;
    uint16_t seconds = (uint16_t)reserved[4] | ((uint16_t)reserved[5] << 8);
    uint16_t check = (uint16_t)reserved[6] | ((uint16_t)reserved[7] << 8);
    if (seconds < 60u || seconds > 600u || seconds % 60u != 0u ||
        check != (uint16_t)(seconds ^ 0xFFFFu))
        return IDLE_POLICY_DEFAULT_SECONDS;
    return seconds;
}

// Expose support through the ordinary settings read without writing flash.
// Preserve any nonblank foreign extension. An unrelated manufacturer save may
// later persist the marker, while the behavior remains five minutes by default.
static inline void idle_policy_bootstrap(uint8_t reserved[11])
{
    if (!reserved) return;
    uint8_t first = reserved[0];
    if (first != 0 && first != 0xFF) return;
    for (unsigned i = 1; i < 11; ++i)
        if (reserved[i] != first) return;
    reserved[0] = 'G'; reserved[1] = 'I'; reserved[2] = 'D'; reserved[3] = '1';
    reserved[4] = 300u & 0xFFu; reserved[5] = 300u >> 8;
    reserved[6] = (300u ^ 0xFFFFu) & 0xFFu;
    reserved[7] = (300u ^ 0xFFFFu) >> 8;
    reserved[8] = 0; reserved[9] = 0; reserved[10] = 0;
}

#endif
