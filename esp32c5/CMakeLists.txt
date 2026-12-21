cmake_minimum_required(VERSION 3.16)

# Unified MAJOR.MINOR.PATCH version shared with RP2040/RP2350/C6 co-proc.
# Override with -DBTGW_VERSION=X.Y.Z or -DBTGW_VERSION_DEV=0..9 (or
# tools/esp_build.sh <board> --dev N / --version X.Y.Z).
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/btgw_version.cmake)

# One project builds the ESP32-C5 and the ESP32-C6 image. The target names
# the image (btgw-esp32c5, btgw-esp32c6). An upload of the other chip's file
# fails at esp_ota_end: the image header carries the chip id.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(NOT IDF_TARGET MATCHES "^esp32c[56]$")
    message(FATAL_ERROR "btgw: IDF_TARGET must be esp32c5 or esp32c6, not '${IDF_TARGET}'")
endif()
project(btgw-${IDF_TARGET})
