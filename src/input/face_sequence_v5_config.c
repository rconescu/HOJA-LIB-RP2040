#include "input/face_sequence_v5_config.h"

#if defined(HOJA_GCU_R4K_FACE_SEQUENCE_V5) && HOJA_GCU_R4K_FACE_SEQUENCE_V5

#include <stdatomic.h>
#include <string.h>
#include "hal/record_hal.h"
#include "input/face_sequence_config.h"
#include "input/face_sequence_runtime.h"
#include "input/face_sequence_v5.h"
#include "utilities/crc32.h"

enum { V5_IDLE, V5_EDITING, V5_RECEIVING, V5_QUEUED, V5_PROCESSING };
enum { V5_OK, V5_INVALID, V5_BUSY, V5_CHANGED, V5_CHECKSUM, V5_STORE_FAILED };
enum { V5_CHUNK_BYTES = 32u, V5_TTL_TICKS = 2000u }; // 32 s at 16 ms/tick.

static struct {
    atomic_uint state;
    webusb_session_s session;
    uint32_t token;
    uint32_t old_crc;
    uint32_t new_crc;
    uint32_t expires;
    uint16_t old_length;
    uint16_t new_length;
    uint8_t next_part;
    uint8_t staged[MACRO_V5_MAX_BYTES];
} transaction;
static atomic_uint ticks;
// Validation scratch is never used on a report core or retained after commit.
static macro_v5_record_s decoded;

static uint16_t read16(const uint8_t *data)
{
    return (uint16_t)data[0] | (uint16_t)data[1] << 8;
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)read16(data) | (uint32_t)read16(data + 2) << 16;
}

static void write16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

static void write32(uint8_t *data, uint32_t value)
{
    write16(data, (uint16_t)value);
    write16(data + 2, (uint16_t)(value >> 16));
}

static bool same_session(webusb_session_s session)
{
    return webusb_session_current(session) &&
           transaction.session.sink == session.sink &&
           transaction.session.generation == session.generation;
}

static void reply(uint8_t op, uint8_t status, uint8_t next,
                  uint32_t token, webusb_session_s session)
{
    uint8_t out[9] = {FACE_SEQUENCE_CONFIG_ID, FACE_SEQUENCE_CONFIG_V5_VERSION,
                      op, status, next};
    write32(out + 5, token);
    (void)webusb_send_bulk_session(session, out, sizeof(out));
}

// The record pool owns whole, CRC-protected sectors. An unknown version must
// never be replaced by an editor that only understands V1-V5.
static bool current(uint16_t *length, uint32_t *crc, const uint8_t **bytes)
{
    uint32_t size = 0;
    const uint8_t *record = record_hal_find(RECORD_HAL_ID_FACE_SEQUENCE, &size);
    if (!record) {
        *length = 0;
        *crc = 0;
        if (bytes) *bytes = NULL;
        return true;
    }
    if (size > MACRO_V5_MAX_BYTES || size > UINT16_MAX)
        return false;
    macro_v5_mode_policy_s policy;
    face_sequence_s legacy[4];
    macro_v5_default_policy(&policy);
    if (!macro_v5_read_legacy(record, size, &policy, legacy))
        return false;
    *length = (uint16_t)size;
    *crc = crc32_compute(record, size);
    if (bytes) *bytes = record;
    return true;
}

static void snapshot(const uint8_t *data, uint32_t size,
                     webusb_session_s session)
{
    const uint8_t op = data[2];
    const bool meta = op == FACE_SEQUENCE_CONFIG_V5_META && size == 3u;
    const bool chunk = op == FACE_SEQUENCE_CONFIG_V5_CHUNK && size == 4u;
    if (!meta && !chunk) {
        reply(op, V5_INVALID, 0, 0, session);
        return;
    }
    uint16_t length = 0;
    uint32_t crc = 0;
    const uint8_t *bytes = NULL;
    if (!current(&length, &crc, &bytes)) {
        reply(op, V5_STORE_FAILED, 0, 0, session);
        return;
    }
    // Metadata status 1 denotes an older valid record; 2 denotes no record.
    // Neither is an empty V5 assignment record or permission to write.
    const uint8_t status = !bytes ? 2u : read16(bytes + 4) != 5u ? 1u : 0u;
    if (chunk && status != V5_OK) {
        reply(op, status, 0, 0, session);
        return;
    }
    uint8_t out[10u + V5_CHUNK_BYTES] = {
        FACE_SEQUENCE_CONFIG_ID, FACE_SEQUENCE_CONFIG_V5_VERSION, op,
        status, 0u, 0u
    };
    if (meta) {
        write16(out + 4, length);
        write32(out + 6, crc);
        (void)webusb_send_bulk_session(session, out, 10u);
        return;
    }
    const uint32_t offset = (uint32_t)data[3] * V5_CHUNK_BYTES;
    if (offset >= length) {
        reply(op, V5_INVALID, 0, 0, session);
        return;
    }
    const uint8_t count = (uint8_t)(length - offset < V5_CHUNK_BYTES ?
                                     length - offset : V5_CHUNK_BYTES);
    out[4] = data[3];
    out[5] = count;
    write32(out + 6, crc);
    memcpy(out + 10, bytes + offset, count);
    (void)webusb_send_bulk_session(session, out, (uint16_t)(10u + count));
}

static bool valid_new_length(uint16_t length)
{
    return length >= MACRO_V5_HEADER_BYTES && length <= MACRO_V5_MAX_BYTES &&
           (length - MACRO_V5_HEADER_BYTES) % MACRO_V5_ENTRY_BYTES == 0u;
}

static void begin(const uint8_t *data, uint32_t size, webusb_session_s session)
{
    const uint32_t token = size >= 7u ? read32(data + 3) : 0u;
    if (size != 19u || !token || !valid_new_length(read16(data + 13))) {
        reply(FACE_SEQUENCE_CONFIG_V5_BEGIN, V5_INVALID, 0, token, session);
        return;
    }
    unsigned expected = V5_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
                                                  V5_EDITING, memory_order_acq_rel,
                                                  memory_order_acquire)) {
        reply(FACE_SEQUENCE_CONFIG_V5_BEGIN, V5_BUSY, 0, token, session);
        return;
    }
    uint16_t length = 0;
    uint32_t crc = 0;
    uint8_t status = V5_OK;
    if (!current(&length, &crc, NULL))
        status = V5_STORE_FAILED;
    else if (length != read16(data + 7) || crc != read32(data + 9))
        status = V5_CHANGED;
    else if (!webusb_session_current(session))
        status = V5_BUSY;
    if (status == V5_OK) {
        transaction.session = session;
        transaction.token = token;
        transaction.old_length = length;
        transaction.old_crc = crc;
        transaction.new_length = read16(data + 13);
        transaction.new_crc = read32(data + 15);
        transaction.next_part = 0;
        transaction.expires = atomic_load_explicit(&ticks, memory_order_relaxed) + V5_TTL_TICKS;
        atomic_store_explicit(&transaction.state, V5_RECEIVING, memory_order_release);
    } else {
        atomic_store_explicit(&transaction.state, V5_IDLE, memory_order_release);
    }
    reply(FACE_SEQUENCE_CONFIG_V5_BEGIN, status, 0, token, session);
}

static void part(const uint8_t *data, uint32_t size, webusb_session_s session)
{
    const uint32_t token = size >= 7u ? read32(data + 3) : 0u;
    unsigned expected_state = V5_RECEIVING;
    if (size < 10u || size > 41u || !token ||
        !atomic_compare_exchange_strong_explicit(&transaction.state, &expected_state,
                                                  V5_EDITING, memory_order_acq_rel,
                                                  memory_order_acquire)) {
        reply(FACE_SEQUENCE_CONFIG_V5_PART, V5_INVALID, 0, token, session);
        return;
    }
    uint8_t status = V5_INVALID;
    const uint32_t offset = (uint32_t)data[7] * V5_CHUNK_BYTES;
    const uint8_t count = data[8];
    const uint8_t wanted = (uint8_t)(offset < transaction.new_length ?
        (transaction.new_length - offset < V5_CHUNK_BYTES ?
         transaction.new_length - offset : V5_CHUNK_BYTES) : 0u);
    if (same_session(session) && transaction.token == token &&
        data[7] == transaction.next_part && wanted && count == wanted &&
        size == (uint32_t)(9u + count)) {
        memcpy(transaction.staged + offset, data + 9, count);
        ++transaction.next_part;
        transaction.expires = atomic_load_explicit(&ticks, memory_order_relaxed) + V5_TTL_TICKS;
        status = V5_OK;
    }
    const uint8_t next = transaction.next_part;
    atomic_store_explicit(&transaction.state, V5_RECEIVING, memory_order_release);
    reply(FACE_SEQUENCE_CONFIG_V5_PART, status, next, token, session);
}

static void commit(const uint8_t *data, uint32_t size, webusb_session_s session)
{
    const uint32_t token = size >= 7u ? read32(data + 3) : 0u;
    unsigned expected = V5_RECEIVING;
    if (size != 7u || !token ||
        !atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
                                                  V5_EDITING, memory_order_acq_rel,
                                                  memory_order_acquire)) {
        reply(FACE_SEQUENCE_CONFIG_V5_COMMIT, V5_INVALID, 0, token, session);
        return;
    }
    uint8_t status = V5_OK;
    macro_v5_mode_policy_s policy;
    macro_v5_default_policy(&policy);
    if (!same_session(session) || transaction.token != token ||
        (uint32_t)transaction.next_part * V5_CHUNK_BYTES < transaction.new_length)
        status = V5_INVALID;
    else if (crc32_compute(transaction.staged, transaction.new_length) != transaction.new_crc)
        status = V5_CHECKSUM;
    else if (!macro_v5_decode(transaction.staged, transaction.new_length,
                              &policy, &decoded))
        status = V5_INVALID;
    if (status == V5_OK) {
        transaction.expires = atomic_load_explicit(&ticks, memory_order_relaxed) + V5_TTL_TICKS;
        atomic_store_explicit(&transaction.state, V5_QUEUED, memory_order_release);
        return; // The settings task acknowledges only after durable readback.
    }
    memset(&decoded, 0, sizeof(decoded));
    atomic_store_explicit(&transaction.state, V5_IDLE, memory_order_release);
    reply(FACE_SEQUENCE_CONFIG_V5_COMMIT, status, 0, token, session);
}

void face_sequence_v5_config_command(const uint8_t *data, uint32_t size,
                                     webusb_session_s session)
{
    if (!webusb_session_current(session) || !data || size < 3u ||
        data[0] != FACE_SEQUENCE_CONFIG_ID ||
        data[1] != FACE_SEQUENCE_CONFIG_V5_VERSION)
        return;
    const uint8_t op = data[2];
    if (op == FACE_SEQUENCE_CONFIG_V5_META || op == FACE_SEQUENCE_CONFIG_V5_CHUNK) {
        snapshot(data, size, session);
        return;
    }
    if (op == FACE_SEQUENCE_CONFIG_V5_BEGIN) {
        begin(data, size, session);
        return;
    }
    if (op == FACE_SEQUENCE_CONFIG_V5_PART) {
        part(data, size, session);
        return;
    }
    if (op == FACE_SEQUENCE_CONFIG_V5_COMMIT) {
        commit(data, size, session);
        return;
    }
    const uint32_t token = size >= 7u ? read32(data + 3) : 0u;
    unsigned expected = V5_RECEIVING;
    if (op == FACE_SEQUENCE_CONFIG_V5_CANCEL && size == 7u && token &&
        atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
                                                 V5_EDITING, memory_order_acq_rel,
                                                 memory_order_acquire)) {
        const bool allowed = same_session(session) && transaction.token == token;
        atomic_store_explicit(&transaction.state,
                              allowed ? V5_IDLE : V5_RECEIVING, memory_order_release);
        reply(op, allowed ? V5_OK : V5_INVALID, 0, token, session);
        return;
    }
    reply(op, V5_INVALID, 0, token, session);
}

void face_sequence_v5_config_tick(void)
{
    const uint32_t now = atomic_fetch_add_explicit(&ticks, 1u, memory_order_relaxed) + 1u;
    const unsigned state = atomic_load_explicit(&transaction.state, memory_order_acquire);
    if ((state == V5_RECEIVING || state == V5_QUEUED) &&
        (!webusb_session_current(transaction.session) ||
         (int32_t)(now - transaction.expires) >= 0)) {
        unsigned expected = state;
        (void)atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
            V5_IDLE, memory_order_acq_rel, memory_order_acquire);
    }
}

bool face_sequence_v5_config_task(void)
{
    unsigned expected = V5_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
                                                  V5_PROCESSING, memory_order_acq_rel,
                                                  memory_order_acquire))
        return false;
    const webusb_session_s session = transaction.session;
    const uint32_t token = transaction.token;
    uint16_t old_length = 0;
    uint32_t old_crc = 0;
    const uint8_t *old_bytes = NULL;
    uint8_t status = V5_OK;
    if (!same_session(session))
        status = V5_BUSY;
    else if (!current(&old_length, &old_crc, &old_bytes))
        status = V5_STORE_FAILED;
    else if (old_length != transaction.old_length || old_crc != transaction.old_crc)
        status = V5_CHANGED;
    else if (!old_bytes || old_length != transaction.new_length ||
             memcmp(old_bytes, transaction.staged, old_length) != 0) {
        const record_hal_part_s part = {
            .data = transaction.staged, .len = transaction.new_length
        };
        if (!same_session(session) ||
            !record_hal_write(RECORD_HAL_ID_FACE_SEQUENCE, &part, 1u))
            status = V5_STORE_FAILED;
    }
    if (status == V5_OK) {
        uint16_t read_length = 0;
        uint32_t read_crc = 0;
        const uint8_t *read_bytes = NULL;
        if (!current(&read_length, &read_crc, &read_bytes) ||
            read_length != transaction.new_length ||
            read_crc != transaction.new_crc ||
            !read_bytes || memcmp(read_bytes, transaction.staged, read_length) != 0)
            status = V5_STORE_FAILED;
    }
    // A flash operation may have committed even when its acknowledgement or
    // readback failed. If the newest durable record is V5, an old V4 writer
    // must not be allowed to replace it before the host resolves uncertainty.
    uint16_t durable_length = 0;
    uint32_t durable_crc = 0;
    const uint8_t *durable_bytes = NULL;
    if (current(&durable_length, &durable_crc, &durable_bytes) &&
        durable_bytes && durable_length >= MACRO_V5_HEADER_BYTES &&
        read16(durable_bytes + 4) == 5u)
        face_sequence_runtime_lock_for_v5();
    memset(&decoded, 0, sizeof(decoded));
    atomic_store_explicit(&transaction.state, V5_IDLE, memory_order_release);
    reply(FACE_SEQUENCE_CONFIG_V5_COMMIT, status, 0, token, session);
    return true;
}

void face_sequence_v5_config_fail_pending(void)
{
    unsigned expected = V5_QUEUED;
    if (!atomic_compare_exchange_strong_explicit(&transaction.state, &expected,
                                                  V5_PROCESSING, memory_order_acq_rel,
                                                  memory_order_acquire))
        return;
    const webusb_session_s session = transaction.session;
    const uint32_t token = transaction.token;
    atomic_store_explicit(&transaction.state, V5_IDLE, memory_order_release);
    reply(FACE_SEQUENCE_CONFIG_V5_COMMIT, V5_STORE_FAILED, 0, token, session);
}

#endif
