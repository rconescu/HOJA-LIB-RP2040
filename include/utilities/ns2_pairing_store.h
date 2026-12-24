#ifndef UTILITIES_NS2_PAIRING_STORE_H
#define UTILITIES_NS2_PAIRING_STORE_H

#include <stdbool.h>
#include <stdint.h>

// Experimental native USB enrollment, isolated from the Classic Switch bond and staged update.
// The device address binds the record to the identity presented during enrollment.
bool ns2_pairing_store_save(const uint8_t device_mac[6], const uint8_t host_mac[6],
                            const uint8_t ltk[16]);
bool ns2_pairing_store_load(const uint8_t device_mac[6], uint8_t host_mac[6], uint8_t ltk[16]);

#endif
