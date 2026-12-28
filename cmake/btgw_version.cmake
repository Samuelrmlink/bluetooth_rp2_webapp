# Unified BTGW firmware versioning across RP2040, RP2350, ESP32-C5, ESP32-C6,
# and ESP32-C6 co-processor.
#
# Format: MAJOR.MINOR.PATCH (u8.u8.u16)
#   Default: MAJOR=2, MINOR=0, PATCH=(git_count - epoch) * 10 + dev
#   -DBTGW_VERSION_DEV=0..9   uncommitted dev OTA bump (default 0)
#   -DBTGW_VERSION=X.Y.Z      explicit override
#
# Exports:
#   BTGW_VER_MAJOR, BTGW_VER_MINOR, BTGW_VER_PATCH
#   BTGW_VERSION_STR    ("2.0.4040")
#   PROJECT_VER         ("${BTGW_VERSION_STR}")
#   BTGW_RP2_VER_MAJOR  ((MAJOR << 8) | MINOR)   -- RP2350 picobin / RP2040 BRV2
#   BTGW_RP2_VER_MINOR  (PATCH)                  -- RP2350 picobin / RP2040 BRV2
#
# Also writes ${CMAKE_BINARY_DIR}/btgw_version.txt for host OTA tooling.

get_filename_component(_btgw_ver_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Register git HEAD, active branch ref, and packed-refs so every new commit
# reconfigures automatically without wiping build directories.
set(_btgw_gitdir "")
set(_btgw_commondir "")
if(IS_DIRECTORY "${_btgw_ver_root}/.git")
    set(_btgw_gitdir "${_btgw_ver_root}/.git")
    set(_btgw_commondir "${_btgw_gitdir}")
elseif(EXISTS "${_btgw_ver_root}/.git")
    file(STRINGS "${_btgw_ver_root}/.git" _btgw_gitfile LIMIT_COUNT 1)
    if(_btgw_gitfile MATCHES "^gitdir:[ \t]*(.+)$")
        set(_btgw_raw_gd "${CMAKE_MATCH_1}")
        if(IS_ABSOLUTE "${_btgw_raw_gd}")
            set(_btgw_gitdir "${_btgw_raw_gd}")
        else()
            get_filename_component(_btgw_gitdir "${_btgw_ver_root}/${_btgw_raw_gd}" ABSOLUTE)
        endif()
        set(_btgw_commondir "${_btgw_gitdir}")
        if(EXISTS "${_btgw_gitdir}/commondir")
            file(STRINGS "${_btgw_gitdir}/commondir" _btgw_cd LIMIT_COUNT 1)
            if(_btgw_cd)
                if(IS_ABSOLUTE "${_btgw_cd}")
                    set(_btgw_commondir "${_btgw_cd}")
                else()
                    get_filename_component(_btgw_commondir "${_btgw_gitdir}/${_btgw_cd}" ABSOLUTE)
                endif()
            endif()
        endif()
    endif()
endif()

if(_btgw_gitdir AND EXISTS "${_btgw_gitdir}/HEAD")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_btgw_gitdir}/HEAD")
    file(STRINGS "${_btgw_gitdir}/HEAD" _btgw_head_line LIMIT_COUNT 1)
    if(_btgw_head_line MATCHES "^ref:[ \t]*(.+)$")
        set(_btgw_ref "${CMAKE_MATCH_1}")
        if(EXISTS "${_btgw_gitdir}/${_btgw_ref}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_btgw_gitdir}/${_btgw_ref}")
        elseif(_btgw_commondir AND EXISTS "${_btgw_commondir}/${_btgw_ref}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_btgw_commondir}/${_btgw_ref}")
        endif()
    endif()
    if(_btgw_commondir AND EXISTS "${_btgw_commondir}/packed-refs")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_btgw_commondir}/packed-refs")
    endif()
endif()

# Warn and ignore stale legacy version cache variables from older build dirs.
foreach(_legacy_var BTGW_PROJECT_VER BTGW_VERSION_MINOR BTGW_C6_VER)
    if(DEFINED ${_legacy_var} AND NOT "${${_legacy_var}}" STREQUAL "")
        message(WARNING "btgw_version: ignoring deprecated cache variable ${_legacy_var}='${${_legacy_var}}'; use -DBTGW_VERSION=X.Y.Z or -DBTGW_VERSION_DEV=0..9")
    endif()
endforeach()

set(_btgw_epoch 0)

if(DEFINED BTGW_VERSION AND NOT "${BTGW_VERSION}" STREQUAL "")
    if(NOT "${BTGW_VERSION}" MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
        message(FATAL_ERROR "BTGW_VERSION='${BTGW_VERSION}' must have form MAJOR.MINOR.PATCH (e.g. 2.0.4040)")
    endif()
    set(BTGW_VER_MAJOR "${CMAKE_MATCH_1}")
    set(BTGW_VER_MINOR "${CMAKE_MATCH_2}")
    set(BTGW_VER_PATCH "${CMAKE_MATCH_3}")
else()
    set(BTGW_VER_MAJOR 2)
    set(BTGW_VER_MINOR 0)
    execute_process(
        COMMAND git rev-list --count HEAD
        WORKING_DIRECTORY "${_btgw_ver_root}"
        OUTPUT_VARIABLE _btgw_git_count
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _btgw_git_rc)
    if(NOT _btgw_git_rc EQUAL 0 OR NOT "${_btgw_git_count}" MATCHES "^[0-9]+$")
        set(_btgw_git_count 0)
    endif()
    if(DEFINED BTGW_VERSION_DEV AND NOT "${BTGW_VERSION_DEV}" STREQUAL "")
        if(NOT "${BTGW_VERSION_DEV}" MATCHES "^[0-9]+$")
            message(FATAL_ERROR "BTGW_VERSION_DEV='${BTGW_VERSION_DEV}' must be an integer 0..9")
        endif()
        if(BTGW_VERSION_DEV LESS 0 OR BTGW_VERSION_DEV GREATER 9)
            message(FATAL_ERROR "BTGW_VERSION_DEV=${BTGW_VERSION_DEV} out of range 0..9")
        endif()
        set(_btgw_dev "${BTGW_VERSION_DEV}")
    else()
        set(_btgw_dev 0)
    endif()
    if(_btgw_git_count LESS _btgw_epoch)
        message(FATAL_ERROR "git commit count (${_btgw_git_count}) < epoch (${_btgw_epoch})")
    endif()
    math(EXPR BTGW_VER_PATCH "(${_btgw_git_count} - ${_btgw_epoch}) * 10 + ${_btgw_dev}")
endif()

# Strict MCUboot u8.u8.u16 bounds check (never truncate silently).
if(BTGW_VER_MAJOR LESS 1 OR BTGW_VER_MAJOR GREATER 255)
    message(FATAL_ERROR "BTGW_VER_MAJOR=${BTGW_VER_MAJOR} out of range 1..255")
endif()
if(BTGW_VER_MINOR LESS 0 OR BTGW_VER_MINOR GREATER 255)
    message(FATAL_ERROR "BTGW_VER_MINOR=${BTGW_VER_MINOR} out of range 0..255")
endif()
if(BTGW_VER_PATCH LESS 0 OR BTGW_VER_PATCH GREATER 65535)
    message(FATAL_ERROR "BTGW_VER_PATCH=${BTGW_VER_PATCH} out of range 0..65535")
endif()

set(BTGW_VERSION_STR "${BTGW_VER_MAJOR}.${BTGW_VER_MINOR}.${BTGW_VER_PATCH}")
string(LENGTH "${BTGW_VERSION_STR}" _btgw_ver_strlen)
if(NOT _btgw_ver_strlen LESS 32)
    message(FATAL_ERROR "BTGW_VERSION_STR='${BTGW_VERSION_STR}' exceeds 31 chars")
endif()

set(PROJECT_VER "${BTGW_VERSION_STR}")
math(EXPR BTGW_RP2_VER_MAJOR "(${BTGW_VER_MAJOR} << 8) | ${BTGW_VER_MINOR}")
set(BTGW_RP2_VER_MINOR "${BTGW_VER_PATCH}")

set(_btgw_ver_file "${CMAKE_BINARY_DIR}/btgw_version.txt")
set(_btgw_ver_existing "")
if(EXISTS "${_btgw_ver_file}")
    file(READ "${_btgw_ver_file}" _btgw_ver_existing)
    string(STRIP "${_btgw_ver_existing}" _btgw_ver_existing)
endif()
if(NOT _btgw_ver_existing STREQUAL "${BTGW_VERSION_STR}")
    file(WRITE "${_btgw_ver_file}" "${BTGW_VERSION_STR}\n")
endif()

# Git metadata & UTC build timestamp for build identification.
execute_process(
    COMMAND git rev-parse --short=7 HEAD
    WORKING_DIRECTORY "${_btgw_ver_root}"
    OUTPUT_VARIABLE BTGW_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _btgw_sha_rc)
if(NOT _btgw_sha_rc EQUAL 0 OR "${BTGW_GIT_SHA}" STREQUAL "")
    set(BTGW_GIT_SHA "unknown")
endif()

execute_process(
    COMMAND git diff --quiet HEAD
    WORKING_DIRECTORY "${_btgw_ver_root}"
    ERROR_QUIET
    RESULT_VARIABLE _btgw_dirty_rc)
if(_btgw_dirty_rc EQUAL 1)
    set(BTGW_GIT_DIRTY 1)
    set(BTGW_GIT_SHA_STR "${BTGW_GIT_SHA}-dirty")
else()
    set(BTGW_GIT_DIRTY 0)
    set(BTGW_GIT_SHA_STR "${BTGW_GIT_SHA}")
endif()

execute_process(
    COMMAND git rev-parse --abbrev-ref HEAD
    WORKING_DIRECTORY "${_btgw_ver_root}"
    OUTPUT_VARIABLE BTGW_GIT_BRANCH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _btgw_br_rc)
if(NOT _btgw_br_rc EQUAL 0 OR "${BTGW_GIT_BRANCH}" STREQUAL "HEAD")
    set(BTGW_GIT_BRANCH "")
endif()

string(TIMESTAMP BTGW_BUILD_DATE_STR "%Y-%m-%dT%H:%M:%SZ" UTC)

# Call after project() / SDK init so PICO_PLATFORM, IDF_TARGET, compiler, and
# SDK versions are resolved. Attaches architecture-tagged build number and
# build metadata compile definitions to `target`.
function(btgw_set_build_info_defs target)
    if(DEFINED IDF_TARGET AND IDF_TARGET STREQUAL "esp32c5")
        set(_arch "esp32c5")
        set(_cpu "ESP32-C5 RV32IMAC")
        set(_pex "c5")
    elseif(DEFINED IDF_TARGET AND IDF_TARGET STREQUAL "esp32c6")
        set(_arch "esp32c6")
        set(_cpu "ESP32-C6 RV32IMAC")
        set(_pex "c6")
    elseif(PICO_RISCV OR "${PICO_PLATFORM}" STREQUAL "rp2350-riscv")
        set(_arch "rp2350-riscv")
        set(_cpu "Hazard3 RV32IMAC")
        set(_pex "h3")
    elseif(PICO_RP2350 OR "${PICO_PLATFORM}" MATCHES "^rp2350")
        set(_arch "rp2350-arm")
        set(_cpu "Cortex-M33")
        set(_pex "m33")
    elseif(PICO_RP2040 OR "${PICO_PLATFORM}" STREQUAL "rp2040")
        set(_arch "rp2040")
        set(_cpu "Cortex-M0+")
        set(_pex "m0p")
    else()
        set(_arch "unknown")
        set(_cpu "unknown")
        set(_pex "")
    endif()

    if(NOT "${BTGW_GIT_SHA}" STREQUAL "" AND NOT "${BTGW_GIT_SHA}" STREQUAL "unknown")
        if(BTGW_GIT_DIRTY)
            set(_build_num "${BTGW_VERSION_STR}-${_arch}+${BTGW_GIT_SHA}.dirty")
        else()
            set(_build_num "${BTGW_VERSION_STR}-${_arch}+${BTGW_GIT_SHA}")
        endif()
    else()
        set(_build_num "${BTGW_VERSION_STR}-${_arch}")
    endif()

    set(_cc_id "${CMAKE_C_COMPILER_ID}")
    if(_cc_id STREQUAL "GNU")
        set(_cc_id "GCC")
    endif()
    if(_cc_id AND CMAKE_C_COMPILER_VERSION)
        set(_compiler "${_cc_id} ${CMAKE_C_COMPILER_VERSION}")
    elseif(_cc_id)
        set(_compiler "${_cc_id}")
    else()
        set(_compiler "unknown")
    endif()

    if(DEFINED IDF_VER AND NOT "${IDF_VER}" STREQUAL "")
        set(_sdk "ESP-IDF ${IDF_VER}")
    elseif(DEFINED PICO_SDK_VERSION_STRING AND NOT "${PICO_SDK_VERSION_STRING}" STREQUAL "")
        set(_sdk "Pico SDK ${PICO_SDK_VERSION_STRING}")
    else()
        set(_sdk "")
    endif()

    if(CMAKE_BUILD_TYPE)
        set(_btype "${CMAKE_BUILD_TYPE}")
    elseif(DEFINED IDF_TARGET)
        set(_btype "Release")
    else()
        set(_btype "Default")
    endif()

    target_compile_definitions(${target} PRIVATE
        BTGW_ARCH_STR=\"${_arch}\"
        BTGW_CPU_STR=\"${_cpu}\"
        BTGW_PEX_ARCH_STR=\"${_pex}\"
        BTGW_BUILD_NUMBER=\"${_build_num}\"
        BTGW_GIT_SHA_STR=\"${BTGW_GIT_SHA_STR}\"
        BTGW_GIT_BRANCH_STR=\"${BTGW_GIT_BRANCH}\"
        BTGW_BUILD_DATE_STR=\"${BTGW_BUILD_DATE_STR}\"
        BTGW_COMPILER_STR=\"${_compiler}\"
        BTGW_SDK_STR=\"${_sdk}\"
        BTGW_BUILD_TYPE_STR=\"${_btype}\"
    )

    set(_info_file "${CMAKE_BINARY_DIR}/btgw_build_info.txt")
    set(_info_content "${_build_num}\narch=${_arch}\ncpu=${_cpu}\npex=${_pex}\ngit=${BTGW_GIT_SHA_STR}\nbranch=${BTGW_GIT_BRANCH}\ndate=${BTGW_BUILD_DATE_STR}\ncompiler=${_compiler}\nsdk=${_sdk}\ntype=${_btype}\n")
    set(_info_existing "")
    if(EXISTS "${_info_file}")
        file(READ "${_info_file}" _info_existing)
    endif()
    if(NOT _info_existing STREQUAL "${_info_content}")
        file(WRITE "${_info_file}" "${_info_content}")
    endif()

    message(STATUS "btgw build ${_build_num} (${_cpu}, ${_compiler}, ${_sdk})")
endfunction()

message(STATUS "btgw unified version ${BTGW_VERSION_STR} (rp2=${BTGW_RP2_VER_MAJOR}.${BTGW_RP2_VER_MINOR})")
