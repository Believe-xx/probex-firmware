// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"
#include <string.h>

_Static_assert(STAGE - APP == LIMIT - STAGE, "equal slots");
_Static_assert(sizeof(image_t) == 16, "manifest format");
static _Alignas(16) uint8_t page[PAGE];
static image_t receiving;
static uint32_t received;
/* At most one unmatched half per page, even if all odd blocks arrive first. */
static uint8_t mask[CAPACITY / PAGE];
static uint8_t half[CAPACITY / PAGE][PAGE / 2];

uint32_t crc32_update(uint32_t crc, const void *data, unsigned size)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (size--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

static bool sane(const image_t *m)
{
    return m->magic == MANIFEST && m->board == PA6_ID && m->size >= 2 * PAGE &&
           m->size <= CAPACITY && m->size % PAGE == 0;
}

static bool verify(uint32_t base, const image_t *m)
{
    uint32_t crc = 0;
    for (unsigned pos = 0; pos < m->size; pos += PAGE) {
        if (!page_read(base + pos, page)) return false;
        if (pos == 0) {
            uint32_t v[2];
            memcpy(v, page, sizeof(v));
            if (v[0] != 0x20031800 || !(v[1] & 1) ||
                v[1] < APP + PAGE || v[1] >= APP + m->size) return false;
        }
        crc = crc32_update(crc, page, PAGE);
    }
    return crc == m->crc;
}

static bool valid(uint32_t base, image_t *m)
{
    if (!page_read(base + CAPACITY, page)) return false;
    memcpy(m, page, sizeof(*m));
    return sane(m) && verify(base, m);
}

static bool commit(uint32_t addr, const image_t *m)
{
    memset(page, 0, PAGE);
    memcpy(page, m, sizeof(*m));
    return page_write(addr, page);
}

/* A durable pending record is the redo log. Never start overwriting the
 * running slot on the strength of a header alone. */
bool select_app(void)
{
    image_t old, next;
    bool bootable = valid(APP, &old);
    if (!valid(STAGE, &next)) return bootable;
    if (!bootable || memcmp(&old, &next, sizeof(old))) {
        if (!page_erase(ACTIVE_META)) return false;
        for (unsigned pos = 0; pos < next.size; pos += PAGE) {
            if (!page_read(STAGE + pos, page) || !page_write(APP + pos, page)) return false;
        }
        if (!verify(APP, &next) || !commit(ACTIVE_META, &next)) return false;
    }
    return page_erase(PENDING_META);
}

void transfer_clear(void)
{
    memset(mask, 0, sizeof(mask));
    received = 0;
}

bool receive_block(const uint8_t *sector)
{
    uint32_t h[8], tags[6], end;
    memcpy(h, sector, sizeof(h));
    memcpy(tags, sector + 288, sizeof(tags));
    memcpy(&end, sector + 508, 4);
    /* UF2 family + extension tags: device type, PA6 length/CRC, terminator. */
    image_t m = {MANIFEST, tags[1], tags[3], tags[4]};
    if (h[0] != 0x0a324655 || h[1] != 0x9e5d5157 || end != 0x0ab16f30 ||
        h[2] != 0xa000 || h[7] != 0x2abc77ec || h[4] != 256 ||
        tags[0] != 0xc8a72908 || tags[2] != 0x6192df0c || tags[5] || !sane(&m) ||
        h[6] != m.size / 256 || h[5] >= h[6] || h[3] != APP + h[5] * 256)
        return false;
    if (!received) {
        if (!page_erase(PENDING_META)) return false;
        receiving = m;
    } else if (memcmp(&receiving, &m, sizeof(m))) return false;
    unsigned i = h[5] / 2, offset = (h[5] & 1) * 256, bit = 1U << (h[5] & 1);
    const uint8_t *payload = sector + 32;
    if (mask[i] & bit) {
        if (mask[i] == 3) {
            if (!page_read(STAGE + i * PAGE, page)) return false;
            return !memcmp(page + offset, payload, 256);
        }
        return !memcmp(half[i], payload, 256);
    }
    if (!mask[i]) {
        memcpy(half[i], payload, 256);
    } else {
        memcpy(page + offset, payload, 256);
        memcpy(page + (offset ^ 256), half[i], 256);
        if (!page_write(STAGE + i * PAGE, page)) return false;
    }
    mask[i] |= bit;
    ++received;
    return true;
}

bool transfer_complete(void)
{
    return received && received == receiving.size / 256;
}

bool seal_transfer(void)
{
    return transfer_complete() && verify(STAGE, &receiving) && commit(PENDING_META, &receiving);
}
