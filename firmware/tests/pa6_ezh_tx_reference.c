// SPDX-License-Identifier: BSD-3-Clause
/* Independent check of every new instruction form in pa6_ezh_tx.py. */
#include "bunny_build.h"
#include <stdio.h>

static void forms(void)
{
    for (unsigned bits = 0; bits < 8; ++bits) {
        E_XOR_IMM(GPO, GPO, bits);
        E_LOAD_IMM(GPO, bits);
        E_COND_LOAD_IMM(ZE, GPO, bits);
    }
    for (unsigned offset = 1; offset <= 15; ++offset) {
        E_STRB_POST(GPO, GPI, offset);
    }

    E_LOAD_IMM(R6, 21);
    E_LOAD_IMM(GPO, 0);
    E_OR_IMM(GPO, GPO, 1);
    E_NOP;
    E_AND_IMM(GPO, GPI, 4);
    E_OR_IMM(GPO, GPO, 1);
    E_LSL_XOR(R5, R6, GPO, 2);
    E_AND_IMM(GPO, GPI, 4);
    E_LSL_OR(GPO, R5, GPO, 1);
    E_AND_IMM(R6, GPO, 24);
    E_ANDORS(GPO, GPI, R4, R6);
    E_COND_OR_IMM(ZE, GPO, GPO, 1);
    E_COND_STRB_POST(ZE, R2, GPO, 1);
    E_COND_AND_IMM(ZE, GPO, GPI, 4);
}

int main(int argc, char **argv)
{
    uint32_t words[64];
    unsigned count = bunny_build__relocate(words, 64, 0x04000000, forms);
    if (argc != 2 || count != 53) return 2;
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            if (fputc((words[i] >> (8*j)) & 255, out) == EOF) return 1;
        }
    }
    return fclose(out) == 0 ? 0 : 1;
}
