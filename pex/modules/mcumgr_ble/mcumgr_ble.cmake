# BLE MCUmgr SMP OTA central PEX module.
# Built standalone or included by firmware builds; outputs mcumgr_ble.<target>.pex.
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
if(NOT PEX_MCUMGR_OUT)
    set(PEX_MCUMGR_OUT ${CMAKE_BINARY_DIR}/pex-mcumgr)
endif()
if(NOT MCUMGR_BLE_TARGETS)
    set(MCUMGR_BLE_TARGETS m33 m0p)
endif()

pex_add_module(mcumgr_ble
    SOURCES
        ${_d}/src/mcumgr_app.c
        ${_d}/src/smp_cbor.c
        ${_d}/src/sha256.c
    TARGETS ${MCUMGR_BLE_TARGETS}
    MODEL reloc
    KIND app
    VERSION 0.1.0
    DESCRIPTION "BLE MCUmgr SMP OTA flasher"
    CFLAGS -fno-jump-tables
    INCLUDES ${_d}/src
    OUTPUT_DIR ${PEX_MCUMGR_OUT})
