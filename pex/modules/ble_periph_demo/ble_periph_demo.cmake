# Dual-Role BLE Peripheral Demo PEX module.
# Outputs ble_periph_demo.<target>.pex for ARM (m33/m0p) and RISC-V (c5/c6).
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
if(NOT PEX_BLE_DEMO_OUT)
    set(PEX_BLE_DEMO_OUT ${CMAKE_BINARY_DIR}/pex)
endif()
if(NOT BLE_PERIPH_DEMO_TARGETS)
    set(BLE_PERIPH_DEMO_TARGETS m33 c5 c6)
endif()
if(NOT BLE_PERIPH_DEMO_MODEL)
    set(BLE_PERIPH_DEMO_MODEL reloc)
endif()

pex_add_module(ble_periph_demo
    SOURCES ${_d}/ble_periph_demo.c
    TARGETS ${BLE_PERIPH_DEMO_TARGETS}
    MODEL ${BLE_PERIPH_DEMO_MODEL}
    KIND app
    VERSION 1.0.0
    DESCRIPTION "Dual-role BLE peripheral demo (cached/callback reads, notify, indicate, beacons)"
    CFLAGS -fno-jump-tables
    OUTPUT_DIR ${PEX_BLE_DEMO_OUT})
