#include "board_config.h"

// The config app over Bluetooth LE (see ble_config.h). The app speaks the same 64-byte packets as
// over WebUSB, wrapped in [type][payload] frames on two characteristics: one the app writes, one
// the gamepad notifies.
#if defined(HOJA_TRANSPORT_BT_DRIVER) && HOJA_BT_USES_FLOSS
#include "hal/rp2040/ble_config.h"

#include <stdio.h>
#include <string.h>

#include "floss/floss.h"

#include "hal/sys_hal.h"
#include "hal/rp2040/boot_update.h"
#include "input/hover.h"
#include "input/mapper.h"
#include "input_shared_types.h"
#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
#include "input/programming_mode.h"
#endif
#include "usb/webusb.h"
#include "devices/battery.h"
#include "devices/fuelgauge.h"
#include "utilities/crc32.h"
#include "utilities/static_config.h"
#include "utilities/settings.h"
#include "hoja.h"
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
#include "secure_ble/passkey_input.h"
#include "secure_ble/secure_channel.h"
#include "secure_ble/hci_nonce.h"
#define BLE_SECURE_STATUS_LEN (GCU_SECURE_FRAME_HEADER + 3u)
#define BLE_SECURE_IDENTITY_LEN (GCU_SECURE_FRAME_HEADER + 6u)
#define BLE_SECURE_CONFIG_CHUNK_LEN 32u
#define BLE_SECURE_CONFIG_REPLY_HEADER (GCU_SECURE_FRAME_HEADER + 10u)
#endif

// Plus + Minus opens the beacon for this long: time to open the app, pick the gamepad in the
// browser's list and connect (a wired mode first brings the radio up)
#define BLE_CFG_BEACON_US   30000000u
#define BLE_CFG_ADV_FAST    0x00A0u // 100 ms
#define BLE_CFG_ADV_SLOW    0x0190u // 250 ms, beside a link that fills the air
// The code: six presses, three face buttons and three d-pad directions, within this long
#define BLE_CFG_CODE_LEN    6u
#define BLE_CFG_CODE_US     30000000u
// Browsers allowed before, oldest first (one value in the pairing store)
#define BLE_CFG_TOKEN_LEN   16u
#define BLE_CFG_TOKENS      4u
#define BLE_CFG_STORE_KEY   0x8001u
#define BLE_CFG_RX_LEN      8u
#define BLE_CFG_PACKET_LEN  64u // A WebUSB packet
#define BLE_CFG_FRAME_MAX   (1u + BLE_CFG_PACKET_LEN)
// Replies waiting for room on the link, sent from the task: a whole config block read (the input
// block is 64 chunks and an end) and a few more. The task never waits on the link.
#define BLE_CFG_OUT_LEN     80u
// ATT: a write or notification carries the MTU less its 3-byte header; 23 until both sides agree more
#define BLE_CFG_ATT_HEADER_LEN  3u
#define BLE_CFG_ATT_MTU_DEFAULT 23u
#define BLE_CFG_ATT_MTU_MAX     247u // What the app's update data asks for
// The app's frames: update data comes in as large as one write at the largest MTU
#define BLE_CFG_WRITE_MAX   (BLE_CFG_ATT_MTU_MAX - BLE_CFG_ATT_HEADER_LEN)
#define BLE_CFG_UPDATE_OFFSET_LEN  4u  // [stream offset u32] ahead of the data
#define BLE_CFG_UPDATE_DATA_HEADER (1u + BLE_CFG_UPDATE_OFFSET_LEN) // [type][offset u32]
#define BLE_CFG_UPDATE_PART_LEN    18u // [destination][encoding][staged size, CRC, image size, CRC: u32]
#define BLE_CFG_UPDATE_INFO_LEN    32u
#define BLE_CFG_UPDATE_INFO_VERSION 1u
#define BLE_CFG_UPDATE_INFO_SUPPORTED  0x01u // UPDATE_INFO flags
#define BLE_CFG_UPDATE_INFO_BATTERY_OK 0x02u
#define BLE_CFG_UPDATE_STATE_LEN   (1u + 4u) // [status][bytes written u32]
// While an update arrives, its acknowledgement is repeated this often: a lost one (the notify was
// refused beside the incoming data) costs this long, not the update
#define BLE_CFG_UPDATE_REACK_US    500000u
// An app that hasn't written for this long (it pings every 2 s) is gone
#define BLE_CFG_QUIET_US     5000000u
// The app's LE link while a game link shares the radio: an exchange every 30 to 50 ms, plenty for the
// app. Measured on a GCU 2 with a Switch 2: at FLOSS's default 7.5 to 15 ms the game's reports fell
// from 125 to 50 a second after an app reconnect, and stayed at 125 with this pace.
#define BLE_CFG_GAME_INTERVAL_MIN_US 30000u
#define BLE_CFG_GAME_INTERVAL_MAX_US 50000u
#define BLE_CFG_LE_INTERVAL_UNIT_US  1250u

typedef enum
{
    BLE_CFG_TO_PAD_AUTH = 0x01,          // [token 16]
    BLE_CFG_TO_PAD_PAIR = 0x02,          // Ask for a code
    BLE_CFG_TO_PAD_DATA = 0x03,          // [WebUSB packet]
    BLE_CFG_TO_PAD_BYE = 0x04,           // The app is done: the gamepad closes the link
    BLE_CFG_TO_PAD_PING = 0x05,          // The app is still there (every 2 s while connected)
    BLE_CFG_TO_PAD_UPDATE_INFO = 0x06,   // Asks for UPDATE_INFO
    BLE_CFG_TO_PAD_UPDATE_BEGIN = 0x07,  // [part count][parts, BLE_CFG_UPDATE_PART_LEN each]
    BLE_CFG_TO_PAD_UPDATE_DATA = 0x08,   // [stream offset u32][data]: in order, within the window
    BLE_CFG_TO_PAD_UPDATE_FINISH = 0x09, // All written: check it, stage it, restart
    BLE_CFG_TO_APP_AUTH = 0x81,          // [0 allowed, 1 refused]
    BLE_CFG_TO_APP_CODE = 0x82,          // [six letters: A B X Y as printed, U D L R for the d-pad]
    // [presses entered][0 entering, 1 wrong (a new code follows), 2 timed out]
    BLE_CFG_TO_APP_CODE_STATE = 0x83,
    BLE_CFG_TO_APP_PAIRED = 0x84,        // [token 16]: allowed from now on
    BLE_CFG_TO_APP_DATA = 0x85,          // [WebUSB packet]
    BLE_CFG_TO_APP_INPUT = 0x86,         // [live input report]
    // [interval, latency, ATT MTU, LL tx octets: u16 LE][tx PHY][rx PHY]
    BLE_CFG_TO_APP_LINK = 0x87,
    // [version][flags: 1 supported, 2 battery ok][battery %, 0xFF unknown][0][app offset, radio offset,
    //  radio size, stage header offset, firmware end, radio header CRC32: u32 LE][window, data max: u16 LE]
    BLE_CFG_TO_APP_UPDATE_INFO = 0x88,
    BLE_CFG_TO_APP_UPDATE_STATE = 0x89,  // [boot_update_status_t][bytes written u32 LE]
} ble_cfg_frame_t;

typedef enum
{
    BLE_CFG_CODE_STATE_ENTERING = 0,
    BLE_CFG_CODE_STATE_WRONG,
    BLE_CFG_CODE_STATE_TIMEOUT,
} ble_cfg_code_state_t;

// b4c1f0a0-3e6d-4c5a-9f2e-6d1a7c8b9e10 (service), ...9e11 (app writes), ...9e12 (gamepad notifies);
// little-endian, as on the wire
static const uint8_t _ble_cfg_uuid[16] = {0x10, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                          0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static const uint8_t _ble_cfg_rx_uuid[16] = {0x11, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                             0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static const uint8_t _ble_cfg_tx_uuid[16] = {0x12, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                             0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};

// The buttons a code is made of, with the letters the app shows (face buttons as printed)
static const int8_t _ble_cfg_face[4] = {INPUT_CODE_SOUTH, INPUT_CODE_EAST, INPUT_CODE_WEST, INPUT_CODE_NORTH};
static const int8_t _ble_cfg_dpad[4] = {INPUT_CODE_UP, INPUT_CODE_DOWN, INPUT_CODE_LEFT, INPUT_CODE_RIGHT};
static const char _ble_cfg_dpad_letter[4] = {'U', 'D', 'L', 'R'};

typedef struct
{
    uint8_t len;
    uint8_t data[64];
    webusb_session_s session;
} ble_cfg_rx_s;

static const char *_ble_cfg_name = "HOJA";
static bool _ble_cfg_slow = false;
static uint64_t _ble_cfg_beacon_until = 0; // 0: no beacon
static bool _ble_cfg_beacon_pending = false; // Plus + Minus asked for it while a link was open
static bool _ble_cfg_close = false;          // Close the app's link (from the task, after the write's answer)
static volatile uint64_t _ble_cfg_heard_us = 0; // When the app last wrote anything
static bool _ble_cfg_chord = false;        // Plus + Minus were down at the last look

static uint16_t _ble_cfg_conn = 0xFFFFu;   // The app's LE link
static bool _ble_cfg_allowed = false;
static const webusb_sink_s *_ble_cfg_prev_sink = NULL;
static webusb_session_s _ble_cfg_session;

static bool _ble_cfg_code_wanted = false; // The app asked for a code (sent from the task)
static bool _ble_cfg_entering = false;
static uint64_t _ble_cfg_code_until = 0;
static int8_t _ble_cfg_code[BLE_CFG_CODE_LEN];
static char _ble_cfg_code_letter[BLE_CFG_CODE_LEN];
static uint8_t _ble_cfg_code_pos = 0;
static uint8_t _ble_cfg_held = 0; // Code buttons down at the last look (bit per _face, then _dpad)

static ble_cfg_rx_s _ble_cfg_rx[BLE_CFG_RX_LEN];
static uint8_t _ble_cfg_rx_head = 0;
static uint8_t _ble_cfg_rx_tail = 0;

typedef struct
{
    uint8_t type;
    uint8_t len;
    uint8_t data[BLE_CFG_PACKET_LEN];
} ble_cfg_out_s;

static ble_cfg_out_s _ble_cfg_out[BLE_CFG_OUT_LEN];
static uint8_t _ble_cfg_out_head = 0;
static uint8_t _ble_cfg_out_tail = 0;

static bool _ble_cfg_reopen = false; // Open the beacon once the radio is back (ble_config_setup)
static bool _ble_cfg_game = false;   // A game link shares the radio: the app's link at the game pace

static bool _ble_cfg_update_receiving = false; // BEGIN accepted, FINISH not yet answered
static bool _ble_cfg_update_finish = false;    // FINISH arrived (answered from the task: it writes flash)
// Answers sent from the task until they go out: right after connecting the app's block reads fill the
// notifications, and an answer must not be lost
static bool _ble_cfg_update_info_wanted = false;
static bool _ble_cfg_update_result_pending = false; // FINISH's result, to send
static boot_update_status_t _ble_cfg_update_result;
static uint32_t _ble_cfg_update_acked = 0;
static uint64_t _ble_cfg_update_acked_us = 0;

static floss_gatt_cccd_t _ble_cfg_tx_cccd;
static uint16_t _ble_cfg_tx_handle = 0;

#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
#define BLE_SECURE_BEACON_US 30000000u
#define BLE_SECURE_HOLD_US 2000000u
#define BLE_SECURE_MODE_US 120000000u
#define BLE_SECURE_REJECT_RETRY_US 1000000u
#define BLE_SECURE_COMMAND_TIMEOUT_US 5000000u
#define BLE_SECURE_REPLY_MAX (GCU_SECURE_FRAME_HEADER + 2u + GCU_SECURE_WEBUSB_MAX)
// A distinct service; legacy HHL handles and packets remain unchanged.
static const uint8_t _secure_uuid[16] = {0x20, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                        0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static const uint8_t _secure_nonce_uuid[16] = {0x21, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                              0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static const uint8_t _secure_rx_uuid[16] = {0x22, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                           0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static const uint8_t _secure_reply_uuid[16] = {0x23, 0x9E, 0x8B, 0x7C, 0x1A, 0x6D, 0x2E, 0x9F,
                                              0x5A, 0x4C, 0x6D, 0x3E, 0xA0, 0xF0, 0xC1, 0xB4};
static uint16_t _secure_base_handle;
static bool _secure_mode;
static bool _secure_close;
static uint64_t _secure_hold_since;
static uint64_t _secure_mode_since;
static uint64_t _secure_link_epoch;
static uint16_t _secure_conn = 0xFFFFu;
static bool _secure_bond_confirmed;
// Do not let a secure-mode link fall through to the HHL write handler while
// its asynchronous disconnect is still pending.
static uint16_t _secure_retiring_conn = 0xFFFFu;
// FLOSS has two LE slots. Keep the unwanted second link until its disconnect
// event so a temporarily full HCI command queue cannot strand it indefinitely.
static uint16_t _secure_rejected_conn = 0xFFFFu;
static uint64_t _secure_reject_last_us;
static gcu_secure_channel_t _secure_channel;
static gcu_hci_nonce_t _secure_nonce;
static gcu_passkey_input_t _secure_passkey;
static floss_smp_config_t _secure_previous_smp;
static floss_smp_config_t _secure_active_smp;
static bool _secure_smp_saved;
static uint8_t _secure_reply[BLE_SECURE_REPLY_MAX];
static uint8_t _secure_reply_len;
static uint32_t _secure_reply_sequence;
static bool _secure_reply_pending;
static webusb_session_s _secure_webusb_session;
static uint8_t _secure_command[GCU_SECURE_WEBUSB_MAX];
static uint8_t _secure_command_len;
static bool _secure_command_queued;
static bool _secure_command_waiting;
static bool _secure_webusb_fenced;
static uint64_t _secure_command_started_us;
static const webusb_sink_s _secure_webusb_sink;

static bool _secure_sink_send_session(webusb_session_s session,
                                      const uint8_t *data, uint16_t size)
{
    if (session.sink != &_secure_webusb_sink ||
        session.generation != _secure_webusb_session.generation ||
        !_secure_reply_pending || !_secure_command_waiting || _secure_reply_len ||
        !webusb_session_current(_secure_webusb_session) || !data ||
        size == 0u || size > GCU_SECURE_WEBUSB_MAX)
        return false;
    _secure_reply[GCU_SECURE_FRAME_HEADER] = 0u;
    _secure_reply[GCU_SECURE_FRAME_HEADER + 1u] = (uint8_t)size;
    memcpy(&_secure_reply[GCU_SECURE_FRAME_HEADER + 2u], data, size);
    _secure_reply_len = (uint8_t)(GCU_SECURE_FRAME_HEADER + 2u + size);
    _secure_command_waiting = false;
    return true;
}

static bool _secure_sink_ready(int timeout_ms)
{
    (void)timeout_ms;
    return webusb_session_current(_secure_webusb_session);
}

static const webusb_sink_s _secure_webusb_sink = {
    .send_session = _secure_sink_send_session,
    .send_input = NULL, // Settings replies only; never stream gameplay input.
    .ready = _secure_sink_ready,
};

static void _secure_release_sink(void)
{
    if (webusb_set_sink_if_session(_secure_webusb_session, NULL))
        webusb_stream_stop();
    _secure_webusb_session = (webusb_session_s){0};
}

static void _secure_command_fail(uint8_t status)
{
    _secure_reply[GCU_SECURE_FRAME_HEADER] = status;
    _secure_reply[GCU_SECURE_FRAME_HEADER + 1u] = 0u;
    _secure_reply_len = GCU_SECURE_FRAME_HEADER + 2u;
    _secure_command_queued = false;
    _secure_command_waiting = false;
    if (status == 2u)
        _secure_webusb_fenced = true; // A late old reply must never fill a new command slot.
}

static bool _secure_webusb_allowed(const uint8_t *packet, size_t size)
{
    if (!packet || size < 3u || size > GCU_SECURE_WEBUSB_MAX)
        return false;
    switch (packet[0])
    {
#if defined(HOJA_GCU_R4K_HOST_CONFIG) && HOJA_GCU_R4K_HOST_CONFIG
    // Host metadata only. The existing B1 handler has no write operation;
    // ordinary HHL writes never enter this separate service.
    case 0xB1u: return size == 3u && packet[1] == 1u;
#endif
#if defined(HOJA_GCU_R4K_HOST_CONTROL) && HOJA_GCU_R4K_HOST_CONTROL && \
    defined(HOJA_GCU_R4K_HOST_CONFIG) && HOJA_GCU_R4K_HOST_CONFIG
    case 0xB2u:
        // The old USB command also accepts unguarded experimental edits.
        // This authenticated route requires the saved host address for every
        // slot edit; only selecting automatic mode has no slot to guard.
        if (size < 4u || packet[1] != 1u)
            return false;
        switch (packet[2])
        {
        case 1u: return (packet[3] == 0xffu && size == 4u) ||
                        (packet[3] < 4u && size == 10u);
        case 2u: return packet[3] < 4u && size == 12u &&
                        (packet[4] == 1u || packet[4] == 2u) &&
                        (packet[5] == 0u || packet[5] == packet[4]);
        case 3u: return packet[3] < 4u && size == 11u && packet[4] < 4u;
        case 4u: return packet[3] < 4u && size == 10u;
        case 5u: return packet[3] < 4u && size == 11u && packet[4] < 4u;
        default: return false;
        }
#endif
#if defined(HOJA_GCU_R4K_TURBO) && HOJA_GCU_R4K_TURBO
    case 0xB3u:
        return packet[1] == 1u &&
            ((size == 3u && (packet[2] == 0u || packet[2] == 2u)) ||
             (size == 8u && packet[2] == 1u));
#endif
#if defined(HOJA_GCU_R4K_RGB_RULES) && HOJA_GCU_R4K_RGB_RULES
    case 0xB4u: return true;
#endif
#if defined(HOJA_GCU_R4K_FACE_SEQUENCE) && HOJA_GCU_R4K_FACE_SEQUENCE
    case 0xB5u: return true;
#endif
#if defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
    // Reuse the manufacturer INFO reply for a fresh active-profile index.
    // Admit only index zero and the read-only operation, never SWITCH/RENAME/COPY.
    case WEBUSB_ID_PROFILE:
        return size == 3u && packet[1] == 0u && packet[2] == 0u;
    case 0xB6u:
        return size == 4u && packet[1] == 1u && packet[2] < 4u;
#endif
#if defined(HOJA_GCU_R4K_STARTUP_PROFILES) && HOJA_GCU_R4K_STARTUP_PROFILES
    case WEBUSB_ID_GCU_STARTUP_PROFILES:
        return packet[1] == 1u && ((size == 3u && packet[2] == 0u) ||
                                   (size == 7u && packet[2] == 1u &&
                                    (packet[3] & 0xf0u) == 0u &&
                                    (packet[5] & 0xf0u) == 0u));
#endif
#if defined(HOJA_GCU_R4K_PROFILE_RESTORE) && HOJA_GCU_R4K_PROFILE_RESTORE && \
    defined(HOJA_GCU_R4K_PROFILE_SNAPSHOT) && HOJA_GCU_R4K_PROFILE_SNAPSHOT
    case 0xB7u:
        if (size < 8u || packet[1] != 1u || packet[3] >= 4u ||
            !(packet[4] | packet[5] | packet[6] | packet[7]))
            return false;
        switch (packet[2])
        {
        case 0u: return size == 18u; // BEGIN
        case 1u: return size >= 11u && size <= 42u &&
                        packet[9] >= 1u && packet[9] <= 32u &&
                        size == 10u + packet[9]; // CHUNK
        case 2u: // COMMIT
        case 3u: return size == 8u; // CANCEL
        default: return false;
        }
#endif
    default: return false;
    }
}

static bool _secure_webusb_accept(const uint8_t *packet, size_t size, void *unused)
{
    (void)unused;
    if (!_secure_webusb_allowed(packet, size) ||
        !webusb_session_current(_secure_webusb_session) ||
        _secure_command_queued || _secure_command_waiting)
        return false;
    memcpy(_secure_command, packet, size);
    _secure_command_len = (uint8_t)size;
    _secure_command_queued = true;
    return true;
}

static void _secure_reply_clear(void)
{
    memset(_secure_reply, 0, sizeof _secure_reply);
    _secure_reply_len = 0;
    _secure_reply_sequence = 0;
    _secure_reply_pending = false;
    memset(_secure_command, 0, sizeof _secure_command);
    _secure_command_len = 0;
    _secure_command_queued = false;
    _secure_command_waiting = false;
    _secure_command_started_us = 0;
}

static uint32_t _secure_frame_sequence(const uint8_t *frame)
{
    return (uint32_t)frame[10] | (uint32_t)frame[11] << 8 |
           (uint32_t)frame[12] << 16 | (uint32_t)frame[13] << 24;
}

static bool _secure_policy_equal(const floss_smp_config_t *a,
                                 const floss_smp_config_t *b)
{
    return a->io_capability == b->io_capability &&
           a->pairable == b->pairable && a->bondable == b->bondable &&
           a->mitm == b->mitm &&
           a->secure_connections == b->secure_connections &&
           a->secure_connections_only == b->secure_connections_only &&
           a->min_key_size == b->min_key_size &&
           a->local_keys == b->local_keys && a->peer_keys == b->peer_keys;
}

static bool _secure_policy_owned(void)
{
    if (!_secure_smp_saved)
        return false;
    floss_smp_config_t current;
    floss_smp_get_config(&current);
    return _secure_policy_equal(&current, &_secure_active_smp);
}

static int _secure_nonce_read(uint16_t conn, uint16_t attr_handle,
                              const floss_gatt_attr_t *attr, uint16_t offset,
                              uint8_t *out, uint16_t cap);
static uint8_t _secure_rx_write(uint16_t conn, uint16_t attr_handle,
                                const floss_gatt_attr_t *attr, uint16_t offset,
                                const uint8_t *data, uint16_t len, uint8_t flags);
static int _secure_reply_read(uint16_t conn, uint16_t attr_handle,
                              const floss_gatt_attr_t *attr, uint16_t offset,
                              uint8_t *out, uint16_t cap);
static const floss_gatt_attr_t _secure_service[] = {
    FLOSS_GATT_PRIMARY_SERVICE128(_secure_uuid),
    FLOSS_GATT_CHARACTERISTIC(FLOSS_GATT_PROP_READ),
    {.uuid128 = _secure_nonce_uuid,
     .perms = FLOSS_GATT_P_READ,
     .read = _secure_nonce_read, .max_len = 8},
    FLOSS_GATT_CHARACTERISTIC(FLOSS_GATT_PROP_WRITE),
    {.uuid128 = _secure_rx_uuid,
     .perms = FLOSS_GATT_P_WRITE,
     .write = _secure_rx_write, .max_len = GCU_SECURE_FRAME_MAX},
    FLOSS_GATT_CHARACTERISTIC(FLOSS_GATT_PROP_READ),
    {.uuid128 = _secure_reply_uuid,
     .perms = FLOSS_GATT_P_READ,
     .read = _secure_reply_read, .max_len = BLE_SECURE_REPLY_MAX},
};
#endif

static uint8_t _ble_cfg_rx_write(uint16_t conn, uint16_t attr_handle, const floss_gatt_attr_t *attr,
                                 uint16_t offset, const uint8_t *data, uint16_t len, uint8_t flags);

static const floss_gatt_attr_t _ble_cfg_service[] = {
    FLOSS_GATT_PRIMARY_SERVICE128(_ble_cfg_uuid),
    FLOSS_GATT_CHARACTERISTIC(FLOSS_GATT_PROP_WRITE | FLOSS_GATT_PROP_WRITE_NO_RSP),
    {.uuid128 = _ble_cfg_rx_uuid, .perms = FLOSS_GATT_P_WRITE, .write = _ble_cfg_rx_write,
     .max_len = BLE_CFG_WRITE_MAX},
    FLOSS_GATT_CHARACTERISTIC(FLOSS_GATT_PROP_NOTIFY),
    {.uuid128 = _ble_cfg_tx_uuid, .perms = 0, .max_len = BLE_CFG_FRAME_MAX},
    FLOSS_GATT_CCCD(_ble_cfg_tx_cccd),
};

/***********************************************/
/********* Sending *****************************/

static floss_err_t _ble_cfg_notify_conn(uint16_t conn, uint8_t type,
                                        const uint8_t *data, uint16_t len)
{
    uint8_t frame[BLE_CFG_FRAME_MAX];
    if (conn == 0xFFFFu || len > sizeof(frame) - 1u)
        return FLOSS_ERR_STATE;
    frame[0] = type;
    if (len)
        memcpy(&frame[1], data, len);
    return floss_gatt_notify(conn, _ble_cfg_tx_handle, frame, (uint16_t)(len + 1u));
}

static floss_err_t _ble_cfg_notify(uint8_t type, const uint8_t *data, uint16_t len)
{
    return _ble_cfg_notify_conn(_ble_cfg_conn, type, data, len);
}

static bool _ble_cfg_out_empty(void)
{
    return _ble_cfg_out_head == _ble_cfg_out_tail;
}

// Replies must all arrive, in order: straight out when nothing waits and the link has room, else
// queued for the task. False only when the queue is full.
static bool _ble_cfg_send(uint8_t type, const uint8_t *data, uint16_t len)
{
    if (len > BLE_CFG_PACKET_LEN)
        return false;
    if (_ble_cfg_out_empty() && (_ble_cfg_notify(type, data, len) == FLOSS_OK))
        return true;

    uint8_t next = (uint8_t)((_ble_cfg_out_head + 1u) % BLE_CFG_OUT_LEN);
    if (next == _ble_cfg_out_tail)
        return false;
    ble_cfg_out_s *out = &_ble_cfg_out[_ble_cfg_out_head];
    out->type = type;
    out->len = (uint8_t)len;
    memcpy(out->data, data, len);
    _ble_cfg_out_head = next;
    return true;
}

// From the task: what waits goes out while the link takes it
static void _ble_cfg_send_queued(void)
{
    while (!_ble_cfg_out_empty())
    {
        const ble_cfg_out_s *out = &_ble_cfg_out[_ble_cfg_out_tail];
        if (_ble_cfg_notify(out->type, out->data, out->len) != FLOSS_OK)
            return;
        _ble_cfg_out_tail = (uint8_t)((_ble_cfg_out_tail + 1u) % BLE_CFG_OUT_LEN);
    }
}

static bool _ble_cfg_sink_send(const uint8_t *data, uint16_t size)
{
    return _ble_cfg_send(BLE_CFG_TO_APP_DATA, data, size);
}

static const webusb_sink_s _ble_cfg_sink;

static bool _ble_cfg_sink_send_session(webusb_session_s session,
                                       const uint8_t *data, uint16_t size)
{
    return session.sink == &_ble_cfg_sink && _ble_cfg_allowed &&
           webusb_session_current(session) && _ble_cfg_sink_send(data, size);
}

// The live input report: the newest one wins, so it goes only when nothing else waits on the link.
// A slow link (the ESP32 empties its LE queue slower than 125 reports a second) would otherwise fill
// the queue with input nobody wants any more, and the app's replies would wait behind it.
static bool _ble_cfg_sink_send_input_session(webusb_session_s session,
                                              const uint8_t *data, uint16_t size)
{
    if (session.sink != &_ble_cfg_sink || !_ble_cfg_allowed ||
        !webusb_session_current(session))
        return false;
    // Not while an update arrives: nobody watches input then, and the air time is the update's. Not
    // while replies wait either: they go first.
    if (_ble_cfg_update_receiving || !_ble_cfg_out_empty())
        return true;
    const uint16_t conn = _ble_cfg_conn;
    if (conn != 0xFFFFu && floss_hci_acl_can_send_fresh(conn, 1) &&
        webusb_session_current(session) && conn == _ble_cfg_conn)
        _ble_cfg_notify_conn(conn, BLE_CFG_TO_APP_INPUT, data, size);
    return true;
}

static bool _ble_cfg_sink_ready(int timeout_ms)
{
    (void)timeout_ms;
    return _ble_cfg_allowed;
}

static const webusb_sink_s _ble_cfg_sink = {
    .send = _ble_cfg_sink_send,
    .send_session = _ble_cfg_sink_send_session,
    .send_input_session = _ble_cfg_sink_send_input_session,
    .ready = _ble_cfg_sink_ready,
};

/***********************************************/
/********* Allowed browsers ********************/

static void _ble_cfg_tokens_load(uint8_t tokens[BLE_CFG_TOKENS][BLE_CFG_TOKEN_LEN])
{
    if (floss_hal_store_read(BLE_CFG_STORE_KEY, tokens, BLE_CFG_TOKENS * BLE_CFG_TOKEN_LEN) !=
        (int)(BLE_CFG_TOKENS * BLE_CFG_TOKEN_LEN))
        memset(tokens, 0, BLE_CFG_TOKENS * BLE_CFG_TOKEN_LEN);
}

static bool _ble_cfg_token_known(const uint8_t *token)
{
    static const uint8_t blank[BLE_CFG_TOKEN_LEN] = {0};
    if (!memcmp(token, blank, BLE_CFG_TOKEN_LEN))
        return false;

    uint8_t tokens[BLE_CFG_TOKENS][BLE_CFG_TOKEN_LEN];
    _ble_cfg_tokens_load(tokens);
    for (uint8_t i = 0; i < BLE_CFG_TOKENS; i++)
    {
        if (!memcmp(tokens[i], token, BLE_CFG_TOKEN_LEN))
            return true;
    }
    return false;
}

// A new browser: the oldest one makes room
static bool _ble_cfg_token_add(const uint8_t *token)
{
    uint8_t tokens[BLE_CFG_TOKENS][BLE_CFG_TOKEN_LEN];
    _ble_cfg_tokens_load(tokens);
    memmove(tokens[0], tokens[1], (BLE_CFG_TOKENS - 1u) * BLE_CFG_TOKEN_LEN);
    memcpy(tokens[BLE_CFG_TOKENS - 1u], token, BLE_CFG_TOKEN_LEN);
    // A token that was not committed must never be reported as a durable pairing.
    return floss_hal_store_write(BLE_CFG_STORE_KEY, tokens, sizeof(tokens)) == FLOSS_OK;
}

// What the LE link runs with, for the app (and bench work): changes as the browser and the
// controller settle the parameters, data length and PHY after connecting
static void _ble_cfg_link_report(void)
{
    const floss_le_link_t *l = floss_le_link(_ble_cfg_conn);
    if (!l || !_ble_cfg_allowed)
        return;
    uint8_t msg[10];
    floss_put_le16(&msg[0], l->interval);
    floss_put_le16(&msg[2], l->latency);
    floss_put_le16(&msg[4], l->att_mtu);
    floss_put_le16(&msg[6], l->tx_octets);
    msg[8] = l->tx_phy;
    msg[9] = l->rx_phy;
    _ble_cfg_notify(BLE_CFG_TO_APP_LINK, msg, sizeof(msg));
}

static void _ble_cfg_allow(bool allowed)
{
    if (allowed == _ble_cfg_allowed)
        return;
    _ble_cfg_allowed = allowed;
    if (allowed)
    {
        // The app's traffic comes here until it disconnects, then goes back (USB, or the dongle)
        _ble_cfg_prev_sink = webusb_get_sink();
        webusb_set_sink(&_ble_cfg_sink);
        _ble_cfg_session = webusb_session_capture();
        _ble_cfg_link_report();
    }
    else
    {
        webusb_set_sink_if_session(_ble_cfg_session, _ble_cfg_prev_sink);
        _ble_cfg_session = (webusb_session_s){0};
        _ble_cfg_prev_sink = NULL;
    }
}

void ble_config_dongle_stopped(void)
{
    // The only non-USB predecessor today is the dongle. Its stop may run
    // while BLE owns WebUSB, so BLE must return to USB when it later closes.
    if (_ble_cfg_allowed)
        _ble_cfg_prev_sink = NULL;
}

/***********************************************/
/********* The code ****************************/

static uint32_t _ble_cfg_random(uint32_t below)
{
    return sys_hal_random() % below;
}

// Three face buttons and three d-pad presses, in a random order
static void _ble_cfg_code_new(void)
{
    bool face[BLE_CFG_CODE_LEN] = {true, true, true, false, false, false};
    for (uint8_t i = BLE_CFG_CODE_LEN - 1u; i > 0; i--)
    {
        uint8_t j = (uint8_t)_ble_cfg_random(i + 1u);
        bool t = face[i];
        face[i] = face[j];
        face[j] = t;
    }

    for (uint8_t i = 0; i < BLE_CFG_CODE_LEN; i++)
    {
        uint8_t pick = (uint8_t)_ble_cfg_random(4u);
        if (face[i])
        {
            _ble_cfg_code[i] = _ble_cfg_face[pick];
            char letter = (char)input_static.input_info[_ble_cfg_face[pick]].input_name[0];
            _ble_cfg_code_letter[i] = letter ? letter : '?';
        }
        else
        {
            _ble_cfg_code[i] = _ble_cfg_dpad[pick];
            _ble_cfg_code_letter[i] = _ble_cfg_dpad_letter[pick];
        }
    }
    _ble_cfg_code_pos = 0;
    _ble_cfg_code_until = sys_hal_now_us() + BLE_CFG_CODE_US;
}

static void _ble_cfg_code_start(void)
{
    _ble_cfg_code_new();
    _ble_cfg_entering = true;
    _ble_cfg_held = 0xFF; // Buttons already down don't count until released
    mapper_hold_neutral(true);
    _ble_cfg_send(BLE_CFG_TO_APP_CODE, (const uint8_t *)_ble_cfg_code_letter, BLE_CFG_CODE_LEN);
}

static void _ble_cfg_code_stop(void)
{
    if (!_ble_cfg_entering)
        return;
    _ble_cfg_entering = false;
    mapper_hold_neutral(false);
}

static void _ble_cfg_code_state(ble_cfg_code_state_t state)
{
    uint8_t msg[2] = {_ble_cfg_code_pos, (uint8_t)state};
    _ble_cfg_send(BLE_CFG_TO_APP_CODE_STATE, msg, sizeof(msg));
}

// The code buttons pressed since the last look, one bit each (face buttons, then the d-pad)
static uint8_t _ble_cfg_code_presses(const mapper_input_s *in)
{
    uint8_t down = 0;
    for (uint8_t i = 0; i < 4; i++)
    {
        if (in->presses[_ble_cfg_face[i]])
            down |= (uint8_t)(1u << i);
        if (in->presses[_ble_cfg_dpad[i]])
            down |= (uint8_t)(1u << (4 + i));
    }
    uint8_t pressed = down & (uint8_t)~_ble_cfg_held;
    _ble_cfg_held = down;
    return pressed;
}

static int8_t _ble_cfg_bit_code(uint8_t bit)
{
    return (bit < 4) ? _ble_cfg_face[bit] : _ble_cfg_dpad[bit - 4];
}

static void _ble_cfg_code_task(uint64_t now_us, const mapper_input_s *in)
{
    if (!_ble_cfg_entering)
        return;

    if (now_us > _ble_cfg_code_until)
    {
        _ble_cfg_code_state(BLE_CFG_CODE_STATE_TIMEOUT);
        _ble_cfg_code_stop();
        return;
    }

    uint8_t pressed = _ble_cfg_code_presses(in);
    for (uint8_t bit = 0; pressed && bit < 8; bit++)
    {
        if (!(pressed & (1u << bit)))
            continue;
        pressed &= (uint8_t)~(1u << bit);

        if (_ble_cfg_bit_code(bit) != _ble_cfg_code[_ble_cfg_code_pos])
        {
            // Wrong: a fresh code, so guessing gains nothing
            _ble_cfg_code_state(BLE_CFG_CODE_STATE_WRONG);
            _ble_cfg_code_new();
            _ble_cfg_send(BLE_CFG_TO_APP_CODE, (const uint8_t *)_ble_cfg_code_letter, BLE_CFG_CODE_LEN);
            return;
        }

        _ble_cfg_code_pos++;
        if (_ble_cfg_code_pos < BLE_CFG_CODE_LEN)
        {
            _ble_cfg_code_state(BLE_CFG_CODE_STATE_ENTERING);
            continue;
        }

        // Entered: this browser is allowed from now on
        uint8_t token[BLE_CFG_TOKEN_LEN];
        for (uint8_t i = 0; i < BLE_CFG_TOKEN_LEN; i += 4)
        {
            uint32_t r = sys_hal_random();
            memcpy(&token[i], &r, 4);
        }
        bool stored = _ble_cfg_token_add(token);
        _ble_cfg_code_stop();
        if (!stored)
        {
            // Use the existing terminal state understood by the official HHL app.
            _ble_cfg_code_state(BLE_CFG_CODE_STATE_TIMEOUT);
            return;
        }
        _ble_cfg_send(BLE_CFG_TO_APP_PAIRED, token, sizeof(token));
        _ble_cfg_allow(true);
        return;
    }
}

/***********************************************/
/********* Updates over the air ****************/

// True once it went out (the task tries again otherwise)
static bool _ble_cfg_update_state(boot_update_status_t status)
{
    uint8_t msg[BLE_CFG_UPDATE_STATE_LEN];
    msg[0] = (uint8_t)status;
    floss_put_le32(&msg[1], boot_update_written());
    return _ble_cfg_notify(BLE_CFG_TO_APP_UPDATE_STATE, msg, sizeof(msg)) == FLOSS_OK;
}

static bool _ble_cfg_update_info(void)
{
    boot_update_info_s info;
    boot_update_info(&info);

    // Data frames as large as this link takes in one write
    const floss_le_link_t *l = floss_le_link(_ble_cfg_conn);
    uint16_t mtu = (l && (l->att_mtu > BLE_CFG_ATT_HEADER_LEN)) ? l->att_mtu : BLE_CFG_ATT_MTU_DEFAULT;
    uint16_t write_max = (uint16_t)(mtu - BLE_CFG_ATT_HEADER_LEN);
    if (write_max > BLE_CFG_WRITE_MAX)
        write_max = BLE_CFG_WRITE_MAX;

    uint8_t msg[BLE_CFG_UPDATE_INFO_LEN] = {0};
    msg[0] = BLE_CFG_UPDATE_INFO_VERSION;
    msg[1] = (uint8_t)((info.supported ? BLE_CFG_UPDATE_INFO_SUPPORTED : 0u) |
                       (info.battery_ok ? BLE_CFG_UPDATE_INFO_BATTERY_OK : 0u));
    msg[2] = info.battery_percent;
    floss_put_le32(&msg[4], info.app_offset);
    floss_put_le32(&msg[8], info.radio_offset);
    floss_put_le32(&msg[12], info.radio_size);
    floss_put_le32(&msg[16], info.stage_header_offset);
    floss_put_le32(&msg[20], info.running_end);
    floss_put_le32(&msg[24], info.radio_header_crc32);
    floss_put_le16(&msg[28], (uint16_t)BOOT_UPDATE_WINDOW);
    floss_put_le16(&msg[30], (uint16_t)(write_max - BLE_CFG_UPDATE_DATA_HEADER));
    return _ble_cfg_notify(BLE_CFG_TO_APP_UPDATE_INFO, msg, sizeof(msg)) == FLOSS_OK;
}

static void _ble_cfg_update_begin(const uint8_t *data, uint16_t len)
{
    boot_update_part_s parts[BOOT_UPDATE_PARTS_MAX];
    uint8_t count = len ? data[0] : 0;
    boot_update_status_t status = BOOT_UPDATE_BAD_REQUEST;

    if (count && (count <= BOOT_UPDATE_PARTS_MAX) && (len == 1u + count * BLE_CFG_UPDATE_PART_LEN))
    {
        for (uint8_t i = 0; i < count; i++)
        {
            const uint8_t *at = &data[1u + i * BLE_CFG_UPDATE_PART_LEN];
            parts[i] = (boot_update_part_s){
                .destination = at[0],
                .encoding = at[1],
                .staged_size = floss_get_le32(&at[2]),
                .staged_crc32 = floss_get_le32(&at[6]),
                .image_size = floss_get_le32(&at[10]),
                .image_crc32 = floss_get_le32(&at[14]),
            };
        }
        status = boot_update_begin(parts, count);
    }
    _ble_cfg_update_acked = 0;
    _ble_cfg_update_finish = false;
    _ble_cfg_update_receiving = (status == BOOT_UPDATE_OK);
    _ble_cfg_update_state(status);
}

// Data goes out without answers; only a refused write is told (the app resends from what is written)
static void _ble_cfg_update_data(const uint8_t *data, uint16_t len)
{
    if (len < BLE_CFG_UPDATE_OFFSET_LEN)
        return;
    boot_update_status_t status = boot_update_data(floss_get_le32(data), &data[BLE_CFG_UPDATE_OFFSET_LEN],
                                                   (uint32_t)(len - BLE_CFG_UPDATE_OFFSET_LEN));
    if (status != BOOT_UPDATE_OK)
        _ble_cfg_update_state(status);
}

// From the task: written sectors are acknowledged, and FINISH is answered once flash allows. Every
// answer is tried again on the next pass until it goes out; none waits.
static void _ble_cfg_update_task(uint64_t now_us)
{
    boot_update_task(now_us);
    if (!_ble_cfg_allowed)
        return;

    if (_ble_cfg_update_info_wanted && _ble_cfg_update_info())
        _ble_cfg_update_info_wanted = false;

    // FINISH's result goes out before the restart (boot_update.c gives it the time)
    if (_ble_cfg_update_result_pending && _ble_cfg_update_state(_ble_cfg_update_result))
        _ble_cfg_update_result_pending = false;

    if (!_ble_cfg_update_receiving)
        return;

    if (_ble_cfg_update_finish)
    {
        _ble_cfg_update_finish = false;
        _ble_cfg_update_receiving = false;
        _ble_cfg_update_result = boot_update_finish();
        _ble_cfg_update_result_pending = true;
        return;
    }

    // Each written sector, and the latest again now and then
    uint32_t written = boot_update_written();
    bool due = (now_us - _ble_cfg_update_acked_us) > BLE_CFG_UPDATE_REACK_US;
    if (((written != _ble_cfg_update_acked) || due) && _ble_cfg_update_state(BOOT_UPDATE_OK))
    {
        _ble_cfg_update_acked = written;
        _ble_cfg_update_acked_us = now_us;
    }
}

// The update frames, once the app is allowed in
static void _ble_cfg_update_write(uint8_t type, const uint8_t *data, uint16_t len)
{
    switch (type)
    {
        case BLE_CFG_TO_PAD_UPDATE_INFO:
            _ble_cfg_update_info_wanted = true;
            break;

        case BLE_CFG_TO_PAD_UPDATE_BEGIN:
            _ble_cfg_update_begin(data, len);
            break;

        case BLE_CFG_TO_PAD_UPDATE_DATA:
            _ble_cfg_update_data(data, len);
            break;

        case BLE_CFG_TO_PAD_UPDATE_FINISH:
            _ble_cfg_update_finish = true;
            break;

        default:
            break;
    }
}

/***********************************************/
/********* GATT and LE *************************/

static uint8_t _ble_cfg_rx_write(uint16_t conn, uint16_t attr_handle, const floss_gatt_attr_t *attr,
                                 uint16_t offset, const uint8_t *data, uint16_t len, uint8_t flags)
{
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    if (_secure_mode || conn == _secure_retiring_conn)
        return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
#endif
    (void)attr_handle;
    (void)attr;
    (void)flags;
    if (conn != _ble_cfg_conn || offset != 0 || len < 1)
        return FLOSS_ATT_ERR_UNLIKELY;

    // Every answer is a notification, so an app that writes wants them. A browser that kept its
    // subscription from an earlier link may not write the CCCD again on this one (it is cleared
    // when a link drops), and would then never hear back.
    int link = floss_le_link_index(conn);
    if (link >= 0)
        _ble_cfg_tx_cccd.v[link] |= FLOSS_GATT_CCCD_NOTIFY;
    _ble_cfg_heard_us = sys_hal_now_us();
    mapper_app_heard();

    switch (data[0])
    {
        case BLE_CFG_TO_PAD_AUTH:
        {
            if (len != 1u + BLE_CFG_TOKEN_LEN)
                return FLOSS_ATT_ERR_INVALID_VALUE_LEN;
            bool known = _ble_cfg_token_known(&data[1]);
            uint8_t result = known ? 0 : 1;
            _ble_cfg_notify(BLE_CFG_TO_APP_AUTH, &result, 1);
            if (known)
                _ble_cfg_allow(true);
            return 0;
        }

        case BLE_CFG_TO_PAD_PAIR:
            // Started from the task: the code goes out as a notification after this write's answer
            if (!_ble_cfg_allowed && !_ble_cfg_entering)
                _ble_cfg_code_wanted = true;
            return 0;

        case BLE_CFG_TO_PAD_BYE:
            _ble_cfg_close = true;
            return 0;

        case BLE_CFG_TO_PAD_PING:
            return 0;

        case BLE_CFG_TO_PAD_UPDATE_INFO:
        case BLE_CFG_TO_PAD_UPDATE_BEGIN:
        case BLE_CFG_TO_PAD_UPDATE_DATA:
        case BLE_CFG_TO_PAD_UPDATE_FINISH:
            if (!_ble_cfg_allowed)
                return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
            _ble_cfg_update_write(data[0], &data[1], (uint16_t)(len - 1u));
            return 0;

        case BLE_CFG_TO_PAD_DATA:
        {
            if (!_ble_cfg_allowed)
                return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
            const webusb_session_s session = webusb_session_capture();
            if (!webusb_session_current(session) || session.sink != &_ble_cfg_sink)
                return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
            // The newer owner extensions are USB-only until the secure
            // service has its own bounded reply and authorization path.
            // Manufacturer HHL packet IDs and wire format stay intact.
            if (len > 1u && data[1] >= 0xB2u && data[1] <= 0xB7u)
                return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
#endif
            uint8_t next = (uint8_t)((_ble_cfg_rx_head + 1u) % BLE_CFG_RX_LEN);
            if (next == _ble_cfg_rx_tail || len > 1u + BLE_CFG_PACKET_LEN)
                return FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
            _ble_cfg_rx[_ble_cfg_rx_head].len = (uint8_t)(len - 1u);
            memcpy(_ble_cfg_rx[_ble_cfg_rx_head].data, &data[1], len - 1u);
            _ble_cfg_rx[_ble_cfg_rx_head].session = session;
            _ble_cfg_rx_head = next;
            return 0;
        }

        default:
            return FLOSS_ATT_ERR_REQUEST_NOT_SUPPORTED;
    }
}

// The app's link is gone (a disconnect, or a restart that drops every link without callbacks). A
// half-sent update stays where it got to and the beacon opens again by itself: the app reconnects,
// begins it again and carries on, without anyone pressing anything.
static void _ble_cfg_link_closed(void)
{
    _ble_cfg_conn = 0xFFFFu;
    _ble_cfg_code_wanted = false;
    _ble_cfg_close = false;
    _ble_cfg_update_finish = false;
    _ble_cfg_update_receiving = false;
    _ble_cfg_update_info_wanted = false;
    _ble_cfg_update_result_pending = false;
    _ble_cfg_out_tail = _ble_cfg_out_head;
    _ble_cfg_code_stop();
    _ble_cfg_allow(false);
    if (boot_update_active())
        _ble_cfg_beacon_pending = true;
}

#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
static void _secure_exit(bool disconnect_link);
static void _secure_task(uint64_t now_us, const mapper_input_s *input);
static void _secure_smp_event(const floss_smp_evt_t *evt, void *user);
#endif

static void _ble_cfg_le_event(const floss_le_evt_t *evt, void *user)
{
    (void)user;
    switch (evt->type)
    {
        case FLOSS_LE_EVT_CONNECTED:
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
            if (_secure_mode)
            {
                if (_secure_conn != 0xFFFFu)
                {
                    // A second central must not become an untracked LE link.
                    // FLOSS's own LE controller uses this same disconnect
                    // path from its connection callback when a slot is busy.
                    _secure_rejected_conn = evt->handle;
                    _secure_reject_last_us = sys_hal_now_us();
                    floss_le_disconnect(evt->handle,
                                        FLOSS_HCI_ERR_REJECTED_LIMITED_RESOURCES);
                    break;
                }
                _secure_conn = evt->handle;
                _secure_bond_confirmed = false;
                ++_secure_link_epoch;
                if (!_secure_link_epoch)
                    ++_secure_link_epoch;
                if (!gcu_hci_nonce_request(&_secure_nonce))
                    _secure_close = true;
            }
#endif
            _ble_cfg_conn = evt->handle;
            _ble_cfg_heard_us = sys_hal_now_us();
            _ble_cfg_beacon_until = 0;
            _ble_cfg_rx_head = _ble_cfg_rx_tail = 0;
            break;

        case FLOSS_LE_EVT_CONN_PARAMS:
        case FLOSS_LE_EVT_MTU:
        case FLOSS_LE_EVT_DATA_LENGTH:
        case FLOSS_LE_EVT_PHY:
            if (evt->handle == _ble_cfg_conn)
                _ble_cfg_link_report();
            break;

        case FLOSS_LE_EVT_DISCONNECTED:
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
            if (evt->handle == _secure_rejected_conn)
                _secure_rejected_conn = 0xFFFFu;
            if (evt->handle == _secure_conn)
                _secure_exit(false);
            if (evt->handle == _secure_retiring_conn)
                _secure_retiring_conn = 0xFFFFu;
#endif
            if (evt->handle == _ble_cfg_conn)
                _ble_cfg_link_closed();
            break;

        default:
            break;
    }
}

// The name the browser's device list shows: the model, and the user's name from the config app
// when set ("GCU 2 (Mitch)"), not the mode's HID name (Switch mode would say "Pro Controller")
static void _ble_cfg_beacon_name(char *out, size_t cap)
{
    const hoja_config_s *cfg = hoja_config_get();
    const char *model = (cfg && cfg->device_name) ? cfg->device_name : _ble_cfg_name;
    char user[sizeof(user_config->user_name) + 1] = {0};
    memcpy(user, user_config->user_name, sizeof(user_config->user_name));
    if (user[0])
        snprintf(out, cap, "%s (%s)", model, user);
    else
        snprintf(out, cap, "%s", model);
}

static void _ble_cfg_beacon_start(uint64_t now_us)
{
    char name[30];
    _ble_cfg_beacon_name(name, sizeof(name));

    floss_le_adv_params_t p;
    floss_le_adv_params_defaults(&p);
    p.interval_min = _ble_cfg_slow ? BLE_CFG_ADV_SLOW : BLE_CFG_ADV_FAST;
    p.interval_max = p.interval_min;
    // An LE-only identity of its own: Windows would otherwise mix this link up with the gamepad's
    // Classic pairing, which shares the public address
    p.own_addr_type = FLOSS_LE_ADDR_RANDOM;
    p.auto_restart = false;
    floss_le_adv_set_params(&p);

    floss_le_ad_t ad;
    floss_le_ad_init(&ad);
    floss_le_ad_flags(&ad, FLOSS_AD_FLAG_GENERAL_DISC | FLOSS_AD_FLAG_NO_BREDR);
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    const uint8_t *service_uuid = _secure_mode ? _secure_uuid : _ble_cfg_uuid;
#else
    const uint8_t *service_uuid = _ble_cfg_uuid;
#endif
    floss_le_ad_add(&ad, FLOSS_AD_UUID128_ALL, service_uuid, sizeof(_ble_cfg_uuid));
    if (FLOSS_LE_ADV_DATA_MAX - ad.len >= 3)
        floss_le_ad_name(&ad, name);
    floss_le_adv_set_data(ad.data, ad.len);

    floss_le_ad_t rsp;
    floss_le_ad_init(&rsp);
    floss_le_ad_name(&rsp, name);
    floss_le_adv_set_scan_rsp(rsp.data, rsp.len);

    floss_le_adv_start();
    _ble_cfg_beacon_until = now_us + BLE_CFG_BEACON_US;
}

#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
// Claim the WebUSB reply sink only after a durable authenticated link. The
// ordinary HHL service keeps its own enrollment and wire format.
static int _secure_nonce_read(uint16_t conn, uint16_t attr_handle,
                              const floss_gatt_attr_t *attr, uint16_t offset,
                              uint8_t *out, uint16_t cap)
{
    (void)attr_handle;
    (void)attr;
    // Reject before returning an authentication error while mode is closed:
    // FLOSS starts SMP on ATT authentication errors even for a cached peer.
    if (!_secure_mode || conn != _secure_conn)
        return -FLOSS_ATT_ERR_READ_NOT_PERMITTED;
    if (!_secure_policy_owned())
    {
        _secure_close = true;
        return -FLOSS_ATT_ERR_READ_NOT_PERMITTED;
    }
    if (!out || offset > 8)
        return -FLOSS_ATT_ERR_INVALID_OFFSET;
    if (!_secure_bond_confirmed || floss_smp_security_level(conn) != 4)
        return -FLOSS_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (!_secure_channel.session.active)
    {
        webusb_session_s unclaimed = webusb_session_capture();
        if (!unclaimed.generation || unclaimed.sink != NULL)
            return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
        _secure_reply_clear();
        uint8_t bytes[8];
        if (!gcu_hci_nonce_take(&_secure_nonce, bytes))
            return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
        uint64_t nonce = 0;
        for (unsigned i = 0; i < 8; ++i)
            nonce |= (uint64_t)bytes[i] << (8 * i);
        memset(bytes, 0, sizeof bytes);
        if (!gcu_secure_channel_open(&_secure_channel, conn, _secure_link_epoch,
                                      nonce, sys_hal_now_us(),
                                      _ble_cfg_game, _ble_cfg_allowed))
            return -FLOSS_ATT_ERR_UNLIKELY;
        gcu_secure_channel_security(&_secure_channel, conn, _secure_link_epoch, 4);
        if (!webusb_set_sink_if_session(unclaimed, &_secure_webusb_sink))
        {
            gcu_secure_channel_close(&_secure_channel);
            return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
        }
        _secure_webusb_session = webusb_session_capture();
        _secure_webusb_fenced = false;
        if (!webusb_session_current(_secure_webusb_session))
        {
            gcu_secure_channel_close(&_secure_channel);
            return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
        }
    }
    else if (_secure_channel.session.connection != conn ||
             _secure_channel.session.link_epoch != _secure_link_epoch)
        return -FLOSS_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint8_t bytes[8];
    for (unsigned i = 0; i < 8; ++i)
        bytes[i] = (uint8_t)(_secure_channel.nonce >> (8 * i));
    uint16_t available = (uint16_t)(8u - offset);
    uint16_t count = available < cap ? available : cap;
    memcpy(out, &bytes[offset], count);
    memset(bytes, 0, sizeof bytes);
    return count;
}

static uint8_t _secure_rx_write(uint16_t conn, uint16_t attr_handle,
                                const floss_gatt_attr_t *attr, uint16_t offset,
                                const uint8_t *data, uint16_t len, uint8_t flags)
{
    (void)attr_handle;
    (void)attr;
    if (!_secure_mode || conn != _secure_conn ||
        (flags & (FLOSS_GATT_WRITE_F_CMD | FLOSS_GATT_WRITE_F_PREPARED)))
        return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
    if (!_secure_policy_owned())
    {
        _secure_close = true;
        return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
    }
    if (!_secure_bond_confirmed)
        return FLOSS_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (offset || !data || len < GCU_SECURE_FRAME_HEADER)
        return FLOSS_ATT_ERR_INVALID_VALUE_LEN;
    const bool web_packet = data[1] == GCU_SECURE_OP_WEBUSB;
    if (web_packet &&
        (_secure_webusb_fenced || !webusb_session_current(_secure_webusb_session) ||
         !_secure_webusb_allowed(data + GCU_SECURE_FRAME_HEADER,
                                 len - GCU_SECURE_FRAME_HEADER)))
        return FLOSS_ATT_ERR_WRITE_NOT_PERMITTED;
    bool ack = data[1] == GCU_SECURE_OP_ACK;
    if (ack)
    {
        if (!_secure_reply_pending || !_secure_reply_len)
            return FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
        if (len != GCU_SECURE_FRAME_HEADER + 4u ||
            ((uint32_t)data[14] | (uint32_t)data[15] << 8 |
             (uint32_t)data[16] << 16 | (uint32_t)data[17] << 24) !=
                _secure_reply_sequence)
            return FLOSS_ATT_ERR_INVALID_VALUE_LEN;
    }
    else if (_secure_reply_pending)
        return FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
    gcu_secure_result_t result = gcu_secure_channel_write(
        &_secure_channel, conn, _secure_link_epoch,
        floss_smp_security_level(conn), sys_hal_now_us(),
        _ble_cfg_game, _ble_cfg_allowed, data, len,
        web_packet ? _secure_webusb_accept : NULL, NULL);
    if (result == GCU_SECURE_ACCEPTED)
    {
        if (ack)
            _secure_reply_clear();
        else
        {
            // Keep one exact response until a level-4 ACK names its sequence.
            // This supports multi-read ATT replies without a timing guess.
            memcpy(_secure_reply, data, GCU_SECURE_FRAME_HEADER);
            _secure_reply_len = GCU_SECURE_FRAME_HEADER;
            if (web_packet)
            {
                // The task owns settings and flash. The read remains BUSY
                // until its one WebUSB response arrives or the deadline ends.
                _secure_reply_len = 0;
                _secure_command_started_us = sys_hal_now_us();
            }
            else if (data[1] == GCU_SECURE_OP_STATUS)
            {
                // Read cached snapshots only; no ADC or flash work on the ATT path.
                battery_status_s battery = {0};
                fuelgauge_status_s gauge = {0};
                battery_get_status(&battery);
                fuelgauge_get_status(&gauge);
                _secure_reply[14] = (uint8_t)((battery.connected ? 1u : 0u) |
                    (battery.plugged ? 2u : 0u) | (battery.charging ? 4u : 0u) |
                    (battery.charging_done ? 8u : 0u) | (gauge.connected ? 16u : 0u));
                _secure_reply[15] = gauge.connected && gauge.display_available &&
                                    gauge.display_percent <= 100u ? gauge.display_percent : 0xFFu;
                _secure_reply[16] = gauge.connected && gauge.percent <= 100u ?
                                    gauge.percent : 0xFFu;
                _secure_reply_len = BLE_SECURE_STATUS_LEN;
            }
            else if (data[1] == GCU_SECURE_OP_IDENTITY)
            {
                // Both values are already held in memory. Do not probe or
                // reset the radio from an ATT callback.
                uint32_t rp = FIRMWARE_VERSION_TIMESTAMP;
                uint16_t esp = transport_bt_static_external_version();
                for (unsigned i = 0; i < 4; ++i)
                    _secure_reply[14u + i] = (uint8_t)(rp >> (i * 8u));
                _secure_reply[18] = (uint8_t)esp;
                _secure_reply[19] = (uint8_t)(esp >> 8u);
                _secure_reply_len = BLE_SECURE_IDENTITY_LEN;
            }
            else if (data[1] == GCU_SECURE_OP_CONFIG_CHUNK)
            {
                uint8_t block = data[GCU_SECURE_FRAME_HEADER];
                uint8_t part = data[GCU_SECURE_FRAME_HEADER + 1u];
                uint8_t *bytes = NULL;
                uint32_t size = 0;
                bool valid = block < CFG_BLOCK_MAX &&
                    settings_config_block_bytes((cfg_block_t)block, &bytes, &size) &&
                    bytes && size > 0 && size <= 4096u;
                uint8_t status = valid ? 0u : 1u;
                uint8_t count = 0;
                uint32_t crc = 0;
                if (valid)
                {
                    uint32_t first = (uint32_t)part * BLE_SECURE_CONFIG_CHUNK_LEN;
                    uint32_t end_part = (size + BLE_SECURE_CONFIG_CHUNK_LEN - 1u) /
                                        BLE_SECURE_CONFIG_CHUNK_LEN;
                    if (part > end_part)
                        status = 2u;
                    else if (first < size)
                    {
                        uint32_t remaining = size - first;
                        count = (uint8_t)(remaining < BLE_SECURE_CONFIG_CHUNK_LEN ?
                                          remaining : BLE_SECURE_CONFIG_CHUNK_LEN);
                        memcpy(&_secure_reply[BLE_SECURE_CONFIG_REPLY_HEADER],
                               bytes + first, count);
                    }
                    crc = crc32_compute(bytes, size);
                }
                _secure_reply[14] = block;
                _secure_reply[15] = part;
                _secure_reply[16] = status;
                _secure_reply[17] = (uint8_t)size;
                _secure_reply[18] = (uint8_t)(size >> 8);
                for (unsigned i = 0; i < 4; ++i)
                    _secure_reply[19 + i] = (uint8_t)(crc >> (8u * i));
                _secure_reply[23] = count;
                _secure_reply_len = (uint8_t)(BLE_SECURE_CONFIG_REPLY_HEADER + count);
            }
            _secure_reply_sequence = _secure_frame_sequence(data);
            _secure_reply_pending = true;
        }
        return 0;
    }
    if (result == GCU_SECURE_DENIED)
        return FLOSS_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (result == GCU_SECURE_MALFORMED)
        return FLOSS_ATT_ERR_INVALID_VALUE_LEN;
    return FLOSS_ATT_ERR_UNLIKELY;
}

static int _secure_reply_read(uint16_t conn, uint16_t attr_handle,
                              const floss_gatt_attr_t *attr, uint16_t offset,
                              uint8_t *out, uint16_t cap)
{
    (void)attr_handle;
    (void)attr;
    if (!_secure_mode || conn != _secure_conn)
        return -FLOSS_ATT_ERR_READ_NOT_PERMITTED;
    if (!_secure_policy_owned())
    {
        _secure_close = true;
        _secure_reply_clear();
        return -FLOSS_ATT_ERR_READ_NOT_PERMITTED;
    }
    gcu_secure_channel_tick(&_secure_channel, sys_hal_now_us(),
                            _ble_cfg_game, _ble_cfg_allowed);
    if (!_secure_channel.session.active)
        _secure_reply_clear();
    if (!_secure_bond_confirmed || floss_smp_security_level(conn) != 4 ||
        !_secure_channel.session.active ||
        _secure_channel.session.link_epoch != _secure_link_epoch)
        return -FLOSS_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (!_secure_reply_pending)
        return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
    if (!_secure_reply_len)
        return -FLOSS_ATT_ERR_INSUFFICIENT_RESOURCES;
    if (!out || offset > _secure_reply_len)
        return -FLOSS_ATT_ERR_INVALID_OFFSET;
    uint16_t remaining = (uint16_t)(_secure_reply_len - offset);
    uint16_t count = remaining < cap ? remaining : cap;
    memcpy(out, &_secure_reply[offset], count);
    return count;
}

static uint16_t _secure_button_mask(const mapper_input_s *input)
{
    static const uint8_t digits[10] = {
        INPUT_CODE_SOUTH, INPUT_CODE_EAST, INPUT_CODE_WEST, INPUT_CODE_NORTH,
        INPUT_CODE_UP, INPUT_CODE_DOWN, INPUT_CODE_LEFT, INPUT_CODE_RIGHT,
        INPUT_CODE_LB, INPUT_CODE_RB,
    };
    uint16_t mask = input->presses[INPUT_CODE_HOME] ? GCU_PASSKEY_CANCEL_MASK : 0;
    for (unsigned i = 0; i < 10; ++i)
        if (input->presses[digits[i]])
            mask |= (uint16_t)(1u << i);
    return mask;
}

static void _secure_exit(bool disconnect_link)
{
    uint16_t conn = _secure_conn;
    if (conn != 0xFFFFu)
        _secure_retiring_conn = conn;
    bool advertising = _secure_mode && _ble_cfg_beacon_until && conn == 0xFFFFu;
    _secure_mode = false;
    _secure_conn = 0xFFFFu;
    _secure_bond_confirmed = false;
    _secure_close = false;
    _secure_hold_since = 0;
    _secure_mode_since = 0;
    _ble_cfg_beacon_until = 0;
    _secure_reply_clear();
    _secure_release_sink();
    _secure_webusb_fenced = false;
    gcu_secure_channel_close(&_secure_channel);
    gcu_hci_nonce_cancel(&_secure_nonce);
    gcu_passkey_input_cancel(&_secure_passkey);
    if (_secure_smp_saved)
    {
        // SInput or another owner may have changed the shared FLOSS policy.
        // Do not overwrite its newer value with our old snapshot.
        if (_secure_policy_owned())
            floss_smp_set_config(&_secure_previous_smp);
        _secure_smp_saved = false;
    }
    if (advertising)
        floss_le_adv_stop();
    if (disconnect_link && conn != 0xFFFFu)
        floss_le_disconnect(conn, FLOSS_HCI_ERR_REMOTE_USER_TERMINATED);
}

static void _secure_smp_event(const floss_smp_evt_t *evt, void *user)
{
    (void)user;
    if (!_secure_mode || evt->handle != _secure_conn)
        return;
    if (evt->type == FLOSS_SMP_EVT_PASSKEY_INPUT)
    {
        mapper_input_s input = {0};
        hover_access_safe(&input);
        gcu_passkey_input_start(&_secure_passkey, evt->handle,
                                sys_hal_now_us(), _secure_button_mask(&input));
    }
    else if (evt->type == FLOSS_SMP_EVT_PAIRING_STARTED)
    {
        _secure_bond_confirmed = false;
        gcu_secure_channel_close(&_secure_channel);
        _secure_reply_clear();
        _secure_release_sink();
    }
    else if (evt->type == FLOSS_SMP_EVT_PAIRING_FAILED)
    {
        _secure_bond_confirmed = false;
        _secure_reply_clear();
        _secure_close = true;
    }
    else if (evt->type == FLOSS_SMP_EVT_PAIRING_COMPLETE)
    {
        if (evt->bonded && evt->level == 4)
            _secure_bond_confirmed = true;
        else
        {
            _secure_bond_confirmed = false;
            _secure_reply_clear();
            _secure_close = true;
        }
    }
    else if (evt->type == FLOSS_SMP_EVT_SECURITY_CHANGED)
    {
        // FLOSS emits level 4 here only when an existing durable bond
        // encrypted the link; first pairing uses PAIRING_COMPLETE instead.
        if (evt->level == 4)
            _secure_bond_confirmed = true;
        else
        {
            _secure_bond_confirmed = false;
            _secure_reply_clear();
            _secure_close = true;
        }
    }
}

static void _secure_task(uint64_t now_us, const mapper_input_s *input)
{
    // The second link is never authorized to use either configuration
    // service. Retry only once per second while FLOSS still tracks it; an
    // initial HCI BUSY result must not leave a permanent extra connection.
    if (_secure_rejected_conn != 0xFFFFu &&
        (now_us < _secure_reject_last_us ||
         now_us - _secure_reject_last_us >= BLE_SECURE_REJECT_RETRY_US))
    {
        if (floss_le_link_index(_secure_rejected_conn) < 0)
            _secure_rejected_conn = 0xFFFFu;
        else
        {
            floss_le_disconnect(_secure_rejected_conn,
                                FLOSS_HCI_ERR_REJECTED_LIMITED_RESOURCES);
            _secure_reject_last_us = now_us;
        }
    }
    if (_secure_mode)
    {
        if (!_secure_policy_owned())
        {
            _secure_exit(true);
            return;
        }
        if (_secure_channel.session.active)
        {
            gcu_secure_channel_tick(&_secure_channel, now_us, _ble_cfg_game,
                                     _ble_cfg_allowed);
            if (!_secure_channel.session.active)
                _secure_reply_clear();
        }
        if (_secure_webusb_session.generation &&
            !webusb_session_current(_secure_webusb_session))
        {
            _secure_exit(true);
            return;
        }
        if (_secure_command_queued)
        {
            _secure_command_queued = false;
            _secure_command_waiting = true;
            if (!webusb_command_handler_session(_secure_webusb_session,
                                                _secure_command, _secure_command_len))
                _secure_command_fail(1u);
        }
        if (_secure_command_waiting)
        {
            if (now_us < _secure_command_started_us ||
                now_us - _secure_command_started_us >= BLE_SECURE_COMMAND_TIMEOUT_US)
                _secure_command_fail(2u);
            else
                webusb_drain_replies(); // No live input stream or readiness wait.
        }
        if (_secure_passkey.active)
        {
            uint16_t handle = 0;
            uint32_t passkey = 0;
            gcu_passkey_result_t result = gcu_passkey_input_feed(
                &_secure_passkey, now_us, _secure_button_mask(input),
                &handle, &passkey);
            if (result == GCU_PASSKEY_COMPLETE)
            {
                if (floss_smp_passkey_reply(handle, passkey) != FLOSS_OK)
                    _secure_close = true;
            }
            else if (result == GCU_PASSKEY_CANCELED ||
                     result == GCU_PASSKEY_TIMED_OUT)
            {
                floss_smp_passkey_reply(handle, FLOSS_SMP_PASSKEY_REJECT);
                _secure_close = true;
            }
        }
        if (now_us < _secure_mode_since ||
            now_us - _secure_mode_since >= BLE_SECURE_MODE_US ||
            (_secure_conn == 0xFFFFu &&
             now_us - _secure_mode_since >= BLE_SECURE_BEACON_US) ||
            _secure_close || _ble_cfg_game || _ble_cfg_allowed)
            _secure_exit(true);
        return;
    }

    bool chord = input->presses[INPUT_CODE_HOME] &&
                 input->presses[INPUT_CODE_START] &&
                 input->presses[INPUT_CODE_SELECT];
    if (!chord || _ble_cfg_game || _ble_cfg_conn != 0xFFFFu ||
        _secure_rejected_conn != 0xFFFFu ||
        _ble_cfg_beacon_until || _ble_cfg_beacon_pending ||
        _ble_cfg_allowed || !_secure_base_handle)
    {
        _secure_hold_since = 0;
        return;
    }
    if (!_secure_hold_since || now_us < _secure_hold_since)
    {
        _secure_hold_since = now_us;
        return;
    }
    if (now_us - _secure_hold_since < BLE_SECURE_HOLD_US)
        return;

    floss_smp_get_config(&_secure_previous_smp);
    floss_smp_config_t secure = _secure_previous_smp;
    secure.io_capability = FLOSS_SMP_IO_KEYBOARD_ONLY;
    secure.pairable = true;
    secure.bondable = true;
    secure.mitm = true;
    secure.secure_connections = true;
    secure.secure_connections_only = true;
    secure.min_key_size = 16;
    if (floss_smp_set_config(&secure) != FLOSS_OK)
    {
        _secure_hold_since = 0;
        return;
    }
    floss_smp_get_config(&_secure_active_smp);
    _secure_smp_saved = true;
    _secure_mode = true;
    _secure_mode_since = now_us;
    _secure_hold_since = 0;
    _ble_cfg_rx_head = _ble_cfg_rx_tail = 0;
    _ble_cfg_out_head = _ble_cfg_out_tail = 0;
    _ble_cfg_beacon_start(now_us);
}
#endif

void ble_config_set_game_link(bool game)
{
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    if (game && _secure_mode)
        _secure_close = true;
#endif
    if (game == _ble_cfg_game)
        return;
    _ble_cfg_game = game;

    floss_le_link_policy_t policy = *floss_le_link_policy();
    if (game)
    {
        policy.preferred.interval_min =
            (uint16_t)(BLE_CFG_GAME_INTERVAL_MIN_US / BLE_CFG_LE_INTERVAL_UNIT_US);
        policy.preferred.interval_max =
            (uint16_t)(BLE_CFG_GAME_INTERVAL_MAX_US / BLE_CFG_LE_INTERVAL_UNIT_US);
    }
    else
    {
        floss_le_link_policy_t fast;
        floss_le_link_policy_defaults(&fast);
        policy.preferred.interval_min = fast.preferred.interval_min;
        policy.preferred.interval_max = fast.preferred.interval_max;
    }
    floss_le_set_link_policy(&policy);

    // An app already connected moves now; a new one gets it from FLOSS's request after connecting
    if (_ble_cfg_conn != 0xFFFFu)
        floss_le_request_conn_params(_ble_cfg_conn, &policy.preferred);
}

void ble_config_reopen_beacon(void)
{
    _ble_cfg_reopen = true;
}

void ble_config_setup(const char *name, bool slow_beacon)
{
    _ble_cfg_game = false; // FLOSS starts over with its default link policy
    _ble_cfg_beacon_until = 0;
    _ble_cfg_beacon_pending = false;
    _ble_cfg_link_closed();

    _ble_cfg_name = name ? name : "HOJA";
    _ble_cfg_slow = slow_beacon;
    uint16_t base = floss_gatt_register(_ble_cfg_service, FLOSS_ARRAY_SIZE(_ble_cfg_service));
    _ble_cfg_tx_handle = base ? (uint16_t)(base + 4u) : 0;
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    // floss_init discarded the prior stack's command queue. Reset local mode
    // state without restoring a policy snapshot from that older stack.
    _secure_release_sink();
    _secure_webusb_fenced = false;
    _secure_mode = false;
    _secure_smp_saved = false;
    _secure_conn = 0xFFFFu;
    _secure_bond_confirmed = false;
    _secure_retiring_conn = 0xFFFFu;
    _secure_rejected_conn = 0xFFFFu;
    _secure_reject_last_us = 0;
    _secure_close = false;
    _secure_hold_since = 0;
    _secure_mode_since = 0;
    _secure_reply_clear();
    gcu_secure_channel_close(&_secure_channel);
    gcu_passkey_input_cancel(&_secure_passkey);
    memset(&_secure_nonce, 0, sizeof _secure_nonce);
    base = floss_gatt_register(_secure_service, FLOSS_ARRAY_SIZE(_secure_service));
    _secure_base_handle = base;
    if (floss_smp_add_listener(_secure_smp_event, NULL) != FLOSS_OK)
        _secure_base_handle = 0;
#endif
    floss_le_add_listener(_ble_cfg_le_event, NULL);

    // Asked for before the restart, or back from an update the app sent (it reconnects)
    if (_ble_cfg_reopen || boot_update_take_beacon())
    {
        _ble_cfg_reopen = false;
        ble_config_open_beacon();
    }
}

static bool _ble_cfg_legacy_chord(const mapper_input_s *input)
{
    bool chord = input->presses[INPUT_CODE_START] &&
                 input->presses[INPUT_CODE_SELECT];
#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    chord = chord && !input->presses[INPUT_CODE_HOME];
#endif
    return chord;
}

static void _ble_cfg_dispatch_queued(void)
{
    while (_ble_cfg_rx_tail != _ble_cfg_rx_head)
    {
        ble_cfg_rx_s *rx = &_ble_cfg_rx[_ble_cfg_rx_tail];
        (void)webusb_command_handler_session(rx->session, rx->data, rx->len);
        _ble_cfg_rx_tail = (uint8_t)((_ble_cfg_rx_tail + 1u) % BLE_CFG_RX_LEN);
    }
}

void ble_config_task(uint64_t now_us)
{
    _ble_cfg_send_queued();

    mapper_input_s in = {0};
    hover_access_safe(&in);

#if defined(HOJA_GCU_R4K_SECURE_BLE_CONFIG) && HOJA_GCU_R4K_SECURE_BLE_CONFIG
    _secure_task(now_us, &in);
    if (_secure_mode)
        return;
#endif

    // Plus and Minus pressed together open the beacon (again). An app still talking keeps its
    // session. A link gone quiet (a browser closed its side but the computer kept the link, or a tab
    // crashed) is closed first, so the press starts afresh.
    bool chord = _ble_cfg_legacy_chord(&in);
#if defined(HOJA_GCU_R4K_PROGRAMMING_MODE) && HOJA_GCU_R4K_PROGRAMMING_MODE
    if (programming_mode_intercepts_config())
        chord = programming_mode_take_config_request();
#endif
    if (chord && !_ble_cfg_chord && _ble_cfg_tx_handle)
    {
        if (_ble_cfg_conn == 0xFFFFu)
            _ble_cfg_beacon_start(now_us);
        else if (!_ble_cfg_allowed || (now_us - _ble_cfg_heard_us) > BLE_CFG_QUIET_US)
        {
            _ble_cfg_beacon_pending = true;
            _ble_cfg_close = true;
        }
    }
    _ble_cfg_chord = chord;

    if (_ble_cfg_close && _ble_cfg_conn != 0xFFFFu)
    {
        _ble_cfg_close = false;
        floss_le_disconnect(_ble_cfg_conn, FLOSS_HCI_ERR_REMOTE_USER_TERMINATED);
    }
    if (_ble_cfg_beacon_pending && _ble_cfg_conn == 0xFFFFu)
    {
        _ble_cfg_beacon_pending = false;
        _ble_cfg_beacon_start(now_us);
    }

    if (_ble_cfg_beacon_until && now_us > _ble_cfg_beacon_until)
    {
        _ble_cfg_beacon_until = 0;
        if (_ble_cfg_conn == 0xFFFFu)
            floss_le_adv_stop();
    }

    // A code was asked for (from the write callback)
    if (_ble_cfg_code_wanted)
    {
        _ble_cfg_code_wanted = false;
        if (!_ble_cfg_allowed && !_ble_cfg_entering)
            _ble_cfg_code_start();
    }
    _ble_cfg_code_task(now_us, &in);
    _ble_cfg_update_task(now_us);

    if (!_ble_cfg_allowed)
        return;

    _ble_cfg_dispatch_queued();
    webusb_send_rawinput(now_us);
}

bool ble_config_connected(void)
{
    return _ble_cfg_conn != 0xFFFFu;
}

void ble_config_open_beacon(void)
{
    _ble_cfg_beacon_pending = true;
    _ble_cfg_chord = true; // The press that asked is still down: don't count it again
}

bool ble_config_active(void)
{
    return _ble_cfg_beacon_until || _ble_cfg_beacon_pending || (_ble_cfg_conn != 0xFFFFu);
}

#endif
