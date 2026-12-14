# Build rules for the Kconfig-configured SWD PEX module.
# Standalone:
#   cmake -S pex/modules/swd -B build-swd -G Ninja && cmake --build build-swd
include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_swd_dir ${CMAKE_CURRENT_LIST_DIR})
set(SWD_DEFCONFIG "${_swd_dir}/configs/samd21_defconfig"
    CACHE FILEPATH "Kconfig defaults for pex/modules/swd")
set(SWD_GEN "${CMAKE_BINARY_DIR}/swd_gen" CACHE INTERNAL "")
if(NOT SWD_OUT)
    set(SWD_OUT "${CMAKE_BINARY_DIR}/pex-swd")
endif()

execute_process(
    COMMAND ${Python3_EXECUTABLE} ${_swd_dir}/gen_swd_config.py
            ${_swd_dir} ${SWD_DEFCONFIG} ${SWD_GEN}
    RESULT_VARIABLE _swd_krc OUTPUT_VARIABLE _swd_kout ERROR_VARIABLE _swd_kout)
if(NOT _swd_krc EQUAL 0)
    message(FATAL_ERROR "swd kconfig failed:\n${_swd_kout}")
endif()
message(STATUS "${_swd_kout}")
include(${SWD_GEN}/swd_config.cmake)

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
    list(APPEND _swd_srcs ${_swd_dir}/src/rtt.c)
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

set(_swd_arm_targets)
if(CONFIG_SWD_HOST_M33)
    list(APPEND _swd_arm_targets m33)
endif()
if(CONFIG_SWD_HOST_M0P)
    list(APPEND _swd_arm_targets m0p)
endif()

if(CONFIG_SWD_MODEL_PIC)
    set(_swd_arm_model pic)
else()
    set(_swd_arm_model reloc)
endif()

set(_swd_cflags -include ${SWD_GEN}/swd_autoconf.h)
set(_swd_incs ${_swd_dir}/include ${_swd_dir}/src ${SWD_GEN})
if(CONFIG_SWD_TARGET_LFS)
    list(APPEND _swd_cflags
        -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -DLFS_NAME_MAX=255 -DLFS_COOPERATIVE_MOUNT)
    list(APPEND _swd_incs ${_swd_dir}/../../../src/fs/littlefs)
endif()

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

if(CONFIG_SWD_HOST_C5)
    pex_add_module(${_swd_name}
        TARGET_NAME pex_${_swd_name}_c5
        SOURCES ${_swd_srcs}
        TARGETS c5
        MODEL reloc
        KIND app
        VERSION 0.1.0
        DESCRIPTION "${_swd_desc}"
        CFLAGS ${_swd_cflags}
        INCLUDES ${_swd_incs}
        OUTPUT_DIR ${SWD_OUT})
    list(APPEND _all_pex ${${_swd_name}_PEX_FILES})
endif()

if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(SWD_PEX_FILES ${_all_pex} PARENT_SCOPE)
endif()
