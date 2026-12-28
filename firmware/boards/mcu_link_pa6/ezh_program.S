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
.equ uns,   10                  /* scheduled: both following words execute */
.equ nzs,   11
.equ gpo,    8
.equ gpd,    9
.equ stack, 12
.equ pc,    13
.equ gpi,   14
.equ half,  15                  /* RA, no subroutine calls */

.macro branch label, cond=always
    .word 0x215 | (\cond << 5) | ((\label - pa6_ezh_image) << 9)
.endm
.macro load dst, offset, cond=always
.if (\offset < -128) || (\offset > 127)
.error "EZH word offset must fit signed imm8"
.endif
    .word 0x40001 | (\cond << 5) | (7 << 14) | (\dst << 10) | (((\offset) & 255) << 24)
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
    /* E_LSR_XOR R1,R1,R1,n */
    .word 0x60080010 | (1 << 10) | (1 << 14) | (1 << 20) | (\n << 24)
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
    imm and_i, 4, 1, 1
.ifc \format,jtag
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
    shift 1, 1, 1, 1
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
    imm and_i, 0, 6, EZH_CAPTURE, 1 /* restore NZ after SWD parity test */
.else
    shift 5, 5, 3, 1
.endif
    shift 5, 5, 31               /* LSL discards all but the selected bit */
    .word beat
    /* E_LSR_OR R3,R5,R3,1. Last repeated instruction, preserves NZ. */
    .word 0x41080010 | (3 << 10) | (5 << 14) | (3 << 20)
end_bit\@:
    store 3, 3, nz               /* no SRAM write for output-only fields */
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
    /* Exercise both NZS slots without driving pins. R0 must stay 32.
     * Missing a slot, treating NZS as untaken, or losing NZ fails closed. */
    imm sub_i, 4, 0, 0, 1
    branch scheduled_ok, nzs
    imm add_i, 0, 0, 1
    imm add_i, 0, 0, 2
    imm and_i, 0, 7, 0
scheduled_ok:
    imm sub_i, 0, 0, 3
    store 0, 7                   /* CPU1 requires exactly 32 */
#if PROBEX_PA6_EZH_BURST
    imm sub_i, 4, half, EZH_BURST_HALF, 1
    branch regular_rate, nz
    /* Exercise the same latch, mask and rotate as the burst with GPD=0.
     * (11 & 12) | 2 = 10. 10 ^ ror(11,1) = 0x8000000f. */
    .word 0x40000 | (2 << 10) | (11 << 20)
    .word 0x40000 | (4 << 10) | (12 << 20)
    .word 0x40000 | (1 << 10) | (2 << 20)
    .word 0x16 | (gpo << 10) | (2 << 14) | (4 << 20) | (1 << 24)
    .word 0x610c0010 | (5 << 10) | (gpo << 14) | (2 << 20)
    store 5, 8
    /* Test the periodic end calculation before running generated code.
     * R6=job+36 and R1=2. Expect job+36+(2 << 12). */
    imm add_i, 6, 7, 36
    .word 0x8c000010 | (5 << 10) | (6 << 14) | (1 << 20)
    store 5, 10
    /* Verify byte stores, increment and untouched guard bytes. */
    .word 0x01080402 | (6 << 14) | (gpo << 20)
    .word 0x01080402 | (6 << 14) | (1 << 20)
#if PROBEX_PA6_EZH_30
    /* Check byte loads and bit 13 of the repeat count before muxing.
     * Seed = 10, count = 2 << 12. A truncated counter fails closed. */
    imm and_i, gpo, 7, 0
    imm sub_i, 6, 6, 2
    .word 0x01180001 | (3 << 10) | (6 << 14)
    .word 0x01180001 | (1 << 10) | (6 << 14)
    shift 0, 1, 12
    imm add_i, 5, pc, 8
    repeat_bits
    .word nop
    imm add_i, 3, 3, 1
    store 3, 11
#endif
    branch poll
regular_rate:
#endif
    /* AN14650 §4.2.6. Edge -> reload -> WAIT -> sample/merge -> edge.
     * Compensate two of three overhead ticks. Sample age remains >= half.
     * The burst path bypasses heartbeat entirely. */
    imm sub_i, half, half, 2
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
    branch complete_lines, uns   /* AN14650 §5.22: no pipeline flush */
    store gpo, 5                 /* slot 1: report latch and direction */
    store gpd, 6                 /* slot 2: checked before pinmux */
scan:
#if PROBEX_PA6_EZH_BURST
#if PROBEX_PA6_EZH_30
    /* Resident five-cycle engine. R7 stays on the job, RA is scratch.
     * TX symbols contain only bits 1 and 2. Launch rising data early
     * on either lane, falling data with CLK low. Sample before fall. */
.macro next_byte dst
    .word 0x01180001 | (\dst << 10) | (2 << 14) /* LDRB_POST dst,R2,1 */
.endm
.macro capture_byte cond=always
    .word 0x01080402 | (5 << 14) | (gpi << 20) | (\cond << 5)
.endm
.macro early reg, cond=always
    .word 0x0c | (gpo << 10) | (gpo << 14) | (\reg << 20) | (\cond << 5)
.endm
.macro prime30 loop
    /* Even spans start with one extra clock. NZ survives the prefix. */
    early half, nz
    .word nop
    move gpo, half, nz
    .word nop
    .word 0x4000c | (nz << 5) | (gpo << 10) | (gpo << 14) | (1 << 20)
    early 6
    capture_byte nz
    move gpo, 6
.if \loop
    .word 0x1a | (3 << 14) | (4 << 20) /* TIGHT_LOOP R3,R4 */
.else
    .word nop
.endif
    imm or_i, gpo, gpo, 1       /* one-shot */
.endm
    imm sub_i, 4, 0, EZH_STREAM, 1
    branch descriptors, nz
stream30_entry:
    load 2, 6
    load 5, 5
    load 4, 7
    load 3, 8
    next_byte half
    next_byte 6
    next_byte 0
    next_byte 1
    imm sub_i, 4, 4, 0, 1
    branch short30, zero
    imm sub_i, 4, 4, 1
    imm sub_i, 3, 3, 0, 1
    imm add_i, 3, pc, (drain30 - . - 8)
    prime30 1
.irp reg,0,1
    early \reg
    capture_byte
    move gpo, \reg
    next_byte \reg              /* seven ticks to next consumer */
    imm or_i, gpo, gpo, 1
.endr
drain30:
    .word nop
    capture_byte
    branch park30
short30:
    imm sub_i, 3, 3, 0, 1
    prime30 0
    .word nop
    capture_byte
park30:
    load 3, 9
    store 5, 5
    load half, 1
    imm sub_i, 3, 3, 0, 1
    .word 0x4000d | (nz << 5) | (gpo << 10) | (gpo << 14) | (6 << 20)
    branch done
#else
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
    branch done, uns
    store 5, 8                    /* descriptor[0].rx */
    store 6, 12                   /* descriptor[1].rx */
check_stream:
    imm sub_i, 4, 0, EZH_STREAM, 1
    branch descriptors, nz
    load 5, 5                     /* RX and code occupy separate SRAM banks */
    load 6, 6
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
#endif
descriptors:
#endif
    imm add_i, 7, 7, 20          /* first field */
field:
pa6_ezh_packed_fields:
    /* Separate each DFETCH from its consumer. A scheduled branch executes
     * the next two words on BOTH paths. Neither slot modifies the flags. */
    load 6, 0                    /* flags and repeat count */
    load 1, 1                    /* TDI, SWDIO or raw pairs */
    imm and_i, 4, 6, (EZH_RAW | EZH_SWD), 1
    branch serial, nzs
    load 2, 2, zero              /* slot 1: TMS only for separate lanes */
    shift 0, 6, EZH_REPEAT_SHIFT, 1 /* slot 2: 0..31 */
    bit_loop jtag
    /* Finish Update-DR and requested idle clocks before checking status. */
    imm and_i, 4, 6, EZH_DR_ENDS, 1
    branch advance, zero
    /* E_LDR uses a signed word displacement (§5.24). RX is word 3
     * of a four-word field. Never move R7 away from the current field. */
    imm and_i, 4, 6, EZH_DP_END, 1
    load 5, -5, nz               /* DP: -2 * 4 + 3 */
    load 5, -9, zero             /* DP+BYPASS or DMI: -3 * 4 + 3 */
    imm and_i, 4, 6, EZH_DMI_END, 1
    branch check_dp, zero
    imm sub_i, 4, 5, 0, 1
    branch finish, nz
    branch advance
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
    imm add_i, 7, 7, 16
    branch field, nz
finish:
    context
    imm and_i, 4, 6, EZH_PARK_AFTER, 1
    /* E_COND_AND_IMM NZ,GPO,GPO,6: retain last TDI/TMS on park. */
    .word 0x4000d | (nz << 5) | (gpo << 10) | (gpo << 14) | (6 << 20)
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
    move 1, 3, nz
    fold 16
    fold 8
    fold 4
    fold 2
    fold 1
    imm and_i, 1, 1, 1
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
