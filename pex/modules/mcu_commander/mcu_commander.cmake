# Centralized MCU Commander PEX module (flashing, memory, GPIO/SPI/I2C HAL, RTT, backend launcher).
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
if(NOT PEX_MCU_COMMANDER_OUT)
    set(PEX_MCU_COMMANDER_OUT ${CMAKE_BINARY_DIR}/pex-mcu-commander)
endif()
if(NOT MCU_COMMANDER_TARGETS)
    set(MCU_COMMANDER_TARGETS m33 m0p)
endif()
if(NOT MCU_COMMANDER_MODEL)
    set(MCU_COMMANDER_MODEL reloc)
endif()

set(_mcu_arm_targets)
set(_mcu_rv_targets)
foreach(_t ${MCU_COMMANDER_TARGETS})
    if(_t MATCHES "^c[56]$")
        list(APPEND _mcu_rv_targets ${_t})
    else()
        list(APPEND _mcu_arm_targets ${_t})
    endif()
endforeach()

set(_mcu_srcs
    ${_d}/src/mcu_app.c
    ${_d}/src/mcu_hal.c)
set(_mcu_all_pex)

if(_mcu_arm_targets AND NOT _mcu_rv_targets)
    pex_add_module(mcu_commander
        SOURCES ${_mcu_srcs}
        TARGETS ${_mcu_arm_targets}
        MODEL ${MCU_COMMANDER_MODEL}
        KIND app
        VERSION 0.1.0
        DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/include ${_d}/src
        OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
    list(APPEND _mcu_all_pex ${mcu_commander_PEX_FILES})
elseif(_mcu_rv_targets AND NOT _mcu_arm_targets)
    # c5/c6 are MODEL reloc only and require -fno-jump-tables.
    pex_add_module(mcu_commander
        SOURCES ${_mcu_srcs}
        TARGETS ${_mcu_rv_targets}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/include ${_d}/src
        OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
    list(APPEND _mcu_all_pex ${mcu_commander_PEX_FILES})
elseif(MCU_COMMANDER_MODEL STREQUAL "reloc")
    pex_add_module(mcu_commander
        SOURCES ${_mcu_srcs}
        TARGETS ${MCU_COMMANDER_TARGETS}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/include ${_d}/src
        OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
    list(APPEND _mcu_all_pex ${mcu_commander_PEX_FILES})
else()
    # Mixed ARM (pic) + RISC-V (reloc) target list.
    pex_add_module(mcu_commander
        SOURCES ${_mcu_srcs}
        TARGETS ${_mcu_arm_targets}
        MODEL ${MCU_COMMANDER_MODEL}
        KIND app
        VERSION 0.1.0
        DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/include ${_d}/src
        OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
    list(APPEND _mcu_all_pex ${mcu_commander_PEX_FILES})
    pex_add_module(mcu_commander
        TARGET_NAME pex_mcu_commander_rv_reloc
        SOURCES ${_mcu_srcs}
        TARGETS ${_mcu_rv_targets}
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}/include ${_d}/src
        OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
    list(APPEND _mcu_all_pex ${mcu_commander_PEX_FILES})
endif()
set(mcu_commander_PEX_FILES ${_mcu_all_pex})
