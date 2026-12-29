# SPDX-License-Identifier: BSD-3-Clause
# Standalone Open-Source AG32VF407/VH407 + On-Chip FPGA ProbeX Firmware Build
#
# Usage:
#   cmake -S firmware -B build/ag32 -G Ninja \
#     -DPROBEX_PORT=ag32 \
#     -DCMAKE_TOOLCHAIN_FILE=<path/to/clang-ag32.cmake> \
#     -DAG32_SDK_DIR=<path/to/ag32/sdk> \
#     -DPROBEX_CHERRYUSB_DIR=<path/to/CherryUSB>
#   cmake --build build/ag32

project(probex VERSION ${PROBEX_VERSION} LANGUAGES C ASM)
include(cmake/probex_core.cmake)

set(AG32_SDK_DIR "" CACHE PATH "Path to AG32VF407/VH407 SDK directory (containing src/alta.h)")
set(PROBEX_CHERRYUSB_DIR "" CACHE PATH "Path to upstream CherryUSB directory (with port/chipidea)")
set(AG32_LINKER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/ag32_flash.ld" CACHE FILEPATH "AG32 linker script (.ld)")
option(AG32_TCX "Use official L48/Q32 TCX wiring and patchable pin map" OFF)
set(AG32_PACKAGE "l100" CACHE STRING "AG32 package for embedded prebuilt FPGA bitstream: l100, l48, or q32")
set(AG32_BITSTREAM_MODE "fpga" CACHE STRING "Embedded FPGA bitstream mode: fpga, gpio-allpins, or none")

if(NOT EXISTS "${AG32_SDK_DIR}/src/alta.h")
    message(FATAL_ERROR "Set AG32_SDK_DIR to an AG32 SDK checkout containing src/alta.h")
endif()
if(NOT EXISTS "${PROBEX_CHERRYUSB_DIR}/port/chipidea/usb_dc_chipidea.c")
    message(FATAL_ERROR "Set PROBEX_CHERRYUSB_DIR to CherryUSB containing port/chipidea/usb_dc_chipidea.c")
endif()

set(lite_profile "ag32_fpga")
set(lite_profile_id 17)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE lite_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT lite_revision)
    set(lite_revision "unknown")
endif()
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)
set(TOOLCHAIN_VARIANT "${CMAKE_C_COMPILER_ID}")
set(HPM_BUILD_TYPE "flash_xip")
set(lite_uf2_address "0x80000000")
set(probex_debug_scan_backend "fpga_streamer")
set(probex_build_jtag_max_hz 20000000)
set(probex_build_cjtag_max_hz 4000000)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

file(GLOB AG32_SDK_SOURCES "${AG32_SDK_DIR}/src/*.c")
list(FILTER AG32_SDK_SOURCES EXCLUDE REGEX "tiny-malloc\\.c$")

set(AG32_PORT_SOURCES
    ports/ag32/ag32_pal.c
    ports/ag32/ag32_usb_dcd.c
    ports/ag32/ag32_cdc_uart.c
    boards/ag32_fpga/ag32_arm_stream.c
    boards/ag32_fpga/ag32_cjtag.c
    boards/ag32_fpga/ag32_dbg_fpga.c
    boards/ag32_fpga/ag32_dbg_gpio.c
    boards/ag32_fpga/board_profile.c
    src/protocol/tunnel_arm_native.c
    src/protocol/riscv/tunnel_rv32_native.c
)
set_source_files_properties(${AG32_PORT_SOURCES} PROPERTIES COMPILE_OPTIONS "-std=gnu11;-Wall;-Wextra;-Werror")
set_source_files_properties(boards/ag32_fpga/ag32_dbg_fpga.c boards/ag32_fpga/ag32_dbg_gpio.c boards/ag32_fpga/ag32_arm_stream.c boards/ag32_fpga/ag32_cjtag.c
    PROPERTIES COMPILE_OPTIONS "-std=gnu11;-O2;-Wall;-Wextra;-Werror")

add_executable(probex
    ${PROBEX_CORE_C_SOURCES}
    ${PROBEX_PORTABLE_MEM_SOURCE}
    ${AG32_PORT_SOURCES}
    ${AG32_SDK_SOURCES}
    "${AG32_SDK_DIR}/misc/crt.S"
    "${PROBEX_CHERRYUSB_DIR}/core/usbd_core.c"
    "${PROBEX_CHERRYUSB_DIR}/class/cdc/usbd_cdc_acm.c"
    "${PROBEX_CHERRYUSB_DIR}/port/chipidea/usb_dc_chipidea.c"
)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_LESS "12.0")
    set(AG32_MARCH "rv32imafc")
else()
    set(AG32_MARCH "rv32imafc_zicsr_zifencei")
endif()

target_compile_options(probex PRIVATE
    "-march=${AG32_MARCH}"
    -mabi=ilp32f
    -Os
    -ffunction-sections
    -fdata-sections
)

target_include_directories(probex PRIVATE
    ${PROBEX_CORE_INCLUDE_DIRS}
    ports/ag32
    boards/ag32_fpga
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_CURRENT_LIST_DIR}/../../../fpga/ag32_fpga/prebuilt"
)

target_include_directories(probex SYSTEM PRIVATE
    "${AG32_SDK_DIR}/src"
    "${AG32_SDK_DIR}/misc"
    "${PROBEX_CHERRYUSB_DIR}/core"
    "${PROBEX_CHERRYUSB_DIR}/common"
    "${PROBEX_CHERRYUSB_DIR}/class/cdc"
    "${PROBEX_CHERRYUSB_DIR}/osal"
    "${PROBEX_CHERRYUSB_DIR}/port/chipidea"
)

target_compile_definitions(probex PRIVATE
    PROBEX_ENABLE_CJTAG=1
    PROBEX_ENABLE_WCH=1
    PROBEX_WCH_PIO=1
    PROBEX_WCH_RVSWD_BURST=1
    PROBEX_WCH_SDI_NATIVE_CLOCK=1
    PROBEX_USE_SCAN_OVERLAY=0
    PROBEX_ENABLE_ARM_NATIVE_DEBUG=1
    PROBEX_ENABLE_RV32_NATIVE_DEBUG=1 PROBEX_DM_CAPTURE_PIPELINE=1
    PROBEX_ARM_MEM_PIPELINE=1 PROBEX_ARM_APV2_BLOCK=1
    PROBEX_ARM_FAST_IR=1
    PROBEX_ARM_WORKER=1
    PROBEX_USB_ARM_HANDOFF=1
    PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h"
    PROBER_MAX_WIRE_PAYLOAD=4080U
    PROBER_USB_RX_QUEUE_BUFFER_COUNT=4U
    PROBER_VENDOR_TX_SLOT_COUNT=4U
    BOARD_HSE_FREQUENCY=8000000
    _CRT_NO_RETARGET=1
)

if(AG32_PACKAGE STREQUAL "l48")
    target_compile_definitions(probex PRIVATE AG32_PKG_L48=1)
elseif(AG32_PACKAGE STREQUAL "q32")
    target_compile_definitions(probex PRIVATE AG32_PKG_Q32=1)
elseif(AG32_PACKAGE STREQUAL "l100")
    target_compile_definitions(probex PRIVATE AG32_PKG_L100=1)
else()
    message(FATAL_ERROR "Unsupported AG32_PACKAGE='${AG32_PACKAGE}' (expected l48, q32, or l100)")
endif()

set(_ag32_prefix "")
if(AG32_TCX)
    if(AG32_PACKAGE STREQUAL "l100")
        message(FATAL_ERROR "AG32_TCX requires l48 or q32")
    endif()
    target_compile_definitions(probex PRIVATE AG32_TCX=1)
elseif(NOT AG32_PACKAGE STREQUAL "l100")
    # Keep the original eight-pad bitstreams for existing wiring.
    set(_ag32_prefix "legacy/")
endif()

foreach(_pin_var AG32_PIN_SWCLK AG32_PIN_SWDIO AG32_PIN_TDI AG32_PIN_TDO AG32_PIN_NRST AG32_PIN_NTRST AG32_PIN_DIR)
    if(DEFINED ${_pin_var} AND NOT "${${_pin_var}}" STREQUAL "")
        if(NOT AG32_TCX)
            message(FATAL_ERROR "${_pin_var} requires AG32_TCX=ON")
        endif()
        target_compile_definitions(probex PRIVATE "${_pin_var}=${${_pin_var}}")
    endif()
endforeach()

if(AG32_BITSTREAM_MODE STREQUAL "fpga")
    target_compile_definitions(probex PRIVATE
        AG32_MODE_FPGA=1
        AG32_EMBED_BITSTREAM_INC="${_ag32_prefix}ag32_fpga_probex_${AG32_PACKAGE}.inc"
        BOARD_PLL_FREQUENCY=160000000
    )
elseif(AG32_BITSTREAM_MODE STREQUAL "gpio-allpins")
    target_compile_definitions(probex PRIVATE
        AG32_MODE_ALLPINS=1
        AG32_EMBED_BITSTREAM_INC="${_ag32_prefix}ag32_gpio_allpins_${AG32_PACKAGE}.inc"
        BOARD_PLL_FREQUENCY=200000000
    )
else()
    target_compile_definitions(probex PRIVATE BOARD_PLL_FREQUENCY=200000000)
endif()

if(AG32_LINKER_SCRIPT)
    target_link_options(probex PRIVATE
        "-march=${AG32_MARCH}"
        -mabi=ilp32f
        -nostartfiles
        "-T${AG32_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
    )
endif()

if(CMAKE_OBJCOPY)
    add_custom_command(TARGET probex POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:probex> ${CMAKE_CURRENT_BINARY_DIR}/probex.bin
        COMMENT "Generating probex.bin"
    )
endif()
if(CMAKE_SIZE)
    add_custom_command(TARGET probex POST_BUILD
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:probex>
        COMMENT "AG32 ProbeX ELF size"
    )
endif()
