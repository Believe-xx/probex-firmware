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
option(PROBEX_PA6_EZH "Experimental LPC55S69 EZH-B SWD/JTAG engine" OFF)
option(PROBEX_PA6_EZH_FAST "Expose unmeasured 2/4 MHz EZH SWD/JTAG settings" OFF)
option(PROBEX_PA6_EZH_50 "Experimental 3-cycle EZH bursts on LPC55S69 1B" OFF)
if(PROBEX_PA6_EZH_50)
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
if(PROBEX_PA6_EZH_50)
    set(probex_build_jtag_max_hz 50000000)
endif()
set(probex_build_cjtag_max_hz 0)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

set(port_sources boards/mcu_link_pa6/board_profile.c boards/mcu_link_pa6/wire.c boards/mcu_link_pa6/wch.c
    ports/lpc55s69/pal.c ports/lpc55s69/cdc.c ports/lpc55s69/swo.c ports/lpc55s69/usb_dc.c
    ports/lpc55s69/dual_core.c ports/lpc55s69/debug_client.c)
if(PROBEX_PA6_EZH)
    list(APPEND port_sources boards/mcu_link_pa6/ezh.c boards/mcu_link_pa6/ezh_program.S)
endif()
set_source_files_properties(${port_sources} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
# Replace the single-core scheduler. Only protocol and target code sees the
# CPU1 client API. CherryUSB, the endpoint queues and the UART stay on CPU0.
list(FILTER PROBEX_CORE_C_SOURCES EXCLUDE REGEX "/src/main[.]c$")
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
    PROBEX_PA6_EZH=$<BOOL:${PROBEX_PA6_EZH}>
    $<$<BOOL:${PROBEX_PA6_EZH_50}>:PROBEX_JTAG_FENCED_SCAN=1>
    PROBEX_PA6_EZH_50=$<BOOL:${PROBEX_PA6_EZH_50}>
    PROBEX_PA6_EZH_FAST=$<BOOL:${PROBEX_PA6_EZH_FAST}>
    NDEBUG PROBEX_ENABLE_CJTAG=0 PROBEX_ENABLE_WCH=1 PROBEX_USE_SCAN_OVERLAY=0
    # Reuse the packed short-frame and batch API. PA6 uses CPU1 GPIO for WCH.
    PROBEX_WCH_PIO=1 PROBEX_WCH_PA6=1 PROBEX_WCH_SDI_NATIVE_CLOCK=1
    PROBEX_ENABLE_ARM_NATIVE_DEBUG=1 PROBEX_ENABLE_RV32_NATIVE_DEBUG=1
    PROBEX_ARM_MEM_PIPELINE=1 PROBEX_ARM_APV2_BLOCK=1 PROBEX_ARM_FAST_IR=1 PROBEX_JTAG_DIRECT_SEQUENCE=1
    PROBEX_JTAG_UNALIGNED_BURST=1 PROBEX_JTAG_UNALIGNED_WRITE_BURST=1
    PROBEX_JTAG_PROGBUF_BATCH=1 PROBEX_JTAG_CHECKED_JOBS=1 PROBEX_JTAG_PACED_SAMPLES=1
    PROBEX_USB_ARM_HANDOFF=1 PROBEX_ENABLE_ARM_SWO=1 PROBEX_SWO_REQUIRES_SWD=1
    PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h" PROBEX_USB_REMOTE_ENGINE=1
    PROBEX_USB_OUT_PACKET_BYTES=512U PROBER_USB_RX_QUEUE_BUFFER_COUNT=18U)
# Both cores execute this image. CPU1 lacks the DSP and FP extensions.
set(arch -mcpu=cortex-m33+nodsp -mthumb -mfloat-abi=soft)
target_compile_options(probex PRIVATE ${arch} -O2 -ffunction-sections -fdata-sections)
# SDK startup handles .data and .bss. Reserve its NOLOAD shared RAM for the fault record.
target_link_options(probex PRIVATE ${arch} -nostartfiles --specs=nano.specs --specs=nosys.specs
    -Wl,--gc-sections,--print-memory-usage,-Map=probex.map
    -Wl,--defsym=__stack_size__=16384,--defsym=__use_shmem__=1 -T${linker})
set_target_properties(probex PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${linker}")
if(PROBEX_PA6_EZH_50)
    set(stream_ld "${CMAKE_CURRENT_LIST_DIR}/ezh_stream.ld")
    # The SDK emits a dummy .stack below __StackLimit. Put it at the
    # actual CPU0 stack so that it cannot overlap the fixed EZH stream.
    target_link_options(probex PRIVATE -T${stream_ld} -Wl,--section-start=.stack=0x2002d800)
    set_property(TARGET probex APPEND PROPERTY LINK_DEPENDS "${stream_ld}")
endif()
add_custom_command(TARGET probex POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:probex> probex-mcu-link-pa6.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:probex> probex-mcu-link-pa6.hex
    VERBATIM)
