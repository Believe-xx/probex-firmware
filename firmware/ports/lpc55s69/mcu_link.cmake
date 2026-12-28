# SPDX-License-Identifier: BSD-3-Clause
project(probex VERSION ${PROBEX_VERSION} LANGUAGES C ASM)
include(cmake/probex_core.cmake)

set(MCUX_SDK_DIR "" CACHE PATH "MCUXpresso SDK 2.16.0 root")
set(CMSIS_DIR "" CACHE PATH "CMSIS root containing CMSIS/Core/Include")
set(PROBEX_CHERRYUSB_DIR "" CACHE PATH "CherryUSB root")
set(device "${MCUX_SDK_DIR}/devices/LPC55S69")
set(drivers "${MCUX_SDK_DIR}/drivers")
set(clocks "${MCUX_SDK_DIR}/boards/lpcxpresso55s69")
set(usb "${PROBEX_CHERRYUSB_DIR}")
set(linker "${device}/gcc/LPC55S69_cm33_core0_flash.ld")
foreach(required "${linker}" "${clocks}/clock_config.c" "${CMSIS_DIR}/CMSIS/Core/Include/core_cm33.h"
                 "${usb}/core/usbd_core.c")
    if(NOT EXISTS "${required}")
        message(FATAL_ERROR "Missing ${required}. See ports/lpc55s69/README.md for dependencies.")
    endif()
endforeach()

set(lite_profile mcu_link_pa6)
set(lite_profile_id 18)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE lite_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT lite_revision)
    set(lite_revision unknown)
endif()
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)
set(TOOLCHAIN_VARIANT arm-none-eabi)
set(HPM_BUILD_TYPE flash)
set(lite_uf2_address 0)
option(PROBEX_PA6_UF2 "Build PA6 UF2 loader and relocated application" OFF)
if(PROBEX_PA6_UF2)
    set(lite_uf2_address 0x10000)
    set(sdk_linker "${linker}")
    set(linker "${CMAKE_CURRENT_BINARY_DIR}/pa6-app.ld")
    file(READ "${sdk_linker}" script)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sdk_linker}")
    string(REPLACE "ORIGIN = 0x00000000, LENGTH = 0x00000200" "ORIGIN = 0x00010000, LENGTH = 0x00000200" script "${script}")
    string(REPLACE "ORIGIN = 0x00000200, LENGTH = 0x00071E00" "ORIGIN = 0x00010200, LENGTH = 0x0003FC00" script "${script}")
    file(WRITE "${linker}" "${script}"
        "\nASSERT(ADDR(.interrupts) == 0x10000, \"PA6 app vectors\")"
        "\nASSERT(ORIGIN(m_text) == 0x10200 && __DATA_END <= 0x4fe00, \"PA6 app layout\")"
        "\nASSERT(SIZEOF(.core1_code) == 0, \"PA6 requires a shared dual-core image\")"
        "\nASSERT(__RPMSG_SH_MEM_END__ <= 0x20032fe0, \"PA6 mailbox overlap\")\n")
endif()
option(PROBEX_PA6_EZH "Experimental LPC55S69 EZH-B SWD/JTAG engine" OFF)
option(PROBEX_PA6_FAST_GPIO "CPU1 AHB GPIO bursts on LPC55S69 1B" OFF)
if(PROBEX_PA6_FAST_GPIO AND PROBEX_PA6_EZH)
    message(FATAL_ERROR "Choose one PA6 scan engine")
endif()
option(PROBEX_PA6_EZH_FAST "Expose unmeasured 2/4 MHz EZH SWD/JTAG settings" OFF)
option(PROBEX_PA6_EZH_30 "Experimental 5-cycle EZH stream on LPC55S69 1B" OFF)
option(PROBEX_PA6_EZH_PROFILE "Read back PA6 raw JTAG timing over EP0" OFF)
if(PROBEX_PA6_EZH_PROFILE AND NOT (PROBEX_PA6_EZH_30 AND PROBEX_PA6_UF2))
    message(FATAL_ERROR "PA6 profiling requires the 30 MHz UF2 image")
endif()
option(PROBEX_PA6_EZH_50 "Experimental 3-cycle EZH bursts on LPC55S69 1B" OFF)
if(PROBEX_PA6_EZH_30 AND PROBEX_PA6_EZH_50)
    message(FATAL_ERROR "Choose one PA6 EZH burst rate per image")
endif()
set(PROBEX_PA6_EZH_BURST OFF)
if(PROBEX_PA6_EZH_30 OR PROBEX_PA6_EZH_50)
    set(PROBEX_PA6_EZH_BURST ON)
    set(PROBEX_PA6_EZH_FAST ON)
endif()
if(PROBEX_PA6_EZH)
    set(probex_debug_scan_backend ezh)
else()
    set(probex_debug_scan_backend gpio)
endif()
set(probex_build_jtag_max_hz 1000000)
if(PROBEX_PA6_EZH_FAST)
    if(NOT PROBEX_PA6_EZH)
        message(FATAL_ERROR "PROBEX_PA6_EZH_FAST requires PROBEX_PA6_EZH")
    endif()
    set(probex_build_jtag_max_hz 4000000)
endif()
set(pa6_usb_fast OFF)
if(PROBEX_PA6_EZH_30 OR PROBEX_PA6_FAST_GPIO)
    set(pa6_usb_fast ON)
    set(probex_build_jtag_max_hz 30000000)
elseif(PROBEX_PA6_EZH_50)
    set(probex_build_jtag_max_hz 50000000)
endif()
set(probex_build_cjtag_max_hz 4000000)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

set(port_sources boards/mcu_link_pa6/board_profile.c boards/mcu_link_pa6/wire.c boards/mcu_link_pa6/cjtag.c
    ports/lpc55s69/pal.c ports/lpc55s69/cdc.c ports/lpc55s69/swo.c ports/lpc55s69/usb_dc.c
    ports/lpc55s69/dual_core.c ports/lpc55s69/debug_client.c)
if(PROBEX_PA6_EZH)
    list(APPEND port_sources boards/mcu_link_pa6/ezh.c boards/mcu_link_pa6/ezh_program.S)
endif()
if(PROBEX_PA6_FAST_GPIO)
    list(APPEND port_sources boards/mcu_link_pa6/fast_gpio.S)
endif()
set_source_files_properties(${port_sources} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
# Replace the single-core scheduler. Only protocol and target code sees the
# CPU1 client API. CherryUSB, the endpoint queues and the UART stay on CPU0.
list(FILTER PROBEX_CORE_C_SOURCES EXCLUDE REGEX "/src/main[.]c$")
list(FILTER PROBEX_CORE_C_SOURCES EXCLUDE REGEX "/src/(protocol/tunnel_wch[.]c|target/wch_)")
set_property(SOURCE src/usb/probex_usb_rx_queue.c src/usb/probex_usb.c
    src/protocol/tunnel_jtag.c src/usb/probex_vendor_tx_slots.c src/protocol/tunnel_frame.c src/protocol/tunnel_dispatch.c
    APPEND PROPERTY COMPILE_DEFINITIONS PA6_USB_RAM)
set(native_sources src/protocol/tunnel_arm_native.c src/protocol/riscv/tunnel_rv32_native.c)
set(debug_sources ${PROBEX_CORE_C_SOURCES})
list(FILTER debug_sources EXCLUDE REGEX "/src/usb/")
set_property(SOURCE ${debug_sources} ${native_sources} APPEND PROPERTY COMPILE_OPTIONS
    -include "${CMAKE_CURRENT_LIST_DIR}/debug_client.h")
add_executable(probex ${PROBEX_CORE_C_SOURCES} ${PROBEX_PORTABLE_MEM_SOURCE} ${port_sources}
    boards/common/swd_wire.c ${native_sources}
    ${device}/gcc/startup_LPC55S69_cm33_core0.S ${device}/system_LPC55S69_cm33_core0.c
    ${device}/drivers/fsl_clock.c ${device}/drivers/fsl_reset.c ${device}/drivers/fsl_power.c
    ${clocks}/clock_config.c ${drivers}/common/fsl_common.c ${drivers}/common/fsl_common_arm.c
    ${drivers}/iap1/fsl_iap.c ${drivers}/wwdt/fsl_wwdt.c
    ${drivers}/flexcomm/fsl_flexcomm.c ${drivers}/flexcomm/fsl_usart.c
    ${usb}/core/usbd_core.c ${usb}/class/cdc/usbd_cdc_acm.c)
target_include_directories(probex PRIVATE ${PROBEX_CORE_INCLUDE_DIRS}
    boards/common boards/mcu_link_pa6 ports/lpc55s69 "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(probex SYSTEM PRIVATE
    ${device} ${device}/drivers ${clocks} ${CMSIS_DIR}/CMSIS/Core/Include
    ${drivers}/common ${drivers}/iap1 ${drivers}/lpc_iocon ${drivers}/wwdt ${drivers}/flexcomm ${drivers}/mailbox ${drivers}/lpc_dma
    ${usb}/core ${usb}/common ${usb}/osal ${usb}/class/cdc)
target_compile_definitions(probex PRIVATE CPU_LPC55S69JBD64_cm33_core0 __START=main __STARTUP_CLEAR_BSS
    PROBEX_PA6_USB_FAST=$<BOOL:${pa6_usb_fast}>
    PROBEX_PA6_FAST_GPIO=$<BOOL:${PROBEX_PA6_FAST_GPIO}>
    PROBEX_PA6_EZH=$<BOOL:${PROBEX_PA6_EZH}>
    # Run each protected SBA response as one DR41, retaining the two guard clocks.
    $<$<OR:$<BOOL:${PROBEX_PA6_EZH_BURST}>,$<BOOL:${PROBEX_PA6_FAST_GPIO}>>:PROBEX_JTAG_FENCED_SCAN=1>
    PROBEX_PA6_EZH_BURST=$<BOOL:${PROBEX_PA6_EZH_BURST}>
    PROBEX_PA6_EZH_PROFILE=$<BOOL:${PROBEX_PA6_EZH_PROFILE}>
    PROBEX_PA6_EZH_30=$<BOOL:${PROBEX_PA6_EZH_30}>
    PROBEX_PA6_EZH_50=$<BOOL:${PROBEX_PA6_EZH_50}>
    PROBEX_PA6_EZH_FAST=$<BOOL:${PROBEX_PA6_EZH_FAST}>
    NDEBUG PROBEX_ENABLE_CJTAG=1 PROBEX_ENABLE_WCH=0 PROBEX_ENABLE_RISCV=1 PROBEX_USE_SCAN_OVERLAY=0
    PROBEX_ENABLE_ARM_NATIVE_DEBUG=1 PROBEX_ENABLE_RV32_NATIVE_DEBUG=1
    PROBEX_ARM_MEM_PIPELINE=1 PROBEX_ARM_APV2_BLOCK=1 PROBEX_ARM_FAST_IR=1 PROBEX_JTAG_DIRECT_SEQUENCE=1
    PROBEX_JTAG_UNALIGNED_BURST=1 PROBEX_JTAG_UNALIGNED_WRITE_BURST=1
    PROBEX_JTAG_PROGBUF_BATCH=1 PROBEX_JTAG_CHECKED_JOBS=1 PROBEX_JTAG_PACED_SAMPLES=1
    PROBEX_USB_ARM_HANDOFF=1 PROBEX_ENABLE_ARM_SWO=1 PROBEX_SWO_REQUIRES_SWD=1
    PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h" PROBEX_USB_REMOTE_ENGINE=1
    $<$<BOOL:${pa6_usb_fast}>:PROBEX_USB_JOIN_RX=1>
    $<$<BOOL:${pa6_usb_fast}>:PROBEX_USB_POLL_RAMFUNC=1>
    PROBEX_USB_OUT_PACKET_BYTES=512U
    PROBER_USB_RX_QUEUE_BUFFER_COUNT=$<IF:$<BOOL:${pa6_usb_fast}>,32U,18U>)
# Both cores execute this image. CPU1 lacks the DSP and FP extensions.
set(arch -mcpu=cortex-m33+nodsp -mthumb -mfloat-abi=soft)
target_compile_options(probex PRIVATE ${arch} -O2 -ffunction-sections -fdata-sections)
if(PROBEX_PA6_EZH_BURST)
    # Insert the fixed SRAM2 buffer in address order. Move the SDK dummy
    # stack to the actual CPU0 stack, keeping its normal size and limits.
    set(stream_ld "${CMAKE_CURRENT_LIST_DIR}/ezh_stream.ld")
    file(READ "${linker}" script)
    if(NOT script MATCHES "[.]stack :")
        message(FATAL_ERROR "Cannot locate SDK CPU0 stack section")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${device}/gcc/LPC55S69_cm33_core0_flash.ld")
    string(REPLACE ".stack :" "INCLUDE \"${stream_ld}\"\n  .stack 0x2002d800 :" script "${script}")
    if(PROBEX_PA6_EZH_30)
        # Put the two-frame OUT array after the other BSS allocations.
        string(REPLACE ".bss :" ".bss (NOLOAD) :" script "${script}")
        string(REPLACE "*(.bss*)" "*(.bss*)\n    *(.pa6_out)" script "${script}")
    endif()
    set(linker "${CMAKE_CURRENT_BINARY_DIR}/pa6-burst.ld")
    file(WRITE "${linker}" "${script}")
    set_property(TARGET probex APPEND PROPERTY LINK_DEPENDS "${stream_ld}")
endif()
if(PROBEX_PA6_FAST_GPIO)
    # Keep UF2 slots unchanged. Optimize cold native command dispatch for
    # size, leaving the wire engines and the sample loop at -O2.
    set_property(SOURCE ${native_sources} src/protocol/riscv/tunnel_riscv.c
        APPEND PROPERTY COMPILE_OPTIONS -Os)
    # SRAMX has its own instruction path. The SDK copies only .data.
    file(READ "${linker}" script)
    string(REPLACE "  m_usb_sram " "  sramx (RX) : ORIGIN = 0x04000000, LENGTH = 32K\n  m_usb_sram " script "${script}")
    # Collect CPU1-only hot paths before the SDK's .text* wildcard.
    # Their flash load image precedes .text so SDK __etext stays intact.
    # Give the NOLOAD slot its own SRAMX load address so it cannot
    # inherit the flash offset and make the resident code segment RWX.
    string(REPLACE "  .text :" "  .pa6_fast : {
    __fast_begin = .;
    *(.pa6_fast) *(.pa6_fast.c)
    *(.text.dap_memory .text.arm_dap_memory .text.mem_ap_read_words .text.dap_read_pair)
    *(.text.arm_dap_mem_run_* .text.arm_dap_batch_word .text.batch_word .text.batch_write*)
    *(.text.instruction .text.dr_frame .text.read_completion .text.word_checked .text.prepare_dap)
    *(.text.ap_scan .text.drain .text.drain_read_with_status .text.arm_jtag_read_regions .text.arm_jtag_mem_scan)
    *(.text.pa6_swd_accelerated .text.probex_board_voltage_matched_for_debug .text.arm_dap_tar_high_needs_clear)
    *(.text.batch_complete_ap .text.batch_restore_csw .text.arm_dap_prepare_legacy_tar_high .text.arm_dap_batch_memory)
    *(.text.arm_dap_read_selected .text.arm_dap_batch_register .text.batch_check_status .text.arm_jtag_batch_word)
    *(.text.tunnel_arm_periodic_dump_handle .text.tunnel_arm_rtt_handle .text.arm_rtt_*)
    *(.text.arm_dap_rtt_memory .text.probex_swd_exchange .text.probex_swd_mem_ap_burst)
    *(.text.tunnel_arm_handle .text.tunnel_arm_memory_queued .text.tunnel_arm_memory_kind)
    . = ALIGN(4);
  } > sramx AT> m_text
  .pa6_slot (NOLOAD) : AT(ADDR(.pa6_slot)) { . = ALIGN(4); KEEP(*(.pa6_slot)) } > sramx
  __fast_end = ADDR(.pa6_fast) + SIZEOF(.pa6_fast);
  __fast_flash = LOADADDR(.pa6_fast);
  .text :" script "${script}")
    # Isolate CPU1's downward-growing stack from USB/SWO data. The SDK
    # normally places a dummy stack after the heap instead of at MSP.
    string(REPLACE ".stack :" ".pa6_stack 0x20024000 (NOLOAD) : { KEEP(*(.pa6_stack)) } > m_data
  .stack 0x2002d800 (NOLOAD) :" script "${script}")
    string(APPEND script "
ASSERT(__HeapLimit <= ADDR(.pa6_stack), \"CPU1 stack overlaps data\")
ASSERT(SIZEOF(.pa6_stack) == 0x4000 && ADDR(.stack) == __StackLimit, \"PA6 stack layout\")
ASSERT(__fast_end <= ADDR(.pa6_slot) && ADDR(.pa6_slot) + SIZEOF(.pa6_slot) <= 0x04008000, \"CPU1 SRAMX overflow\")
")
    set(linker "${CMAKE_CURRENT_BINARY_DIR}/pa6-gpio.ld")
    file(WRITE "${linker}" "${script}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${device}/gcc/LPC55S69_cm33_core0_flash.ld")
endif()
# SDK startup handles .data and .bss. Reserve its NOLOAD shared RAM for the fault record.
target_link_options(probex PRIVATE ${arch} -nostartfiles --specs=nano.specs --specs=nosys.specs
    -Wl,--gc-sections,--print-memory-usage,-Map=probex.map
    -Wl,--defsym=__stack_size__=16384,--defsym=__use_shmem__=1 -T${linker})
set_target_properties(probex PROPERTIES SUFFIX ".elf")
set_property(TARGET probex APPEND PROPERTY LINK_DEPENDS "${linker}")
add_custom_command(TARGET probex POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:probex> probex-mcu-link-pa6.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:probex> probex-mcu-link-pa6.hex
    VERBATIM)

if(PROBEX_PA6_UF2)
    target_compile_definitions(probex PRIVATE PA6_UF2_APP PROBEX_USB_VENDOR_HANDLER=pa6_image_info)
    include(ports/lpc55s69/uf2/boot.cmake)
endif()
