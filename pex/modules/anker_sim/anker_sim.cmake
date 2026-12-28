# Optional Multi-Product Anker SOLIX / Prime Simulator & Active MITM PEX module.
# Supports RP2350 (m33), ESP32-C5 (c5), and ESP32-C6 (c6).
#
# Uses host PEX_GROUP_CODEC when available, and includes a built-in pure-C
# fallback (anker_frame/tlv/crypto + tiny-AES + micro-ecc) so the module also
# loads cleanly on firmwares built without CONFIG_PROTO_ANKER (e.g. Fruit Jam).
#
# Examples:
#   # Build all three architectures (m33, c5, c6):
#   cmake -S pex/modules/anker_sim -B /tmp/build-anker-sim -G Ninja
#   cmake --build /tmp/build-anker-sim
#
#   # Build a single target (e.g. ESP32-C5 or ESP32-C6 only):
#   cmake -S pex/modules/anker_sim -B /tmp/build-anker-sim-c5 -G Ninja -DANKER_SIM_TARGETS=c5
#   cmake --build /tmp/build-anker-sim-c5
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_d ${CMAKE_CURRENT_LIST_DIR})
get_filename_component(_repo "${_d}/../../.." ABSOLUTE)

if(NOT PEX_ANKER_SIM_OUT)
    set(PEX_ANKER_SIM_OUT ${CMAKE_BINARY_DIR}/pex-anker-sim)
endif()
if(NOT ANKER_SIM_TARGETS)
    set(ANKER_SIM_TARGETS)
    if(EXISTS "${PEX_GCC}")
        list(APPEND ANKER_SIM_TARGETS m33)
    endif()
    if(PEX_GCC_c5 AND EXISTS "${PEX_GCC_c5}")
        list(APPEND ANKER_SIM_TARGETS c5 c6)
    endif()
    if(PEX_GCC_h3 AND EXISTS "${PEX_GCC_h3}")
        list(APPEND ANKER_SIM_TARGETS h3)
    endif()
    if(NOT ANKER_SIM_TARGETS)
        set(ANKER_SIM_TARGETS m33)
    endif()
endif()
if(NOT ANKER_SIM_MODEL)
    set(ANKER_SIM_MODEL reloc)
endif()

if(NOT ANKER_SIM_UECC_DIR)
    if(DEFINED ENV{PICO_SDK_PATH} AND EXISTS "$ENV{PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc/uECC.c")
        set(ANKER_SIM_UECC_DIR "$ENV{PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc")
    else()
        file(GLOB _uecc_cands "$ENV{HOME}/.pico-sdk/sdk/*/lib/btstack/3rd-party/micro-ecc")
        if(_uecc_cands)
            list(SORT _uecc_cands)
            list(GET _uecc_cands -1 ANKER_SIM_UECC_DIR)
        endif()
    endif()
endif()
if(NOT ANKER_SIM_UECC_DIR OR NOT EXISTS "${ANKER_SIM_UECC_DIR}/uECC.c")
    message(FATAL_ERROR "anker_sim: cannot locate micro-ecc/uECC.c (set ANKER_SIM_UECC_DIR or PICO_SDK_PATH)")
endif()

set(_anker_sim_srcs
    ${_d}/anker_sim_app.c
    ${_d}/anker_sim_proto.c
    ${_d}/anker_sim_profiles.c
    ${_d}/anker_sim_codec_local.c
    ${_d}/../drivers/anker_adv.c
    ${_repo}/src/codec/anker_frame.c
    ${_repo}/src/codec/anker_tlv.c
    ${_repo}/src/crypto/anker_crypto.c
    ${_repo}/src/crypto/ghash.c
    ${_repo}/src/crypto/sha256.c
    ${_repo}/third_party/tiny-AES-c/aes.c
    ${ANKER_SIM_UECC_DIR}/uECC.c)

# c5/c6 reloc modules require -fno-jump-tables (R_RISCV_32 only, no ADD32/SUB32 pairs)
# and MODEL reloc.
pex_add_module(anker_sim
    SOURCES ${_anker_sim_srcs}
    TARGETS ${ANKER_SIM_TARGETS}
    MODEL ${ANKER_SIM_MODEL}
    KIND app
    VERSION 0.2.0
    DESCRIPTION "Multi-product Anker SOLIX / Prime simulator and active MITM inspector"
    CFLAGS -fno-jump-tables -DCBC=1 -DECB=1 -DCTR=1 -DAES256=1 -DAES128=1
    INCLUDES
        ${_d}
        ${_d}/../drivers
        ${_repo}/src
        ${_repo}/third_party/tiny-AES-c
        ${ANKER_SIM_UECC_DIR}
    OUTPUT_DIR ${PEX_ANKER_SIM_OUT})
