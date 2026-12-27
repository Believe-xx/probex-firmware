/* SPDX-License-Identifier: BSD-3-Clause */
/* Augment the SDK script. Keep the CPU1 code/data and the EZH instruction
 * stream on different AHB slaves. Reserve space before the SDK stack. */
SECTIONS
{
    .pa6_stream 0x20020000 (NOLOAD) :
    {
        KEEP(*(.pa6_stream))
    } > m_data
    ASSERT(ADDR(.stack) == __StackLimit, "PA6 CPU0 stack moved")
    ASSERT(ADDR(.pa6_stream) >= __HeapLimit, "PA6 stream overlaps heap")
    ASSERT(ADDR(.pa6_stream) + SIZEOF(.pa6_stream) <= __StackLimit, "PA6 stream overlaps stack")
}
