# Standalone build of the Renesas RL78 TOOL0 PIO programmer PEX module:
#   cmake -S pex/modules/rl78 -B /tmp/build-rl78 -G Ninja && cmake --build /tmp/build-rl78
cmake_minimum_required(VERSION 3.20)
project(pex_rl78 NONE)
include(${CMAKE_CURRENT_LIST_DIR}/rl78.cmake)
