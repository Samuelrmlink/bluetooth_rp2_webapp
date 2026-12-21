cmake_minimum_required(VERSION 3.16)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/btgw_version.cmake)

# Minimal build: only compile components transitively required by main (no fatfs/spiffs/http/mdns).
set(COMPONENTS main esptool_py)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

if(NOT IDF_TARGET STREQUAL "esp32c6")
    message(FATAL_ERROR "esp32c6_coproc: IDF_TARGET must be esp32c6, got '${IDF_TARGET}'")
endif()

project(btgw-c6-coproc)
