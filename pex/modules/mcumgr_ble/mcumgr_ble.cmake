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
if(NOT MCUMGR_BLE_MODEL)
    set(MCUMGR_BLE_MODEL reloc)
endif()

set(_mcumgr_arm_targets)
set(_mcumgr_rv_targets)
foreach(_t ${MCUMGR_BLE_TARGETS})
    if(_t MATCHES "^c[56]$")
        list(APPEND _mcumgr_rv_targets ${_t})
    else()
        list(APPEND _mcumgr_arm_targets ${_t})
    endif()
endforeach()

set(_mcumgr_srcs
    ${_d}/src/mcumgr_app.c
    ${_d}/src/smp_cbor.c
    ${_d}/src/sha256.c)
set(_mcumgr_all_pex)

if(_mcumgr_arm_targets AND NOT _mcumgr_rv_targets)
    pex_add_module(mcumgr_ble
        SOURCES ${_mcumgr_srcs}
        TARGETS ${_mcumgr_arm_targets}
        MODEL ${MCUMGR_BLE_MODEL}
        KIND app
        VERSION 0.1.0
        DESCRIPTION "BLE MCUmgr SMP OTA flasher"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/src
        OUTPUT_DIR ${PEX_MCUMGR_OUT})
    list(APPEND _mcumgr_all_pex ${mcumgr_ble_PEX_FILES})
elseif(_mcumgr_rv_targets AND NOT _mcumgr_arm_targets)
    # c5/c6 are MODEL reloc only and require -fno-jump-tables.
    pex_add_module(mcumgr_ble
        SOURCES ${_mcumgr_srcs}
        TARGETS ${_mcumgr_rv_targets}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "BLE MCUmgr SMP OTA flasher"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/src
        OUTPUT_DIR ${PEX_MCUMGR_OUT})
    list(APPEND _mcumgr_all_pex ${mcumgr_ble_PEX_FILES})
elseif(MCUMGR_BLE_MODEL STREQUAL "reloc")
    pex_add_module(mcumgr_ble
        SOURCES ${_mcumgr_srcs}
        TARGETS ${MCUMGR_BLE_TARGETS}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "BLE MCUmgr SMP OTA flasher"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/src
        OUTPUT_DIR ${PEX_MCUMGR_OUT})
    list(APPEND _mcumgr_all_pex ${mcumgr_ble_PEX_FILES})
else()
    # Mixed ARM (pic) + RISC-V (reloc) target list.
    pex_add_module(mcumgr_ble
        SOURCES ${_mcumgr_srcs}
        TARGETS ${_mcumgr_arm_targets}
        MODEL ${MCUMGR_BLE_MODEL}
        KIND app
        VERSION 0.1.0
        DESCRIPTION "BLE MCUmgr SMP OTA flasher"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/src
        OUTPUT_DIR ${PEX_MCUMGR_OUT})
    list(APPEND _mcumgr_all_pex ${mcumgr_ble_PEX_FILES})
    pex_add_module(mcumgr_ble
        TARGET_NAME pex_mcumgr_ble_rv_reloc
        SOURCES ${_mcumgr_srcs}
        TARGETS ${_mcumgr_rv_targets}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "BLE MCUmgr SMP OTA flasher"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/src
        OUTPUT_DIR ${PEX_MCUMGR_OUT})
    list(APPEND _mcumgr_all_pex ${mcumgr_ble_PEX_FILES})
endif()
set(mcumgr_ble_PEX_FILES ${_mcumgr_all_pex})
