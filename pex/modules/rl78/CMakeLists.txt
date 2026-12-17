# Standalone build of the Renesas RL78 TOOL0 programmer PEX module:
#   cmake -S pex/modules/rl78 -B /tmp/build-rl78 -G Ninja && cmake --build /tmp/build-rl78
#   cmake -S pex/modules/rl78 -B /tmp/build-rl78-rv -DRL78_TARGETS="m33;m0p;c5;c6" -G Ninja && cmake --build /tmp/build-rl78-rv
cmake_minimum_required(VERSION 3.20)
project(pex_rl78 NONE)
include(${CMAKE_CURRENT_LIST_DIR}/rl78.cmake)
