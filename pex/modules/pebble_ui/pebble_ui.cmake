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
    set(PEBBLE_UI_MODEL pic)
endif()

set(_pui_arm_targets)
set(_pui_rv_targets)
foreach(_t ${PEBBLE_UI_TARGETS})
    if(_t MATCHES "^(c[56]|h3)$")
        list(APPEND _pui_rv_targets ${_t})
    else()
        list(APPEND _pui_arm_targets ${_t})
    endif()
endforeach()

set(_pui_srcs
    ${_d}/pebble_ui_app.c
    ${_d}/pui_core.c
    ${_d}/pui_chan.c
    ${_d}/pui_meter.c)
set(_pui_all_pex)

if(_pui_arm_targets AND NOT _pui_rv_targets)
    pex_add_module(pebble_ui
        SOURCES ${_pui_srcs}
        TARGETS ${_pui_arm_targets}
        MODEL ${PEBBLE_UI_MODEL}
        KIND app
        VERSION 1.0.0
        DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}
        OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
    list(APPEND _pui_all_pex ${pebble_ui_PEX_FILES})
elseif(_pui_rv_targets AND NOT _pui_arm_targets)
    # RISC-V targets (c5, c6, h3) are MODEL reloc only.
    pex_add_module(pebble_ui
        SOURCES ${_pui_srcs}
        TARGETS ${_pui_rv_targets}
        MODEL reloc
        KIND app
        VERSION 1.0.0
        DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}
        OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
    list(APPEND _pui_all_pex ${pebble_ui_PEX_FILES})
elseif(PEBBLE_UI_MODEL STREQUAL "reloc")
    pex_add_module(pebble_ui
        SOURCES ${_pui_srcs}
        TARGETS ${PEBBLE_UI_TARGETS}
        MODEL reloc
        KIND app
        VERSION 1.0.0
        DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}
        OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
    list(APPEND _pui_all_pex ${pebble_ui_PEX_FILES})
else()
    # Mixed ARM (pic) + RISC-V (reloc) target list.
    pex_add_module(pebble_ui
        SOURCES ${_pui_srcs}
        TARGETS ${_pui_arm_targets}
        MODEL ${PEBBLE_UI_MODEL}
        KIND app
        VERSION 1.0.0
        DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}
        OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
    list(APPEND _pui_all_pex ${pebble_ui_PEX_FILES})
    pex_add_module(pebble_ui
        TARGET_NAME pex_pebble_ui_rv_reloc
        SOURCES ${_pui_srcs}
        TARGETS ${_pui_rv_targets}
        MODEL reloc
        KIND app
        VERSION 1.0.0
        DESCRIPTION "BTGW Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)"
        CFLAGS -fno-jump-tables
        INCLUDES ${_d}
        OUTPUT_DIR ${PEX_PEBBLE_UI_OUT})
    list(APPEND _pui_all_pex ${pebble_ui_PEX_FILES})
endif()

set(pebble_ui_PEX_FILES ${_pui_all_pex})
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(pebble_ui_PEX_FILES ${_pui_all_pex} PARENT_SCOPE)
endif()
