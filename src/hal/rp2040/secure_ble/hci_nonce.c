#include "hci_nonce.h"

#if defined(HOJA_BT_FLOSS) || defined(GCU_SECURE_BLE_HOST_TEST)
#include <string.h>

#include "floss/floss.h"

static void nonce_complete(void *ctx, uint16_t opcode, uint8_t status,
                           const uint8_t *ret, uint16_t ret_len)
{
    gcu_hci_nonce_t *state = ctx;
    if (!state || !state->pending)
        return;
    state->pending = false;
    state->ready = false;
    memset(state->value, 0, sizeof state->value);
    if (state->canceled || opcode != FLOSS_HCI_LE_RAND || status || !ret ||
        ret_len != sizeof state->value)
        return;
    bool nonzero = false;
    for (unsigned i = 0; i < sizeof state->value; ++i)
        nonzero |= ret[i] != 0;
    if (nonzero)
    {
        memcpy(state->value, ret, sizeof state->value);
        state->ready = true;
    }
}

bool gcu_hci_nonce_request(gcu_hci_nonce_t *state)
{
    if (!state || state->pending || state->ready)
        return false;
    state->canceled = false;
    state->pending = true;
    if (floss_hci_cmd(FLOSS_HCI_LE_RAND, NULL, 0, nonce_complete, state) != FLOSS_OK)
    {
        state->pending = false;
        return false;
    }
    return true;
}

void gcu_hci_nonce_cancel(gcu_hci_nonce_t *state)
{
    if (!state)
        return;
    state->canceled = true;
    state->ready = false;
    memset(state->value, 0, sizeof state->value);
    // Leave pending armed so a late callback cannot be mistaken for a new
    // activation. No new request starts until that callback completes.
}

bool gcu_hci_nonce_take(gcu_hci_nonce_t *state, uint8_t out[8])
{
    if (!state || !out || !state->ready || state->canceled)
        return false;
    memcpy(out, state->value, sizeof state->value);
    memset(state->value, 0, sizeof state->value);
    state->ready = false;
    return true;
}
#endif
