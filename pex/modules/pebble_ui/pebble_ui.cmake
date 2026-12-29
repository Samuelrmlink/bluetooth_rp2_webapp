include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})

if(NOT PEX_PEBBLE_UI_OUT)
    set(PEX_PEBBLE_UI_OUT ${CMAKE_BINARY_DIR}/pex-pebble-ui)
endif()
if(NOT PEBBLE_UI_TARGETS)
    set(PEBBLE_UI_TARGETS)
    if(EXISTS "${PEX_GCC}")
        list(APPEND PEBBLE_UI_TARGETS m33)
    endif()
    if(PEX_GCC_c5 AND EXISTS "${PEX_GCC_c5}")
        list(APPEND PEBBLE_UI_TARGETS c5 c6)
    endif()
    if(PEX_GCC_h3 AND EXISTS "${PEX_GCC_h3}")
        list(APPEND PEBBLE_UI_TARGETS h3)
    endif()
    if(NOT PEBBLE_UI_TARGETS)
        set(PEBBLE_UI_TARGETS m33)
    endif()
endif()
if(NOT PEBBLE_UI_MODEL)
    set(PEBBLE_UI_MODEL reloc)
endif()

pex_add_module(pebble_ui
    SOURCES
        ${_d}/pebble_ui_app.c
        ${_d}/pui_core.c
        ${_d}/pui_chan.c
        ${_d}/pui_meter.c
    TARGETS ${PEBBLE_UI_TARGETS}
    MODEL ${PEBBLE_UI_MODEL}
    KIND app
    VERSION 1.0.0
    DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
    CFLAGS -fno-jump-tables
    INCLUDES ${_d}
    OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
