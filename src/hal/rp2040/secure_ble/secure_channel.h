#ifndef GCU_SECURE_BLE_CHANNEL_H
#define GCU_SECURE_BLE_CHANNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "secure_session.h"

// Candidate wire format [version][operation][nonce LE64][sequence LE32][payload]
// for a separate authenticated GATT service. The nonce must be fresh,
// unpredictable, nonzero, and read over the authenticated link before use.
// This module does not provide encryption or register a characteristic; the
// GATT adapter must enforce LE security level 4 on every write.
#define GCU_SECURE_WIRE_VERSION 1u
#define GCU_SECURE_FRAME_HEADER 14u
#define GCU_SECURE_WEBUSB_MAX 64u
#define GCU_SECURE_FRAME_MAX (GCU_SECURE_FRAME_HEADER + GCU_SECURE_WEBUSB_MAX)

typedef enum {
    GCU_SECURE_OP_PING = 1,
    GCU_SECURE_OP_WEBUSB = 2,
    GCU_SECURE_OP_ACK = 3,
    GCU_SECURE_OP_STATUS = 4,
    GCU_SECURE_OP_CONFIG_CHUNK = 5,
    GCU_SECURE_OP_IDENTITY = 6,
} gcu_secure_op_t;

typedef enum {
    GCU_SECURE_ACCEPTED = 0,
    GCU_SECURE_DENIED,
    GCU_SECURE_MALFORMED,
    GCU_SECURE_REPLAY,
    GCU_SECURE_HANDLER_FAILED,
} gcu_secure_result_t;

typedef bool (*gcu_secure_webusb_fn)(const uint8_t *packet, size_t length, void *user);

typedef struct {
    gcu_secure_session_t session;
    uint64_t nonce;
    uint32_t next_sequence;
} gcu_secure_channel_t;

bool gcu_secure_channel_open(gcu_secure_channel_t *channel, uint16_t connection,
                             uint64_t link_epoch, uint64_t nonce, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active);
void gcu_secure_channel_security(gcu_secure_channel_t *channel, uint16_t connection,
                                 uint64_t link_epoch, uint8_t security_level);
void gcu_secure_channel_disconnected(gcu_secure_channel_t *channel, uint16_t connection,
                                     uint64_t link_epoch);
void gcu_secure_channel_tick(gcu_secure_channel_t *channel, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active);
void gcu_secure_channel_close(gcu_secure_channel_t *channel);
gcu_secure_result_t gcu_secure_channel_write(gcu_secure_channel_t *channel,
    uint16_t connection, uint64_t link_epoch, uint8_t security_level,
    uint64_t now_us, bool gameplay_active, bool legacy_config_active,
    const uint8_t *frame, size_t frame_length,
    gcu_secure_webusb_fn handler, void *user);

#endif
