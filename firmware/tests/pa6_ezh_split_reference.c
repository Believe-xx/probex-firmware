// SPDX-License-Identifier: BSD-3-Clause
/* Offline independent assembler for the fixed split-phase programs. */
#include "bunny_build.h"
#include <stdio.h>

static void raw(unsigned width)
{
    const unsigned ptr[] = { R2, R4, R3, R5 };
    E_TIGHT_LOOP(R6, R7);
    E_NOP;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned r = i & 1;
        E_ROR_OR(GPO, GPO, r, 5);
        E_LSR_ADD(GPO, ptr[i], r, 5);
        E_LDRB_PRE(1 - r, GPO, 1);
        for (unsigned j = 0; j < 6/width - 1; ++j) {
            unsigned rot = width == 2 ? 2*j : (j+30)%32;
            E_ROR_OR(GPO, GPO, r, rot);
            E_ROR_AND(GPO, RA, r, rot);
            E_OR_IMM(GPO, GPO, 1);
        }
    }
}

static void high(void) { E_COND_OR_IMM(ZE, GPO, GPO, 1); }
static void low(void) { E_COND_LOAD_IMM(ZE, GPO, 0); }
static void sample(void) { E_COND_AND_IMM(ZE, GPO, GPI, 4); }
static void emit(unsigned reg, unsigned bit)
{
    unsigned rot = (bit + 30) % 32;
    E_COND_ROR_OR(ZE, GPO, GPO, reg, rot);
    E_COND_ROR_AND(ZE, GPO, R4, reg, rot);
    high();
}

static void transaction(bool read, int stride)
{
    for (unsigned j = 0; j < 8; ++j) emit(R0, j);
    E_COND_LOAD_IMM(ZE, GPD, 1);
    E_COND_LOAD_IMM(ZE, GPO, 4);
    high();
    E_COND_PER_WRITE(ZE, R7, 0x8e280);
    low(); high();
    E_NOP; low(); high();
    E_COND_LOAD_IMM(ZE, R5, 0);
    low(); high();
    E_COND_LOAD_IMM(ZE, R6, 21);
    low(); high();
    E_NOP; sample(); high();
    E_COND_LSL_XOR(ZE, R5, R6, GPO, 2);
    sample();
    E_COND_LSL_OR(ZE, GPO, R5, GPO, 1);
    E_COND_AND_IMM(ZE, R6, GPO, 24);
    E_COND_ANDORS(ZE, GPO, GPI, R4, R6);
    if (read) {
        for (unsigned j = 0; j < 33; ++j) {
            high();
            if (j) { E_COND_STRB_POST(ZE, R2, GPO, 1); }
#ifdef SWD_CHAIN
            else { E_COND_GOTO_REG(NZ, RA); }
#else
            else { E_NOP; }
#endif
            sample();
        }
    }
    high();
    if (read) { E_COND_STRB_POST(ZE, R2, GPO, 4); }
#ifdef SWD_CHAIN
    else { E_COND_GOTO_REG(NZ, RA); }
#else
    else { E_NOP; }
#endif
    low(); high();
    E_COND_PER_WRITE(ZE, R7, 0x8e200);
    low(); high();
    E_NOP;
    if (read) { low(); }
    else { E_COND_ROR_AND(ZE, GPO, R4, R1, 30); }
    high();
    E_COND_LOAD_IMM(ZE, GPD, 5);
    E_COND_AND_IMM(ZE, GPO, GPO, 6);
    high();
    if (!read) {
        for (unsigned i = 1; i < 32; ++i) emit(R1, i);
        emit(R3, 0);
        E_NOP; low(); high();
    }
    for (unsigned j = 0; j < 7; ++j) {
#ifdef SWD_CHAIN
        int skip = read ? 9 : 0;
        if (j == 0) { E_COND_LDR_POST(ZE, R0, R2, 1); }
        else if (j == 1) { E_COND_LDR_POST(ZE, R1, R2, 1); }
        else if (j == 2) { E_COND_LDR_POST(ZE, R3, R2, 1); }
        else if (j == 3) { E_COND_LDR_POST(ZE, R5, R2, stride-skip-3); }
        else if (j == 4) { E_COND_STR(ZE, R2, R4, skip-stride); }
        else if (j == 6) { E_COND_GOTO_REG(UNS, R5); }
#else
        if (j == 0) { E_COND_LDR_POST(ZE, R0, R2, read ? stride-9 : 1); }
        else if (!read && j == 1) { E_COND_LDR_POST(ZE, R1, R2, 1); }
        else if (!read && j == 2) { E_COND_LDR_POST(ZE, R3, R2, stride-2); }
        else if (j == 4) { E_COND_STR(ZE, R2, R4, (read ? 9 : 0)-stride); }
#endif
        else { E_NOP; }
        low(); high();
    }
}

static void programs(void)
{
#ifdef SWD_CHAIN
    transaction(false, 13);
    transaction(true, 13);
    E_TIGHT_LOOP(R6, R7);
    E_NOP;
    E_OR_IMM(GPO, GPO, 1);
    E_STRB_POST(R2, GPO, 1);
    E_AND_IMM(GPO, GPI, 4);
    E_NOP;
    E_STRB_POST(R2, GPO, 1);
    E_AND_IMM(GPO, GPI, 4);
    E_STRB_POST(R2, GPO, 1);
#else
    raw(2);
    raw(1);
    for (unsigned read = 0; read <= 1; ++read) {
        E_TIGHT_LOOP(R5, R6);
        E_NOP;
        transaction(read, 16);
        transaction(read, -16);
    }
#endif
}

int main(int argc, char **argv)
{
    uint32_t words[900];
    unsigned count = bunny_build__relocate(words, 900, 0x04000000, programs);
#ifdef SWD_CHAIN
    if (argc != 2 || count != 369) return 2;
#else
    if (argc != 2 || count != 836) return 2;
#endif
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned j = 0; j < 4; ++j)
            if (fputc((words[i] >> (8*j)) & 255, out) == EOF) return 1;
    return fclose(out) != 0;
}
