/* SPDX-License-Identifier: BSD-3-Clause
 * Offline, not part of the probe. R0/R1 carry bytes, R2..5 point to
 * successive slots of A and B. R6/R7 set up the loop. RA is saved by
 * the caller and reused as a mask (6 JTAG / 4 SWD). P0_3 is GPIO input.
 */
.section .rodata.split,"a",%progbits
.equ gpo,8
.equ mask,15
.equ rise,0x14000c | (gpo << 10) | (gpo << 14)
.macro group ptr, reg, kind
    /* A rising transition is sent one tick before the falling clock.
     * A falling transition waits until the falling clock. */
    .word 0x450c0010 | (gpo << 10) | (gpo << 14) | (\reg << 20)
    .word 0x85080010 | (gpo << 10) | (\ptr << 14) | (\reg << 20)
    .word 0x01100001 | ((1-\reg) << 10) | (gpo << 14)
    .if \kind == 0
        .irp rot,0,2
            pair \reg,\rot
        .endr
    .else
        .irp rot,30,31,0,1,2
            pair \reg,\rot
        .endr
    .endif
.endm
.macro pair reg, rot
    .word 0x400c0010 | (gpo << 10) | (gpo << 14) | (\reg << 20) | (\rot << 24)
    .word 0x200c0010 | (gpo << 10) | (mask << 14) | (\reg << 20) | (\rot << 24)
    .word rise
.endm
.irp mode,0,1
    .word 0x1a | (6 << 14) | (7 << 20),0x12
    group 2,0,\mode
    group 4,1,\mode
    group 3,0,\mode
    group 5,1,\mode
.endr
