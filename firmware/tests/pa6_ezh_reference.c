// SPDX-License-Identifier: BSD-3-Clause
/* Host-only reference for the PA6 EZH program. Use bunny_build's two
 * assembler passes and labels independently of the GNU assembler and ELF.
 * Its host config defaults to MCX so select the LPC556x mailbox here. */
#define ARM2EZH (LPC_EZH_ARCH_B_CON_BASE__LPC556x + 0x20u)
#include "bunny_build.h"
#ifndef PROBEX_PA6_EZH_30
#define PROBEX_PA6_EZH_30 0
#endif

/* Three separately assembled loops. The PC-relative displacement
 * includes the one-shot instruction before the repeated body. */
enum format { JTAG, RAW, SWD };

static void symbol(enum format fmt)
{
    if (fmt == RAW) E_AND_IMM(R4, R1, 3);
    else if (fmt == SWD) E_AND_IMM(R4, R1, 1);
    else {
        E_AND_IMM(R4, R1, 1);
        E_AND_IMM(R5, R2, 1);
        E_LSL_OR(R4, R4, R5, 1);
    }
}

static void bit_loop(enum format fmt)
{
    symbol(fmt);
    E_ADD_IMM(R5, PC, (fmt == RAW ? 14 : 17) * 4);
    E_TIGHT_LOOP(R5, R0);
    E_AND_IMM(R3, R7, 0);
    E_LSL(GPO, R4, fmt == SWD ? 2 : 1);
    E_HEART_RYTHM(RA);
    E_LSR(R1, R1, fmt == RAW ? 2 : 1);
    if (fmt == JTAG) E_LSR(R2, R2, 1);
    symbol(fmt);
    E_AND_IMMS(R5, R6, 1);
    E_WAIT_FOR_BEAT();
    E_COND_MOV(NZ, R5, GPI);
    E_OR_IMM(GPO, GPO, 1);
    E_HEART_RYTHM(RA);
    if (fmt == SWD) {
        E_AND_IMMS(R0, R6, 16);
        E_COND_XOR(NZ, R5, R5, GPO);
    }
    E_LSR(R5, R5, fmt == SWD ? 2 : 3);
    if (fmt == SWD) E_AND_IMMS(R0, R6, 1);
    E_LSL(R5, R5, 31);
    E_WAIT_FOR_BEAT();
    E_LSR_OR(R3, R5, R3, 1);
    E_COND_STR(NZ, R7, R3, 3);
}

#if PROBEX_PA6_EZH_30
static void prime30(int loop)
{
    E_COND_OR(NZ, GPO, GPO, RA);
    E_NOP;
    E_COND_MOV(NZ, GPO, RA);
    E_NOP;
    E_COND_OR_IMM(NZ, GPO, GPO, 1);
    E_OR(GPO, GPO, R6);
    E_COND_STRB_POST(NZ, R5, GPI, 1);
    E_MOV(GPO, R6);
    if (loop) E_TIGHT_LOOP(R3, R4);
    else E_NOP;
    E_OR_IMM(GPO, GPO, 1);
    if (loop) {
        for (unsigned reg = 0; reg < 2; ++reg) {
            E_OR(GPO, GPO, reg);
            E_STRB_POST(R5, GPI, 1);
            E_MOV(GPO, reg);
            E_LDRB_POST(reg, R2, 1);
            E_OR_IMM(GPO, GPO, 1);
        }
    }
    E_NOP;
    E_STRB_POST(R5, GPI, 1);
}
#endif

static void program(void)
{
    E_NOP;
    E_NOP;
    E_PER_READ(R7, ARM2EZH);
    E_LDR(SP, R7, 0);
    E_LDR(RA, R7, 1);
    E_AND_IMM(GPD, R7, 0);
    E_AND_IMM(GPO, R7, 0);
    E_AND_IMM(R0, R7, 0);
    E_ADD_IMM(R0, R0, 31);
    E_ADD_IMM(R5, PC, 8);
    E_TIGHT_LOOP(R5, R0);
    E_AND_IMM(R0, R7, 0);
    E_ADD_IMM(R0, R0, 1);
    E_SUB_IMMS(R4, R0, 0);
    E_COND_GOTO(NZS, "scheduled_ok");
    E_ADD_IMM(R0, R0, 1);
    E_ADD_IMM(R0, R0, 2);
    E_AND_IMM(R0, R7, 0);
    E_LABEL("scheduled_ok");
    E_SUB_IMM(R0, R0, 3);
    E_STR(R7, R0, 7);
#if PROBEX_PA6_EZH_50 || PROBEX_PA6_EZH_30
    E_SUB_IMMS(R4, RA, PROBEX_PA6_EZH_30 ? 3 : 2);
    E_COND_GOTO(NZ, "regular_rate");
    E_LOAD_IMM(R2, 11);
    E_LOAD_IMM(R4, 12);
    E_LOAD_IMM(R1, 2);
    E_ANDOR(GPO, R2, R4, R1);
    E_ROR_XOR(R5, GPO, R2, 1);
    E_STR(R7, R5, 8);
    E_ADD_IMM(R6, R7, 36);
    E_LSL_ADD(R5, R6, R1, 12);
    E_STR(R7, R5, 10);
    E_STRB_POST(R6, GPO, 1);
    E_STRB_POST(R6, R1, 1);
#if PROBEX_PA6_EZH_30
    E_AND_IMM(GPO, R7, 0);
    E_SUB_IMM(R6, R6, 2);
    E_LDRB_POST(R3, R6, 1);
    E_LDRB_POST(R1, R6, 1);
    E_LSL(R0, R1, 12);
    E_ADD_IMM(R5, PC, 8);
    E_TIGHT_LOOP(R5, R0);
    E_NOP;
    E_ADD_IMM(R3, R3, 1);
    E_STR(R7, R3, 11);
#endif
    E_GOTO("poll");
    E_LABEL("regular_rate");
#endif
    E_SUB_IMM(RA, RA, 2);

    E_LABEL("poll");
    E_LDR(R0, R7, 2);
    E_SUB_IMMS(R4, R0, 0);
    E_COND_GOTO(ZE, "idle");
    E_SUB_IMMS(R4, R0, 1);
    E_COND_GOTO(NZ, "scan");
    E_LDR(R1, R7, 3);
    E_LDR(R2, R7, 4);
    E_AND_IMM(GPO, R1, 7);
    E_AND_IMM(GPD, R2, 7);
    E_COND_GOTO(UNS, "complete_lines");
    E_STR(R7, GPO, 5);
    E_STR(R7, GPD, 6);

    E_LABEL("scan");
#if PROBEX_PA6_EZH_30
    E_SUB_IMMS(R4, R0, 5);
    E_COND_GOTO(NZ, "descriptors");
    E_LDR(R2, R7, 6);
    E_LDR(R5, R7, 5);
    E_LDR(R4, R7, 7);
    E_LDR(R3, R7, 8);
    E_LDRB_POST(RA, R2, 1);
    E_LDRB_POST(R6, R2, 1);
    E_LDRB_POST(R0, R2, 1);
    E_LDRB_POST(R1, R2, 1);
    E_SUB_IMMS(R4, R4, 0);
    E_COND_GOTO(ZE, "short30");
    E_SUB_IMM(R4, R4, 1);
    E_SUB_IMMS(R3, R3, 0);
    E_ADD_IMM(R3, PC, 19 * 4);
    prime30(1);
    E_GOTO("park30");
    E_LABEL("short30");
    E_SUB_IMMS(R3, R3, 0);
    prime30(0);
    E_LABEL("park30");
    E_LDR(R3, R7, 9);
    E_STR(R7, R5, 5);
    E_LDR(RA, R7, 1);
    E_SUB_IMMS(R3, R3, 0);
    E_COND_AND_IMM(NZ, GPO, GPO, 6);
    E_GOTO("done");
    E_LABEL("descriptors");
#elif PROBEX_PA6_EZH_50
    E_SUB_IMMS(R4, R0, 4);
    E_COND_GOTO(NZ, "check_stream");
    for (unsigned i = 0; i < 5; ++i) E_LOAD_IMM(i, 2 * i);
    E_LOAD_IMM(R5, 0);
    E_LOAD_IMM(R6, 0);
    bunny_build__add_instruction(0x215u | (0x1000u << 9));
    E_COND_GOTO(UNS, "done");
    E_STR(R7, R5, 8);
    E_STR(R7, R6, 12);
    E_LABEL("check_stream");
    E_SUB_IMMS(R4, R0, 5);
    E_COND_GOTO(NZ, "descriptors");
    E_LDR(R5, R7, 5);
    E_LDR(R6, R7, 6);
    for (unsigned i = 0; i < 5; ++i) E_LOAD_IMM(i, 2 * i);
    E_ADD_IMM(RA, PC, 0);
    E_GOTO_REG(R6);
    E_STR(R7, R5, 5);
    E_LDR(RA, R7, 1);
    E_GOTO("done");
    E_LABEL("descriptors");
#endif
    E_ADD_IMM(R7, R7, 20);

    E_LABEL("field");
    E_LDR(R6, R7, 0);
    E_LDR(R1, R7, 1);
    E_AND_IMMS(R4, R6, 6);
    E_COND_GOTO(NZS, "serial");
    E_COND_LDR(ZE, R2, R7, 2);
    E_LSR(R0, R6, 16);
    bit_loop(JTAG);
    E_AND_IMMS(R4, R6, 448);
    E_COND_GOTO(ZE, "advance");
    E_AND_IMMS(R4, R6, 128);
    E_COND_LDR(NZ, R5, R7, 3 - 2*4);
    E_COND_LDR(ZE, R5, R7, 3 - 3*4);
    E_AND_IMMS(R4, R6, 64);
    E_COND_GOTO(ZE, "check_dp");
    E_SUB_IMMS(R4, R5, 0);
    E_COND_GOTO(NZ, "finish");
    E_GOTO("advance");

    E_LABEL("check_dp");
    E_LSR(R5, R5, 29);
    E_AND_IMMS(R4, R6, 512);
    E_COND_GOTO(NZ, "check_dp_v1");
    E_SUB_IMMS(R4, R5, 2);
    E_COND_GOTO(NZ, "finish");
    E_GOTO("advance");

    E_LABEL("check_dp_v1");
    E_SUB_IMMS(R4, R5, 4);
    E_COND_GOTO(NZ, "finish");

    E_LABEL("advance");
    E_AND_IMMS(R4, R6, 8);
    E_ADD_IMM(R7, R7, 16);
    E_COND_GOTO(NZ, "field");

    E_LABEL("finish");
    E_PER_READ(R7, ARM2EZH);
    E_AND_IMMS(R4, R6, 1024);
    E_COND_AND_IMM(NZ, GPO, GPO, 6);

    E_LABEL("done");
    E_STR(R7, GPO, 3);

    E_LABEL("complete_lines");
    E_AND_IMM(R0, R7, 0);
    E_STR(R7, R0, 2);
    E_GOTO("poll");

    E_LABEL("idle");
    E_HEART_RYTHM_IMM(16);
    E_WAIT_FOR_BEAT();
    E_GOTO("poll");

    E_LABEL("serial");
    E_AND_IMMS(R4, R6, 4);
    E_COND_GOTO(NZ, "raw");
    E_AND_IMMS(R4, R6, 16);
    E_COND_GOTO(ZE, "setup_loop");
    E_AND_IMMS(R4, R6, 1);
    E_COND_MOV(NZ, R1, R3);
    E_LSR_XOR(R1, R1, R1, 16);
    E_LSR_XOR(R1, R1, R1, 8);
    E_LSR_XOR(R1, R1, R1, 4);
    E_LSR_XOR(R1, R1, R1, 2);
    E_LSR_XOR(R1, R1, R1, 1);
    E_AND_IMM(R1, R1, 1);

    E_LABEL("setup_loop");
    bit_loop(SWD);
    E_AND_IMMS(R4, R6, 32);
    E_COND_GOTO(ZE, "advance");
    E_LSR(R5, R3, 29);
    E_SUB_IMMS(R4, R5, 1);
    E_COND_GOTO(NZ, "finish");
    E_GOTO("advance");

    E_LABEL("raw");
    bit_loop(RAW);
    E_GOTO("advance");
}

#if PROBEX_PA6_EZH_50
/* Snapshots taken at publication, before CPU1 can reuse either area. */
static void stream(void)
{
    for (unsigned i = 0; i < 4096; ++i) {
        if (!i) {
            E_LOAD_IMM(GPO, 0);
            E_NOP;
        } else {
            E_ANDOR(GPO, GPI, R4, i & 3);
            E_STRB_POST(R5, GPO, 1);
        }
        E_OR_IMM(GPO, GPO, 1);
    }
    E_AND_IMM(R4, GPI, 8);
    E_STRB_POST(R5, R4, 1);
    E_LOAD_IMM(GPO, 6);
    E_GOTO_REG(RA);
}

static void periodic(void)
{
    E_LOAD_IMM(R7, 3);
    E_LSL_ADD(R6, R6, R7, 12);
    E_ADD_IMM(R6, R6, 28);
    E_LOAD_IMM(R7, 30);
    E_LOAD_IMM(GPO, 0);
    E_TIGHT_LOOP(R6, R7);
    E_OR_IMM(GPO, GPO, 1);
    for (unsigned i = 1; i <= 1024 + 963; ++i) {
        E_ANDOR(GPO, GPI, R4, i & 3);
        E_STRB_POST(R5, GPO, 1);
        E_OR_IMM(GPO, GPO, 1);
    }
    E_AND_IMM(R4, GPI, 8);
    E_STRB_POST(R5, R4, 1);
    E_LOAD_IMM(GPO, 6);
    E_PER_READ(R7, ARM2EZH);
    E_GOTO_REG(RA);
}

static unsigned mode, resume_offset;
static void burst(void)
{
    unsigned bits = mode ? 32 : 64, levels = 0;
    for (unsigned i = 0; i < bits; ++i) {
        if (!mode) levels = (i & 3) << 1; /* raw byte 0xe4 */
        if (mode == 2) levels = ((0x69969669U >> i) & 1) << 2;
        if (i == 0 || mode == 2) E_LOAD_IMM(GPO, levels);
        else if (mode == 1) E_AND_IMM(GPO, GPI, 4);
        else E_ANDOR(GPO, GPI, R4, levels >> 1);
        if (!i) { E_NOP; }
        else if (i <= 32) E_ROR_XOR(R5, GPO, R5, 1);
        else E_ROR_XOR(R6, GPO, R6, 1);
        E_OR_IMM(GPO, GPO, 1);
    }
    if (mode == 2) E_LOAD_IMM(R4, 0);
    else E_AND_IMM(R4, GPI, mode ? 4 : 8);
    if (mode) E_ROR_XOR(R5, R4, R5, 1);
    else E_ROR_XOR(R6, R4, R6, 1);
    E_LOAD_IMM(GPO, levels | !!mode);
    bunny_build__add_instruction(0x215u | (resume_offset << 9));
}
#endif

int main(int argc, char **argv)
{
#if PROBEX_PA6_EZH_50
    if (argc != 4 && argc != 6) return 2;
#else
    if (argc != 4) return 2;
#endif
    enum { capacity = 3 * 4096 + 4 };
    uint32_t words[capacity] = {0};
    uint32_t count = bunny_build__relocate(words, capacity, 0x04000000, program);
    unsigned long start = strtoul(argv[2], NULL, 16), end = strtoul(argv[3], NULL, 16);
    if (!count || count > capacity || end <= start || end - start != 4 * count) return 1;
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 2;
    uint32_t vectors[2];
    if (fread(vectors, sizeof(*vectors), 2, file) != 2) return 2;
    unsigned origin = vectors[1] & 0xffff0000u;
    if (start < origin || fseek(file, start - origin, SEEK_SET)) return 2;
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            if (fgetc(file) != (int)((words[i] >> (8 * j)) & 255)) {
                fprintf(stderr, "EZH word %u at offset 0x%lx differs from bunny_build\n", i, start + 4*i);
                return 1;
            }
        }
    }
    fclose(file);
#if PROBEX_PA6_EZH_50
    if (argc == 6) {
        resume_offset = strtoul(argv[5], NULL, 16) - start;
        file = fopen(argv[4], "rb");
        if (!file) return 2;
        for (mode = 0; mode < 5; ++mode) {
            uint32_t n = mode == 4 ? bunny_build__relocate(words, capacity, 0x04001800, periodic) :
                         mode == 3 ? bunny_build__relocate(words, capacity, 0x20020000, stream) :
                                     bunny_build__relocate(words, capacity, 0x04001000, burst);
            if (n != (mode == 4 ? 5973 : mode == 3 ? 12292 : mode ? 100 : 196)) return 1;
            for (unsigned i = 0; i < n; ++i) {
                for (unsigned j = 0; j < 4; ++j) {
                    if (fgetc(file) != (int)((words[i] >> (8*j)) & 255)) {
                        fprintf(stderr, "EZH burst %u word %u differs\n", mode, i);
                        return 1;
                    }
                }
            }
        }
        if (fgetc(file) != EOF) return 1;
        fclose(file);
        printf("PASS  18661 identical runtime words across 64/4096/32708-bit raw JTAG, SWD RX and SWD TX\n");
    }
#endif
    printf("PASS  bunny_build assembled %u identical EZH words, including branch targets\n", count);
    return 0;
}
