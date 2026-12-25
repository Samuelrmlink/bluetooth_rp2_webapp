# Standalone multi-target build for the optional Anker Simulator / MITM PEX module:
#   cmake -S pex/modules/anker_sim -B /tmp/build-anker-sim -G Ninja
#   cmake --build /tmp/build-anker-sim
# Outputs: anker_sim.m33.pex, anker_sim.c5.pex, anker_sim.c6.pex
cmake_minimum_required(VERSION 3.20)
project(pex_anker_sim NONE)
include(${CMAKE_CURRENT_LIST_DIR}/anker_sim.cmake)
