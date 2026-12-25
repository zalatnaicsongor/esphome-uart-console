#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LZSS_BLOCK = 4096, LZSS_HASH = 1024 };

/* Independent 4 KiB blocks. Eight tokens per flag byte (bit 1 = match);
 * literals are one byte; matches encode distance-1 (12 bits) and length-3
 * (4 bits). Zero means use the original raw data instead. */
size_t lzss_encode(const uint8_t *src, size_t n, uint8_t *dst, size_t space,
                   uint16_t hash[LZSS_HASH]);
bool lzss_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t expected);
