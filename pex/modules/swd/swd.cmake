# Build rules for the Kconfig-configured SWD PEX module.
# Standalone:
#   cmake -S pex/modules/swd -B build-swd -G Ninja && cmake --build build-swd
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_swd_dir ${CMAKE_CURRENT_LIST_DIR})
if(NOT DEFINED SWD_DEFCONFIG)
    set(SWD_DEFCONFIG "${_swd_dir}/configs/samd21_defconfig"
        CACHE FILEPATH "Kconfig defaults for pex/modules/swd")
endif()
get_filename_component(_swd_cfg_tag "${SWD_DEFCONFIG}" NAME_WE)
set(_swd_gen "${CMAKE_BINARY_DIR}/swd_gen_${_swd_cfg_tag}")
if(NOT SWD_OUT)
    set(SWD_OUT "${CMAKE_BINARY_DIR}/pex-swd")
endif()

# Clear previous include's CONFIG_SWD_* variables so multiple SWD targets can be
# included sequentially in the same CMakeLists.txt without leaking state.
foreach(_v CONFIG_SWD_TARGET_SAMD21 CONFIG_SWD_TARGET_RP2040 CONFIG_SWD_TARGET_RP2350
           CONFIG_SWD_TARGET_EFR32MG21 CONFIG_SWD_TARGET_EFR32MG24
           CONFIG_SWD_PHY_GPIO CONFIG_SWD_PHY_PIO CONFIG_SWD_RTT CONFIG_SWD_TARGET_LFS
           CONFIG_SWD_HOST_M33 CONFIG_SWD_HOST_M0P CONFIG_SWD_HOST_C5 CONFIG_SWD_HOST_C6
           CONFIG_SWD_MODEL_PIC)
    unset(${_v})
endforeach()

execute_process(
    COMMAND ${Python3_EXECUTABLE} ${_swd_dir}/gen_swd_config.py
            ${_swd_dir} ${SWD_DEFCONFIG} ${_swd_gen}
    RESULT_VARIABLE _swd_krc OUTPUT_VARIABLE _swd_kout ERROR_VARIABLE _swd_kout)
if(NOT _swd_krc EQUAL 0)
    message(FATAL_ERROR "swd kconfig failed:\n${_swd_kout}")
endif()
message(STATUS "${_swd_kout}")
include(${_swd_gen}/swd_config.cmake)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${_swd_dir}/Kconfig
    ${SWD_DEFCONFIG})

set(_swd_srcs
    ${_swd_dir}/src/swd_app.c
    ${_swd_dir}/src/adiv5.c
    ${_swd_dir}/src/cm_debug.c
    ${_swd_dir}/src/swd_job.c
    ${_swd_dir}/src/swd_tar.c
)
if(CONFIG_SWD_PHY_GPIO)
    list(APPEND _swd_srcs ${_swd_dir}/src/swd_phy_gpio.c)
endif()
if(CONFIG_SWD_PHY_PIO)
    list(APPEND _swd_srcs ${_swd_dir}/src/swd_phy_pio.c)
endif()
if(CONFIG_SWD_RTT)
    list(APPEND _swd_srcs ${_swd_dir}/src/rtt.c ${_swd_dir}/src/rtt_log.c)
endif()
if(CONFIG_SWD_TARGET_LFS)
    list(APPEND _swd_srcs
        ${_swd_dir}/src/swd_lfs.c
        ${_swd_dir}/../../../src/fs/littlefs/lfs.c
        ${_swd_dir}/../../../src/fs/littlefs/lfs_util.c)
endif()

if(CONFIG_SWD_TARGET_SAMD21)
    set(_swd_name swd_samd21)
    set(_swd_desc "SWD debugger/flasher/RTT for ATSAMD21")
    list(APPEND _swd_srcs ${_swd_dir}/src/targets/target_samd21.c)
elseif(CONFIG_SWD_TARGET_RP2040)
    set(_swd_name swd_rp2040)
    set(_swd_desc "SWD debugger/flasher/RTT for RP2040")
    list(APPEND _swd_srcs
        ${_swd_dir}/src/targets/rp2_flash.c
        ${_swd_dir}/src/targets/target_rp2040.c)
elseif(CONFIG_SWD_TARGET_RP2350)
    set(_swd_name swd_rp2350)
    set(_swd_desc "SWD debugger/flasher/RTT for RP2350")
    list(APPEND _swd_srcs
        ${_swd_dir}/src/rv_debug.c
        ${_swd_dir}/src/targets/rp2_flash.c
        ${_swd_dir}/src/targets/target_rp2350.c)
elseif(CONFIG_SWD_TARGET_EFR32MG21)
    set(_swd_name swd_efr32mg21)
    set(_swd_desc "SWD debugger/flasher/RTT/DCI for EFR32MG21")
    list(APPEND _swd_srcs
        ${_swd_dir}/src/targets/efr32s2_flash.c
        ${_swd_dir}/src/targets/efr32s2_dci.c
        ${_swd_dir}/src/targets/target_efr32mg21.c)
elseif(CONFIG_SWD_TARGET_EFR32MG24)
    set(_swd_name swd_efr32mg24)
    set(_swd_desc "SWD debugger/flasher/RTT/DCI for EFR32MG24")
    list(APPEND _swd_srcs
        ${_swd_dir}/src/targets/efr32s2_flash.c
        ${_swd_dir}/src/targets/efr32s2_dci.c
        ${_swd_dir}/src/targets/target_efr32mg24.c)
else()
    message(FATAL_ERROR "No SWD target MCU family selected in Kconfig")
endif()

# Host targets: caller may pass SWD_TARGETS (e.g. set(SWD_TARGETS c6)) to
# override Kconfig CONFIG_SWD_HOST_* without needing a separate defconfig.
set(_swd_arm_targets)
set(_swd_want_c5 OFF)
set(_swd_want_c6 OFF)
if(SWD_TARGETS)
    foreach(_t ${SWD_TARGETS})
        if(_t STREQUAL "c5")
            set(_swd_want_c5 ON)
        elseif(_t STREQUAL "c6")
            set(_swd_want_c6 ON)
        elseif(_t STREQUAL "m33" OR _t STREQUAL "m0p")
            list(APPEND _swd_arm_targets ${_t})
        else()
            message(FATAL_ERROR "swd: unknown target '${_t}' in SWD_TARGETS")
        endif()
    endforeach()
else()
    if(CONFIG_SWD_HOST_M33)
        list(APPEND _swd_arm_targets m33)
    endif()
    if(CONFIG_SWD_HOST_M0P)
        list(APPEND _swd_arm_targets m0p)
    endif()
    if(CONFIG_SWD_HOST_C5)
        set(_swd_want_c5 ON)
    endif()
    if(CONFIG_SWD_HOST_C6)
        set(_swd_want_c6 ON)
    endif()
endif()

if(CONFIG_SWD_MODEL_PIC)
    set(_swd_arm_model pic)
else()
    set(_swd_arm_model reloc)
endif()

set(_swd_cflags -include ${_swd_gen}/swd_autoconf.h)
set(_swd_incs ${_swd_dir}/include ${_swd_dir}/src ${_swd_gen})
if(CONFIG_SWD_TARGET_LFS)
    list(APPEND _swd_cflags
        -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -DLFS_NAME_MAX=255 -DLFS_COOPERATIVE_MOUNT)
    list(APPEND _swd_incs ${_swd_dir}/../../../src/fs/littlefs)
endif()
# A c5/c6 reloc module takes R_RISCV_32 only (no switch jump tables) and runs
# on ESP32 (no RP2 PIO), so drop the RP2 PIO PHY object on RISC-V builds while
# keeping PIO intact on RP2040/RP2350 (m0p/m33).
set(_swd_rv_srcs ${_swd_srcs})
list(REMOVE_ITEM _swd_rv_srcs ${_swd_dir}/src/swd_phy_pio.c)
if(NOT "${_swd_dir}/src/swd_phy_gpio.c" IN_LIST _swd_rv_srcs)
    list(APPEND _swd_rv_srcs ${_swd_dir}/src/swd_phy_gpio.c)
endif()
if(NOT "${_swd_dir}/src/swd_phy_spi.c" IN_LIST _swd_rv_srcs)
    list(APPEND _swd_rv_srcs ${_swd_dir}/src/swd_phy_spi.c)
endif()
set(_swd_rv_cflags ${_swd_cflags} -fno-jump-tables -DSWD_NO_PIO=1 -DCONFIG_SWD_PHY_GPIO=1 -DCONFIG_SWD_PHY_SPI=1 -DLFS_NO_INTRINSICS)

set(_all_pex)
if(_swd_arm_targets)
    pex_add_module(${_swd_name}
        SOURCES ${_swd_srcs}
        TARGETS ${_swd_arm_targets}
        MODEL ${_swd_arm_model}
        KIND app
        VERSION 0.1.0
        DESCRIPTION "${_swd_desc}"
        CFLAGS ${_swd_cflags}
        INCLUDES ${_swd_incs}
        OUTPUT_DIR ${SWD_OUT})
    list(APPEND _all_pex ${${_swd_name}_PEX_FILES})
endif()

if(_swd_want_c5)
    pex_add_module(${_swd_name}
        TARGET_NAME pex_${_swd_name}_c5
        SOURCES ${_swd_rv_srcs}
        TARGETS c5
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "${_swd_desc}"
        CFLAGS ${_swd_rv_cflags}
        INCLUDES ${_swd_incs}
        OUTPUT_DIR ${SWD_OUT})
    list(APPEND _all_pex ${${_swd_name}_PEX_FILES})
endif()

if(_swd_want_c6)
    pex_add_module(${_swd_name}
        TARGET_NAME pex_${_swd_name}_c6
        SOURCES ${_swd_rv_srcs}
        TARGETS c6
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "${_swd_desc}"
        CFLAGS ${_swd_rv_cflags}
        INCLUDES ${_swd_incs}
        OUTPUT_DIR ${SWD_OUT})
    list(APPEND _all_pex ${${_swd_name}_PEX_FILES})
endif()

set(SWD_PEX_FILES ${_all_pex})
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(SWD_PEX_FILES ${_all_pex} PARENT_SCOPE)
endif()
