// SPDX-License-Identifier: BSD-3-Clause
/* Offline independent assembler for the complete dictionary alphabet. */
#include "bunny_build.h"
#include <stdio.h>

#if defined(THREE_DROPS)
#define NWORDS 583
#elif defined(CROSS_WINDOWS)
#define NWORDS 578
#elif defined(SHARED_WINDOWS)
#define NWORDS 515
#elif defined(STREAM_ENDS)
#define NWORDS 344
#elif defined(LOOKAHEAD)
#define NWORDS 159
#else
#define NWORDS 78
#endif

static void alphabet(void)
{
    E_NOP;
    E_STRB_POST(GPO, GPI, 1);
    E_STRB_PRE(GPO, GPI, 1);
    E_AND_IMM(R5, GPI, 8);
    E_STRB(R0, R5, 252);
    for (unsigned i = 0; i <= 6; i += 2) {
        E_LDRB_PRE(RA, GPO, 8+i);
        E_OR_IMM(GPO, GPO, i);
    }
    for (int i = -15; i <= 7; i += 2)
        E_ADD_IMM(GPO, GPO, i & 4095);
    for (unsigned reg = R0; reg <= R7; ++reg)
        for (unsigned shift = 5; shift <= 9; ++shift)
            E_LSL_ADDS(PC, reg, RA, shift);
    E_MOVS(PC, RA);
    for (unsigned reg = 1; reg <= 6; ++reg)
        E_TIGHT_LOOP(reg, R7);
    for (unsigned symbol = 2; symbol <= 4; symbol += 2) {
        E_ADD_IMM(GPO, GPO, symbol);
        E_ADD_IMM(GPO, GPO, 8+symbol);
        E_AND_IMM(GPO, GPO, 4096-8+symbol);
    }
#ifdef LOOKAHEAD
    for (unsigned i = 0; i <= 6; i += 2)
        E_LDRB_PRE(CFM, GPO, 16+i);
    for (unsigned reg = R0; reg <= R7; ++reg)
        for (unsigned shift = 5; shift <= 9; ++shift)
            E_LSL_ADDS(PC, reg, CFM, shift);
    E_TIGHT_LOOP(R4, RA);
    E_ROR_ORS(GPO, GPO, R3, 1);
    E_AND(GPO, GPO, R2);
    E_ADD(GPO, GPO, R1);
    for (unsigned i = 0; i <= 6; i += 2)
        E_LDRB_PRE(RA, GPO, 16+i);
    for (int i = -23; i < -15; i += 2)
        E_ADD_IMM(GPO, GPO, i & 4095);
    E_SUB(GPO, GPO, R1);
    for (unsigned reg = R1; reg <= R3; reg += 2)
        for (unsigned i = 2; i <= 4; i += 2)
            E_LDRB_PRE(reg, GPO, 16+i);
    for (unsigned shift = 3; shift <= 9; ++shift)
        E_COND_LSL_ADDS(PO, PC, R0, RA, shift);
    for (unsigned shift = 3; shift <= 9; ++shift)
        E_COND_LSL_ADDS(PO, PC, PC, RA, shift);
    for (unsigned reg = R5; reg <= R7; ++reg)
        E_TIGHT_LOOP(reg, RA);
    E_COND_RLSL_ADDS(PO, PC, R0, RA, R3);
    E_COND_RLSL_ADDS(PO, PC, PC, RA, R3);
    E_COND_RLSL_ADDS(PO, PC, CFM, RA, R3);
#endif
#ifdef STREAM_ENDS
    const unsigned ends[] = {R1, R3, R4, R5, R6, R7, CFM};
    for (unsigned i = 0; i < sizeof ends / sizeof ends[0]; ++i) {
        E_LDR_POST(ends[i], R2, 1);
        E_TIGHT_LOOP(ends[i], RA);
    }
    E_LSL_ADDS(PC, R0, RA, 10);
    for (unsigned n = 1; n <= 170; ++n)
        E_ADD_IMM(CFM, PC, 12*n);
#endif
#ifdef SHARED_WINDOWS
    E_TIGHT_LOOP(RA, CFM);
    for (unsigned n = 1; n <= 170; ++n)
        E_ADD_IMM(RA, PC, 12*n);
#endif
#ifdef CROSS_WINDOWS
    E_SUB(GPO, GPO, R3);
    E_STRB_POST(GPO, GPI, 9);
    for (unsigned symbol = 0; symbol <= 6; symbol += 2)
        E_AND_IMM(GPO, GPO, 4096-8+symbol);
    for (unsigned src = 0; src < 2; ++src)
        for (unsigned reg = R0; reg <= R7; ++reg)
            for (unsigned shift = 2; shift <= 4; ++shift)
                E_LSL_ADDS(PC, reg, src ? CFM : RA, shift);
    E_RLSL_ADDS(PC, R5, RA, R3);
    E_RLSL_ADDS(PC, R5, CFM, R3);
    E_LDRB_PRE(R4, GPO, 18);
    E_LDRB_PRE(R4, GPO, 20);
    E_SUB(GPO, GPO, R4);
    E_RLSL_ADDS(PC, R0, RA, R3);
    E_RLSL_ADDS(PC, R2, RA, R3);
    E_RLSL_ADDS(PC, R6, RA, R3);
    E_RLSL_ADDS(PC, R7, RA, R3);
#ifdef THREE_DROPS
    E_LDRB_PRE(R6, GPO, 18);
    E_LDRB_PRE(R6, GPO, 20);
    E_SUB(GPO, GPO, R6);
    E_ADD_IMM(GPO, GPO, 9);
    E_ADD_IMM(GPO, GPO, 11);
#endif
#endif
}

int main(int argc, char **argv)
{
    uint32_t words[NWORDS+2];
    unsigned n = bunny_build__relocate(words, NWORDS+2, 0x20000040, alphabet);
    if (argc != 2 || n != NWORDS) return 2;
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    for (unsigned i = 0; i < n; ++i)
        for (unsigned j = 0; j < 4; ++j)
            if (fputc((words[i] >> (8*j)) & 255, out) == EOF) return 1;
    return fclose(out) != 0;
}
