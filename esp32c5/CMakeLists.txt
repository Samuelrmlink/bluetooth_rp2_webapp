cmake_minimum_required(VERSION 3.16)

# The running app reports this string in image state-read. An update has to
# be strictly newer or state-write will not arm it. -DBTGW_PROJECT_VER=1.0.1
# builds the next image without editing this file.
if(NOT BTGW_PROJECT_VER)
    set(BTGW_PROJECT_VER "1.0.0")
endif()
set(PROJECT_VER "${BTGW_PROJECT_VER}")

# One project builds the ESP32-C5 and the ESP32-C6 image. The target names
# the image (btgw-esp32c5, btgw-esp32c6). An upload of the other chip's file
# fails at esp_ota_end: the image header carries the chip id.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(NOT IDF_TARGET MATCHES "^esp32c[56]$")
    message(FATAL_ERROR "btgw: IDF_TARGET must be esp32c5 or esp32c6, not '${IDF_TARGET}'")
endif()
project(btgw-${IDF_TARGET})
