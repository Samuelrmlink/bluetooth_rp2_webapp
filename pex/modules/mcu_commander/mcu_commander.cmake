# Centralized MCU Commander PEX module (flashing, memory, GPIO/SPI/I2C HAL, RTT, backend launcher).
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
if(NOT PEX_MCU_COMMANDER_OUT)
    set(PEX_MCU_COMMANDER_OUT ${CMAKE_BINARY_DIR}/pex-mcu-commander)
endif()
if(NOT MCU_COMMANDER_TARGETS)
    set(MCU_COMMANDER_TARGETS m33 m0p)
endif()

pex_add_module(mcu_commander
    SOURCES
        ${_d}/src/mcu_app.c
        ${_d}/src/mcu_hal.c
    TARGETS ${MCU_COMMANDER_TARGETS}
    MODEL reloc
    KIND app
    VERSION 0.1.0
    DESCRIPTION "MCU Commander: Flasher, RTT, Memory & Target GPIO/SPI/I2C HAL"
    CFLAGS -fno-jump-tables
    INCLUDES ${_d}/include ${_d}/src
    OUTPUT_DIR ${PEX_MCU_COMMANDER_OUT})
