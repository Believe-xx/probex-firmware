/* SPDX-License-Identifier: BSD-3-Clause
 * LPC55S69 EZH-B program, not Thumb code. See NXP AN14650 sections 3-5.
 * The Cortex-M assembler emits the instruction words and resolves labels.
 * All immediate branches stay in the same 2 MiB region at EZH_IMAGE_BASE.
 */
#include "ezh.h"
.section .rodata.pa6_ezh,"a",%progbits
.balign 4
.global pa6_ezh_image, pa6_ezh_end
.type pa6_ezh_image, %object

.equ always, 0
.equ zero,   1
.equ nz,     2
.equ gpo,    8
.equ gpd,    9
.equ stack, 12
.equ pc,    13
.equ gpi,   14
.equ half,  15                  /* RA, no subroutine calls */

.macro branch label, cond=always
    .word 0x215 | (\cond << 5) | ((\label - pa6_ezh_image) << 9)
.endm
.macro load dst, offset
    .word 0x40001 | (7 << 14) | (\dst << 10) | (\offset << 24)
.endm
.macro store src, offset, cond=always
    .word 0x40002 | (\cond << 5) | (7 << 14) | (\src << 20) | (\offset << 24)
.endm
.macro move dst, src, cond=always
    .word (\dst << 10) | (\src << 14) | (\cond << 5)
.endm
.macro imm op, dst, src, val, setflags=0
    .word 0x40000 | \op | (\dst << 10) | (\src << 14) | ((\val) << 20) | (\setflags << 9)
.endm
.macro shift dst, src, n, right=0, cond=always
    .word 0x10 | (\dst << 10) | (\src << 20) | (\n << 24) | (\right << 19) | (\cond << 5)
.endm
.macro context
    /* E_PER_READ R7, ARM2EZH. Both handshake bits are zero. */
    .word 0x04 | (7 << 10) | (0x1d040 << 12)
.endm
.macro rhythm
    .word 0x232 | (half << 14)
.endm
.macro fold n
    /* E_LSR_XOR R2,R2,R2,n */
    .word 0x60080010 | (2 << 10) | (2 << 14) | (2 << 20) | (\n << 24)
.endm
.equ beat, 0x72
.equ nop,  0x12
.equ add_i, 6
.equ sub_i, 8
.equ or_i, 12
.equ and_i, 13

/* Select a format once per field. R4 holds the next output symbol
 * throughout the high half, R5 the captured pin sample. */
.macro symbol_pair format
.ifc \format,raw
    imm and_i, 4, 1, 3
.else
.ifc \format,swd
    imm and_i, 4, 2, 1
.else
    imm and_i, 4, 1, 1
    imm and_i, 5, 2, 1
    .word 0x41000010 | (4 << 10) | (4 << 14) | (5 << 20)
.endif
.endif
.endm

.macro repeat_bits
    .word 0x1a | (5 << 14) | (0 << 20)  /* E_TIGHT_LOOP R5,R0 */
.endm

.macro bit_loop format
    symbol_pair \format
loop_ptr\@:
    /* PC reads two words ahead. Rend is exclusive. AN14650 §§4.2.10, 5.15. */
    imm add_i, 5, pc, (end_bit\@ - loop_ptr\@ - 8)
    repeat_bits
    imm and_i, 3, 7, 0           /* one-shot slot, not repeated */
    /* Falling edge and data in one write. No memory or branch inside
     * the loop. Prepare the NEXT symbol while this low half elapses. */
.ifc \format,swd
    shift gpo, 4, 2
    rhythm
    shift 2, 2, 1, 1
.else
    shift gpo, 4, 1
    rhythm
.ifc \format,raw
    shift 1, 1, 2, 1
.else
    shift 1, 1, 1, 1
    shift 2, 2, 1, 1
.endif
.endif
    symbol_pair \format
    imm and_i, 5, 6, EZH_CAPTURE, 1
    .word beat
    move 5, gpi, nz              /* sample just before the rising edge */
    imm or_i, gpo, gpo, 1
    rhythm
.ifc \format,swd
    imm and_i, 0, 6, EZH_PARITY, 1
    /* E_COND_XOR NZ,R5,R5,GPO. RX parity field returns the mismatch. */
    .word 0x0e | (nz << 5) | (5 << 10) | (5 << 14) | (gpo << 20)
    shift 5, 5, 2, 1
.else
    shift 5, 5, 3, 1
.endif
    shift 5, 5, 31               /* LSL discards all but the selected bit */
    imm and_i, 0, 6, EZH_CAPTURE, 1
    .word beat
    /* E_LSR_OR R3,R5,R3,1. Last repeated instruction, preserves NZ. */
    .word 0x41080010 | (3 << 10) | (5 << 14) | (3 << 20)
end_bit\@:
    store 3, 4, nz               /* no SRAM write for output-only fields */
.endm

pa6_ezh_image:
    .word nop, nop
    context
    load stack, 0
    load half, 1
    imm and_i, gpd, 7, 0         /* no driven pins before first LINES */
    imm and_i, gpo, 7, 0
    /* Check the loop supervisor with pads disconnected. Overwrite the
     * count in the one-shot slot, just as the bit loop reuses R0/R5. */
    imm and_i, 0, 7, 0
    imm add_i, 0, 0, 31
    imm add_i, 5, pc, 8          /* PC + one-shot word + one loop word */
    repeat_bits
    imm and_i, 0, 7, 0
    imm add_i, 0, 0, 1
    store 0, 7                   /* CPU1 requires exactly 32 */
#if PROBEX_PA6_EZH_50
    imm sub_i, 4, half, EZH_BURST_HALF, 1
    branch poll, nz
    /* Exercise the same latch, mask and rotate as the burst with GPD=0.
     * (11 & 12) | 2 = 10. 10 ^ ror(11,1) = 0x8000000f. */
    .word 0x40000 | (2 << 10) | (11 << 20)
    .word 0x40000 | (4 << 10) | (12 << 20)
    .word 0x40000 | (1 << 10) | (2 << 20)
    .word 0x16 | (gpo << 10) | (2 << 14) | (4 << 20) | (1 << 24)
    .word 0x610c0010 | (5 << 10) | (gpo << 14) | (2 << 20)
    store 5, 8
    /* Verify byte stores, increment and untouched guard bytes. */
    imm add_i, 6, 7, 36
    .word 0x01080402 | (6 << 14) | (gpo << 20)
    .word 0x01080402 | (6 << 14) | (1 << 20)
#endif
poll:
    load 0, 2
    imm sub_i, 4, 0, 0, 1
    branch idle, zero
    imm sub_i, 4, 0, EZH_LINES, 1
    branch scan, nz
    load 1, 3
    load 2, 4
    imm and_i, gpo, 1, 7         /* preload, then enable outputs */
    imm and_i, gpd, 2, 7         /* P0_3 can never be an output */
    store gpo, 5                 /* report latch and direction separately */
    store gpd, 6
    branch complete_lines
scan:
#if PROBEX_PA6_EZH_50
    imm sub_i, 4, 0, EZH_BURST, 1
    branch check_stream, nz
    /* R0..3 select one of four CLK-low TDI/TMS pairs. R4 masks TDO.
     * R5/R6 hold two groups of up to 32 samples, R7 remains &job. */
    .word 0x40000
    .word 0x40000 | (1 << 10) | (2 << 20)
    .word 0x40000 | (2 << 10) | (4 << 20)
    .word 0x40000 | (3 << 10) | (6 << 20)
    .word 0x40000 | (4 << 10) | (8 << 20)
    .word 0x40000 | (5 << 10)
    .word 0x40000 | (6 << 10)
    .word 0x215 | (EZH_BURST_OFFSET << 9)
.global pa6_ezh_resume
pa6_ezh_resume:
    store 5, 9
    store 6, 14
    branch done
check_stream:
    imm sub_i, 4, 0, EZH_STREAM, 1
    branch descriptors, nz
    load 5, 5                     /* fixed SRAMX receive buffer */
    load 6, 6                     /* fixed SRAM2 instruction buffer */
    .word 0x40000
    .word 0x40000 | (1 << 10) | (2 << 20)
    .word 0x40000 | (2 << 10) | (4 << 20)
    .word 0x40000 | (3 << 10) | (6 << 20)
    .word 0x40000 | (4 << 10) | (8 << 20)
    /* PC reads two words ahead. Keep the return address in RA. */
    imm add_i, half, pc, 0
    .word 0x15 | (6 << 14)        /* E_GOTO_REG(R6), ordinary branch */
stream_return:
    store 5, 5                    /* one-past-last RX byte */
    load half, 1
    branch done
descriptors:
#endif
    imm add_i, 7, 7, 20          /* first field */
field:
    load 6, 3                    /* first use after three other loads */
    load 0, 0                    /* clocks, 1..32 */
    load 1, 1                    /* TDI bits or packed TDI/TMS pairs */
    load 2, 2                    /* TMS or SWDIO */
    imm sub_i, 0, 0, 1           /* hardware counts repeats after first */
    imm and_i, 4, 6, (EZH_RAW | EZH_SWD), 1
    branch serial, nz
    bit_loop jtag
    /* Finish Update-DR and requested idle clocks before checking status. */
    imm and_i, 4, 6, EZH_DR_ENDS, 1
    branch advance, zero
    /* RX is left aligned. The ACK is two fields back for DP, three
     * for DP+BYPASS and DMI. R7 is restored before advancing. */
    imm and_i, 4, 6, EZH_DP_END, 1
    branch short_dr, nz
    imm sub_i, 7, 7, 60
    load 5, 4
    imm add_i, 7, 7, 60
    imm and_i, 4, 6, EZH_DMI_END, 1
    branch check_dp, zero
    imm sub_i, 4, 5, 0, 1
    branch finish, nz
    branch advance
short_dr:
    imm sub_i, 7, 7, 40
    load 5, 4
    imm add_i, 7, 7, 40
check_dp:
    shift 5, 5, 29, 1
    imm and_i, 4, 6, EZH_DP_V1, 1
    branch check_dp_v1, nz
    imm sub_i, 4, 5, 2, 1
    branch finish, nz
    branch advance
check_dp_v1:
    imm sub_i, 4, 5, 4, 1       /* v1 OK=100, FAULT=010 */
    branch finish, nz
advance:
    imm and_i, 4, 6, EZH_MORE, 1
    imm add_i, 7, 7, 20
    branch field, nz
finish:
    context
    load 0, 2
    imm sub_i, 4, 0, EZH_PARK, 1
    branch done, nz
    imm and_i, gpo, gpo, 6       /* JTAG idle, retain last TDI/TMS */
done:
    store gpo, 3
complete_lines:
    imm and_i, 0, 7, 0
    store 0, 2                   /* unbuffered completion, after RX */
    branch poll
idle:
    .word 0x00100032, beat       /* throttle SRAM polling between jobs */
    branch poll
serial:
    imm and_i, 4, 6, EZH_RAW, 1
    branch raw, nz
    imm and_i, 4, 6, EZH_PARITY, 1
    branch setup_loop, zero
    /* SWD parity field follows a full payload. TX gets a copy of the
     * payload, RX still has the preceding samples in R3. On RX the GPO
     * latch supplies the expected parity but P0_2 remains an input. */
    imm and_i, 4, 6, EZH_CAPTURE, 1
    move 2, 3, nz
    fold 16
    fold 8
    fold 4
    fold 2
    fold 1
    imm and_i, 2, 2, 1
setup_loop:
    bit_loop swd
    /* An unsuccessful read must stop before the payload. */
    imm and_i, 4, 6, EZH_SWD_ACK, 1
    branch advance, zero
    shift 5, 3, 29, 1            /* discard the first turnaround bit */
    imm sub_i, 4, 5, 1, 1
    branch finish, nz
    branch advance
raw:
    bit_loop raw
    branch advance
pa6_ezh_end:
.size pa6_ezh_image, . - pa6_ezh_image
.if (. - pa6_ezh_image) > EZH_BURST_OFFSET
.error "PA6 EZH code exceeds SRAMX"
.endif
