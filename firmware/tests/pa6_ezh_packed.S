/* SPDX-License-Identifier: BSD-3-Clause
 * Offline LPC55S69 EZH-B experiments. Never linked into a probe image.
 * R0 = first packed unit, R1 = alternate. R2/R3 = A/B pointers (8-byte
 * aligned), R4 = lane mask (6 JTAG, 4 SWD). R6 = exclusive end of body,
 * R7 = count of additional A/B pairs. GPD and mux are set before entry.
 * Only the low three GPO bits may reach outputs. Keep TDO input-only.
 */
.section .rodata.packed,"a",%progbits
.equ gpo,8
.equ gpi,14
.equ rise,0x14000c | (gpo << 10) | (gpo << 14)
.equ nop,0x12

.macro loop_start
    .word 0x1a | (6 << 14) | (7 << 20)
    .word nop
.endm
.macro sample ptr, src, inc, ze=0
    /* STRB_POST, signed byte offset */
    .word 0x80402 | (\ptr << 14) | (\src << 20) | (((\inc) & 255) << 24) | (\ze << 5)
.endm
.macro launch reg, amount
    /* ROR_AND GPO,R4,reg,amount */
    .word 0x200c0010 | (gpo << 10) | (4 << 14) | ((\reg) << 20) | (((\amount) & 31) << 24)
.endm

/* Three JTAG pairs per byte: 76, 21, 43. Bits 5 and 0 are zero.
 * Offsets 0/2/3 receive TDO (bit 3). Odd offset 1+2*first
 * holds the NEXT packed byte. PRE updates bit 0 without changing 2:1.
 * Offset 3 can be reused seven ticks after the load. Drain only the
 * first word of each group via DMA SRCINC=2. Requires in-order DFETCH
 * and GPO base writeback in the issue cycle. */
.macro duplex ptr, groups=16, late=0
    .set group,0
    .rept \groups
        .word 0x85080010 | (gpo << 10) | (\ptr << 14) | ((group & 1) << 20) /* LSR_ADD */
        .if !\late
            .word 0x01100001 | ((1 - (group & 1)) << 10) | (gpo << 14) /* LDRB_PRE */
        .endif
        sample \ptr,gpi,2
        .if \late
            .word 0x01100001 | ((1 - (group & 1)) << 10) | (gpo << 14)
        .endif
        launch (group & 1),0
        .if !\late
            .word rise
        .endif
        sample \ptr,gpi,1
        .if \late
            .word rise
        .endif
        launch (group & 1),2
        .if !\late
            .word rise
        .endif
        .if group == 15
            sample \ptr,gpi,-123
        .else
            sample \ptr,gpi,5
        .endif
        .if \late
            .word rise
        .endif
        .set group,group+1
    .endr
.endm

/* Pure output uses unmodified raw JTAG pairs or SWD bits, LSB first.
 * Read into the alternate register a whole word ahead of its first use. */
.macro transmit ptr, step
    .set idx,0
    .rept 8
        .set pos,0
        .rept (32 / \step)
            launch (idx & 1),(pos + \step - 3)
            .if pos == 0
                .if idx == 7
                    .word 0xf91c0001 | (\ptr << 14) /* LDR_POST R0,ptr,-7 words */
                .else
                    .word 0x011c0001 | ((1 - (idx & 1)) << 10) | (\ptr << 14)
                .endif
            .else
                .word nop
            .endif
            .word rise
            .set pos,pos+\step
        .endr
        .set idx,idx+1
    .endr
.endm

.macro receive ptr
    .rept 127
        .word 0x42000,rise
        sample \ptr,gpi,1
    .endr
    .word 0x42000,rise
    sample \ptr,gpi,-127
.endm

loop_start
duplex 2
duplex 3
loop_start
transmit 2,2
transmit 3,2
loop_start
transmit 2,1
transmit 3,1
loop_start
receive 2
receive 3

/* A finite scan can use the same format with one linear SRAM allocation.
 * The two-group loop does not hit the wrap at group 15. */
loop_start
duplex 2,2

/* SWD read, U4 already switched to input. A samples the preceding bit
 * and drives CLK low. Reject any ACK != 001 before the next rising edge.
 * R5 contains ACK0:ACK1 at bits 3:2. GPO bit 2 holds ACK2 on failure.
 * R2 points to 33 sample bytes. No automatic WAIT retry or output here. */
.equ dio,0x44000d | (gpo << 10) | (gpi << 14)
.word 0x42000,0x41400,rise              /* turnaround, R5 = 0 */
.word 0x42000,nop,rise                  /* ACK0 */
.rept 2
    .word dio
    .word 0x41000010 | (5 << 10) | (gpo << 14) | (5 << 20) /* LSL_OR */
    .word rise
.endr
.word dio | 512                        /* AND_IMMS, ZE iff ACK2 == 0 */
.word 0x840228 | (6 << 10) | (5 << 14) /* COND_SUB_IMMS ZE,R6,R5,8 */
.word rise | 32                        /* first data rising edge */
.rept 33
    .word dio | 32
    sample 2,gpo,1,1
    .word rise | 32                    /* last rise clocks turnaround */
.endr

/* Late TDO. Store before rising. Discard the very first sample once,
 * carry the pipeline across page boundaries and drain the last bit
 * into R5 with TCK held high. No extra edge, including partial tails. */
loop_start
duplex 2,16,1
duplex 3,16,1
loop_start
duplex 2,2,1
.word nop,0x4000d | (5 << 10) | (gpi << 14) | (8 << 20)

/* SWD isolated transaction kernels, normal transfers, ORUNDETECT=0.
 * P0_28 stays FUNC0. R7 = 1<<28 for GPIO0 CLR/SET, R0 = request,
 * R1 = WDATA, R3 = write parity, R4 = 4. GPD starts at 5.
 * Failed ACKs leave SWCLK low and both data drivers in receive mode
 * on the probe. Recovery belongs to the caller. */
.equ gpd,9
.equ ze,32
.equ low,0x42000
.equ release,0x40000 | (gpd << 10) | (1 << 20)
.equ drive,0x40000 | (gpd << 10) | (5 << 20)
.equ gpio_clr,0x8e028005 | (7 << 20)    /* PER_WRITE R7,0x8e280 */
.equ gpio_set,0x8e020005 | (7 << 20)    /* PER_WRITE R7,0x8e200 */
.equ latch,0x00400016 | (gpo << 10) | (gpi << 14)
.macro swd_transaction read, trn, phase
    .set pos,0
    .rept 8
        launch 0,(pos-2)
        .word nop,rise
        .set pos,pos+1
    .endr
    /* Relative to Park rising, disconnect SWDIO at +1, issue CLR at
     * +4. Four negotiated turn clocks or one stretched default clock. */
    .word release,low | (4 << 20)
    .if \trn == 4
        .word rise,gpio_clr,low,rise,nop,low,rise
    .else
        .word nop,gpio_clr,nop,nop,nop,nop,nop
    .endif
    .word low,0x41400,rise              /* R5 = 0, target launches ACK0 */
    .if \phase == 3
        /* Sample at the rising edge. The latched clock contributes
         * 2+1 to the expected ACK prefix in R5. */
        .word low,0x140000
        .rept 2
            .word latch,0x41000010 | (5 << 10) | (gpo << 14) | (5 << 20),low
        .endr
        .word latch,0x44020d | (gpo << 10) | (gpo << 14)
        .word 0xb40228 | (6 << 10) | (5 << 14)
        .if \read
            .rept 33
                .word latch | ze
                sample 2,gpo,1,1
                .word low | ze
            .endr
        .endif
    .elseif \phase == 5
        /* Sample two ticks after the rising edge. While GPD=1, use
         * undriven GPO bits as scratch. Pack !ACK0:ACK2:ACK1 in R0[3:1].
         * Only zero enables any subsequent clocks or SET. */
        .word low,0x140000,rise
        .word low,0x44000d | (5 << 10) | (gpi << 14),rise
        .word 0x44000e | (gpo << 10) | (5 << 14)
        .word 0x44000d | (6 << 10) | (gpi << 14)
        .word 0x42000010 | (gpo << 10) | (gpo << 20)
        .word 0x4160000c | (gpo << 10) | (gpo << 14)
        .word 0x08400216 | (gpi << 14)
        .if \read
            .rept 33
                .word rise | ze,low | ze
                sample 2,gpi,1,1
            .endr
        .endif
    .else
        .word low,nop,rise
        .rept 2
            .word dio,0x41000010 | (5 << 10) | (gpo << 14) | (5 << 20),rise
        .endr
        .word dio | 512,0x840228 | (6 << 10) | (5 << 14)
        .if \read
            .rept 33
                .word rise | ze,dio | ze
                sample 2,gpo,1,1
            .endr
        .endif
    .endif
    /* Last target rising edge at +0. At +7 request TX. Allow the A
     * driver to turn off before re-enabling P0_2 at +13. */
    .if \trn == 4
        .word rise | ze,low | ze,nop,rise | ze
    .else
        .word nop,nop,nop,nop
    .endif
    .word gpio_set | ze,low | ze
    .if \trn == 4
        .word rise | ze
    .else
        .word nop
    .endif
    .if \read
        .word low | ze
    .else
        .word 0x3e1c0010 | (gpo << 10) | (4 << 14) | ze /* ROR_AND R1,30 */
    .endif
    .word nop,rise | ze,drive | ze,0x64000d | (gpo << 10) | (gpo << 14) | ze,rise | ze
    .if !\read
        .set pos,1
        .rept 31
            .word 0x200c0010 | (gpo << 10) | (4 << 14) | (1 << 20) | (((pos-2)&31)<<24) | ze
            .word nop,rise | ze
            .set pos,pos+1
        .endr
        .word 0x3e3c0010 | (gpo << 10) | (4 << 14) | ze,nop,rise | ze
    .endif
    /* First idle bit was emitted above on reads. */
    .rept (8-\read)
        .word low | ze,nop,rise | ze
    .endr
.endm
.irp phase,3,4,5
    swd_transaction 1,1,\phase
    swd_transaction 0,1,\phase
    swd_transaction 1,4,\phase
    swd_transaction 0,4,\phase
.endr
