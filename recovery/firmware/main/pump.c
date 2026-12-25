#include "pump.h"
#include <string.h>

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
bool pump_init(struct pump *p, void *storage, size_t cap)
{
    if (!storage || (uintptr_t)storage % _Alignof(struct block) || cap < 32768
        || cap > UINT32_MAX) return false;
    size_t records = min_size(MAX_RECORDS, cap / 512);
    size_t index_bytes = records * sizeof(struct block);
    size_t scratch = 3 * LZSS_BLOCK + LZSS_HASH * sizeof(uint16_t);
    if (cap - index_bytes < scratch + LZSS_BLOCK) return false;
    uint8_t *b = storage;
    *p = (struct pump){
        .index = storage, .index_cap = records, .cap = cap,
        .hash = (uint16_t *)(b + index_bytes),
        .pending = b + index_bytes + LZSS_HASH * sizeof(uint16_t),
        .arena_cap = cap - index_bytes - scratch
    };
    p->encoded = p->pending + LZSS_BLOCK;
    p->decoded = p->encoded + LZSS_BLOCK;
    p->arena = p->decoded + LZSS_BLOCK;
    return true;
}
void pump_session(struct pump *p, bool open)
{
    p->active = open;
    p->pos = p->end = 0; /* Pending operator input is never replayed. */
}
const struct block *pump_block(const struct pump *p, uint64_t seq)
{
    if (seq < p->first_seq || seq - p->first_seq >= p->count) return NULL;
    return &p->index[(p->head + (size_t)(seq - p->first_seq)) % p->index_cap];
}
uint64_t pump_oldest_ms(const struct pump *p)
{
    if (p->count) return p->index[p->head].first_ms;
    return p->pending_end > p->pending_pos ? p->pending_first : 0;
}
uint64_t pump_newest_ms(const struct pump *p)
{
    if (p->pending_end > p->pending_pos) return p->pending_last;
    const struct block *last = p->count ? pump_block(p, p->first_seq + p->count - 1) : NULL;
    return last ? last->last_ms : 0;
}
static void arena_copy_out(const struct pump *p, uint32_t start, uint8_t *dst, size_t n)
{
    size_t first = min_size(n, p->arena_cap - start);
    memcpy(dst, p->arena + start, first);
    memcpy(dst + first, p->arena, n - first);
}
static void pop(struct pump *p)
{
    p->stored -= p->index[p->head].stored;
    p->head = (p->head + 1) % p->index_cap;
    --p->count;
    ++p->first_seq;
    p->decoded_head = false;
}
static void evict(struct pump *p)
{
    const struct block *b = &p->index[p->head];
    size_t lost = b->logical - b->sent;
    p->evicted += lost;
    p->queued -= lost;
    pop(p);
}
static void seal(struct pump *p)
{
    const uint8_t *raw = p->pending + p->pending_pos;
    size_t n = p->pending_end - p->pending_pos;
    if (!n) return;
    size_t coded = lzss_encode(raw, n, p->encoded, LZSS_BLOCK, p->hash);
    const uint8_t *data = coded ? p->encoded : raw;
    size_t len = coded ? coded : n;
    while (p->stored + len > p->arena_cap || p->count == p->index_cap) evict(p);
    size_t first = min_size(len, p->arena_cap - p->tail);
    memcpy(p->arena + p->tail, data, first);
    memcpy(p->arena, data + first, len - first);
    p->index[(p->head + p->count) % p->index_cap] = (struct block){
        .start = (uint32_t)p->tail, .logical = (uint16_t)n, .stored = (uint16_t)len,
        .first_ms = p->pending_first, .last_ms = p->pending_last
    };
    p->tail = (p->tail + len) % p->arena_cap;
    ++p->count;
    p->stored += len;
    p->pending_pos = p->pending_end = 0;
}
static void capture(struct pump *p, const uint8_t *data, size_t n, uint64_t now_ms)
{
    p->captured += n;
    p->queued += n;
    if (p->pending_end && now_ms - p->pending_first >= BLOCK_AGE_MS) seal(p);
    while (n) {
        if (!p->pending_end) p->pending_first = now_ms;
        p->pending_last = now_ms;
        size_t write = min_size(n, LZSS_BLOCK - p->pending_end);
        memcpy(p->pending + p->pending_end, data, write);
        p->pending_end += write;
        data += write; n -= write;
        if (p->pending_end == LZSS_BLOCK) seal(p);
    }
}
static bool decode_head(struct pump *p)
{
    const struct block *b = &p->index[p->head];
    if (p->decoded_head) return true;
    if (b->stored == b->logical) {
        arena_copy_out(p, b->start, p->decoded, b->logical);
    } else {
        arena_copy_out(p, b->start, p->encoded, b->stored);
        if (!lzss_decode(p->encoded, b->stored, p->decoded, b->logical)) {
            ++p->decode_errors;
            evict(p);
            return false;
        }
    }
    p->decoded_head = true;
    return true;
}
static void output(struct pump *p, transfer_fn write)
{
    /* At most one short full-speed USB packet per service tick. Never count
     * rejected bytes as submitted, and maintain FIFO order across wraps. */
    size_t n = 0;
    if (p->count) {
        if (!decode_head(p)) return;
        struct block *b = &p->index[p->head];
        n = write(p->decoded + b->sent, min_size(b->logical - b->sent, 63));
        b->sent += (uint16_t)n;
        if (b->sent == b->logical) pop(p);
    } else if (p->pending_end > p->pending_pos) {
        /* No age/size delay in the live path: drain unsealed bytes directly. */
        n = write(p->pending + p->pending_pos, min_size(p->pending_end - p->pending_pos, 63));
        p->pending_pos += n;
        if (p->pending_pos == p->pending_end) p->pending_pos = p->pending_end = 0;
    }
    p->submitted += n;
    p->queued -= n;
}
void pump_step(struct pump *p, const struct io_ops *io, uint64_t now_ms)
{
    uint8_t raw[256];
    for (unsigned i = 0; i < 4; ++i) {
        size_t n = io->uart_read(raw, sizeof raw);
        if (!n) break;
        capture(p, raw, n, now_ms);
        if (n < sizeof raw) break;
    }
    if (!p->active) return;
    if (p->pos == p->end) {
        p->pos = 0; p->end = io->host_read(p->cmd, sizeof p->cmd);
    }
    if (p->pos < p->end)
        p->pos += io->uart_write(p->cmd + p->pos, p->end - p->pos);
    output(p, io->host_write);
}
