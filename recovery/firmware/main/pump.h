#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum { COMMAND_CHUNK = 64 };
struct pump {
    uint8_t cmd[COMMAND_CHUNK]; size_t pos, end; bool active;
    uint8_t *history; size_t cap, head, used;
    uint64_t captured, evicted, submitted;
};
typedef size_t (*transfer_fn)(uint8_t *, size_t);
struct io_ops { transfer_fn host_read, uart_write, uart_read, host_write; };
void pump_init(struct pump *p, uint8_t *storage, size_t cap);
void pump_session(struct pump *p, bool open);
void pump_step(struct pump *p, const struct io_ops *io);
