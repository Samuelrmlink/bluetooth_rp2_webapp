# Standalone build of esp_flasher.pex (PIO UART Espressif ROM SLIP flasher):
#   cmake -S pex/modules/esp_flasher -B /tmp/build-esp-flasher -G Ninja && cmake --build /tmp/build-esp-flasher
cmake_minimum_required(VERSION 3.20)
project(pex_esp_flasher NONE)
include(${CMAKE_CURRENT_LIST_DIR}/esp_flasher.cmake)
