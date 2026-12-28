/* SPDX-License-Identifier: BSD-3-Clause
 * Offline alphabet for the PA6 scheduled-branch experiment.
 * GPO[2:0] drives TMS,TDI,TCK. GPI[3] reads TDO. R0..R7 are
 * dictionary bases. RA is the byte index, saved by caller on entry.
 */
.section .rodata.dict,"a",%progbits
.equ gpo,8
.equ gpi,14
.equ pc_reg,13
.equ index_reg,15
.word 0x12
.word 0x01080402 | (gpo<<14) | (gpi<<20) /* STRB_POST */
.word 0x01000402 | (gpo<<14) | (gpi<<20) /* STRB_PRE  */
.word 0x84000d | (5<<10) | (gpi<<14)
.word 0xfc000002 | (5<<20) /* STRB R0,R5,-4 */
.irp delta,0,2,4,6
    .word 0x00100001 | (index_reg<<10) | (gpo<<14) | ((8+\delta)<<24)
    .word 0x4000c | (gpo<<10) | (gpo<<14) | (\delta<<20)
.endr
/* Signed ADD_IMM. Account for both pointer movement and pin changes. */
.set n,-15
.rept 12
    .word 0x40006 | (gpo<<10) | (gpo<<14) | ((n&4095)<<20)
    .set n,n+2
.endr
/* LSL_ADDS to PC requests a scheduled branch. Two instructions follow. */
.irp base,0,1,2,3,4,5,6,7
    .irp shift,5,6,7,8,9
        .word 0x80000210 | (pc_reg<<10) | (\base<<14) | (index_reg<<20) | (\shift<<24)
    .endr
.endr
.word 0x200 | (pc_reg<<10) | (index_reg<<14) /* MOVS PC,RA */
.irp endreg,1,2,3,4,5,6
    .word 0x1a | (\endreg<<14) | (7<<20)
.endr
.irp symbol,2,4
    .word 0x62006 | (\symbol<<20)
    .word 0x62006 | ((8+\symbol)<<20)
    .word 0x6200d | ((4096-8+\symbol)<<20)
.endr

#ifdef LOOKAHEAD
/* CFM is available while the event logic is unused. */
.irp delta,0,2,4,6
    .word 0x00100001 | (11<<10) | (gpo<<14) | ((16+\delta)<<24)
.endr
.irp base,0,1,2,3,4,5,6,7
    .irp shift,5,6,7,8,9
        .word 0x80000210 | (pc_reg<<10) | (\base<<14) | (11<<20) | (\shift<<24)
    .endr
.endr
.word 0x1a | (4<<14) | (index_reg<<20) /* TIGHT_LOOP R4,RA */
.word 0x410c0210 | (gpo<<10) | (gpo<<14) | (3<<20) /* ROR_ORS GPO,GPO,R3,1 */
.word 0x0022200d /* AND GPO,GPO,R2 */
.word 0x00122006 /* ADD GPO,GPO,R1 */
.irp delta,0,2,4,6
    .word 0x00100001 | (index_reg<<10) | (gpo<<14) | ((16+\delta)<<24)
.endr
.irp delta,-23,-21,-19,-17
    .word 0x62006 | ((\delta&4095)<<20)
.endr
.word 0x00122008 /* SUB GPO,GPO,R1 */
.irp reg,1,3
    .irp delta,2,4
        .word 0x00100001 | (\reg<<10) | (gpo<<14) | ((16+\delta)<<24)
    .endr
.endr
.irp shift,3,4,5,6,7,8,9
    .word 0x80000210 | (3<<5) | (pc_reg<<10) | (index_reg<<20) | (\shift<<24)
.endr
.irp shift,3,4,5,6,7,8,9
    .word 0x80000210 | (3<<5) | (pc_reg<<10) | (pc_reg<<14) | (index_reg<<20) | (\shift<<24)
.endr
.irp endreg,5,6,7
    .word 0x1a | (\endreg<<14) | (index_reg<<20)
.endr
/* Positive-flag branch, index in RA, variable left shift in R3. */
.irp base,0,13,11
    .word 0x80000219 | (3<<5) | (pc_reg<<10) | (\base<<14) | (index_reg<<20) | (3<<24)
.endr
#endif

#ifdef STREAM_ENDS
/* R2 walks an aligned table. RA is the unsigned extra repeat count. */
.irp endreg,1,3,4,5,6,7,11
    .word 0x011c0001 | (2<<14) | (\endreg<<10)
    .word 0x1a | (\endreg<<14) | (index_reg<<20)
.endr
.word 0x80000210 | (pc_reg<<10) | (index_reg<<20) | (10<<24)
#endif

#ifdef STREAM_ENDS
/* ADD_IMM CFM,PC,12*n. PC is two words ahead in a linear fragment. */
.set distance,12
.rept 170
    .word 0x40006 | (11<<10) | (pc_reg<<14) | (distance<<20)
    .set distance,distance+12
.endr
#endif

#ifdef SHARED_WINDOWS
/* Count already in CFM. Use RA for the PC-relative loop end. */
.word 0x1a | (index_reg<<14) | (11<<20)
.set distance,12
.rept 170
    .word 0x40006 | (index_reg<<10) | (pc_reg<<14) | (distance<<20)
    .set distance,distance+12
.endr
#endif

#ifdef CROSS_WINDOWS
/* Release the current receive row as part of the last sample. */
.word 0x00322008 /* SUB GPO,GPO,R3 */
.word 0x09080402 | (gpo<<14) | (gpi<<20)
.irp symbol,0,2,4,6
    .word 0x6200d | ((4096-8+\symbol)<<20)
.endr
.irp src,15,11
    .irp base,0,1,2,3,4,5,6,7
        .irp shift,2,3,4
            .word 0x80000210 | (pc_reg<<10) | (\base<<14) | (\src<<20) | (\shift<<24)
        .endr
    .endr
.endr
/* Scheduled branches with the shift in R3. R4 is the penultimate drop. */
.irp src,15,11
    .word 0x83000219 | (pc_reg<<10) | (5<<14) | (\src<<20)
.endr
.irp delta,2,4
    .word 0x00100001 | (4<<10) | (gpo<<14) | ((16+\delta)<<24)
.endr
.word 0x00422008 /* SUB GPO,GPO,R4 */
.irp base,0,2,6,7
    .word 0x83000219 | (pc_reg<<10) | (\base<<14) | (index_reg<<20)
.endr
#endif

#ifdef THREE_DROPS
/* Third falling correction in R6, loaded ahead of both PC tokens. */
.irp delta,2,4
    .word 0x00100001 | (6<<10) | (gpo<<14) | ((16+\delta)<<24)
.endr
.word 0x00622008 /* SUB GPO,GPO,R6 */
/* The late lane can rise on the row advance. */
.word 0x00962006, 0x00b62006
#endif
