# Standalone build for the BLE MCUmgr SMP OTA central PEX module:
#   cmake -S pex/modules/mcumgr_ble -B /tmp/build-mcumgr-ble -G Ninja
#   cmake --build /tmp/build-mcumgr-ble
cmake_minimum_required(VERSION 3.20)
project(pex_mcumgr_ble NONE)
include(${CMAKE_CURRENT_LIST_DIR}/mcumgr_ble.cmake)
