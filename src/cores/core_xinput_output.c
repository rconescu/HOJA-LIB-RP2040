#include "cores/core_xinput_output.h"

#include "transport/transport.h"

void _core_xinput_report_tunnel_cb(const uint8_t *data, uint16_t len)
{
    if (!data || len < 2)
        return;

    if (data[0] == 0x00 && data[1] == 0x08) {
        if (len < 5)
            return;
        transport_evt_cb((tp_evt_s){
            .evt = TP_EVT_ERMRUMBLE,
            .evt_ermrumble = {
                .left = data[3], .right = data[4],
                .leftbrake = data[3] == 0, .rightbrake = data[4] == 0,
            },
        });
    } else if (data[0] == 0x01 && data[1] == 0x03) {
        if (len < 3)
            return;
        tp_evt_s connection = {
            .evt = TP_EVT_CONNECTIONCHANGE,
            .evt_connectionchange = {.connection = TP_CONNECTION_CONNECTED},
        };
        tp_evt_s player = {
            .evt = TP_EVT_PLAYERLED,
            .evt_playernumber = {.player_number = 0},
        };

        switch (data[2]) {
            case 0x02 ... 0x05:
                connection.evt_connectionchange.connection = TP_CONNECTION_DISCONNECTED;
                transport_evt_cb(connection);
                break;
            case 0x06 ... 0x09:
                player.evt_playernumber.player_number = data[2] - 0x05;
                transport_evt_cb(connection);
                transport_evt_cb(player);
                break;
            default:
                break;
        }
    }
}
