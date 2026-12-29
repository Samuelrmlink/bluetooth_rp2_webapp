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
# built only when m33 is in the list.
if(NOT PEX_DRIVER_TARGETS)
    set(PEX_DRIVER_TARGETS m33)
endif()
# A c5/c6 reloc module takes R_RISCV_32 only. A switch jump table emits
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

set(_anker_cflags_arg)
if(_drv_cflags OR _anker_extra_cflags)
    set(_anker_cflags_arg CFLAGS)
    if(_drv_cflags)
        list(SUBLIST _drv_cflags 1 -1 _dc_only)
        list(APPEND _anker_cflags_arg ${_dc_only})
    endif()
    list(APPEND _anker_cflags_arg ${_anker_extra_cflags})
endif()

pex_add_module(anker
    SOURCES ${_d}/anker_app.c ${_d}/anker_adv.c ${_d}/anker_wire.c ${_d}/anker_models.c ${_d}/anker_pui.c ${_anker_extra_srcs}
    TARGETS ${PEX_DRIVER_TARGETS}
    MODEL reloc
    KIND app
    LUA
    VERSION 1.1.0
    DESCRIPTION "Anker SOLIX / Prime driver"
    ${_anker_cflags_arg}
    ${_anker_extra_incs}
    OUTPUT_DIR ${PEX_DRIVER_OUT})

pex_add_module(pinecil
    SOURCES ${_d}/pinecil_app.c ${_d}/pinecil_live.c
    TARGETS ${PEX_DRIVER_TARGETS}
    MODEL reloc
    KIND app
    VERSION 1.0.0
    DESCRIPTION "Pinecil V2 driver"
    ${_drv_cflags}
    OUTPUT_DIR ${PEX_DRIVER_OUT})

if("m33" IN_LIST PEX_DRIVER_TARGETS OR "h3" IN_LIST PEX_DRIVER_TARGETS)
set(_ws2812_targets)
if("m33" IN_LIST PEX_DRIVER_TARGETS)
    list(APPEND _ws2812_targets m33)
endif()
if("h3" IN_LIST PEX_DRIVER_TARGETS)
    list(APPEND _ws2812_targets h3)
endif()
pex_add_module(ws2812
    SOURCES ${_d}/ws2812_app.c
    TARGETS ${_ws2812_targets}
    MODEL reloc
    KIND app
    VERSION 1.0.0
    DESCRIPTION "WS2812B strip"
    ${_drv_cflags}
    OUTPUT_DIR ${PEX_DRIVER_OUT})
endif()
