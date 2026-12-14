include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_rl78_dir ${CMAKE_CURRENT_LIST_DIR})
if(NOT RL78_OUT)
    set(RL78_OUT "${CMAKE_BINARY_DIR}/pex-rl78")
endif()

set(_rl78_srcs
    ${_rl78_dir}/src/rl78_phy_pio.c
    ${_rl78_dir}/src/rl78_proto.c
    ${_rl78_dir}/src/rl78_app.c
)

pex_add_module(rl78_tool0
    SOURCES ${_rl78_srcs}
    TARGETS m33 m0p
    MODEL reloc
    KIND app
    VERSION 0.1.0
    DESCRIPTION "Renesas RL78/L13 1-wire TOOL0 PIO serial flash programmer"
    INCLUDES ${_rl78_dir}/include ${_rl78_dir}/src
    OUTPUT_DIR ${RL78_OUT}
)
