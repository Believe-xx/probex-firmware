// SPDX-License-Identifier: BSD-3-Clause
/* Host-only independent assembler for pa6_ezh_packed.S. */
#include "bunny_build.h"

static void start_loop(void)
{
    E_TIGHT_LOOP(R6, R7);
    E_NOP;
}

static void tx(unsigned width)
{
    start_loop();
    for (unsigned p = R2; p <= R3; ++p) {
        for (unsigned i = 0; i < 8; ++i) {
            for (unsigned bit = 0; bit < 32; bit += width) {
                E_ROR_AND(GPO, R4, i % 2, (bit + width + 29) % 32);
                if (!bit) {
                    E_LDR_POST(1 - i % 2, p, i == 7 ? -7 : 1);
                } else {
                    E_NOP;
                }
                E_OR_IMM(GPO, GPO, 1);
            }
        }
    }
}

static void duplex(unsigned p, unsigned groups, bool late)
{
    for (unsigned i = 0; i < groups; ++i) {
        E_LSR_ADD(GPO, p, i % 2, 5);
        if (!late) E_LDRB_PRE(1 - i % 2, GPO, 1);
        E_STRB_POST(p, GPI, 2);
        if (late) E_LDRB_PRE(1 - i % 2, GPO, 1);
        E_ROR_AND(GPO, R4, i % 2, 0);
        if (!late) E_OR_IMM(GPO, GPO, 1);
        E_STRB_POST(p, GPI, 1);
        if (late) E_OR_IMM(GPO, GPO, 1);
        E_ROR_AND(GPO, R4, i % 2, 2);
        if (!late) E_OR_IMM(GPO, GPO, 1);
        E_STRB_POST(p, GPI, i == 15 ? -123 : 5);
        if (late) E_OR_IMM(GPO, GPO, 1);
    }
}

static void transaction(bool read, unsigned trn, unsigned phase)
{
    for (unsigned i = 0; i < 8; i++) {
        E_ROR_AND(GPO, R4, R0, (i+30) % 32);
        E_NOP;
        E_OR_IMM(GPO, GPO, 1);
    }
    E_LOAD_IMM(GPD, 1);
    E_LOAD_IMM(GPO, 4);
    if (trn == 4) { E_OR_IMM(GPO, GPO, 1); } else { E_NOP; }
    E_PER_WRITE(R7, 0x8e280);
    if (trn == 4) {
        E_LOAD_IMM(GPO, 0);
        E_OR_IMM(GPO, GPO, 1);
        E_NOP;
        E_LOAD_IMM(GPO, 0);
        E_OR_IMM(GPO, GPO, 1);
    } else {
        for (unsigned i = 0; i < 5; ++i) { E_NOP; }
    }
    E_LOAD_IMM(GPO, 0);
    E_LOAD_IMM(R5, 0);
    E_OR_IMM(GPO, GPO, 1);
    if (phase == 3) {
        E_LOAD_IMM(GPO, 0);
        E_LOAD_IMM(R0, 1);
        for (unsigned i = 0; i < 2; ++i) {
            E_ANDOR(GPO, GPI, R4, R0);
            E_LSL_OR(R5, GPO, R5, 1);
            E_LOAD_IMM(GPO, 0);
        }
        E_ANDOR(GPO, GPI, R4, R0);
        E_AND_IMMS(GPO, GPO, 4);
        E_COND_SUB_IMMS(ZE, R6, R5, 11);
        if (read) {
            for (unsigned i = 0; i < 33; ++i) {
                E_COND_ANDOR(ZE, GPO, GPI, R4, R0);
                E_COND_STRB_POST(ZE, R2, GPO, 1);
                E_COND_LOAD_IMM(ZE, GPO, 0);
            }
        }
    } else if (phase == 5) {
        E_LOAD_IMM(GPO, 0);
        E_LOAD_IMM(R0, 1);
        E_OR_IMM(GPO, GPO, 1);
        E_LOAD_IMM(GPO, 0);
        E_AND_IMM(R5, GPI, 4);
        E_OR_IMM(GPO, GPO, 1);
        E_XOR_IMM(GPO, R5, 4);
        E_AND_IMM(R6, GPI, 4);
        E_LSL_OR(GPO, R0, GPO, 2);
        E_OR_LSR(GPO, GPO, R6, 1);
        E_ANDORS(R0, GPI, R4, GPO);
        if (read) {
            for (unsigned i = 0; i < 33; ++i) {
                E_COND_OR_IMM(ZE, GPO, GPO, 1);
                E_COND_LOAD_IMM(ZE, GPO, 0);
                E_COND_STRB_POST(ZE, R2, GPI, 1);
            }
        }
    } else {
        E_LOAD_IMM(GPO, 0);
        E_NOP;
        E_OR_IMM(GPO, GPO, 1);
        for (unsigned i = 0; i < 2; ++i) {
            E_AND_IMM(GPO, GPI, 4);
            E_LSL_OR(R5, GPO, R5, 1);
            E_OR_IMM(GPO, GPO, 1);
        }
        E_AND_IMMS(GPO, GPI, 4);
        E_COND_SUB_IMMS(ZE, R6, R5, 8);
        if (read) {
            for (unsigned i = 0; i < 33; ++i) {
                E_COND_OR_IMM(ZE, GPO, GPO, 1);
                E_COND_AND_IMM(ZE, GPO, GPI, 4);
                E_COND_STRB_POST(ZE, R2, GPO, 1);
            }
        }
    }
    if (trn == 4) {
        E_COND_OR_IMM(ZE, GPO, GPO, 1);
        E_COND_LOAD_IMM(ZE, GPO, 0);
        E_NOP;
        E_COND_OR_IMM(ZE, GPO, GPO, 1);
    } else {
        for (unsigned i = 0; i < 4; ++i) { E_NOP; }
    }
    E_COND_PER_WRITE(ZE, R7, 0x8e200);
    E_COND_LOAD_IMM(ZE, GPO, 0);
    if (trn == 4) { E_COND_OR_IMM(ZE, GPO, GPO, 1); } else { E_NOP; }
    if (read) E_COND_LOAD_IMM(ZE, GPO, 0);
    else E_COND_ROR_AND(ZE, GPO, R4, R1, 30);
    E_NOP;
    E_COND_OR_IMM(ZE, GPO, GPO, 1);
    E_COND_LOAD_IMM(ZE, GPD, 5);
    E_COND_AND_IMM(ZE, GPO, GPO, 6);
    E_COND_OR_IMM(ZE, GPO, GPO, 1);
    if (!read) {
        for (unsigned i = 1; i <= 32; ++i) {
            E_COND_ROR_AND(ZE, GPO, R4, i == 32 ? R3 : R1, (i+30) % 32);
            E_NOP;
            E_COND_OR_IMM(ZE, GPO, GPO, 1);
        }
    }
    for (unsigned i = read; i < 8; ++i) {
        E_COND_LOAD_IMM(ZE, GPO, 0);
        E_NOP;
        E_COND_OR_IMM(ZE, GPO, GPO, 1);
    }
}

static void program(void)
{
    start_loop();
    duplex(R2, 16, false);
    duplex(R3, 16, false);
    tx(2);
    tx(1);
    start_loop();
    for (unsigned p = R2; p <= R3; ++p) {
        for (unsigned i = 0; i < 128; ++i) {
            E_LOAD_IMM(GPO, 0);
            E_OR_IMM(GPO, GPO, 1);
            E_STRB_POST(p, GPI, i == 127 ? -127 : 1);
        }
    }
    start_loop();
    duplex(R2, 2, false);
    E_LOAD_IMM(GPO, 0);
    E_LOAD_IMM(R5, 0);
    E_OR_IMM(GPO, GPO, 1);
    E_LOAD_IMM(GPO, 0);
    E_NOP;
    E_OR_IMM(GPO, GPO, 1);
    for (unsigned i = 0; i < 2; ++i) {
        E_AND_IMM(GPO, GPI, 4);
        E_LSL_OR(R5, GPO, R5, 1);
        E_OR_IMM(GPO, GPO, 1);
    }
    E_AND_IMMS(GPO, GPI, 4);
    E_COND_SUB_IMMS(ZE, R6, R5, 8);
    E_COND_OR_IMM(ZE, GPO, GPO, 1);
    for (unsigned i = 0; i < 33; ++i) {
        E_COND_AND_IMM(ZE, GPO, GPI, 4);
        E_COND_STRB_POST(ZE, R2, GPO, 1);
        E_COND_OR_IMM(ZE, GPO, GPO, 1);
    }
    start_loop();
    duplex(R2, 16, true);
    duplex(R3, 16, true);
    start_loop();
    duplex(R2, 2, true);
    E_NOP;
    E_AND_IMM(R5, GPI, 8);
    for (unsigned phase = 3; phase <= 5; ++phase) {
        for (unsigned trn = 1; trn <= 4; trn += 3) {
            transaction(true, trn, phase);
            transaction(false, trn, phase);
        }
    }
}

int main(int argc, char **argv)
{
    uint32_t words[6144];
    unsigned count = bunny_build__relocate(words, 6144, 0x04000000, program);
    if (argc != 2 || count != 5974) return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 2;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned j = 0; j < 4; ++j)
            if (fgetc(file) != (int)((words[i] >> (8*j)) & 255)) {
                fprintf(stderr, "EZH packed word %u differs\n", i);
                return 1;
            }
    if (fgetc(file) != EOF) return 1;
    fclose(file);
    printf("PASS  %u packed EZH words match bunny_build\n", count);
    return 0;
}
