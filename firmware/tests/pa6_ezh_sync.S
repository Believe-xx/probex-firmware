/* SPDX-License-Identifier: BSD-3-Clause
 * Offline only. No live code changes. R0/R1 are alternate packed pairs,
 * R2/R3 page bases, R4=30 (slot and B), R6/R7 loop end and repeats.
 * Each page is RX[32] then TX[32]. TCK starts low. GPI[3] is TDO.
 */
.section .rodata.sync,"a",%progbits
.equ gpo,8
.equ gpi,14
.macro pair base, slot, early
    .set cur,(\slot & 1)
    /* Read the next pair from the previous B slot +32 + rising mask.
     * The first instruction of the entire scan has a special seed. */
    .word 0x00100001 | ((1-cur)<<10) | (gpo<<14) | ((32+\early)<<24)
    .word 0x85080010 | (gpo<<10) | (\base<<14) | (cur<<20)
    /* A: store GPI at an odd address, including the cell index. */
    .word 0x00000402 | (gpo<<14) | (gpi<<20) | ((1+8*\slot)<<24)
    .word 0x400c0010 | (gpo<<10) | (gpo<<14) | (cur<<20)
    .word 0x00400016 | (gpo<<10) | (cur<<14) | (\base<<24)
    /* B: store at an even address, then raise TCK. */
    .word 0x01080402 | (gpo<<14) | (gpi<<20)
.endm
.word 0x1a | (6<<14) | (7<<20),0x12
.irp base,2,3
    .irp slot,0,1,2,3
        pair \base,\slot,0
    .endr
.endr
/* Hold high and drain into R5 without accessing a retired bank. */
.word 0x12,0x12,0x84000d | (5<<10) | (gpi<<14)
.irp rise,2,4,6
    pair 2,0,\rise
.endr
/* Fixed one-tick lead B variant. */
.word 0x12

/* Pure EZH. Enter with TCK low and first TDI/TMS ready. Body starts at
 * the first rising edge. Each 8-byte cell includes one lookahead byte
 * consumed before B writes back to the odd half of the cell. */
.irp cur,0,1
    .word 0x01000402 | (gpo<<14) | (gpi<<20)
    .word 0x08100001 | ((1-\cur)<<10) | (gpo<<14)
    .word 0x65080010 | (gpo<<10) | (gpo<<14) | (\cur<<20)
    .word 0x01080402 | (gpo<<14) | (gpi<<20)
    .word 0x4000e | (gpo<<10) | (gpo<<14)
    .word 0x7d040011 | (gpo<<10) | (gpo<<14) | (\cur<<20)
.endr
.irp rise,2,4,6
    .word 0x00100401 | (gpo<<14) | ((8+\rise)<<24)
    .word 0x4000e | (gpo<<10) | (gpo<<14) | (\rise<<20)
.endr
/* Direct variant. The full correction fits in an immediate. */
.irp mask,0,2,4,6
    .word 0x62006 | (\mask<<20)
    .word 0x62006 | ((8+\mask)<<20)
    .word 0x6200e | ((1+\mask)<<20)
.endr
/* After the timed part, save masked TDO to an independent result byte.
 * The caller must save RA before assigning it the result address. */
.word 0x00000002 | (15<<14) | (5<<20)
