#include "lzss.h"
#include <string.h>

static unsigned key(const uint8_t *q)
{
    return ((q[0] * 251u + q[1]) * 251u + q[2]) & (LZSS_HASH - 1);
}
static size_t match(const uint8_t *src, size_t n, size_t i,
                    uint16_t hash[LZSS_HASH], size_t *distance)
{
    if (n - i < 3) return 0;
    unsigned h = key(src + i);
    size_t prev = hash[h];
    if (prev >= i || i - prev > LZSS_BLOCK) return 0;
    size_t m = 0;
    while (m < 18 && i + m < n && src[prev + m] == src[i + m]) ++m;
    *distance = i - prev;
    return m >= 3 ? m : 0;
}
size_t lzss_encode(const uint8_t *src, size_t n, uint8_t *dst, size_t space,
                   uint16_t hash[LZSS_HASH])
{
    if (n < 2 || n > LZSS_BLOCK) return 0;
    size_t limit = space < n ? space : n - 1;
    memset(hash, 0xff, LZSS_HASH * sizeof *hash);
    size_t i = 0, out = 0;
    while (i < n) {
        if (out == limit) return 0;
        size_t flag_at = out++;
        uint8_t flags = 0;
        for (unsigned bit = 0; bit < 8 && i < n; ++bit) {
            size_t dist = 0;
            size_t m = match(src, n, i, hash, &dist);
            if (m) {
                if (limit - out < 2) return 0;
                unsigned code = (unsigned)(((dist - 1) << 4) | (m - 3));
                dst[out++] = (uint8_t)code;
                dst[out++] = (uint8_t)(code >> 8);
                flags |= (uint8_t)(1u << bit);
            } else {
                if (out == limit) return 0;
                dst[out++] = src[i];
                m = 1;
            }
            size_t stop = i + m;
            for (; i < stop; ++i)
                if (n - i >= 3) hash[key(src + i)] = (uint16_t)i;
        }
        dst[flag_at] = flags;
    }
    return out;
}
bool lzss_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t expected)
{
    if (!expected || expected > LZSS_BLOCK || n >= expected) return false;
    size_t i = 0, out = 0;
    while (out < expected) {
        if (i == n) return false;
        uint8_t flags = src[i++];
        unsigned bit = 0;
        for (; bit < 8 && out < expected; ++bit) {
            if (!(flags & (1u << bit))) {
                if (i == n) return false;
                dst[out++] = src[i++];
                continue;
            }
            if (n - i < 2) return false;
            unsigned code = (unsigned)src[i] | ((unsigned)src[i+1] << 8);
            i += 2;
            size_t dist = (code >> 4) + 1u, len = (code & 15u) + 3u;
            if (dist > out || len > expected - out) return false;
            while (len--) { dst[out] = dst[out-dist]; ++out; }
        }
        if ((unsigned)flags >> bit) return false; /* unused bits must be zero */
    }
    return i == n;
}
