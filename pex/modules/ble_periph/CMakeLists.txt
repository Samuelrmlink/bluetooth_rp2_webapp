# Standalone build (m33, c5, and c6):
#   cmake -S pex/modules/ble_periph -B $HOME/.cache/btgw-pex-ble/build-periph -G Ninja \
#         -DPEX_BLE_OUT=$HOME/.cache/btgw-pex-ble
#   cmake --build $HOME/.cache/btgw-pex-ble/build-periph
cmake_minimum_required(VERSION 3.20)
project(pex_ble_periph NONE)
include(${CMAKE_CURRENT_LIST_DIR}/ble_periph.cmake)
