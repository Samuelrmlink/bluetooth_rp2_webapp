include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_rl78_dir ${CMAKE_CURRENT_LIST_DIR})
if(NOT RL78_OUT)
    set(RL78_OUT "${CMAKE_BINARY_DIR}/pex-rl78")
endif()
if(NOT RL78_TARGETS)
    set(RL78_TARGETS m33 m0p)
endif()

set(_rl78_arm_targets)
set(_rl78_rv_targets)
foreach(_t ${RL78_TARGETS})
    if(_t STREQUAL "c5" OR _t STREQUAL "c6")
        list(APPEND _rl78_rv_targets ${_t})
    elseif(_t STREQUAL "m33" OR _t STREQUAL "m0p")
        list(APPEND _rl78_arm_targets ${_t})
    else()
        message(FATAL_ERROR "rl78: unknown target '${_t}' in RL78_TARGETS")
    endif()
endforeach()

set(_rl78_srcs
    ${_rl78_dir}/src/rl78_phy_pio.c
    ${_rl78_dir}/src/rl78_phy_gpio.c
    ${_rl78_dir}/src/rl78_proto.c
    ${_rl78_dir}/src/rl78_app.c
)

# c5/c6 reloc modules accept R_RISCV_32 only; disable switch jump tables
# (which emit R_RISCV_ADD32/SUB32 pairs) whenever RISC-V targets are built.
set(_rl78_cflags)
if(_rl78_rv_targets)
    list(APPEND _rl78_cflags -fno-jump-tables)
endif()

pex_add_module(rl78_tool0
    SOURCES ${_rl78_srcs}
    TARGETS ${RL78_TARGETS}
    MODEL reloc
    KIND app
    VERSION 0.1.0
    DESCRIPTION "Renesas RL78/L13 1-wire TOOL0 serial flash programmer (PIO + GPIO)"
    CFLAGS ${_rl78_cflags}
    INCLUDES ${_rl78_dir}/include ${_rl78_dir}/src
    OUTPUT_DIR ${RL78_OUT}
)

set(RL78_PEX_FILES ${rl78_tool0_PEX_FILES})
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(RL78_PEX_FILES ${rl78_tool0_PEX_FILES} PARENT_SCOPE)
endif()
