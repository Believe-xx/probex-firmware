// SPDX-License-Identifier: BSD-3-Clause
// CPU1, Cortex-M33 without DSP. All edge stores go through masked MPIN.
// Tails enter the unrolled suffix. No timer polling or spills inside a bit.
.syntax unified
.thumb
.section .pa6_fast,"ax",%progbits

.macro entry name
.balign 4
.global \name
.type \name,%function
.thumb_func
\name:
.endm

// r0 = MPIN, r1 = first data byte alias, r2 = LSB-first word,
// r3 = bit count (1..32 for SWD or 1..8 for JTAG).
.macro suffix count, stride, label
    rsb r3,r3,#\count
    movs r4,#\stride
    mul r4,r3,r4
    adr.w r5,\label
    adds.n r5,#1
    add r4,r5
.endm


// period=5 stays resident. Other kernels are copied one at a time to
// the same SRAMX slot. The slow template calls two register-neutral
// delays, so its stride is independent of the requested slow period.
.macro low
.if slow
    bl .Llow
.else
    .rept (period/2-2)
        mov r8,r8
    .endr
.endif
.endm

.macro high
.if slow
    bl .Lhigh
.else
    .rept ((period+1)/2-3)
        mov r8,r8
    .endr
.endif
.endm

.macro tx32
.rept 32
    str.n r1,[r0]
    adds.n r3,r1,#1
    low
    str.n r3,[r0]
    high
    lsrs.n r2,#1
    lsls.n r1,r2,#2
.endr
.endm

// Keep the sample close to the rising edge, including ACK and parity.
// Stretch high only AFTER LDRB. Some targets advance during high.
.macro rx32
.set pos,31
.rept 32
    str.n r2,[r0]
    adds.n r7,r2,#1
    low
    str.n r7,[r0]
    orr.w r6,r6,r5,lsl #pos
    ldrb.n r5,[r1]
    high
.set pos,(pos+1)&31
.endr
.endm

// TDO crosses the GPIO input synchronizer. Select the sample slot from
// the number of CPU cycles per TCK, for both lane and single-TAP scans.
// Period zero is the variable-delay template, never a short period.
.macro jtag_timing
    .set jt_pipeline, (period > 0 && period <= 6)
    .set jt_end_high, (period > 6 && period < 10)
.endm

// One train of identical SWD requests. r0 MPIN, r1 DIO byte alias,
// r2 SRAM buffer (possibly unaligned), r3 (count << 8) | request byte.
// Return zero on success or (remaining << 8) | ACK/error. Do not access
// any subsequent word after a failed ACK or a parity error.
.macro drw_begin
    push {r4-r11,lr}
    mov r8,r2
    lsr.w r9,r3,#8
    mrs r10,primask
    uxtb r3,r3
    lsl.w r11,r3,#2
    sub.w ip,r0,#0x180
    movs r4,#4
    movs r2,#0
    .balign 4
1:  mov r3,r11
    .rept 7
        str.n r3,[r0]
        adds.n r5,r3,#1
        low
        str.n r5,[r0]
        high
        lsrs.n r3,#1
        bic.w r3,r3,#3
    .endr
    // Park high. Make P0_2 an input before switching U4. Hold CLK
    // high through PIN readback, six instructions after DSB before
    // Trn falls and a full turnaround clock before the first ACK.
    str.n r4,[r0]
    adds.n r5,r4,#1
    low
    str.n r5,[r0]
    high
    str.w r4,[ip,#0x400]
    strb r2,[r1,#26]
    dsb
    // Fixed delay before reading the DIR pad.
    movs r3,#0
    eors r3,r2
    eors r3,r2
    ldr.w r3,[ip,#0x100]
    tst.w r3,#(1<<28)
    bne.w 8f
    // Clear the pipeline during Trn. The first real sample is ACK[0].
    str.n r2,[r0]
    adds.n r7,r2,#1
    low
    str.n r7,[r0]
    high
    movs r5,#0
    movs r6,#0
    .irp shift,31,0,1
        str.n r2,[r0]
        adds.n r7,r2,#1
        low
        str.n r7,[r0]
        orr.w r6,r6,r5,lsl #\shift
        ldrb.n r5,[r1]
        high
    .endr
    orr.w r6,r6,r5,lsl #2
.endm

// Fold the abort check into the final turnaround clock. Do not
// re-enable P0_2 after an abort even if it interrupted the ACK.
.macro host_dir
    low
    cpsid i
    ldr.w r3,[ip,#0x80]
    str.n r7,[r0]
    lsls r3,#31
    bne.w 7f
    strb r7,[r1,#26]
    dsb
.endm

.macro drive
    ldr.w r5,[ip,#0x100]
    tst.w r5,#(1<<28)
    beq.w 7f
    str.w r4,[ip,#0x380]
    msr primask,r10
    high
.endm

.macro drw_end
    // Count down during the idle clock, with data low.
    str.n r2,[r0]
    subs.w r9,r9,#1
    low
    str.n r7,[r0]
    high
    bne.w 1b
    movs r0,#0
    pop {r4-r11,pc}
7:  msr primask,r10
8:  movs r6,#0x20
9:  orr.w r0,r6,r9,lsl #8
    pop {r4-r11,pc}
.endm


.macro jt_prepare
    // Prepare edge+1. P0_1 is TDI, P0_2 TMS. Edge 37 drives
    // data[31] together with TMS, followed by Update-DR and idle.
    .if edge==2
        and.w r4,r2,r8,lsl #1
    .elseif edge==3
        and.w r4,r2,r8
    .elseif edge==4
        and.w r4,r2,r8,lsr #1
    .elseif edge==5
        and.w r4,r2,r3,lsl #1
    .elseif edge==6
        and.w r4,r2,r3
    .elseif edge>=7 && edge<=35
        and.w r4,r2,r3,lsr #(edge-6)
    .elseif edge==36
        mov r4,r9
    .elseif edge==37
        movs r4,#4
    .else
        movs r4,#0
    .endif
.endm

// One single-TAP DPACC/APACC scan, RTI to RTI. r2 request, r3 data.
// Use a spare slot to form the next TDI level when available.
// At five cycles precompute all three request levels for scans with
// zero outgoing data. Writes can use pa6_jtag_status
// when only ACK is needed. Other full-duplex scans use the lane shifter.
// Fold TDO one cycle late. Return ACK in r0 and data in r1.
.macro jt_drw
.if period==5
    push {r4-r7,lr}
    // ip and r6 are free until the first ACK and data samples.
    movs r4,#2
    and.w r6,r4,r2,lsr #1
    and.w r4,r4,r2,lsl #1
    and.w ip,r2,#2
    movs r2,#0
    movs r3,#4
.else
    push {r4-r9,lr}
    mov r8,r2
    movs r2,#2
    movs r4,#4
    lsr.w r9,r3,#31
    orr.w r9,r4,r9,lsl #1
    mov.w ip,#0
    movs r6,#0
.endif
    movs r5,#0
    .balign 4
.set edge,0
.rept 40
    .if period!=5
        str.n r4,[r0]
        adds.n r7,r4,#1
    .elseif edge==0 || edge==37 || edge==38
        str.n r3,[r0]
        adds.n r7,r3,#1
    .elseif edge==3
        str.n r4,[r0]
        adds.n r7,r4,#1
    .elseif edge==4
        str.w ip,[r0]
        add.w r7,ip,#1
    .elseif edge==5
        str.n r6,[r0]
        adds.n r7,r6,#1
    .else
        str.n r2,[r0]
        adds.n r7,r2,#1
    .endif
    .if jt_pipeline
        // Read the preceding bit before raising TCK. Navigation edges
        // prime the pipeline and Update-DR drains the final data bit.
        ldrb.n r5,[r1]
    .else
        jt_prepare
        .if slow
            bl .Llow+2
        .else
            .rept (period/2-3)
                mov r8,r8
            .endr
        .endif
    .endif
    str.n r7,[r0]
    .if period==5 && edge==4
        mov.w ip,r5
    .elseif period==5 && edge==7
        mov.w r6,r5
    .elseif edge>=4 && edge<=6
        orr.w ip,ip,r5,lsl #(edge-4)
    .elseif edge>=7 && edge<=38
        orr.w r6,r6,r5,lsl #(edge-7)
    .else
        orr.w r5,r5,r5
    .endif
    .if jt_pipeline
        .if period != 5
            jt_prepare
        .endif
    .elseif jt_end_high
        high
        ldrb.n r5,[r1]
    .else
        ldrb.n r5,[r1]
        high
    .endif
.set edge,edge+1
.endr
.if period==5
    str.n r2,[r0]
.else
    str.n r4,[r0]
.endif
    mov r0,ip
    mov r1,r6
.if period==5
    pop {r4-r7,pc}
.else
    pop {r4-r9,pc}
.endif
.endm

.macro jt_group first=r4
    .irp dst,\first,r5,r6,r7,r8,r9,r10,r11
        str.n r2,[r0]
        adds.n r3,r2,#1
        .if jt_pipeline
            // First sample belongs to the preceding group. Discard it
            // even for a one-bit suffix and drain the last bit below.
            ldrb.w \dst,[r1]
        .else
            low
        .endif
        str.n r3,[r0]
        lsrs.n r2,#3
        .if jt_pipeline
            .if period == 6
                mov r8,r8
            .endif
        .elseif jt_end_high
            high
            ldrb.w \dst,[r1]
        .else
            ldrb.w \dst,[r1]
            high
        .endif
    .endr
.endm

.macro jtag_kernel prefix
// Eight 3-bit symbols (0,TDI,TMS). Save samples in registers so no
// stack or lookup-table access competes with GPIO during the burst.
.balign 4
.L\prefix\()_fast_jtag:
entry \prefix\()_fast_jtag
    .if slow
    push {r4-r11,lr}
    .else
    push {r4-r11}
    .endif
    suffix 8,(12+extra),97f
    mov ip,r3
    movs r5,#0
    movs r6,#0
    movs r7,#0
    mov r8,r5
    mov r9,r5
    mov r10,r5
    mov r11,r5
    mov r3,r4
    movs r4,#0
    bx r3
.balign 4
97:
    jt_group
.if (. - 97b) != 8*(12+extra)
.error "JTAG stride"
.endif
    orr.w r0,r4,r5,lsl #1
    orr.w r0,r0,r6,lsl #2
    orr.w r0,r0,r7,lsl #3
    orr.w r0,r0,r8,lsl #4
    orr.w r0,r0,r9,lsl #5
    orr.w r0,r0,r10,lsl #6
    orr.w r0,r0,r11,lsl #7
    .if jt_pipeline
        // Drain the final TDO while TCK stays high, without a dummy clock.
        ldrb.n r3,[r1]
        orr.w r0,r0,r3,lsl #8
        add.w ip,ip,#1
    .endif
    lsr.w r0,r0,ip
    .if slow
    pop {r4-r11,pc}
    .else
    pop {r4-r11}
    bx lr
    .endif
.size \prefix\()_fast_jtag,.-\prefix\()_fast_jtag
.endm

.macro image prefix,cycles
.set period,\cycles
.set slow,0
.set extra,2*(period-5)
.if period==0
    .set slow,1
    .set extra,8
.endif
.balign 4
.L\prefix\()_fast_tx:
entry \prefix\()_fast_tx
    .if slow
    push {r4,r5,lr}
    .else
    push {r4,r5}
    .endif
    suffix 32,(10+extra),99f
    lsls.n r1,r2,#2
    bx r4
.balign 4
99:
    tx32
.if (. - 99b) != 32*(10+extra)
.error "TX stride"
.endif
    .if slow
    pop {r4,r5,pc}
    .else
    pop {r4,r5}
    bx lr
    .endif
.size \prefix\()_fast_tx,.-\prefix\()_fast_tx

.balign 4
.L\prefix\()_fast_rx:
entry \prefix\()_fast_rx
    .if slow
    push {r4-r7,lr}
    .else
    push {r4-r7}
    .endif
    suffix 32,(12+extra),98f
    movs r2,#0
    movs r5,#0
    movs r6,#0
    bx r4
.balign 4
98:
    rx32
.if (. - 98b) != 32*(12+extra)
.error "RX stride"
.endif
    orr.w r6,r6,r5,lsl #31
    lsr.w r0,r6,r3
    .if slow
    pop {r4-r7,pc}
    .else
    pop {r4-r7}
    bx lr
    .endif
.size \prefix\()_fast_rx,.-\prefix\()_fast_rx

    jtag_timing
    jtag_kernel \prefix


.balign 4
.L\prefix\()_drw_read:
entry \prefix\()_drw_read
    drw_begin
    subs r6,#1
    bne.w 6f
    // ACK[2] in r5 is zero for OK. Both accumulators start clear.
    rx32
    str.n r2,[r0]
    adds.n r7,r2,#1
    low
    str.n r7,[r0]
    orr.w r6,r6,r5,lsl #31
    ldrb.n r5,[r1]
    high
    str.n r2,[r0]
    host_dir
    strb r2,[r1]
    eor.w r3,r6,r6,lsr #16
    eor.w r3,r3,r3,lsr #8
    eor.w r3,r3,r3,lsr #4
    eor.w r3,r3,r3,lsr #2
    eor.w r3,r3,r3,lsr #1
    eors r3,r5
    ands r3,r3,#1
    drive
    .if slow
    cmp r3,#0
    bne.w 5f
    .else
    cbnz r3,5f
    .endif
    str.w r6,[r8],#4
    drw_end
5:  movs r6,#16
    b 9b
6:  adds r6,#1
    b 9b
.size \prefix\()_drw_read,.-\prefix\()_drw_read

.balign 4
.L\prefix\()_drw_write:
entry \prefix\()_drw_write
    drw_begin
    str.n r2,[r0]
    cmp r6,#1
    bne.w 6f
    ldr.w r2,[r8],#4
    host_dir
    strb r2,[r1]
    eor.w r6,r2,r2,lsr #16
    eor.w r6,r6,r6,lsr #8
    eor.w r6,r6,r6,lsr #4
    eor.w r6,r6,r6,lsr #2
    eor.w r6,r6,r6,lsr #1
    and.w r6,r6,#1
    lsls r6,#2
    drive
    mov r5,r1
    lsls r1,r2,#2
    tx32
    str.n r6,[r0]
    adds.n r3,r6,#1
    low
    str.n r3,[r0]
    high
    mov r1,r5
    movs r2,#0
    drw_end
6:  low
    str.n r7,[r0]
    high
    b 9b
.size \prefix\()_drw_write,.-\prefix\()_drw_write
.balign 4
.L\prefix\()_jtag_drw:
entry \prefix\()_jtag_drw
    jt_drw
.size \prefix\()_jtag_drw,.-\prefix\()_jtag_drw
.balign 4
.global \prefix\()_drw_end
\prefix\()_drw_end:

.endm

image pa6,5

// Shortest period, status-only scan. Keep the three ACK samples in
// separate registers until RTI. This frees the high slot for next TDI
// even at five cycles. As in jt_drw, edge 4 reads the bit from edge 3.
entry pa6_jtag_status
    push {r4-r9,lr}
    mov r8,r2
    movs r2,#2
    movs r4,#4
    lsr.w r9,r3,#31
    orr.w r9,r4,r9,lsl #1
    .balign 4
.set edge,0
.rept 40
    str.n r4,[r0]
    adds.n r7,r4,#1
    .if edge==4
        ldrb.n r5,[r1]
    .elseif edge==5
        ldrb.n r6,[r1]
    .elseif edge==6
        ldrb.w ip,[r1]
    .else
        mov r8,r8
    .endif
    str.n r7,[r0]
    jt_prepare
.set edge,edge+1
.endr
    str.n r4,[r0]
    orr.w r0,r5,r6,lsl #1
    orr.w r0,r0,ip,lsl #2
    movs r1,#0
    pop {r4-r9,pc}
.size pa6_jtag_status,.-pa6_jtag_status
// Boot-only CTIMER0 measurement. Three passes of 32 clocks each. Use r4
// as loop counter instead of a discarded TDO destination. GPIO stays
// masked. The empty case measures the same loop, counter and DSB costs.
// r0 MPIN, r1 input, r2 timer, r3 mode. No flash fetches inside the sample.
.macro timed body,count
    .balign 4
    movs r4,#3
    ldr.w lr,[ip]
88: .rept \count
        .ifc \body,jt_group
        jt_group r11
    .else
        \body
    .endif
    .endr
    subs r4,#1
    bne.w 88b
    dsb
    ldr.w r0,[ip]
    sub r0,lr
    pop {r4-r11,pc}
.endm

entry pa6_gpio_time
    push {r4-r11,lr}
    mov ip,r2
    movs r2,#0
    movs r5,#0
    movs r6,#0
    cmp r3,#1
    beq .Ltime_tx
    cmp r3,#2
    beq.w .Ltime_rx
    cmp r3,#3
    beq.w .Ltime_jt
    timed tx32,0
.Ltime_tx:
    movw r2,#0x5a93
    movt r2,#0x069d
    lsls r1,r2,#2
    timed tx32,1
.Ltime_rx:
    timed rx32,1
.Ltime_jt:
    movw r2,#0x2492
    movt r2,#0x52
    timed jt_group,4
.size pa6_gpio_time,.-pa6_gpio_time


// After the flash source pointer, all entry offsets are relative. Each image is halfword-aligned Thumb
// code, including the interior BX tail targets and local BL calls.
.section .rodata.pa6_rates,"a",%progbits
.balign 4
.global pa6_images
pa6_images:
.macro descriptor prefix
    .word .L\prefix\()_fast_tx
    .short \prefix\()_drw_end - .L\prefix\()_fast_tx
    .short .L\prefix\()_fast_rx - .L\prefix\()_fast_tx
    .short .L\prefix\()_fast_jtag - .L\prefix\()_fast_tx
    .short .L\prefix\()_drw_read - .L\prefix\()_fast_tx
    .short .L\prefix\()_drw_write - .L\prefix\()_fast_tx
    .short .L\prefix\()_jtag_drw - .L\prefix\()_fast_tx
.endm
.irp n,6,8,9,10,13,15,17,0
    descriptor k\n
.endr
.section .text.pa6_rates,"ax",%progbits
.irp n,6,8,9,10,13,15,17,0
    image k\n,\n
.endr

// The second delay starts at a fixed offset in SRAMX. Only the
// suffixes actually needed for this rate are copied there.
.Llow:
.set .Lhigh,.Llow+1504
.global pa6_wait_code
pa6_wait_code:
.rept 750
    mov r8,r8
.endr
    bx lr

// A complete DMI scan starts in RTI. Six pre-expanded groups encode
// 3 entry clocks, 41 DR bits and 2 exit clocks. Replace consumed groups
// with response bytes. All branches are relative within the rate slot.
// r0 MPIN, r1 TDO byte alias, r2 groups, r3 additional Idle clocks.
.macro rv_frame prefix
.balign 4
.L\prefix\()_frame:
entry \prefix\()_frame
    push {r3-r11,lr}
    mov ip,r2
    .irp off,0,4,8,12,16
        ldr.w r2,[ip,#\off]
        bl 90f
        strb.w r4,[ip,#(\off/4)]
    .endr
    ldr.w r2,[ip,#20]
    movs r4,#0
    movs r5,#0
    bl .L\prefix\()_six
    lsrs r4,#2
    strb.w r4,[ip,#5]
    ldr r3,[sp]
    movs r2,#0
    movs r4,#1
    cbz r3,93f
92:
    str r2,[r0]
    subs r3,#1
    low
    str r4,[r0]
    high
    bne 92b
93:
    str r2,[r0]
    pop {r3-r11,pc}
.balign 4
90:
    jt_group
    // Six-clock tail enters after the two unused sample registers.
    .set  .L\prefix\()_six,90b + 2*(12+extra)
    orr.w r4,r4,r5,lsl #1
    orr.w r4,r4,r6,lsl #2
    orr.w r4,r4,r7,lsl #3
    orr.w r4,r4,r8,lsl #4
    orr.w r4,r4,r9,lsl #5
    orr.w r4,r4,r10,lsl #6
    orr.w r4,r4,r11,lsl #7
    .if jt_pipeline
        ldrb.n r3,[r1]
        orr.w r4,r4,r3,lsl #8
        lsrs r4,#1
    .endif
    bx lr
.size \prefix\()_frame,.-\prefix\()_frame
.endm

// Relocatable RV-only suffix kernels, copied to the normal rate slot.
// The Arm SWD and JTAG images above retain their original byte layout.
.section .rodata.pa6_rv,"a",%progbits
.balign 4
.global pa6_rv_images
pa6_rv_images:
.irp n,5,6,8,9,10
    .word .Lrv\n\()_fast_jtag
    .short .Lrv\n\()_end - .Lrv\n\()_fast_jtag, .Lrv\n\()_frame - .Lrv\n\()_fast_jtag
.endr
.section .text.pa6_rv,"ax",%progbits
.set slow,0
.irp n,5,6,8,9,10
    .set period,\n
    .set extra,2*(period-5)
    jtag_timing
    jtag_kernel rv\n
    rv_frame rv\n
    .if period == 5
// 30 MHz READ/NOP, RTI to RTI. Keep the late TDO slot from jt_group:
// clock 4 samples OP[0], clock 37 DATA[31], clock 44 ADDRESS[6].
// Fold samples during TCK high. r0 MPIN, r1 TDO, r2 idle, r3 packed
// TDI/TMS for clocks 37..43 (three bits per symbol), bit 31 = READ.
.balign 4
.global pa6_rv_read_offset
pa6_rv_read_offset:
    .word .Lrv_read - .Lrv5_fast_jtag
.Lrv_read:
entry rv5_read
    push {r4-r11,lr}
    mov ip,r3
    lsrs r5,r3,#30
    adds r6,r5,#1
    movs r3,#0
    movs r4,#1
    movs r7,#4
    mov.w lr,#5
    mov.w r9,#0
    mov.w r10,#0
    .set slot,0
    .rept 46
        .if slot == 0 || slot == 44
            str r7,[r0]
            mov r8,r8
            ldrb.w r8,[r1]
            str.w lr,[r0]
        .elseif slot == 3
            str r5,[r0]
            mov r8,r8
            ldrb.w r8,[r1]
            str r6,[r0]
        .elseif slot >= 37 && slot <= 43
            str.w ip,[r0]
            add.w r11,ip,#1
            ldrb.w r8,[r1]
            str.w r11,[r0]
            lsr.w ip,ip,#3
        .else
            str r3,[r0]
            mov r8,r8
            ldrb.w r8,[r1]
            str r4,[r0]
        .endif
        .if slot == 4 || slot == 5
            orr.w r9,r9,r8,lsl #(slot-4)
        .elseif slot >= 6 && slot <= 37
            orr.w r10,r10,r8,lsl #(slot-6)
        .elseif slot >= 38 && slot <= 44
            orr.w r9,r9,r8,lsl #(slot-36)
        .else
            mov r8,r8
        .endif
        .set slot,slot+1
    .endr
    cbz r2,2f
1:
    str r3,[r0]
    subs r2,#1
    str r4,[r0]
    bne 1b
2:
    str r3,[r0]
    and r0,r9,#3
    orr.w r0,r0,r10,lsl #2
    bic r1,r9,#3
    orr.w r1,r1,r10,lsr #30
    pop {r4-r11,pc}
.size rv5_read,.-rv5_read
// Fixed SBDATA0 reads. r0 MPIN, r1 TDO, r2 destination, r3 (idle<<8)|count.
// Stack holds the two reset flags and the active link. Stop before storing
// the failing response. Return (status<<8)|remaining, or 0 on success.
.balign 4
.global pa6_rv_sba_offset
pa6_rv_sba_offset:
    .word .Lrv_sba - .Lrv5_fast_jtag
.Lrv_sba:
entry rv5_sba
    push {r4-r11,lr}
    movs r4,#0
    movs r5,#1
    movs r6,#2
    movs r7,#3
    mov.w r8,#4
    mov.w r9,#5
3:
    mov.w r10,#0
    mov.w r11,#0
    .set slot,0
    .rept 46
        .if slot == 0 || slot == 43 || slot == 44
            str.w r8,[r0]
            mov r8,r8
            ldrb.w ip,[r1]
            str.w r9,[r0]
        .elseif slot == 3 || (slot >= 39 && slot <= 42)
            str r6,[r0]
            mov r8,r8
            ldrb.w ip,[r1]
            str r7,[r0]
        .else
            str r4,[r0]
            mov r8,r8
            ldrb.w ip,[r1]
            str r5,[r0]
        .endif
        .if slot == 4 || slot == 5
            orr.w r11,r11,ip,lsl #(slot-4)
        .elseif slot >= 6 && slot <= 37
            orr.w r10,r10,ip,lsl #(slot-6)
        .else
            mov r8,r8
        .endif
        .set slot,slot+1
    .endr
    lsrs.w lr,r3,#8
    beq 5f
4:
    str r4,[r0]
    subs.w lr,lr,#1
    str r5,[r0]
    bne 4b
5:
    str r4,[r0]
    ldr.w ip,[sp,#36]
    ldrb.w ip,[ip]
    ldr.w lr,[sp,#40]
    ldrb.w lr,[lr]
    dmb
    orrs.w ip,ip,lr
    bne 6f
    ldr.w ip,[sp,#44]
    ldrb.w ip,[ip]
    cmp.w ip,#2
    bne 6f
    cmp.w r11,#0
    bne 7f
    strb.w r10,[r2],#1
    .rept 3
        lsr.w r10,r10,#8
        strb.w r10,[r2],#1
    .endr
    subs r3,#1
    tst r3,#255
    bne 3b
    movs r0,#0
    pop {r4-r11,pc}
6:
    mov.w r11,#4
7:
    uxtb r0,r3
    orr.w r0,r0,r11,lsl #8
    pop {r4-r11,pc}
.size rv5_sba,.-rv5_sba
    .endif
.Lrv\n\()_end:
.endr
