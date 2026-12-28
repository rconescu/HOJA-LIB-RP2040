#include "secure_channel.h"

#include <string.h>

void gcu_secure_channel_close(gcu_secure_channel_t *channel)
{
    if (channel)
        memset(channel, 0, sizeof *channel);
}

bool gcu_secure_channel_open(gcu_secure_channel_t *channel, uint16_t connection,
                             uint64_t link_epoch, uint64_t nonce, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active)
{
    if (!channel || channel->session.active || !nonce)
        return false;
    gcu_secure_channel_close(channel);
    if (!gcu_secure_session_open(&channel->session, connection, link_epoch, now_us,
                                 gameplay_active, legacy_config_active))
        return false;
    channel->next_sequence = 1;
    channel->nonce = nonce;
    return true;
}

void gcu_secure_channel_security(gcu_secure_channel_t *channel, uint16_t connection,
                                 uint64_t link_epoch, uint8_t security_level)
{
    if (!channel)
        return;
    gcu_secure_session_security(&channel->session, connection, link_epoch, security_level);
    if (!channel->session.active)
        gcu_secure_channel_close(channel);
}

void gcu_secure_channel_disconnected(gcu_secure_channel_t *channel, uint16_t connection,
                                     uint64_t link_epoch)
{
    if (!channel)
        return;
    gcu_secure_session_disconnected(&channel->session, connection, link_epoch);
    if (!channel->session.active)
        gcu_secure_channel_close(channel);
}

void gcu_secure_channel_tick(gcu_secure_channel_t *channel, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active)
{
    if (!channel)
        return;
    gcu_secure_session_tick(&channel->session, now_us, gameplay_active,
                            legacy_config_active);
    if (!channel->session.active)
        gcu_secure_channel_close(channel);
}

gcu_secure_result_t gcu_secure_channel_write(gcu_secure_channel_t *channel,
    uint16_t connection, uint64_t link_epoch, uint8_t security_level,
    uint64_t now_us, bool gameplay_active, bool legacy_config_active,
    const uint8_t *frame, size_t frame_length,
    gcu_secure_webusb_fn handler, void *user)
{
    if (!channel)
        return GCU_SECURE_DENIED;
    if (!gcu_secure_session_check_write(&channel->session,
            connection, link_epoch, security_level, now_us,
            gameplay_active, legacy_config_active, false))
    {
        if (!channel->session.active)
            gcu_secure_channel_close(channel);
        return GCU_SECURE_DENIED;
    }
    if (!frame || frame_length < GCU_SECURE_FRAME_HEADER ||
        frame_length > GCU_SECURE_FRAME_MAX || frame[0] != GCU_SECURE_WIRE_VERSION)
        return GCU_SECURE_MALFORMED;

    uint64_t nonce = 0;
    for (unsigned i = 0; i < 8; ++i)
        nonce |= (uint64_t)frame[2 + i] << (8 * i);
    uint32_t sequence = (uint32_t)frame[10] | (uint32_t)frame[11] << 8 |
                        (uint32_t)frame[12] << 16 | (uint32_t)frame[13] << 24;
    if (nonce != channel->nonce || channel->next_sequence == UINT32_MAX ||
        sequence != channel->next_sequence)
        return GCU_SECURE_REPLAY;
    size_t payload_length = frame_length - GCU_SECURE_FRAME_HEADER;
    if ((frame[1] == GCU_SECURE_OP_PING && payload_length != 0) ||
        (frame[1] == GCU_SECURE_OP_WEBUSB &&
         (payload_length == 0 || payload_length > GCU_SECURE_WEBUSB_MAX || !handler)) ||
        (frame[1] == GCU_SECURE_OP_ACK && payload_length != 4) ||
        (frame[1] == GCU_SECURE_OP_STATUS && payload_length != 0) ||
        (frame[1] == GCU_SECURE_OP_CONFIG_CHUNK && payload_length != 2) ||
        (frame[1] == GCU_SECURE_OP_IDENTITY && payload_length != 0) ||
        (frame[1] != GCU_SECURE_OP_PING && frame[1] != GCU_SECURE_OP_WEBUSB &&
         frame[1] != GCU_SECURE_OP_ACK && frame[1] != GCU_SECURE_OP_STATUS &&
         frame[1] != GCU_SECURE_OP_CONFIG_CHUNK &&
         frame[1] != GCU_SECURE_OP_IDENTITY))
        return GCU_SECURE_MALFORMED;

    if (!gcu_secure_session_check_write(&channel->session, connection, link_epoch,
                                         security_level, now_us, gameplay_active,
                                         legacy_config_active, true))
        return GCU_SECURE_DENIED;

    // A valid command consumes its number even when the downstream operation
    // fails. The client must read state back before issuing a new command.
    channel->next_sequence++;
    if (frame[1] == GCU_SECURE_OP_WEBUSB &&
        !handler(frame + GCU_SECURE_FRAME_HEADER, payload_length, user))
        return GCU_SECURE_HANDLER_FAILED;
    return GCU_SECURE_ACCEPTED;
}
