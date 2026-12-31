#include "input/face_sequence_v5.h"

#include <string.h>
#include "hoja_shared_types.h"
#include "input_shared_types.h"

enum { MAGIC = 0x51534546u, V5 = 5, OLD_BYTES = 152 };
_Static_assert(INPUT_CODE_TP2 == INPUT_CODE_START + 7 && INPUT_CODE_MAX < 64,
               "review protected input codes before extending macro V5");
_Static_assert(MACRO_V5_MODE_SWPRO == CORE_REPORTFORMAT_SWPRO + 1 &&
               MACRO_V5_MODE_XINPUT == CORE_REPORTFORMAT_XINPUT + 1 &&
               MACRO_V5_MODE_SLIPPI == CORE_REPORTFORMAT_SLIPPI + 1 &&
               MACRO_V5_MODE_GAMECUBE == CORE_REPORTFORMAT_GAMECUBE + 1 &&
               MACRO_V5_MODE_N64 == CORE_REPORTFORMAT_N64 + 1 &&
               MACRO_V5_MODE_SNES == CORE_REPORTFORMAT_SNES + 1 &&
               MACRO_V5_MODE_SINPUT == CORE_REPORTFORMAT_SINPUT + 1 &&
               MACRO_V5_MODE_WII_NUNCHUK == CORE_REPORTFORMAT_WII + 1 &&
               MACRO_V5_MODE_WII_SIDEWAYS == MACRO_V5_MODE_WII_NUNCHUK + WII_PROFILE_MAX - 1,
               "review report-format policy before extending macro V5");
#define BIT(code) (UINT64_C(1) << (code))
_Static_assert(WII_CODE_MAX <= 64 && SINPUT_CODE_MAX <= 64 &&
               GAMECUBE_CODE_MAX <= 64, "macro V5 masks need a wider type");

// These are report-format indices, not physical INPUT_CODE_* indices. A
// caller-supplied output policy must never be able to admit system buttons.
static uint64_t protected_outputs(uint8_t mode)
{
    switch (mode) {
        case MACRO_V5_MODE_SWPRO:
            return BIT(SWITCH_CODE_PLUS) | BIT(SWITCH_CODE_MINUS) |
                   BIT(SWITCH_CODE_HOME) | BIT(SWITCH_CODE_CAPTURE);
        case MACRO_V5_MODE_XINPUT:
            return BIT(XINPUT_CODE_START) | BIT(XINPUT_CODE_BACK) |
                   BIT(XINPUT_CODE_GUIDE);
        case MACRO_V5_MODE_SLIPPI:
        case MACRO_V5_MODE_GAMECUBE:
            return BIT(GAMECUBE_CODE_START) | BIT(GAMECUBE_CODE_MINUS) |
                   BIT(GAMECUBE_CODE_HOME) | BIT(GAMECUBE_CODE_CAPTURE);
        case MACRO_V5_MODE_N64:
            return BIT(N64_CODE_START);
        case MACRO_V5_MODE_SNES:
            return BIT(SNES_CODE_START) | BIT(SNES_CODE_SELECT);
        case MACRO_V5_MODE_SINPUT:
            return BIT(SINPUT_CODE_START) | BIT(SINPUT_CODE_SELECT) |
                   BIT(SINPUT_CODE_GUIDE) | BIT(SINPUT_CODE_SHARE) |
                   BIT(SINPUT_CODE_MISC_3) | BIT(SINPUT_CODE_MISC_4) |
                   BIT(SINPUT_CODE_TP_1) | BIT(SINPUT_CODE_TP_2);
        case MACRO_V5_MODE_WII_NUNCHUK:
        case MACRO_V5_MODE_WII_CLASSIC:
        case MACRO_V5_MODE_WII_SIDEWAYS:
            return BIT(WII_CODE_PLUS) | BIT(WII_CODE_MINUS) |
                   BIT(WII_CODE_HOME) | BIT(WII_CODE_CC_PLUS) |
                   BIT(WII_CODE_CC_MINUS) | BIT(WII_CODE_CC_HOME) |
                   BIT(WII_CODE_EXTENSION_TOGGLE) |
                   BIT(WII_CODE_POINTER_RECENTER);
        default:
            return UINT64_MAX;
    }
}

static unsigned mode_output_count(uint8_t mode)
{
    switch (mode) {
        case MACRO_V5_MODE_SWPRO: return SWITCH_CODE_MAX;
        case MACRO_V5_MODE_XINPUT: return XINPUT_CODE_MAX;
        case MACRO_V5_MODE_SLIPPI:
        case MACRO_V5_MODE_GAMECUBE: return GAMECUBE_CODE_MAX;
        case MACRO_V5_MODE_N64: return N64_CODE_MAX;
        case MACRO_V5_MODE_SNES: return SNES_CODE_MAX;
        case MACRO_V5_MODE_SINPUT: return SINPUT_CODE_MAX;
        case MACRO_V5_MODE_WII_NUNCHUK:
        case MACRO_V5_MODE_WII_CLASSIC:
        case MACRO_V5_MODE_WII_SIDEWAYS: return WII_CODE_MAX;
        default: return 0;
    }
}

uint8_t macro_v5_mode_for_report(core_reportformat_t format,
                                 mapper_wii_profile_t wii_profile)
{
    if (format == CORE_REPORTFORMAT_WII)
        return wii_profile < WII_PROFILE_MAX ?
            (uint8_t)(MACRO_V5_MODE_WII_NUNCHUK + wii_profile) : 0;
    switch (format) {
        case CORE_REPORTFORMAT_SWPRO:
        case CORE_REPORTFORMAT_XINPUT:
        case CORE_REPORTFORMAT_SLIPPI:
        case CORE_REPORTFORMAT_GAMECUBE:
        case CORE_REPORTFORMAT_N64:
        case CORE_REPORTFORMAT_SNES:
        case CORE_REPORTFORMAT_SINPUT:
            return (uint8_t)(format + 1);
        default:
            return 0;
    }
}

// The legacy engine is still active for these six report formats. A V5
// assignment in the same profile would otherwise cascade into or mask its
// output. Existing legacy macros retain priority until explicitly removed.
static bool legacy_collision(const face_sequence_s legacy[4],
                             const macro_v5_assignment_s *entry)
{
    if (!legacy[entry->profile].count)
        return false;
    switch (entry->mode) {
        case MACRO_V5_MODE_SWPRO:
        case MACRO_V5_MODE_XINPUT:
        case MACRO_V5_MODE_SLIPPI:
        case MACRO_V5_MODE_GAMECUBE:
        case MACRO_V5_MODE_SNES:
        case MACRO_V5_MODE_SINPUT:
            return true;
        default:
            return false;
    }
}

void macro_v5_default_policy(macro_v5_mode_policy_s *policy)
{
    if (!policy) return;
    memset(policy, 0, sizeof(*policy));
#define DIGITAL(mode, code) (policy->digital[(mode) - 1] |= BIT(code))
#define ANALOG(mode, code) (policy->analog[(mode) - 1] |= BIT(code))
    // Six formats share face/D-pad indices 0..7, as checked in the current
    // production face_automation_policy. Other indices are format-specific.
    const uint8_t common[] = {MACRO_V5_MODE_SWPRO, MACRO_V5_MODE_XINPUT,
        MACRO_V5_MODE_SLIPPI, MACRO_V5_MODE_GAMECUBE,
        MACRO_V5_MODE_SNES, MACRO_V5_MODE_SINPUT};
    for (unsigned i = 0; i < sizeof(common); ++i)
        policy->digital[common[i] - 1] = UINT64_C(0xff);
    const uint8_t sw = MACRO_V5_MODE_SWPRO;
    DIGITAL(sw, SWITCH_CODE_L); DIGITAL(sw, SWITCH_CODE_R);
    DIGITAL(sw, SWITCH_CODE_ZL); DIGITAL(sw, SWITCH_CODE_ZR);
    DIGITAL(sw, SWITCH_CODE_LS); DIGITAL(sw, SWITCH_CODE_RS);
    for (unsigned code = SWITCH_CODE_LX_RIGHT; code <= SWITCH_CODE_RY_DOWN; ++code)
        ANALOG(sw, code);

    const uint8_t xi = MACRO_V5_MODE_XINPUT;
    DIGITAL(xi, XINPUT_CODE_LB); DIGITAL(xi, XINPUT_CODE_RB);
    DIGITAL(xi, XINPUT_CODE_LS); DIGITAL(xi, XINPUT_CODE_RS);
    ANALOG(xi, XINPUT_CODE_LT_ANALOG); ANALOG(xi, XINPUT_CODE_RT_ANALOG);
    for (unsigned code = XINPUT_CODE_LX_RIGHT; code <= XINPUT_CODE_RY_DOWN; ++code)
        ANALOG(xi, code);

    const uint8_t gc_modes[] = {MACRO_V5_MODE_SLIPPI, MACRO_V5_MODE_GAMECUBE};
    for (unsigned i = 0; i < sizeof(gc_modes); ++i) {
        const uint8_t mode = gc_modes[i];
        DIGITAL(mode, GAMECUBE_CODE_Z);
        DIGITAL(mode, GAMECUBE_CODE_L); DIGITAL(mode, GAMECUBE_CODE_R);
        ANALOG(mode, GAMECUBE_CODE_L_ANALOG);
        ANALOG(mode, GAMECUBE_CODE_R_ANALOG);
        for (unsigned code = GAMECUBE_CODE_LX_RIGHT; code <= GAMECUBE_CODE_RY_DOWN; ++code)
            ANALOG(mode, code);
    }

    const uint8_t n64 = MACRO_V5_MODE_N64;
    for (unsigned code = N64_CODE_A; code <= N64_CODE_Z; ++code)
        DIGITAL(n64, code);
    for (unsigned code = N64_CODE_LX_RIGHT; code <= N64_CODE_LY_DOWN; ++code)
        ANALOG(n64, code);
    DIGITAL(MACRO_V5_MODE_SNES, SNES_CODE_L);
    DIGITAL(MACRO_V5_MODE_SNES, SNES_CODE_R);

    const uint8_t si = MACRO_V5_MODE_SINPUT;
    DIGITAL(si, SINPUT_CODE_LB); DIGITAL(si, SINPUT_CODE_RB);
    DIGITAL(si, SINPUT_CODE_LT); DIGITAL(si, SINPUT_CODE_RT);
    DIGITAL(si, SINPUT_CODE_LP_1); DIGITAL(si, SINPUT_CODE_RP_1);
    DIGITAL(si, SINPUT_CODE_LP_2); DIGITAL(si, SINPUT_CODE_RP_2);
    DIGITAL(si, SINPUT_CODE_LS); DIGITAL(si, SINPUT_CODE_RS);
    ANALOG(si, SINPUT_CODE_LT_ANALOG);
    ANALOG(si, SINPUT_CODE_RT_ANALOG);
    for (unsigned code = SINPUT_CODE_LX_RIGHT; code <= SINPUT_CODE_LY_DOWN; ++code)
        ANALOG(si, code);
    for (unsigned code = SINPUT_CODE_RX_RIGHT; code <= SINPUT_CODE_RY_DOWN; ++code)
        ANALOG(si, code);

    const uint8_t wii_modes[] = {MACRO_V5_MODE_WII_NUNCHUK,
        MACRO_V5_MODE_WII_CLASSIC, MACRO_V5_MODE_WII_SIDEWAYS};
    for (unsigned i = 0; i < sizeof(wii_modes); ++i) {
        const uint8_t mode = wii_modes[i];
        for (unsigned code = WII_CODE_A; code <= WII_CODE_RIGHT; ++code)
            DIGITAL(mode, code);
    }
    const uint8_t wn = MACRO_V5_MODE_WII_NUNCHUK;
    DIGITAL(wn, WII_CODE_C); DIGITAL(wn, WII_CODE_Z);
    for (unsigned code = WII_CODE_NUNCHUK_X_RIGHT; code <= WII_CODE_NUNCHUK_Y_DOWN; ++code)
        ANALOG(wn, code);
    const uint8_t wc = MACRO_V5_MODE_WII_CLASSIC;
    for (unsigned code = WII_CODE_CC_A; code <= WII_CODE_CC_ZR; ++code)
        if (code != WII_CODE_CC_L && code != WII_CODE_CC_R)
            DIGITAL(wc, code);
    // The production Classic serializer reads L/R travel from inputs[] and
    // derives the click at the physical threshold.
    ANALOG(wc, WII_CODE_CC_L);
    ANALOG(wc, WII_CODE_CC_R);
    for (unsigned code = WII_CODE_CC_LX_RIGHT; code <= WII_CODE_CC_RY_DOWN; ++code)
        ANALOG(wc, code);
#undef DIGITAL
#undef ANALOG
}

static bool opposing_dpad(uint8_t mode, uint64_t mask)
{
    unsigned up, down, left, right;
    switch (mode) {
        case MACRO_V5_MODE_SWPRO:
        case MACRO_V5_MODE_XINPUT:
        case MACRO_V5_MODE_SLIPPI:
        case MACRO_V5_MODE_GAMECUBE:
        case MACRO_V5_MODE_SNES:
        case MACRO_V5_MODE_SINPUT:
            up = 4; down = 5; left = 6; right = 7; break;
        case MACRO_V5_MODE_N64:
            up = N64_CODE_UP; down = N64_CODE_DOWN;
            left = N64_CODE_LEFT; right = N64_CODE_RIGHT; break;
        case MACRO_V5_MODE_WII_NUNCHUK:
        case MACRO_V5_MODE_WII_CLASSIC:
        case MACRO_V5_MODE_WII_SIDEWAYS:
            if (((mask & BIT(WII_CODE_UP)) && (mask & BIT(WII_CODE_DOWN))) ||
                ((mask & BIT(WII_CODE_LEFT)) && (mask & BIT(WII_CODE_RIGHT))))
                return true;
            up = WII_CODE_CC_UP; down = WII_CODE_CC_DOWN;
            left = WII_CODE_CC_LEFT; right = WII_CODE_CC_RIGHT; break;
        default:
            return true;
    }
    return ((mask & BIT(up)) && (mask & BIT(down))) ||
           ((mask & BIT(left)) && (mask & BIT(right)));
}

static uint16_t read16(const uint8_t *p) { return (uint16_t)p[0] | (uint16_t)p[1] << 8; }
static uint32_t read32(const uint8_t *p) { return (uint32_t)read16(p) | (uint32_t)read16(p + 2) << 16; }
static uint64_t read64(const uint8_t *p) { return (uint64_t)read32(p) | (uint64_t)read32(p + 4) << 32; }
static void write16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void write32(uint8_t *p, uint32_t v) { write16(p, (uint16_t)v); write16(p + 2, (uint16_t)(v >> 16)); }
static void write64(uint8_t *p, uint64_t v) { write32(p, (uint32_t)v); write32(p + 4, (uint32_t)(v >> 32)); }

static bool valid_legacy(const face_sequence_s legacy[4], uint16_t record_version)
{
    if (record_version < 1 || record_version > V5)
        return false;
    for (unsigned i = 0; i < 4; ++i)
        if (!face_sequence_valid(&legacy[i], (uint8_t)i) ||
            legacy[i].reserved > record_version)
            return false;
    return true;
}

static bool valid_assignment(const macro_v5_assignment_s *entry,
                             const macro_v5_mode_policy_s *policy,
                             const macro_v5_mode_policy_s *reviewed)
{
    if (!entry || !policy || !reviewed || entry->profile == 0 ||
        entry->profile >= 4 || entry->mode == 0 ||
        entry->mode > MACRO_V5_MODES ||
        entry->trigger_code >= mode_output_count(entry->mode) ||
        entry->count == 0 || entry->count > FACE_SEQUENCE_MAX_STEPS)
        return false;
    const uint64_t protected = protected_outputs(entry->mode);
    uint64_t digital = policy->digital[entry->mode - 1] &
                       reviewed->digital[entry->mode - 1] & ~protected;
    uint64_t analog = policy->analog[entry->mode - 1] &
                      reviewed->analog[entry->mode - 1] & ~protected;
    if (!(digital & (UINT64_C(1) << entry->trigger_code)))
        return false;
    unsigned total_ms = 0;
    for (unsigned j = 0; j < FACE_SEQUENCE_MAX_STEPS; ++j) {
        const macro_v5_step_s *step = &entry->steps[j];
        if (j >= entry->count) {
            if (step->digital_mask || step->analog_code != 0xff ||
                step->analog_value || step->duration_ms)
                return false;
            continue;
        }
        if (step->duration_ms < 20 || step->duration_ms > 500 ||
            (step->digital_mask & ~digital) ||
            opposing_dpad(entry->mode, step->digital_mask))
            return false;
        if (step->analog_code == 0xff) {
            if (step->analog_value)
                return false;
        } else if (step->analog_code >= mode_output_count(entry->mode) ||
                   (digital & BIT(step->analog_code)) ||
                   !(analog & (UINT64_C(1) << step->analog_code)) ||
                   step->analog_value > 4095)
            return false;
        total_ms += step->duration_ms;
    }
    return total_ms <= FACE_SEQUENCE_MAX_TOTAL_MS;
}

static bool valid(const macro_v5_record_s *record, const macro_v5_mode_policy_s *policy)
{
    if (!record || !policy || record->count > MACRO_V5_ASSIGNMENTS ||
        !valid_legacy(record->legacy, V5))
        return false;
    macro_v5_mode_policy_s reviewed;
    macro_v5_default_policy(&reviewed);
    for (unsigned i = 0; i < record->count; ++i) {
        const macro_v5_assignment_s *entry = &record->entries[i];
        if (!valid_assignment(entry, policy, &reviewed) ||
            legacy_collision(record->legacy, entry))
            return false;
        for (unsigned j = 0; j < i; ++j)
            if (record->entries[j].profile == entry->profile &&
                record->entries[j].mode == entry->mode &&
                record->entries[j].trigger_code == entry->trigger_code)
                return false;
    }
    return true;
}

static void decode_legacy(const uint8_t *p, face_sequence_s legacy[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        face_sequence_s *s = &legacy[i];
        s->trigger_mask = *p++;
        s->count = *p++;
        s->reserved = read16(p); p += 2;
        for (unsigned j = 0; j < FACE_SEQUENCE_MAX_STEPS; ++j) {
            s->steps[j].face_mask = *p++;
            s->steps[j].reserved = *p++;
            s->steps[j].duration_ms = read16(p); p += 2;
        }
    }
}

static void encode_legacy(uint8_t *p, const face_sequence_s legacy[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        const face_sequence_s *s = &legacy[i];
        *p++ = s->trigger_mask;
        *p++ = s->count;
        write16(p, s->reserved); p += 2;
        for (unsigned j = 0; j < FACE_SEQUENCE_MAX_STEPS; ++j) {
            *p++ = s->steps[j].face_mask;
            *p++ = s->steps[j].reserved;
            write16(p, s->steps[j].duration_ms); p += 2;
        }
    }
}

static void decode_assignment(const uint8_t *p, macro_v5_assignment_s *entry)
{
    memset(entry, 0, sizeof(*entry));
    entry->profile = *p++;
    entry->mode = *p++;
    entry->trigger_code = *p++;
    entry->count = *p++;
    for (unsigned j = 0; j < FACE_SEQUENCE_MAX_STEPS; ++j) {
        macro_v5_step_s *step = &entry->steps[j];
        step->digital_mask = read64(p); p += 8;
        step->analog_code = *p++;
        step->analog_value = read16(p); p += 2;
        step->duration_ms = read16(p); p += 2;
    }
}

static bool validate_wire(const uint8_t *bytes, size_t length,
                          const macro_v5_mode_policy_s *policy,
                          face_sequence_s legacy[4], uint8_t *assignment_count)
{
    if (!bytes || !policy || !legacy || !assignment_count || length < OLD_BYTES ||
        read32(bytes) != MAGIC || read16(bytes + 6) != 0)
        return false;
    uint16_t version = read16(bytes + 4);
    if (version < 1 || version > V5 ||
        (version != V5 && length != OLD_BYTES) ||
        (version == V5 && length < MACRO_V5_HEADER_BYTES))
        return false;
    decode_legacy(bytes + 8, legacy);
    if (!valid_legacy(legacy, version))
        return false;
    uint8_t count = 0;
    if (version == V5) {
        count = bytes[OLD_BYTES];
        if (count > MACRO_V5_ASSIGNMENTS || bytes[OLD_BYTES + 1] ||
            bytes[OLD_BYTES + 2] || bytes[OLD_BYTES + 3] ||
            length != MACRO_V5_HEADER_BYTES + (size_t)count * MACRO_V5_ENTRY_BYTES)
            return false;
        macro_v5_mode_policy_s reviewed;
        macro_v5_default_policy(&reviewed);
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t *entry_bytes = bytes + MACRO_V5_HEADER_BYTES +
                (size_t)i * MACRO_V5_ENTRY_BYTES;
            macro_v5_assignment_s entry;
            decode_assignment(entry_bytes, &entry);
            if (!valid_assignment(&entry, policy, &reviewed) ||
                legacy_collision(legacy, &entry))
                return false;
            for (unsigned j = 0; j < i; ++j) {
                const uint8_t *prior = bytes + MACRO_V5_HEADER_BYTES +
                    (size_t)j * MACRO_V5_ENTRY_BYTES;
                if (prior[0] == entry.profile && prior[1] == entry.mode &&
                    prior[2] == entry.trigger_code)
                    return false;
            }
        }
    }
    *assignment_count = count;
    return true;
}

bool macro_v5_read_legacy(const uint8_t *bytes, size_t length,
                          const macro_v5_mode_policy_s *policy,
                          face_sequence_s out[4])
{
    if (!out) return false;
    face_sequence_s legacy[4] = {0};
    uint8_t count = 0;
    if (!validate_wire(bytes, length, policy, legacy, &count))
        return false;
    memcpy(out, legacy, sizeof(legacy));
    return true;
}

bool macro_v5_decode(const uint8_t *bytes, size_t length,
                     const macro_v5_mode_policy_s *policy, macro_v5_record_s *out)
{
    if (!out) return false;
    face_sequence_s legacy[4] = {0};
    uint8_t count = 0;
    if (!validate_wire(bytes, length, policy, legacy, &count))
        return false;
    // The caller owns a stable record buffer. Only touch its output after the
    // full wire image has passed validation, including duplicate assignments.
    memset(out, 0, sizeof(*out));
    memcpy(out->legacy, legacy, sizeof(legacy));
    out->count = count;
    for (unsigned i = 0; i < count; ++i)
        decode_assignment(bytes + MACRO_V5_HEADER_BYTES +
                          (size_t)i * MACRO_V5_ENTRY_BYTES, &out->entries[i]);
    return true;
}

bool macro_v5_encode(const macro_v5_record_s *record,
                     const macro_v5_mode_policy_s *policy,
                     uint8_t *out, size_t capacity, size_t *written)
{
    if (!out || !written || !valid(record, policy))
        return false;
    size_t length = MACRO_V5_HEADER_BYTES + (size_t)record->count * MACRO_V5_ENTRY_BYTES;
    if (capacity < length)
        return false;
    memset(out, 0, length);
    write32(out, MAGIC);
    write16(out + 4, V5);
    encode_legacy(out + 8, record->legacy);
    out[OLD_BYTES] = record->count;
    uint8_t *p = out + MACRO_V5_HEADER_BYTES;
    for (unsigned i = 0; i < record->count; ++i) {
        const macro_v5_assignment_s *entry = &record->entries[i];
        *p++ = entry->profile;
        *p++ = entry->mode;
        *p++ = entry->trigger_code;
        *p++ = entry->count;
        for (unsigned j = 0; j < FACE_SEQUENCE_MAX_STEPS; ++j) {
            const macro_v5_step_s *step = &entry->steps[j];
            write64(p, step->digital_mask); p += 8;
            *p++ = step->analog_code;
            write16(p, step->analog_value); p += 2;
            write16(p, step->duration_ms); p += 2;
        }
    }
    *written = length;
    return true;
}

bool macro_v5_player_configure(macro_v5_player_s *player,
                               const macro_v5_assignment_s *assignment,
                               const macro_v5_mode_policy_s *policy)
{
    if (!player) return false;
    memset(player, 0, sizeof(*player));
    if (!assignment || !policy) return false;
    macro_v5_mode_policy_s reviewed;
    macro_v5_default_policy(&reviewed);
    if (!valid_assignment(assignment, policy, &reviewed)) return false;
    player->assignment = *assignment;
    player->configured = true;
    return true;
}

void macro_v5_player_tick(macro_v5_player_s *player, uint8_t profile,
                          uint8_t mode, bool connected, uint64_t now_us,
                          mapper_input_s *mapped)
{
    if (!player || !mapped || !player->configured) return;
    const macro_v5_assignment_s *entry = &player->assignment;
    if (!connected || profile != entry->profile || mode != entry->mode ||
        (player->connected && now_us < player->last_us)) {
        player->connected = connected;
        player->active = false;
        player->consumed = false;
        player->armed = false;
        player->last_us = now_us;
        return;
    }
    player->connected = true;
    player->last_us = now_us;
    unsigned trigger = entry->trigger_code;
    if (!mapped->presses[trigger]) {
        player->active = false;
        player->consumed = false;
        player->armed = true;
        return;
    }
    for (unsigned code = 0; code < 64; ++code) {
        if (code != trigger && (mapped->presses[code] || mapped->inputs[code])) {
            player->active = false;
            player->consumed = false;
            player->armed = false;
            return;
        }
    }
    if (!player->active && !player->consumed && player->armed) {
        player->started_us = now_us;
        player->active = true;
        player->consumed = true;
        player->armed = false;
    }
    if (!player->consumed) return;

    uint64_t elapsed_ms = (now_us - player->started_us) / 1000u;
    const macro_v5_step_s *current = NULL;
    unsigned end_ms = 0;
    for (unsigned i = 0; i < entry->count; ++i) {
        end_ms += entry->steps[i].duration_ms;
        if (elapsed_ms < end_ms) {
            current = &entry->steps[i];
            break;
        }
    }
    if (!current) player->active = false;
    mapped->presses[trigger] = false;
    mapped->inputs[trigger] = 0;
    if (!current) return;
    for (unsigned code = 0; code < 64; ++code) {
        if (current->digital_mask & (UINT64_C(1) << code)) {
            mapped->presses[code] = true;
            mapped->inputs[code] = 4095;
        }
    }
    if (current->analog_code != 0xff) {
        mapped->inputs[current->analog_code] = current->analog_value;
        mapped->presses[current->analog_code] = current->analog_value != 0;
    }
}

bool macro_v5_bank_configure(macro_v5_bank_s *bank,
                             const macro_v5_record_s *record,
                             const macro_v5_mode_policy_s *policy)
{
    if (!bank || !valid(record, policy)) return false;
    // Validation is complete before touching the destination. Build in place
    // so a report core never needs a whole-bank temporary on its small stack.
    memset(bank, 0, sizeof(*bank));
    bank->count = record->count;
    for (unsigned core = 0; core < 2; ++core) {
        bank->last_profile[core] = 0xff;
        bank->last_mode[core] = 0xff;
        for (unsigned i = 0; i < record->count; ++i) {
            bank->players[core][i].assignment = record->entries[i];
            bank->players[core][i].configured = true;
        }
    }
    return true;
}

void macro_v5_bank_tick(macro_v5_bank_s *bank, uint8_t core,
                        uint8_t profile, uint8_t mode, bool connected,
                        uint64_t now_us, mapper_input_s *mapped)
{
    if (!bank || !mapped || core >= 2) return;
    bool changed = bank->last_profile[core] != profile ||
                   bank->last_mode[core] != mode ||
                   !bank->last_connected[core];
    bank->last_profile[core] = profile;
    bank->last_mode[core] = mode;
    bank->last_connected[core] = connected;
    if (changed || !connected) {
        for (unsigned i = 0; i < bank->count; ++i)
            macro_v5_player_tick(&bank->players[core][i], profile,
                                 mode, false, now_us, mapped);
        return;
    }
    unsigned selected = bank->count;
    for (unsigned i = 0; i < bank->count; ++i) {
        const macro_v5_assignment_s *entry = &bank->players[core][i].assignment;
        if (entry->profile == profile && entry->mode == mode &&
            mapped->presses[entry->trigger_code]) {
            if (selected != bank->count) {
                selected = bank->count; // Competing triggers: cancel all.
                for (unsigned j = 0; j < bank->count; ++j)
                    macro_v5_player_tick(&bank->players[core][j], profile,
                                         mode, false, now_us, mapped);
                return;
            }
            selected = i;
        }
    }
    if (selected < bank->count) {
        macro_v5_player_tick(&bank->players[core][selected], profile,
                             mode, connected, now_us, mapped);
    } else {
        // All triggers are released: stop the previous output and arm each
        // assignment only after this shared neutral report.
        for (unsigned i = 0; i < bank->count; ++i)
            macro_v5_player_tick(&bank->players[core][i], profile,
                                 mode, connected, now_us, mapped);
    }
}
