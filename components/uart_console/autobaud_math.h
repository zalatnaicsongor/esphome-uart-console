#ifndef AUTOBAUD_MATH_H
#define AUTOBAUD_MATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Typical asynchronous serial console rates. Hardware pulse timing selects
// one only when the evidence agrees; otherwise try these rates in order.
static const uint32_t auto_rates[] = {
    115200, 57600, 38400, 19200, 9600, 230400, 460800,
    4800, 2400, 921600, 1000000, 500000, 576000, 1200
};
#define AUTO_RATE_COUNT (sizeof(auto_rates) / sizeof(auto_rates[0]))

typedef struct {
    uint32_t clock_hz, low, high, pos, neg, edges;
} edge_measure_t;

// S3 minimum pulse counters are 12 bits. Driver returns adjusted values and
// may leave the remaining fields unadjusted after a saturation. Treat a
// saturated value as a lower bound, never as an ordinary measurement.
static inline bool pulse_near(uint32_t ticks, uint32_t clk, uint32_t rate, uint32_t bits)
{
    if (!ticks || ticks >= 4095) return false;
    uint64_t measured = (uint64_t)ticks * rate;
    uint64_t expected = (uint64_t)bits * clk;
    uint64_t err = measured > expected ? measured - expected : expected - measured;
    return err * 100 <= expected * 10;
}

static inline bool edge_near(uint32_t ticks, uint32_t clk, uint32_t rate)
{
    // At 19200 baud and 40 MHz, two-bit intervals exceed the 12-bit range.
    return pulse_near(ticks, clk, rate, 2) ||
           (ticks >= 4095 && (uint64_t)4095 * rate <= (uint64_t)clk * 2);
}

static inline uint32_t auto_hint(edge_measure_t m)
{
    if (!m.clock_hz || m.edges < 8 || m.low >= 4095 || m.high >= 4095) return 0;
    uint32_t best = 0;
    uint64_t best_error = UINT64_MAX;
    for (size_t i = 0; i < AUTO_RATE_COUNT; ++i) {
        uint32_t r = auto_rates[i];
        if (pulse_near(m.low, m.clock_hz, r, 1) &&
            pulse_near(m.high, m.clock_hz, r, 1) &&
            edge_near(m.pos, m.clock_hz, r) &&
            edge_near(m.neg, m.clock_hz, r)) {
            uint64_t expected = (uint64_t)m.clock_hz * 2;
            uint64_t measured = (uint64_t)(m.low + m.high) * r;
            uint64_t error = measured > expected ? measured - expected : expected - measured;
            if (error < best_error) { best_error = error; best = r; }
            else if (error == best_error) best = 0;
        }
    }
    return best;
}

typedef struct {
    uint32_t printable;
    uint8_t first;
    bool distinct, any, bad;
} ascii_sample_t;

static inline void ascii_observe(ascii_sample_t *s, uint8_t c)
{
    s->any = true;
    if (c >= 0x21 && c <= 0x7e) {
        if (!s->printable) s->first = c;
        else if (c != s->first) s->distinct = true;
        if (s->printable < UINT32_MAX) ++s->printable;
    } else if (c != ' ' && c != '\r' && c != '\n' && c != '\t' && c != 0x1b) {
        s->bad = true;
    }
}

// A baud hypothesis alone is not a lock. For low-rate/sparse streams whose
// hardware periods saturate or disagree, demand stronger text evidence.
static inline bool auto_confident(ascii_sample_t s, uint32_t rate, uint32_t hint)
{
    if (s.bad || (hint && hint != rate)) return false;
    return hint == rate ? s.printable >= 2 : s.printable >= 6 && s.distinct;
}

#endif
