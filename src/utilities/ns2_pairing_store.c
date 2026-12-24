#include "utilities/ns2_pairing_store.h"

#include <string.h>

#include "hal/record_hal.h"

#define NS2_PAIRING_MAGIC 0x4B50324Eu // N2PK
#define NS2_PAIRING_VERSION 1u

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint8_t device_mac[6];
    uint8_t host_mac[6];
    uint8_t ltk[16];
} ns2_pairing_record_s;

_Static_assert(sizeof(ns2_pairing_record_s) <= RECORD_HAL_PAYLOAD_MAX_LEN,
               "native pairing record does not fit");

bool ns2_pairing_store_save(const uint8_t device_mac[6], const uint8_t host_mac[6],
                            const uint8_t ltk[16])
{
    if (!device_mac || !host_mac || !ltk)
        return false;
    ns2_pairing_record_s record = {
        .magic = NS2_PAIRING_MAGIC,
        .version = NS2_PAIRING_VERSION,
        .reserved = 0xFFFFu,
    };
    memcpy(record.device_mac, device_mac, 6);
    memcpy(record.host_mac, host_mac, 6);
    memcpy(record.ltk, ltk, 16);
    const record_hal_part_s part = {.data = &record, .len = sizeof(record)};
    return record_hal_write(RECORD_HAL_ID_NS2_PAIRING, &part, 1);
}

bool ns2_pairing_store_load(const uint8_t device_mac[6], uint8_t host_mac[6], uint8_t ltk[16])
{
    if (!device_mac || !host_mac || !ltk)
        return false;
    uint32_t len = 0;
    const uint8_t *bytes = record_hal_find(RECORD_HAL_ID_NS2_PAIRING, &len);
    if (!bytes || len != sizeof(ns2_pairing_record_s))
        return false;
    ns2_pairing_record_s record;
    memcpy(&record, bytes, sizeof(record));
    if (record.magic != NS2_PAIRING_MAGIC || record.version != NS2_PAIRING_VERSION ||
        memcmp(record.device_mac, device_mac, 6) != 0)
        return false;
    memcpy(host_mac, record.host_mac, 6);
    memcpy(ltk, record.ltk, 16);
    return true;
}
