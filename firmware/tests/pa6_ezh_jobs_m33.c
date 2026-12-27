// SPDX-License-Identifier: BSD-3-Clause
// Offline CPU1 ABI fixture. One exclusive, prevalidated target context.
// The caller owns the aligned zero-copy payload until collect succeeds.
#include <stdint.h>

struct request {
    uint32_t kind, ptr, count, address, select, select1, high;
};

struct job {
    volatile uint32_t door;
    struct request request;
    volatile uint32_t cancel, result, remaining, diag, retry, polls, saved, next, dirty, stack;
};

_Static_assert(sizeof(struct job) == 18 * 4, "mailbox layout");

uint32_t submit(struct job *box, const struct request *r, uint32_t rv, uint32_t v2)
{
    if (box->door || box->dirty || r->kind > 8 || (r->kind >= 2) != rv ||
        !r->count || r->count > 256 || r->ptr != 0x20018400u)
        return 0;
    if (r->kind <= 1) {
        if ((r->address & 3) || ((!v2 || r->high == UINT32_MAX) &&
            r->address > UINT32_MAX - (4 * r->count - 1)) ||
            (v2 ? ((r->select & 4095) != 0xd00 || r->select1 >> 20)
                : (r->select << 8 || r->select1 || r->high)))
            return 0;
    } else if (r->high || (r->kind != 2 && ((r->address & 3) ||
               r->count > (r->kind >= 7 ? 64u : 256u) ||
               r->address > UINT32_MAX - r->count * (r->kind >= 7 ? 16u : 4u)))) {
        return 0;
    }
    box->request = *r;
    box->cancel = box->diag = 0;
    box->result = UINT32_MAX;
    __asm__ volatile("dmb" ::: "memory");
    box->door = 1;
    return 1;
}

// Any error quarantines the batch and the link, including uncertain writes.
// Returning an output pointer is the only way to publish read data.
uint32_t collect(struct job *box)
{
    const uint32_t door = box->door;
    if (door != 2)
        return 0;
    __asm__ volatile("dmb" ::: "memory");
    if (box->result || box->dirty || box->remaining || box->cancel)
        return 0;
    uint32_t ptr = box->request.ptr;
    __asm__ volatile("dmb" ::: "memory");
    box->door = 0;
    return ptr;
}
