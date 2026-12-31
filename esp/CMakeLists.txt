cmake_minimum_required(VERSION 3.16)

if(NOT SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.esp32s3")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

if(NOT IDF_TARGET STREQUAL "esp32s3")
    message(FATAL_ERROR
        "ProbeX ESP32-S3 port requires IDF_TARGET=esp32s3; got '${IDF_TARGET}'.")
endif()

if(NOT DEFINED PROBEX_VERSION)
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../firmware/VERSION" PROBEX_VERSION LIMIT_COUNT 1)
endif()
set(PROJECT_VER "${PROBEX_VERSION}")
project(probex_esp32s3)
