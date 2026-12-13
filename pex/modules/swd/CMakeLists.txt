# Standalone build of the SWD PEX module:
#   cmake -S pex/modules/swd -B build-swd -G Ninja && cmake --build build-swd
cmake_minimum_required(VERSION 3.20)
project(pex_swd NONE)
include(${CMAKE_CURRENT_LIST_DIR}/swd.cmake)
