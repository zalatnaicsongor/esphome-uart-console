#pragma once
#include "lzss.h"

enum { COMMAND_CHUNK = 64, BLOCK_AGE_MS = 5000, MAX_RECORDS = 4096 };

struct block {
    uint64_t first_ms, last_ms;
    uint32_t start;
    uint16_t logical, stored, sent;
};
struct pump {
    uint8_t cmd[COMMAND_CHUNK]; size_t pos, end; bool active;
    struct block *index; size_t index_cap, head, count;
    uint8_t *arena, *pending, *encoded, *decoded;
    uint16_t *hash; size_t cap, arena_cap, tail, stored;
    size_t pending_pos, pending_end, queued;
    uint64_t first_seq, pending_first, pending_last;
    uint64_t captured, evicted, submitted, decode_errors;
    bool decoded_head;
};
typedef size_t (*transfer_fn)(uint8_t *, size_t);
struct io_ops { transfer_fn host_read, uart_write, uart_read, host_write; };
/* Storage must be aligned for struct block and uint16_t. All variable-size
 * archive/index/scratch allocations are carved from this one fixed budget. */
bool pump_init(struct pump *p, void *storage, size_t cap);
void pump_session(struct pump *p, bool open);
void pump_step(struct pump *p, const struct io_ops *io, uint64_t now_ms);
const struct block *pump_block(const struct pump *p, uint64_t seq);
uint64_t pump_oldest_ms(const struct pump *p);
uint64_t pump_newest_ms(const struct pump *p);
