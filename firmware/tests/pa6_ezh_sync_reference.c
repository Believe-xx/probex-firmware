// SPDX-License-Identifier: BSD-3-Clause
/* Independent assembler for the no-CPU JTAG loop and its variants. */
#include "bunny_build.h"
#include <stdio.h>

static void pair(unsigned base, unsigned slot, unsigned rise)
{
    unsigned r = slot & 1;
    E_LDRB_PRE(1-r, GPO, 32+rise);
    E_LSR_ADD(GPO, base, r, 5);
    E_STRB_PRE(GPO, GPI, 1+8*slot);
    E_ROR_OR(GPO, GPO, r, 0);
    E_ANDOR(GPO, r, R4, base);
    E_STRB_POST(GPO, GPI, 1);
}

static void programs(void)
{
    E_TIGHT_LOOP(R6, R7);
    E_NOP;
    for (unsigned base = R2; base <= R3; ++base)
        for (unsigned slot = 0; slot < 4; ++slot) pair(base, slot, 0);
    E_NOP; E_NOP; E_AND_IMM(R5, GPI, 8);
    for (unsigned rise = 2; rise <= 6; rise += 2) pair(R2, 0, rise);
    E_NOP;
    for (unsigned r = 0; r < 2; ++r) {
        E_STRB_PRE(GPO, GPI, 1);
        E_LDRB_PRE(1-r, GPO, 8);
        E_LSR_XOR(GPO, GPO, r, 5);
        E_STRB_POST(GPO, GPI, 1);
        E_XOR_IMM(GPO, GPO, 0);
        E_FBIT_LSR_XOR(GPO, GPO, r, 29);
    }
    for (unsigned rise = 2; rise <= 6; rise += 2) {
        E_LDRB_PRE(R1, GPO, 8+rise);
        E_XOR_IMM(GPO, GPO, rise);
    }
    for (unsigned mask = 0; mask <= 6; mask += 2) {
        E_ADD_IMM(GPO, GPO, mask);
        E_ADD_IMM(GPO, GPO, 8+mask);
        E_XOR_IMM(GPO, GPO, 1+mask);
    }
    E_STRB(RA, R5, 0);
}

int main(int argc, char **argv)
{
    uint32_t words[110];
    unsigned n = bunny_build__relocate(words, 110, 0x04000000, programs);
    if (argc != 2 || n != 103) return 2;
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    for (unsigned i = 0; i < n; ++i)
        for (unsigned j = 0; j < 4; ++j)
            if (fputc((words[i] >> (8*j)) & 255, out) == EOF) return 1;
    return fclose(out) != 0;
}
