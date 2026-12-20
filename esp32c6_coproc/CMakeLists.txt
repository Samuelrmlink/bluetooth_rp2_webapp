cmake_minimum_required(VERSION 3.16)

if(NOT BTGW_C6_VER)
    set(BTGW_C6_VER "1.0.0")
endif()
set(PROJECT_VER "${BTGW_C6_VER}")

# Minimal build: only compile components transitively required by main (no fatfs/spiffs/http/mdns).
set(COMPONENTS main esptool_py)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

if(NOT IDF_TARGET STREQUAL "esp32c6")
    message(FATAL_ERROR "esp32c6_coproc: IDF_TARGET must be esp32c6, got '${IDF_TARGET}'")
endif()

project(btgw-c6-coproc)
