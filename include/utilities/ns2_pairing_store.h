#ifndef UTILITIES_NS2_PAIRING_STORE_H
#define UTILITIES_NS2_PAIRING_STORE_H

#include <stdbool.h>
#include <stdint.h>

// Persist native USB enrollment separately from Classic and update records.
// The device address binds the record to the identity used at enrollment.
bool ns2_pairing_store_save(const uint8_t device_mac[6], const uint8_t host_mac[6],
                            const uint8_t ltk[16]);
// Load only a record for the supplied device identity. Outputs are unchanged on failure.
bool ns2_pairing_store_load(const uint8_t device_mac[6], uint8_t host_mac[6], uint8_t ltk[16]);

#endif
