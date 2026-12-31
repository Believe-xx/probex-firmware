set(FW_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../firmware")

set(PROBEX_CORE_SRCS
    "${FW_ROOT}/src/core/probex_sched.c"
    "${FW_ROOT}/src/core/probex_stream.c"
    "${FW_ROOT}/src/core/probex_memory.c"
    "${FW_ROOT}/src/jtag/jtag_gpio.c"
    "${FW_ROOT}/src/jtag/jtag_tap.c"
    "${FW_ROOT}/src/protocol/tunnel_frame.c"
    "${FW_ROOT}/src/protocol/tunnel_dispatch.c"
    "${FW_ROOT}/src/protocol/tunnel_control.c"
    "${FW_ROOT}/src/protocol/tunnel_arm.c"
    "${FW_ROOT}/src/protocol/tunnel_arm_monitor.c"
    "${FW_ROOT}/src/protocol/tunnel_arm_native.c"
    "${FW_ROOT}/src/protocol/tunnel_jtag.c"
    "${FW_ROOT}/src/protocol/tunnel_wch.c"
    "${FW_ROOT}/src/protocol/tunnel_reset.c"
    "${FW_ROOT}/src/protocol/tunnel_spi.c"
    "${FW_ROOT}/src/protocol/riscv/tunnel_riscv.c"
    "${FW_ROOT}/src/protocol/riscv/tunnel_riscv_memory.c"
    "${FW_ROOT}/src/protocol/riscv/tunnel_riscv_monitor.c"
    "${FW_ROOT}/src/protocol/riscv/tunnel_rv32_native.c"
    "${FW_ROOT}/src/target/debug_transport.c"
    "${FW_ROOT}/src/target/arm_dap.c"
    "${FW_ROOT}/src/target/arm_jtag.c"
    "${FW_ROOT}/src/target/arm_memap_dmi.c"
    "${FW_ROOT}/src/target/wch_sdi.c"
    "${FW_ROOT}/src/target/wch_rvswd.c"
    "${FW_ROOT}/src/target/reset_transaction.c"
    "${FW_ROOT}/src/target/probex_pin_arbiter.c"
    "${FW_ROOT}/src/target/riscv/riscv_debug.c"
    "${FW_ROOT}/src/target/riscv/riscv_debug_reset.c"
    "${FW_ROOT}/src/target/riscv/riscv_debug_sba.c"
    "${FW_ROOT}/src/target/riscv/riscv_debug_progbuf.c"
    "${FW_ROOT}/src/target/riscv/riscv_debug_trigger.c"
    "${FW_ROOT}/src/target/riscv/riscv_dtm.c"
    "${FW_ROOT}/src/target/riscv/riscv_dtm_batch.c"
    "${FW_ROOT}/src/usb/probex_vendor_tx_slots.c"
    "src/tcp_server.c"
    "src/esp_usb_tcp_shim.c"
)

set(PROBEX_CORE_INC
    "include"
    "${FW_ROOT}/src"
    "${FW_ROOT}/src/core"
    "${FW_ROOT}/src/pal"
    "${FW_ROOT}/src/jtag"
    "${FW_ROOT}/src/protocol"
    "${FW_ROOT}/src/protocol/riscv"
    "${FW_ROOT}/src/target"
    "${FW_ROOT}/src/target/riscv"
    "${FW_ROOT}/src/usb"
    "${FW_ROOT}/boards"
    "${FW_ROOT}/boards/common"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

file(STRINGS "${FW_ROOT}/VERSION" PROJECT_VERSION LIMIT_COUNT 1)

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY "${FW_ROOT}/.."
    OUTPUT_VARIABLE lite_revision
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT lite_revision)
    set(lite_revision "dev")
endif()
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)

set(lite_profile "esp32s3-wifi")
set(lite_profile_id 15)
set(TOOLCHAIN_VARIANT "esp-idf")
set(HPM_BUILD_TYPE "esp-wifi")
set(probex_debug_scan_backend "spi2")
set(probex_build_jtag_max_hz 20000000)
if(CONFIG_PROBEX_PIN_DATA_NOE LESS 0)
    if(CONFIG_PROBEX_TWOWIRE_SPI)
        set(probex_build_cjtag_max_hz 10000000)
    else()
        set(probex_build_cjtag_max_hz 1000000)
    endif()
else()
    set(probex_build_cjtag_max_hz 0)
endif()
set(lite_uf2_address "0")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    configure_file(
        "${FW_ROOT}/cmake/probex_build_info.h.in"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/probex_build_info.h"
        @ONLY
    )
endif()

idf_component_register(
    SRCS ${PROBEX_CORE_SRCS}
    INCLUDE_DIRS ${PROBEX_CORE_INC}
    REQUIRES lwip esp_rom esp_system esp_timer freertos
)

if(CMAKE_BUILD_EARLY_EXPANSION)
    return()
endif()

if(NOT DEFINED CONFIG_PROBEX_TCP_PORT)
    set(CONFIG_PROBEX_TCP_PORT 7799)
endif()
if(NOT DEFINED CONFIG_PROBEX_MAX_WIRE_PAYLOAD)
    set(CONFIG_PROBEX_MAX_WIRE_PAYLOAD 8180)
endif()

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    PROBEX_USE_SCAN_OVERLAY=0
    PROBEX_ENABLE_ARM=1
    PROBEX_ENABLE_RISCV=1
    PROBEX_ENABLE_WCH=1
    PROBEX_ENABLE_CJTAG=1
    PROBEX_ENABLE_ARM_NATIVE_DEBUG=1
    PROBEX_ENABLE_RV32_NATIVE_DEBUG=1
    PROBEX_ENABLE_SPI0_DMA=1
    PROBEX_SPI_NO_CONFIG_IO=1
    PROBEX_ESP_WCH_CLKS=1
    PROBEX_TCP_PORT=${CONFIG_PROBEX_TCP_PORT}
    PROBER_MAX_WIRE_PAYLOAD=${CONFIG_PROBEX_MAX_WIRE_PAYLOAD}
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
