/* SPDX-License-Identifier: BSD-3-Clause */
/* Included immediately after the SDK heap, before CPU0's stack. */
  .pa6_stream 0x20020000 (NOLOAD) :
  {
    KEEP(*(.pa6_stream))
    KEEP(*(.pa6_stream.rx))
    KEEP(*(.pa6_stream.stack))
  } > m_data
  ASSERT(ADDR(.stack) == __StackLimit, "PA6 CPU0 stack moved")
  ASSERT(ADDR(.pa6_stream) >= __HeapLimit, "PA6 stream overlaps heap")
  ASSERT(ADDR(.pa6_stream) + SIZEOF(.pa6_stream) <= __StackLimit, "PA6 stream overlaps stack")
