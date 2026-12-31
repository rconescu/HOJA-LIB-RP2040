#ifndef INPUT_FACE_SEQUENCE_V5_H
#define INPUT_FACE_SEQUENCE_V5_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hoja_shared_types.h"
#include "input/face_sequence.h"

// V5 storage and playback primitives. The opt-in production runtime plays
// validated records loaded at startup. A separate B5/V5 transaction commits
// records, but activation still requires a normal reboot and private recovery
// migration remains a separate release gate.
// Modes are explicit so common input-code indices cannot be assumed to have
// the same meaning on Switch, Wii, N64 and other transports.
enum { MACRO_V5_MODE_SWPRO = 1, MACRO_V5_MODE_XINPUT,
       MACRO_V5_MODE_SLIPPI, MACRO_V5_MODE_GAMECUBE,
       MACRO_V5_MODE_N64, MACRO_V5_MODE_SNES,
       MACRO_V5_MODE_SINPUT, MACRO_V5_MODE_WII_NUNCHUK,
       MACRO_V5_MODE_WII_CLASSIC, MACRO_V5_MODE_WII_SIDEWAYS,
       MACRO_V5_MODES = MACRO_V5_MODE_WII_SIDEWAYS,
       MACRO_V5_ASSIGNMENTS = 8,
       MACRO_V5_STEP_BYTES = 13, MACRO_V5_ENTRY_BYTES = 4 + 8 * MACRO_V5_STEP_BYTES,
       MACRO_V5_HEADER_BYTES = 8 + 4 * 36 + 4,
       MACRO_V5_MAX_BYTES = MACRO_V5_HEADER_BYTES +
                            MACRO_V5_ASSIGNMENTS * MACRO_V5_ENTRY_BYTES };

typedef struct {
    uint64_t digital_mask;
    uint8_t analog_code; // 0xff means no analog output.
    uint16_t analog_value; // 0 when analog_code is absent; otherwise 0..4095.
    uint16_t duration_ms;
} macro_v5_step_s;

typedef struct {
    uint8_t profile;
    uint8_t mode; // Explicit mode above, including each Wii extension layout.
    uint8_t trigger_code;
    uint8_t count;
    macro_v5_step_s steps[FACE_SEQUENCE_MAX_STEPS];
} macro_v5_assignment_s;

typedef struct {
    face_sequence_s legacy[4]; // The exact V1..V4 profile payloads.
    uint8_t count;
    macro_v5_assignment_s entries[MACRO_V5_ASSIGNMENTS];
} macro_v5_record_s;

typedef struct {
    uint64_t digital[MACRO_V5_MODES];
    uint64_t analog[MACRO_V5_MODES];
} macro_v5_mode_policy_s;

// Conservative output set derived from the production mode code spaces.
// Callers may further restrict it but must not widen it for device use.
void macro_v5_default_policy(macro_v5_mode_policy_s *policy);
// Returns zero for an unsupported report format or Wii layout.
uint8_t macro_v5_mode_for_report(core_reportformat_t format,
                                 mapper_wii_profile_t wii_profile);

typedef struct {
    macro_v5_assignment_s assignment;
    uint64_t started_us;
    uint64_t last_us;
    bool configured;
    bool connected;
    bool active;
    bool consumed;
    bool armed;
} macro_v5_player_s;

typedef struct {
    macro_v5_player_s players[2][MACRO_V5_ASSIGNMENTS];
    uint8_t count;
    uint8_t last_profile[2];
    uint8_t last_mode[2];
    bool last_connected[2];
} macro_v5_bank_s;

// Decode an existing V1..V4 record into SRAM or a V5 payload.
// The caller supplies separately reviewed, transport-specific output masks.
// No function writes flash, activates a macro, or changes a device setting.
bool macro_v5_decode(const uint8_t *bytes, size_t length,
                     const macro_v5_mode_policy_s *policy, macro_v5_record_s *out);
// Validate the entire record while returning only the legacy V1..V4 prefix.
// A V4 runtime may read this prefix but must not overwrite a V5 record.
bool macro_v5_read_legacy(const uint8_t *bytes, size_t length,
                          const macro_v5_mode_policy_s *policy,
                          face_sequence_s out[4]);
bool macro_v5_encode(const macro_v5_record_s *record,
                     const macro_v5_mode_policy_s *policy,
                     uint8_t *out, size_t capacity, size_t *written);

// Playback boundary. Configure once with a validated transport
// policy, then tick with mapped logical outputs. No report or flash I/O.
bool macro_v5_player_configure(macro_v5_player_s *player,
                               const macro_v5_assignment_s *assignment,
                               const macro_v5_mode_policy_s *policy);
void macro_v5_player_tick(macro_v5_player_s *player, uint8_t profile,
                          uint8_t mode, bool connected, uint64_t now_us,
                          mapper_input_s *mapped);
bool macro_v5_bank_configure(macro_v5_bank_s *bank,
                             const macro_v5_record_s *record,
                             const macro_v5_mode_policy_s *policy);
void macro_v5_bank_tick(macro_v5_bank_s *bank, uint8_t core,
                        uint8_t profile, uint8_t mode, bool connected,
                        uint64_t now_us, mapper_input_s *mapped);

#endif
