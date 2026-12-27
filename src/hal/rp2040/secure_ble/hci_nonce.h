#ifndef GCU_SECURE_BLE_HCI_NONCE_H
#define GCU_SECURE_BLE_HCI_NONCE_H

#include <stdbool.h>
#include <stdint.h>

// Fixed-lifetime context: FLOSS may complete a queued HCI command after the
// mode closes. Do not free or reuse this object until the callback returns.
typedef struct {
    uint8_t value[8];
    bool pending;
    bool canceled;
    bool ready;
} gcu_hci_nonce_t;

bool gcu_hci_nonce_request(gcu_hci_nonce_t *state);
void gcu_hci_nonce_cancel(gcu_hci_nonce_t *state);
bool gcu_hci_nonce_take(gcu_hci_nonce_t *state, uint8_t out[8]);

#endif
