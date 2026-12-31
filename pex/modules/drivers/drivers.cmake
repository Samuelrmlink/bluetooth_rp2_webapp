# Anker and Pinecil PEX drivers.
# Included by the firmware when CONFIG_PEX is on, and by the standalone
# project in this directory:
#   cmake -S pex/modules/drivers -B /tmp/pex-drivers -G Ninja && cmake --build /tmp/pex-drivers
# The .pex files are uploaded to lfs:/pex/. They are not linked into the firmware.
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
if(NOT PEX_DRIVER_OUT)
    set(PEX_DRIVER_OUT ${CMAKE_BINARY_DIR}/pex-drivers)
endif()
# The targets anker and pinecil are built for. The Pico firmware leaves this
# unset (m33). The ESP-IDF image sets c5 or c6. ws2812 drives PIO, so it is
# built only when m33 or h3 is in the list.
if(NOT PEX_DRIVER_TARGETS)
    set(PEX_DRIVER_TARGETS m33)
endif()
# ARM targets (m33/m0p) default to Model B (pic: clang ROPI+RWPI) when clang
# and ld.lld are available; RISC-V targets (h3/c5/c6) always use Model A
# (reloc). Set PEX_DRIVER_MODEL=reloc to force Model A on ARM.
if(NOT PEX_DRIVER_MODEL)
    if(PEX_CLANG AND PEX_LLD)
        set(PEX_DRIVER_MODEL pic)
    else()
        set(PEX_DRIVER_MODEL reloc)
    endif()
endif()
# Clang bare-metal (-ffreestanding) does not ship libc headers like <string.h>
# or <math.h>; point it at the newlib headers from PEX_GCC's sysroot when
# building Model B (pic) modules that include them (shared codec/crypto, etc.).
set(_drv_pic_cflags)
if(PEX_DRIVER_MODEL STREQUAL "pic" AND PEX_GCC AND EXISTS "${PEX_GCC}")
    execute_process(COMMAND ${PEX_GCC} -print-sysroot
        OUTPUT_VARIABLE _drv_sysroot OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _drv_sr_rc)
    if(_drv_sr_rc EQUAL 0 AND _drv_sysroot AND EXISTS "${_drv_sysroot}/include")
        set(_drv_pic_cflags -isystem "${_drv_sysroot}/include")
    else()
        get_filename_component(_drv_gcc_bin "${PEX_GCC}" DIRECTORY)
        get_filename_component(_drv_gcc_root "${_drv_gcc_bin}" DIRECTORY)
        if(EXISTS "${_drv_gcc_root}/arm-none-eabi/include")
            set(_drv_pic_cflags -isystem "${_drv_gcc_root}/arm-none-eabi/include")
        endif()
    endif()
endif()
# A c5/c6/h3 reloc module takes R_RISCV_32 only. A switch jump table emits
# ADD32/SUB32 pairs, so RISC-V builds turn jump tables off.
set(_drv_cflags)
if(NOT PEX_DRIVER_TARGETS STREQUAL "m33")
    set(_drv_cflags CFLAGS -fno-jump-tables)
endif()

# Optional built-in codec/crypto fallback so anker.pex also runs on hosts built
# without CONFIG_PROTO_ANKER (e.g. Fruit Jam), while still preferring host
# PEX_GROUP_CODEC at runtime when present.
get_filename_component(_drv_repo "${_d}/../../.." ABSOLUTE)
if(NOT DEFINED PEX_ANKER_BUILTIN_CODEC)
    set(PEX_ANKER_BUILTIN_CODEC ON)
endif()
set(_anker_extra_srcs)
set(_anker_extra_incs)
set(_anker_extra_cflags)
if(PEX_ANKER_BUILTIN_CODEC)
    if(NOT ANKER_DRIVER_UECC_DIR)
        if(DEFINED ENV{PICO_SDK_PATH} AND EXISTS "$ENV{PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc/uECC.c")
            set(ANKER_DRIVER_UECC_DIR "$ENV{PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc")
        else()
            file(GLOB _uecc_cands "$ENV{HOME}/.pico-sdk/sdk/*/lib/btstack/3rd-party/micro-ecc")
            if(_uecc_cands)
                list(SORT _uecc_cands)
                list(GET _uecc_cands -1 ANKER_DRIVER_UECC_DIR)
            endif()
        endif()
    endif()
    if(ANKER_DRIVER_UECC_DIR AND EXISTS "${ANKER_DRIVER_UECC_DIR}/uECC.c")
        set(_anker_extra_srcs
            ${_d}/anker_codec_fallback.c
            ${_drv_repo}/src/codec/anker_frame.c
            ${_drv_repo}/src/codec/anker_tlv.c
            ${_drv_repo}/src/crypto/anker_crypto.c
            ${_drv_repo}/src/crypto/ghash.c
            ${_drv_repo}/src/crypto/sha256.c
            ${_drv_repo}/third_party/tiny-AES-c/aes.c
            ${ANKER_DRIVER_UECC_DIR}/uECC.c)
        set(_anker_extra_incs
            INCLUDES
                ${_d}
                ${_drv_repo}/src
                ${_drv_repo}/third_party/tiny-AES-c
                ${ANKER_DRIVER_UECC_DIR})
        set(_anker_extra_cflags
            -DANKER_BUILTIN_CODEC=1 -DCBC=1 -DECB=1 -DCTR=1 -DAES256=1 -DAES128=1)
    endif()
endif()

function(_drv_add_module name)
    cmake_parse_arguments(D "LUA" "KIND;VERSION;DESCRIPTION;OUTPUT_DIR"
        "SOURCES;TARGETS;CFLAGS;INCLUDES" ${ARGN})
    set(_arm)
    set(_rv)
    foreach(_t ${D_TARGETS})
        if(_t MATCHES "^(c[56]|h3)$")
            list(APPEND _rv ${_t})
        else()
            list(APPEND _arm ${_t})
        endif()
    endforeach()

    set(_lua_arg)
    if(D_LUA)
        set(_lua_arg LUA)
    endif()
    set(_inc_arg)
    if(D_INCLUDES)
        set(_inc_arg INCLUDES ${D_INCLUDES})
    endif()
    set(_arm_cflags_arg)
    set(_arm_cflags ${D_CFLAGS})
    if(PEX_DRIVER_MODEL STREQUAL "pic" AND _drv_pic_cflags)
        list(APPEND _arm_cflags ${_drv_pic_cflags})
    endif()
    if(_arm_cflags)
        set(_arm_cflags_arg CFLAGS ${_arm_cflags})
    endif()
    set(_rv_cflags_arg CFLAGS -fno-jump-tables ${D_CFLAGS})

    set(_all)
    if(_arm AND NOT _rv)
        pex_add_module(${name}
            SOURCES ${D_SOURCES}
            TARGETS ${_arm}
            MODEL ${PEX_DRIVER_MODEL}
            KIND ${D_KIND}
            ${_lua_arg}
            VERSION ${D_VERSION}
            DESCRIPTION ${D_DESCRIPTION}
            ${_arm_cflags_arg}
            ${_inc_arg}
            OUTPUT_DIR ${D_OUTPUT_DIR})
        list(APPEND _all ${${name}_PEX_FILES})
    elseif(_rv AND NOT _arm)
        pex_add_module(${name}
            SOURCES ${D_SOURCES}
            TARGETS ${_rv}
            MODEL reloc
            KIND ${D_KIND}
            ${_lua_arg}
            VERSION ${D_VERSION}
            DESCRIPTION ${D_DESCRIPTION}
            ${_rv_cflags_arg}
            ${_inc_arg}
            OUTPUT_DIR ${D_OUTPUT_DIR})
        list(APPEND _all ${${name}_PEX_FILES})
    elseif(PEX_DRIVER_MODEL STREQUAL "reloc")
        pex_add_module(${name}
            SOURCES ${D_SOURCES}
            TARGETS ${_arm} ${_rv}
            MODEL reloc
            KIND ${D_KIND}
            ${_lua_arg}
            VERSION ${D_VERSION}
            DESCRIPTION ${D_DESCRIPTION}
            ${_rv_cflags_arg}
            ${_inc_arg}
            OUTPUT_DIR ${D_OUTPUT_DIR})
        list(APPEND _all ${${name}_PEX_FILES})
    else()
        # Mixed ARM (pic) + RISC-V (reloc) target list.
        pex_add_module(${name}
            SOURCES ${D_SOURCES}
            TARGETS ${_arm}
            MODEL ${PEX_DRIVER_MODEL}
            KIND ${D_KIND}
            ${_lua_arg}
            VERSION ${D_VERSION}
            DESCRIPTION ${D_DESCRIPTION}
            ${_arm_cflags_arg}
            ${_inc_arg}
            OUTPUT_DIR ${D_OUTPUT_DIR})
        list(APPEND _all ${${name}_PEX_FILES})
        pex_add_module(${name}
            TARGET_NAME pex_${name}_rv_reloc
            SOURCES ${D_SOURCES}
            TARGETS ${_rv}
            MODEL reloc
            KIND ${D_KIND}
            ${_lua_arg}
            VERSION ${D_VERSION}
            DESCRIPTION ${D_DESCRIPTION}
            ${_rv_cflags_arg}
            ${_inc_arg}
            OUTPUT_DIR ${D_OUTPUT_DIR})
        list(APPEND _all ${${name}_PEX_FILES})
    endif()
    set(${name}_PEX_FILES ${_all} PARENT_SCOPE)
endfunction()

set(_anker_cflags -DANKER_PUI_MAX_DEVS=2 ${_anker_extra_cflags})
_drv_add_module(anker
    SOURCES ${_d}/anker_app.c ${_d}/anker_adv.c ${_d}/anker_wire.c ${_d}/anker_models.c ${_d}/anker_pui.c ${_anker_extra_srcs}
    TARGETS ${PEX_DRIVER_TARGETS}
    KIND app
    LUA
    VERSION 1.1.0
    DESCRIPTION "Anker SOLIX / Prime driver"
    CFLAGS ${_anker_cflags}
    ${_anker_extra_incs}
    OUTPUT_DIR ${PEX_DRIVER_OUT})

_drv_add_module(pinecil
    SOURCES ${_d}/pinecil_app.c ${_d}/pinecil_live.c
    TARGETS ${PEX_DRIVER_TARGETS}
    KIND app
    VERSION 1.0.0
    DESCRIPTION "Pinecil V2 driver"
    OUTPUT_DIR ${PEX_DRIVER_OUT})

if("m33" IN_LIST PEX_DRIVER_TARGETS OR "h3" IN_LIST PEX_DRIVER_TARGETS)
    set(_ws2812_targets)
    if("m33" IN_LIST PEX_DRIVER_TARGETS)
        list(APPEND _ws2812_targets m33)
    endif()
    if("h3" IN_LIST PEX_DRIVER_TARGETS)
        list(APPEND _ws2812_targets h3)
    endif()
    _drv_add_module(ws2812
        SOURCES ${_d}/ws2812_app.c
        TARGETS ${_ws2812_targets}
        KIND app
        VERSION 1.0.0
        DESCRIPTION "WS2812B strip"
        OUTPUT_DIR ${PEX_DRIVER_OUT})
endif()
