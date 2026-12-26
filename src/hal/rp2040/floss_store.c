#include "board_config.h"

#if defined(HOJA_TRANSPORT_BT_DRIVER) && HOJA_BT_USES_FLOSS
// FLOSS key/value storage is kept separate from the radio HAL so flash-failure
// behavior can be exercised against an emulated sector.
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "floss/floss.h"
#include "hal/flash_hal.h"
#include "hal/rp2040/bt_flash_bank.h"

// Pairing storage: FLOSS's small key/value store, one image in the first sector of the Bluetooth
// flash bank, mirrored in RAM. Only written when a pairing completes or a key changes.
#define BT_STORE_MAGIC      0x53534C46u // "FLSS"
#define BT_STORE_VERSION    1u
#define BT_STORE_ENTRIES    16u
#define BT_STORE_VALUE_MAX  64u
#define BT_STORE_OFFSET     BT_FLASH_BANK_OFFSET
// The other core's time to stop for a write; a busy core fails the write (FLOSS_ERR_IO)
#define BT_STORE_LOCKOUT_MS 100u

typedef struct
{
    uint16_t key;
    uint8_t used;
    uint8_t len;
    uint8_t value[BT_STORE_VALUE_MAX];
} bt_store_entry_s;

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t entry_count;
    uint32_t checksum; // FNV-1a over entries
    uint32_t reserved;
    bt_store_entry_s entries[BT_STORE_ENTRIES];
} bt_store_image_s;

#define BT_STORE_IMAGE_BYTES     (((sizeof(bt_store_image_s) + FLASH_PAGE_SIZE - 1u) / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE)

static union
{
    bt_store_image_s img;
    uint8_t raw[BT_STORE_IMAGE_BYTES];
} _bt_store __attribute__((aligned(4)));

static bool _bt_store_loaded = false;

static uint32_t _bt_store_checksum(const bt_store_image_s *img)
{
    const uint8_t *p = (const uint8_t *)img->entries;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(img->entries); i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void _bt_store_load(void)
{
    if (_bt_store_loaded)
        return;
    _bt_store_loaded = true;

    const bt_store_image_s *flash = (const bt_store_image_s *)(XIP_BASE + BT_STORE_OFFSET);
    if (flash->magic == BT_STORE_MAGIC && flash->version == BT_STORE_VERSION &&
        flash->entry_count == BT_STORE_ENTRIES && flash->checksum == _bt_store_checksum(flash))
        memcpy(&_bt_store.img, flash, sizeof(bt_store_image_s));
    else
        memset(&_bt_store, 0, sizeof(_bt_store)); // Blank, or BTstack's data from an older build
}

static floss_err_t _bt_store_commit(void)
{
    _bt_store.img.magic = BT_STORE_MAGIC;
    _bt_store.img.version = BT_STORE_VERSION;
    _bt_store.img.entry_count = BT_STORE_ENTRIES;
    _bt_store.img.checksum = _bt_store_checksum(&_bt_store.img);
    if (!flash_hal_write_sector(BT_STORE_OFFSET, _bt_store.raw, sizeof(_bt_store.raw), BT_STORE_LOCKOUT_MS))
        return FLOSS_ERR_IO;
    // A completed flash-safe command is not proof that every programmed byte
    // matches. Check the XIP readback before acknowledging a durable bond.
    return memcmp((const void *)(XIP_BASE + BT_STORE_OFFSET), _bt_store.raw,
                  sizeof(_bt_store.raw)) == 0 ? FLOSS_OK : FLOSS_ERR_IO;
}

// flash_hal_write_sector can fail before a durable write. Keep the RAM mirror
// consistent with the last acknowledged image so later reads or writes do not
// treat a failed pairing record as saved.
static floss_err_t _bt_store_commit_entry(bt_store_entry_s *entry, const bt_store_entry_s *before)
{
    floss_err_t err = _bt_store_commit();
    if (err != FLOSS_OK)
    {
        *entry = *before;
        _bt_store.img.checksum = _bt_store_checksum(&_bt_store.img);
    }
    return err;
}

static bt_store_entry_s *_bt_store_find(uint16_t key)
{
    for (unsigned i = 0; i < BT_STORE_ENTRIES; i++)
    {
        bt_store_entry_s *e = &_bt_store.img.entries[i];
        if (e->used && e->key == key)
            return e;
    }
    return NULL;
}

int floss_hal_store_read(uint16_t key, void *buf, uint16_t len)
{
    _bt_store_load();
    const bt_store_entry_s *e = _bt_store_find(key);
    if (!e)
        return FLOSS_ERR_NOT_FOUND;
    uint16_t n = len < e->len ? len : e->len;
    memcpy(buf, e->value, n);
    return n;
}

floss_err_t floss_hal_store_write(uint16_t key, const void *buf, uint16_t len)
{
    _bt_store_load();
    if (len > BT_STORE_VALUE_MAX || (len && !buf))
        return FLOSS_ERR_INVALID;

    bt_store_entry_s *e = _bt_store_find(key);
    if (e && e->len == len && !memcmp(e->value, buf, len))
        return FLOSS_OK; // Unchanged, spare the flash

    for (unsigned i = 0; !e && i < BT_STORE_ENTRIES; i++)
    {
        if (!_bt_store.img.entries[i].used)
            e = &_bt_store.img.entries[i];
    }
    if (!e)
        return FLOSS_ERR_NOMEM;

    bt_store_entry_s before = *e;
    memset(e, 0, sizeof(*e));
    e->key = key;
    e->used = 1;
    e->len = (uint8_t)len;
    if (len)
        memcpy(e->value, buf, len);
    return _bt_store_commit_entry(e, &before);
}

floss_err_t floss_hal_store_delete(uint16_t key)
{
    _bt_store_load();
    bt_store_entry_s *e = _bt_store_find(key);
    if (!e)
        return FLOSS_OK;
    bt_store_entry_s before = *e;
    memset(e, 0, sizeof(*e));
    return _bt_store_commit_entry(e, &before);
}

#endif // FLOSS RP2040 store
