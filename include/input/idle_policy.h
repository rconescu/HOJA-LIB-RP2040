#ifndef HOJA_IDLE_POLICY_H
#define HOJA_IDLE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

// The existing gamepadConfig_s.reserved[11] carries this optional extension.
// GID1 is lighting only. GID2 retains that timer and adds an opt-in timeout
// for an unpaired/disconnected controller on battery power. Unknown data
// keeps manufacturer lighting timing and disables the optional shutdown.
// Low-voltage protection, manual ship mode and powered standby are separate.
#define IDLE_POLICY_DEFAULT_SECONDS 300u

static inline bool idle_policy_marker(const uint8_t reserved[11])
{
    return reserved && reserved[0] == 'G' && reserved[1] == 'I' &&
        reserved[2] == 'D' && (reserved[3] == '1' || reserved[3] == '2');
}

static inline uint16_t idle_policy_disconnected_shutdown_seconds(const uint8_t reserved[11])
{
    if (!idle_policy_marker(reserved) || reserved[3] != '2' || reserved[10] ||
        reserved[9] != (uint8_t)(reserved[8] ^ 0xffu))
        return 0;
    uint8_t minutes = reserved[8];
    return minutes == 5u || minutes == 10u || minutes == 20u || minutes == 30u ?
        (uint16_t)minutes * 60u : 0;
}

static inline uint16_t idle_policy_seconds(const uint8_t reserved[11])
{
    if (!idle_policy_marker(reserved) ||
        (reserved[3] == '1' && (reserved[8] || reserved[9] || reserved[10])) ||
        (reserved[3] == '2' && reserved[10]))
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
