#include "pump.h"
#include <string.h>
static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
void pump_init(struct pump *p, uint8_t *storage, size_t cap)
{
    *p = (struct pump){ .history = storage, .cap = cap };
}
void pump_session(struct pump *p, bool open)
{
    p->active = open;
    p->pos = p->end = 0; /* Pending operator input is never replayed. */
}
static void capture(struct pump *p, uint8_t *bytes, size_t len)
{
    p->captured += len;
    if (len >= p->cap) {
        size_t skip = len - p->cap;
        p->evicted += p->used + skip;
        memcpy(p->history, bytes + skip, p->cap);
        p->head = 0; p->used = p->cap;
        return;
    }
    size_t room = p->cap - p->used;
    if (len > room) {
        size_t skip = len - room;
        p->evicted += skip;
        p->head = (p->head + skip) % p->cap; p->used -= skip;
    }
    size_t tail = (p->head + p->used) % p->cap;
    size_t first = min_size(len, p->cap - tail);
    memcpy(p->history + tail, bytes, first);
    memcpy(p->history, bytes + first, len - first);
    p->used += len;
}
void pump_step(struct pump *p, const struct io_ops *io)
{
    /* Service UART even when the host never raised DTR. The four-read limit
     * bounds lock time under sustained RX and leaves room for operator input. */
    uint8_t raw[256];
    for (unsigned i = 0; i < 4; ++i) {
        size_t n = io->uart_read(raw, sizeof raw);
        if (!n) break;
        capture(p, raw, n);
        if (n < sizeof raw) break;
    }
    if (!p->active) return;
    if (p->pos == p->end) {
        p->pos = 0; p->end = io->host_read(p->cmd, sizeof p->cmd);
    }
    if (p->pos < p->end)
        p->pos += io->uart_write(p->cmd + p->pos, p->end - p->pos);
    if (p->used) {
        size_t want = min_size(p->used, p->cap - p->head);
        /* Submit at most one short FS packet per service tick. */
        size_t out = io->host_write(p->history + p->head, min_size(want, 63));
        p->submitted += out;
        p->head = (p->head + out) % p->cap; p->used -= out;
    }
}
