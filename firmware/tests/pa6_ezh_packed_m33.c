// SPDX-License-Identifier: BSD-3-Clause
// Offline CPU1 cost model. No peripheral or firmware entry points.
#include <stdint.h>

/* A group of three LSB-first TDI/TMS pairs occupies bits 7:6, 2:1,
 * 4:3. Bit 5 must stay zero for the low phase of LSR_ADD. */
static inline uint8_t pack(unsigned bits)
{
    // The four low-bit pairs select the leading symbol.
#define ROW(x) (x), (x)+64, (x)+128, (x)+192
    static const uint8_t table[64] = {
        ROW(0), ROW(2), ROW(4), ROW(6), ROW(8), ROW(10), ROW(12), ROW(14),
        ROW(16), ROW(18), ROW(20), ROW(22), ROW(24), ROW(26), ROW(28), ROW(30)
    };
#undef ROW
    return table[bits & 63];
}

static inline void append(uint8_t *slot, unsigned *prev, unsigned raw)
{
    unsigned next = pack(raw);
    slot[1 + (*prev >> 5)] = next;
    *prev = next;
}

unsigned prepare(const uint8_t *raw, uint8_t *slot, unsigned clocks)
{
    if (!clocks || clocks > 32708) return 256;
    unsigned first = 0, prev = 0, left = clocks;
    while (left >= 12) {
        unsigned data = raw[0] | (raw[1] << 8) | (raw[2] << 16);
        if (left == clocks) {
            first = prev = pack(data);
        } else {
            append(slot, &prev, data);
            slot += 8;
        }
        append(slot, &prev, data >> 6);
        append(slot + 8, &prev, data >> 12);
        append(slot + 16, &prev, data >> 18);
        raw += 3;
        slot += 24;
        left -= 12;
    }
    if (left) {
        unsigned data = raw[0];
        if (left > 4) data |= raw[1] << 8;
        if (left > 8) data |= raw[2] << 16;
        data &= (1u << (left*2)) - 1u;
        for (unsigned i = 0; i < left; i += 3, data >>= 6) {
            if (!i && left == clocks) {
                first = prev = pack(data);
            } else {
                append(slot, &prev, data);
                slot += 8;
            }
        }
    }
    append(slot, &prev, 0);  // final benign prefetch
    return first;
}

/* Each sample byte contains unrelated GPI bits. Never export them. */
static inline unsigned three(const uint8_t *p)
{
    // Three TDO bits at positions 3, 19 and 27 gather into 29..31.
    uint32_t samples;
    __builtin_memcpy(&samples, p, 4);
    uint32_t lanes = samples & 0x08080008u;
    return (lanes * ((1u << 26) | (1u << 11) | (1u << 4))) >> 29;
}

void collect(const uint8_t *slot, uint8_t *tdo, unsigned clocks)
{
    if (clocks > 32708) return;
    while (clocks >= 24) {
        unsigned bits = 0;
#pragma GCC unroll 8
        for (unsigned i = 0; i < 8; i++) bits |= three(slot + 8*i) << (3*i);
        tdo[0] = bits;
        tdo[1] = bits >> 8;
        tdo[2] = bits >> 16;
        tdo += 3;
        slot += 64;
        clocks -= 24;
    }
    unsigned bits = 0;
    for (unsigned i = 0; i < clocks; i++)
        bits |= ((slot[(i/3)*8 + (i%3 ? i%3+1 : 0)] >> 3) & 1u) << i;
    for (unsigned i = 0; i < clocks; i += 8) *tdo++ = bits >> i;
}
