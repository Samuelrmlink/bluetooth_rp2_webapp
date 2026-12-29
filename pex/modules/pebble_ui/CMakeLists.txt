# Standalone multi-target build for the BTGW Dynamic Pebble UI (PUI v1) PEX module:
#   cmake -S pex/modules/pebble_ui -B /tmp/build-pebble-ui -G Ninja
#   cmake --build /tmp/build-pebble-ui
cmake_minimum_required(VERSION 3.20)
project(pex_pebble_ui NONE)
include(${CMAKE_CURRENT_LIST_DIR}/pebble_ui.cmake)
