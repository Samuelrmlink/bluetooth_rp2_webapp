# bluetooth_rp2_webapp
#
#   export PICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.3.0
#   export PICO_TOOLCHAIN_PATH=$HOME/.pico-sdk/toolchain/15_2_Rel1
#   cmake -S . -B build -G Ninja && cmake --build build
#
# The defconfig's CONFIG_BOARD_* symbol selects the header in boards/, and
# that header selects the chip. A Pico W image uses its own directory:
#   cmake -S . -B build-picow -G Ninja -DAPP_DEFCONFIG=configs/picow_defconfig
#
# Build options are NOT declared here -- they live in Kconfig, which is why
# this file stays short. tools/genconfig.py turns Kconfig + configs/*_defconfig
# into build/autoconf.h (included by our sources AND by the third-party
# lwipopts.h / tusb_config.h / btstack_config.h) and build/config.cmake, which
# is what gates the target_sources() below.
cmake_minimum_required(VERSION 3.13)

# SDK 2.3.0 hard-requires picotool 2.3.0; ~/.pico-sdk ships 2.2.0-a4.
set(PICOTOOL_FORCE_FETCH_FROM_GIT ON CACHE BOOL "" FORCE)

option(BTGW_ROLE_CON "UART console for the BLE role-swap simulator" OFF)
option(BTGW_ROLE_NET "HTTP role console; leave Wi-Fi up" OFF)
set(APP_DEFCONFIG "${CMAKE_CURRENT_LIST_DIR}/configs/pico2w_defconfig"
    CACHE FILEPATH "Kconfig defaults used when build/.config does not exist yet")
# Ignored unless CONFIG_OTA_RP2040. Each slot is a separate link.
set(BTGW_RP2040_SLOT "0" CACHE STRING "RP2040 OTA image slot (0 or 1)")

# The board header sets PICO_PLATFORM. Setting it here would reject a header
# whose chip does not match (pico_pre_load_platform.cmake).
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
if(EXISTS "${CMAKE_BINARY_DIR}/.config")
    set(_btgw_board_src "${CMAKE_BINARY_DIR}/.config")
else()
    set(_btgw_board_src "${APP_DEFCONFIG}")
endif()
if(NOT EXISTS "${_btgw_board_src}")
    message(FATAL_ERROR "board config not found: ${_btgw_board_src}")
endif()
file(STRINGS "${_btgw_board_src}" _btgw_board_lines)
set(_btgw_board_sym "")
set(_btgw_riscv OFF)
foreach(_line IN LISTS _btgw_board_lines)
    if(_line MATCHES "^CONFIG_BOARD_([A-Z0-9_]+)=y$")
        if(_btgw_board_sym)
            message(FATAL_ERROR "more than one CONFIG_BOARD_*=y in ${_btgw_board_src}")
        endif()
        set(_btgw_board_sym "${CMAKE_MATCH_1}")
    elseif(_line MATCHES "^CONFIG_RP2350_RISCV=y$")
        set(_btgw_riscv ON)
    endif()
endforeach()
if(_btgw_riscv AND NOT DEFINED PICO_PLATFORM)
    set(PICO_PLATFORM "rp2350-riscv" CACHE STRING "RP2350 Hazard3 RISC-V platform")
endif()
if(_btgw_board_sym STREQUAL "PICO2_W")
    set(_btgw_pico_board pico2_w)
elseif(_btgw_board_sym STREQUAL "PICO2")
    set(_btgw_pico_board pico2)
elseif(_btgw_board_sym STREQUAL "WAVESHARE_RP2350B_PLUS_W")
    set(_btgw_pico_board waveshare_rp2350b_plus_w)
elseif(_btgw_board_sym STREQUAL "FRUIT_JAM")
    set(_btgw_pico_board adafruit_fruit_jam)
elseif(_btgw_board_sym STREQUAL "PICO_W")
    set(_btgw_pico_board pico_w)
elseif(_btgw_board_sym STREQUAL "PICO")
    set(_btgw_pico_board pico)
elseif(_btgw_board_sym STREQUAL "FEATHER_RP2040_USBH")
    set(_btgw_pico_board adafruit_feather_rp2040_usb_host)
elseif(_btgw_board_sym STREQUAL "ESP32_C5")
    message(FATAL_ERROR "CONFIG_BOARD_ESP32_C5 is the esp32c5/ IDF project, not this Pico build")
elseif(_btgw_board_sym STREQUAL "")
    message(FATAL_ERROR "no CONFIG_BOARD_*=y in ${_btgw_board_src}")
else()
    message(FATAL_ERROR "unknown board symbol CONFIG_BOARD_${_btgw_board_sym} in ${_btgw_board_src}")
endif()
if(DEFINED PICO_BOARD AND NOT PICO_BOARD STREQUAL "${_btgw_pico_board}")
    message(FATAL_ERROR "PICO_BOARD=${PICO_BOARD} but ${_btgw_board_src} selects ${_btgw_pico_board}")
endif()
set(PICO_BOARD "${_btgw_pico_board}" CACHE STRING "Board type")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
set(CMAKE_C_STANDARD 11)
project(btgw C CXX ASM)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/btgw_version.cmake)

# --- Kconfig -------------------------------------------------------------
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/genconfig.py
            ${CMAKE_CURRENT_LIST_DIR} ${APP_DEFCONFIG} ${CMAKE_BINARY_DIR}
    RESULT_VARIABLE kconf_rc OUTPUT_VARIABLE kconf_out ERROR_VARIABLE kconf_out)
if(NOT kconf_rc EQUAL 0)
    message(FATAL_ERROR "kconfig failed:\n${kconf_out}")
endif()
message(STATUS "${kconf_out}")
include(${CMAKE_BINARY_DIR}/config.cmake)
# These name behavior that is specified and not built. A defconfig that
# turns one on fails here, so the image cannot claim the feature.
foreach(_unbuilt IEEE802154 NET_THREAD CAN CAN_TWAI CAN_MCP2515 CAN_J1939)
    if(CONFIG_${_unbuilt})
        message(FATAL_ERROR "CONFIG_${_unbuilt} is specified and not built")
    endif()
endforeach()
# Reconfigure when the option definitions or the defaults change.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_LIST_DIR}/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/radio/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/usb/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/can/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/net/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/bt/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/lua/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/io/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/ota/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/sd/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/fs/Kconfig
    ${CMAKE_CURRENT_LIST_DIR}/src/pex/Kconfig
    ${APP_DEFCONFIG})

if(CONFIG_BOARD_FEATHER_RP2040_USBH AND CONFIG_RADIO_CYW43)
    set(PICO_CYW43_SUPPORTED 1)
endif()

pico_sdk_init()
if(CONFIG_OTA AND PICO_RP2040)
    message(FATAL_ERROR "CONFIG_OTA is the RP2350 boot ROM. Pico W images leave it off.")
endif()
if(CONFIG_OTA AND CONFIG_OTA_RP2040)
    message(FATAL_ERROR "CONFIG_OTA and CONFIG_OTA_RP2040 are different OTA implementations")
endif()
if(CONFIG_OTA_RP2040 AND NOT PICO_RP2040)
    message(FATAL_ERROR "CONFIG_OTA_RP2040 is the RP2040 second-stage slot pair")
endif()
if(PICO_RP2040 AND NOT (CONFIG_BOARD_PICO_W OR CONFIG_BOARD_PICO OR CONFIG_BOARD_FEATHER_RP2040_USBH))
    message(FATAL_ERROR "RP2040 toolchain but no RP2040 board (CONFIG_BOARD_PICO_W / CONFIG_BOARD_PICO / CONFIG_BOARD_FEATHER_RP2040_USBH) is on")
endif()
if(PICO_RP2350 AND NOT (CONFIG_BOARD_PICO2_W OR CONFIG_BOARD_PICO2 OR CONFIG_BOARD_WAVESHARE_RP2350B_PLUS_W OR CONFIG_BOARD_FRUIT_JAM))
    message(FATAL_ERROR "RP2350 toolchain but no RP2350 board (CONFIG_BOARD_PICO2_W / CONFIG_BOARD_PICO2 / CONFIG_BOARD_WAVESHARE_RP2350B_PLUS_W / CONFIG_BOARD_FRUIT_JAM) is on")
endif()
# PIO-USB compiles cleanly for Hazard3 RISC-V as well as ARM Cortex-M33.

add_executable(btgw
    src/main.c
    src/api/api.c
    src/api/json_escape.c
    src/api/ops.c
    src/api/topic_mask.c
    src/api/pipe_sub.c
    src/fs/fs.c
    src/fs/fs_batch.c
    src/fs/fs_job.c
    src/fs/fs_untar.c
    src/fs/fs_watch.c
    src/fs/fs_ops.c
    src/mem/psram.c
    src/mem/psram_ops.c
    src/ota/crc32.c
    src/util/inflate.c
    src/fs/littlefs/lfs.c
    src/fs/littlefs/lfs_util.c
    src/config/config.c
    src/util/crumb.c
    src/util/libc_slim.c
    src/util/panic_caller.c
    src/util/stackmark.c
    src/launch.c
    src/launch_core.c
)

if(NOT CONFIG_PROTO_ANKER_CRYPTO AND NOT CONFIG_OTA AND NOT CONFIG_OTA_RP2040)
    target_sources(btgw PRIVATE src/crypto/sha256.c)
endif()

# The pre-PEX filesystem move (fs_migrate.h). Off unless a defconfig asks.
# One boot per old board, so size over speed.
if(CONFIG_FS_MIGRATE)
    target_sources(btgw PRIVATE src/fs/fs_migrate.c)
    set_property(SOURCE src/fs/fs_migrate.c APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()

target_include_directories(btgw PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/src/fs
    ${CMAKE_CURRENT_LIST_DIR}/third_party/tiny-AES-c
    ${CMAKE_BINARY_DIR}            # autoconf.h
)

target_link_libraries(btgw
    pico_stdlib
    pico_unique_id
    pico_flash
    hardware_flash
    pico_lwip
)

# Work around an upstream lwIP 2.2.1 bug in mem_trim() (lib/lwip/src/core/mem.c):
# shrinking a near-fit tail block whose mem->next == MEM_SIZE_ALIGNED (ram_end,
# used == 1) fires a bogus LWIP_ASSERT("invalid next ptr", mem->next != MEM_SIZE_ALIGNED)
# that should check ptr2 != MEM_SIZE_ALIGNED. Compile a patched copy instead of
# modifying the SDK tree.
if(NOT PICO_LWIP_PATH)
    set(PICO_LWIP_PATH ${PICO_SDK_PATH}/lib/lwip)
endif()
set(_lwip_mem_orig ${PICO_LWIP_PATH}/src/core/mem.c)
set(_lwip_mem_patched ${CMAKE_CURRENT_BINARY_DIR}/lwip_mem_patched.c)
add_custom_command(
    OUTPUT ${_lwip_mem_patched}
    COMMAND ${CMAKE_COMMAND} -E copy ${_lwip_mem_orig} ${_lwip_mem_patched}
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tools/patch_lwip_mem_trim.py ${_lwip_mem_patched}
    DEPENDS ${_lwip_mem_orig} ${CMAKE_CURRENT_LIST_DIR}/tools/patch_lwip_mem_trim.py
    VERBATIM)
set_source_files_properties(${_lwip_mem_orig} PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(btgw PRIVATE ${_lwip_mem_patched})

# The cyw43 driver blocks inside cyw43_await_background_or_timeout_us() waiting
# for an ioctl response, and this firmware's single loop is the only thing
# pumping TinyUSB -- so a radio that stops answering takes USB down with it,
# which is exactly how the board was found unreachable on both interfaces at
# once. src/net/cyw43_wait.c services USB before delegating to the real wait,
# and records how long the driver waited. See that file for why tud_task() is
# safe to call there and usb_ncm_poll() is not.
if(CONFIG_RADIO_CYW43)
    target_sources(btgw PRIVATE src/net/cyw43_wait.c src/net/cyw43_diag.c src/io/cyw43_bus_pio_spi.c)
    set_property(SOURCE src/net/cyw43_diag.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    target_link_libraries(btgw pico_cyw43_arch_lwip_poll)
    target_link_options(btgw PRIVATE
        -Wl,--wrap=cyw43_await_background_or_timeout_us
        -Wl,--wrap=cyw43_cb_process_ethernet
        -Wl,--wrap=cyw43_ll_ioctl
        -Wl,--wrap=cyw43_ll_wifi_join
        -Wl,--wrap=cyw43_ll_wifi_scan
        -Wl,--wrap=cyw43_ll_wifi_ap_init)
    # Our bus defines cyw43_spi_*. The SDK copy would define them again.
    # The .pio header is still generated for cyw43_driver_picow.
    set_source_files_properties(
        ${PICO_SDK_PATH}/src/rp2_common/pico_cyw43_driver/cyw43_bus_pio_spi.c
        PROPERTIES HEADER_FILE_ONLY TRUE)
    if(CONFIG_RADIO_CYW43_CUSTOM_PINS)
        target_compile_definitions(btgw PRIVATE
            CYW43_DEFAULT_PIN_WL_REG_ON=${CONFIG_RADIO_CYW43_PIN_REG_ON}
            CYW43_DEFAULT_PIN_WL_CS=${CONFIG_RADIO_CYW43_PIN_CS}
            CYW43_DEFAULT_PIN_WL_CLOCK=${CONFIG_RADIO_CYW43_PIN_CLK}
            CYW43_DEFAULT_PIN_WL_DATA_OUT=${CONFIG_RADIO_CYW43_PIN_DAT}
            CYW43_DEFAULT_PIN_WL_DATA_IN=${CONFIG_RADIO_CYW43_PIN_DAT}
            CYW43_DEFAULT_PIN_WL_HOST_WAKE=${CONFIG_RADIO_CYW43_PIN_DAT}
            CYW43_WL_GPIO_LED_PIN=0)
    endif()
    if(CONFIG_RADIO_CYW43_PIO_CLKDIV GREATER 0)
        target_compile_definitions(btgw PRIVATE CYW43_PIO_CLOCK_DIV_INT=${CONFIG_RADIO_CYW43_PIO_CLKDIV})
    elseif(CONFIG_USBH_BACKEND_PIO)
        if(CONFIG_USBH_PIO_SYSCLK_KHZ GREATER_EQUAL 200000)
            target_compile_definitions(btgw PRIVATE CYW43_PIO_CLOCK_DIV_INT=4)
        else()
            target_compile_definitions(btgw PRIVATE CYW43_PIO_CLOCK_DIV_INT=2)
        endif()
    endif()
else()
    target_sources(btgw PRIVATE src/net/lwip_sys_arch.c)
    target_link_libraries(btgw pico_lwip_arch)
endif()
if(CONFIG_RADIO_ESP_C6)
    target_sources(btgw PRIVATE src/net/esp_c6_spi.c)
    set_property(SOURCE src/net/esp_c6_spi.c APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()
if(CONFIG_NET_HTTP_SERVER)
    target_sources(btgw PRIVATE src/net/http.c src/net/ws.c src/net/peer_proxy.c
                   src/net/peer_fwd.c src/net/peer_fwd_msg.c)
endif()
target_link_options(btgw PRIVATE -Wl,--wrap=panic)

if(CONFIG_BT_LE)
    target_sources(btgw PRIVATE src/bt/bt.c src/bt/registry.c src/bt/le/central.c src/bt/le/gattdb.c src/bt/le/bond.c src/bt/le/gattserver.c)
    if(CONFIG_RADIO_CYW43)
        target_link_libraries(btgw pico_btstack_ble pico_btstack_cyw43 pico_btstack_flash_bank)
    elseif(CONFIG_RADIO_ESP_C6)
        target_sources(btgw PRIVATE
            src/bt/bt_transport_esp.c
            ${PICO_SDK_PATH}/lib/btstack/platform/embedded/btstack_run_loop_embedded.c)
        set_property(SOURCE
            src/bt/bt_transport_esp.c
            ${PICO_SDK_PATH}/lib/btstack/platform/embedded/btstack_run_loop_embedded.c
            APPEND PROPERTY COMPILE_OPTIONS -Os)
        target_link_libraries(btgw pico_btstack_ble pico_btstack_flash_bank)
    endif()
endif()
if(CONFIG_BT_CLASSIC)
    # RFCOMM and SDP only. pico_btstack_classic also compiles A2DP, AVRCP,
    # HFP, HSP, HID, OBEX and PBAP, and that set does not fit this image.
    # The CYW43 port asks for the TLV link-key db once ENABLE_CLASSIC is set.
    # Same -Os as the rest of BTstack: this is bookkeeping around the radio.
    # The SDP server handles a search inside its own file, so --wrap never
    # sees the call. The NAP image compiles a copy that logs the request.
    set(_sdp_server ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_server.c)
    if(CONFIG_BT_CLASSIC_NAP)
        set(_sdp_server ${CMAKE_CURRENT_BINARY_DIR}/sdp_server_logged.c)
        add_custom_command(
            OUTPUT ${_sdp_server}
            COMMAND ${CMAKE_COMMAND} -E copy
                    ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_server.c ${_sdp_server}
            COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tools/patch_sdp_log.py ${_sdp_server}
            DEPENDS ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_server.c
                    ${CMAKE_CURRENT_LIST_DIR}/tools/patch_sdp_log.py
            VERBATIM)
    endif()
    set(_classic_srcs
        src/bt/classic/cl_sess.c
        src/bt/classic/spp.c
        ${PICO_SDK_PATH}/lib/btstack/src/classic/rfcomm.c
        ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_client.c
        ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_client_rfcomm.c
        ${_sdp_server}
        ${PICO_SDK_PATH}/lib/btstack/src/classic/sdp_util.c
        ${PICO_SDK_PATH}/lib/btstack/src/classic/btstack_link_key_db_tlv.c)
    target_sources(btgw PRIVATE ${_classic_srcs})
    set_property(SOURCE ${_classic_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()
if(CONFIG_BT_CLASSIC_NAP)
    # bnep.c and pan.c. pico_btstack_bnep_lwip also compiles the FreeRTOS
    # bnep_lwip.c, which this NO_SYS=1 build cannot use. pan.c builds the
    # SDP records only.
    # l2cap_ready_to_connect is static. The NAP image compiles a copy that
    # waits for the Information exchange, and the SDK file is not compiled.
    set(_l2cap ${CMAKE_CURRENT_BINARY_DIR}/l2cap_info_wait.c)
    add_custom_command(
        OUTPUT ${_l2cap}
        COMMAND ${CMAKE_COMMAND} -E copy
                ${PICO_SDK_PATH}/lib/btstack/src/l2cap.c ${_l2cap}
        COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tools/patch_l2cap_info_wait.py ${_l2cap}
        DEPENDS ${PICO_SDK_PATH}/lib/btstack/src/l2cap.c
                ${CMAKE_CURRENT_LIST_DIR}/tools/patch_l2cap_info_wait.py
        VERBATIM)
    set_source_files_properties(${PICO_SDK_PATH}/lib/btstack/src/l2cap.c
        PROPERTIES HEADER_FILE_ONLY TRUE)
    set(_nap_srcs src/bt/classic/nap.c
        src/net/nap_fwd.c
        ${_l2cap}
        ${PICO_SDK_PATH}/lib/btstack/src/classic/bnep.c
        ${PICO_SDK_PATH}/lib/btstack/src/classic/pan.c)
    target_sources(btgw PRIVATE ${_nap_srcs})
    set_property(SOURCE ${_nap_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()
if(CONFIG_BT_PERIPHERAL)
    target_sources(btgw PRIVATE src/bt/le/peripheral.c)
endif()

# PIO claim ledger. The SDIO driver and the PEX pio group both use it, so it
# is part of every image. The port is the only file that includes the SDK.
target_sources(btgw PRIVATE src/io/pio_res.c src/io/pio_dma.c src/io/pio_port_pico.c)
target_link_libraries(btgw hardware_pio hardware_gpio hardware_irq hardware_dma)

if(CONFIG_IO_PINS)
    target_sources(btgw PRIVATE src/io/pins.c src/io/io_ops.c)
    target_link_libraries(btgw hardware_gpio)
    # io.caps reports PWM outputs from hardware/pwm.h even when the PWM
    # driver itself is not linked.
    target_include_directories(btgw PRIVATE ${PICO_SDK_PATH}/src/rp2_common/hardware_pwm/include)
    if(CONFIG_IO_ADC)
        target_link_libraries(btgw hardware_adc)
    endif()
    if(CONFIG_IO_I2C)
        target_link_libraries(btgw hardware_i2c)
    endif()
    if(CONFIG_IO_SPI)
        target_link_libraries(btgw hardware_spi)
    endif()
    if(CONFIG_IO_UART)
        target_link_libraries(btgw hardware_uart)
    endif()
    if(CONFIG_IO_PWM)
        target_link_libraries(btgw hardware_pwm)
    endif()
endif()

# The SPI bus layer: the only code that touches an SPI block (spi.xfer and
# every SPI driver go through it). See src/io/spibus.h.
if(CONFIG_SPI_BUS)
    target_sources(btgw PRIVATE src/io/spibus.c src/io/spibus_pico.c)
    target_link_libraries(btgw hardware_spi hardware_dma hardware_irq pico_sync)
endif()

if(CONFIG_NET_ETH_W5500)
    target_sources(btgw PRIVATE src/net/w5500.c src/net/eth_w5500.c src/net/eth_port_pico.c src/net/eth_cfg.c src/net/eth_ops.c)
endif()
if(CONFIG_NET_GW_LAN)
    target_sources(btgw PRIVATE src/net/gw_core.c src/net/gw_lan.c src/net/gw_ops.c)
endif()
if(CONFIG_NET_NAT)
    target_sources(btgw PRIVATE src/net/gw_nat.c)
endif()
# The SD card (src/sd, FatFs). SDIO adds the PIO programs; SPI goes through
# the bus layer above (CONFIG_SD_BUS_SPI selects CONFIG_SPI_BUS).
if(CONFIG_SD)
    target_sources(btgw PRIVATE
        src/sd/sd_card.c src/sd/sd_crc.c src/sd/sd_diskio.c src/sd/sd_store.c
        src/sd/sd_api.c src/sd/sd_status_json.c src/sd/sd_core.c src/sd/sd_ops.c src/sd/sd_worker_coro.c
        src/sd/sd_port_pico.c src/sd/sd_jobs.c
        third_party/fatfs/ff.c third_party/fatfs/ffunicode.c)
    target_include_directories(btgw PRIVATE third_party/fatfs)
    if(CONFIG_SD_BUS_SDIO)
        target_sources(btgw PRIVATE src/sd/sd_sdio.c src/sd/sdio_hw_pico.c)
        pico_generate_pio_header(btgw ${CMAKE_CURRENT_LIST_DIR}/src/sd/sdio.pio)
        target_link_libraries(btgw hardware_pio hardware_dma hardware_clocks)
    endif()
    if(CONFIG_SD_BUS_SPI OR CONFIG_SD_BUS_DUAL)
        target_sources(btgw PRIVATE src/sd/sd_spi.c)
    endif()
    if(CONFIG_SD_CRASHLOG)
        target_sources(btgw PRIVATE
            src/util/crashlog.c
            src/util/crashlog_ops.c
            src/sd/sd_crash.c)
        target_link_libraries(btgw hardware_exception)
        set_property(SOURCE src/util/crashlog.c src/util/crashlog_ops.c src/sd/sd_crash.c
            APPEND PROPERTY COMPILE_OPTIONS -Os)
    endif()
endif()
# The per-netif DHCP server: USB-NCM, the SoftAP and Ethernet's server mode.
if(CONFIG_NET_USB_NCM OR CONFIG_NET_WIFI OR CONFIG_NET_ETH_W5500)
    target_sources(btgw PRIVATE src/net/dhcpserver.c)
endif()
if(CONFIG_NET_UPLINK)
    target_sources(btgw PRIVATE src/net/uplink.c src/net/uplink_core.c)
endif()
if(CONFIG_NET_FORWARD)
    target_sources(btgw PRIVATE src/net/fwd.c src/net/fwd_core.c)
endif()

if(CONFIG_PROTO_ANKER)
    target_sources(btgw PRIVATE src/codec/anker_frame.c src/codec/anker_tlv.c)
    if(CONFIG_PROTO_ANKER_CRYPTO)
        # uECC comes in with pico_btstack_ble (or OTA); without those, compile it here.
        target_sources(btgw PRIVATE
            src/crypto/ghash.c
            src/crypto/anker_crypto.c
            src/crypto/sha256.c
            third_party/tiny-AES-c/aes.c)
        if(NOT CONFIG_BT_LE AND NOT CONFIG_OTA AND NOT CONFIG_OTA_RP2040)
            target_include_directories(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc)
            target_sources(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc/uECC.c)
            target_compile_definitions(btgw PRIVATE ENABLE_MICRO_ECC_ECDSA=1 ENABLE_MICO_ECC_ECDSA=1)
        endif()
    endif()
endif()

if(CONFIG_LUA_ENABLE)
    add_subdirectory(third_party/lua)
    target_sources(btgw PRIVATE src/lua/lrt.c src/lua/lheap.c src/lua/lwait.c src/lua/ljson.c src/lua/lbind.c src/lua/lops.c
        src/lua/lfile.c src/lua/lfile_path.c src/lua/lpipe.c)
    # The file module is bound by flash and card speed, not by its own code.
    set_property(SOURCE src/lua/lfile.c src/lua/lfile_path.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    if(CONFIG_PROTO_ANKER)
        target_sources(btgw PRIVATE src/lua/lbind_proto.c)
    endif()
    target_link_libraries(btgw lua)
elseif(CONFIG_NET_HTTP_CLIENT)
    # The TLS pool lives in lheap.c. A no-Lua image that still fetches
    # https:// links that file and leaves the arena at eight bytes.
    target_sources(btgw PRIVATE src/lua/lheap.c)
endif()

if(CONFIG_NET_WIFI)
    if(CONFIG_RADIO_ESP_C6)
        target_sources(btgw PRIVATE src/net/wifi_esp.c src/net/wifi_ops.c)
        set_property(SOURCE src/net/wifi_esp.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    else()
        target_sources(btgw PRIVATE src/net/wifi.c src/net/wifi_ops.c)
    endif()
    if(NOT CONFIG_BT_LE)
        set_property(SOURCE src/net/wifi_ops.c APPEND PROPERTY COMPILE_OPTIONS
                     "-include" "stdint.h"
                     "-include" "${CMAKE_CURRENT_LIST_DIR}/src/bt/bt.h")
    endif()
endif()
# Wall-clock time (sys.time, TLS dates). sntp_time.c is always built: with
# SNTP off it just reports "no time".
target_sources(btgw PRIVATE src/net/sntp_time.c src/net/ping.c src/net/net_log.c src/net/ws_link.c)
if(CONFIG_NET_SNTP)
    target_link_libraries(btgw pico_lwip_sntp)
endif()
# The Lua HTTP client (src/net/httpc.c, src/lua/lhttp.c) and, for https://,
# mbedTLS configured by include/mbedtls_config.h. mbedTLS is compiled -Os:
# it is the largest thing added, the firmware slot is 864 KiB, and none of
# it is on a hot path a script can feel (a handshake is dominated by the
# elliptic-curve and RSA arithmetic, which -Os barely slows).
if(CONFIG_NET_HTTP_CLIENT)
    target_sources(btgw PRIVATE src/net/httpc.c src/net/httpc_parse.c)
    # lhttp.c is the Lua binding. The client itself does not call Lua, so a
    # build without the runtime can still fetch.
    if(CONFIG_LUA_ENABLE)
        target_sources(btgw PRIVATE src/lua/lhttp.c)
    endif()
    # Not on any hot path either: the client moves at most a few hundred KB/s.
    set_property(SOURCE src/net/httpc.c src/net/httpc_parse.c
                 APPEND PROPERTY COMPILE_OPTIONS -Os)
    if(CONFIG_LUA_ENABLE)
        set_property(SOURCE src/lua/lhttp.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    endif()
    if(CONFIG_NET_HTTP_TLS)
        target_link_libraries(btgw pico_mbedtls)
        foreach(_lib crypto x509 tls)
            get_target_property(_srcs pico_mbedtls_${_lib} INTERFACE_SOURCES)
            set_property(SOURCE ${_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
        endforeach()
    endif()
endif()
if(CONFIG_NET_WIREGUARD)
    # Vendored from smartalock/wireguard-lwip; see third_party/wireguard-lwip/
    # VENDORED.txt for what was taken and what was left behind.
    target_sources(btgw PRIVATE
        src/net/wg.c
        src/net/wg_cfg.c
        src/net/wg_port_pico.c
        src/net/wg_ops.c
        third_party/wireguard-lwip/src/wireguard.c
        third_party/wireguard-lwip/src/wireguardif.c
        third_party/wireguard-lwip/src/crypto.c
        third_party/wireguard-lwip/src/crypto/refc/blake2s.c
        third_party/wireguard-lwip/src/crypto/refc/chacha20.c
        third_party/wireguard-lwip/src/crypto/refc/chacha20poly1305.c
        third_party/wireguard-lwip/src/crypto/refc/poly1305-donna.c
        third_party/wireguard-lwip/src/crypto/refc/x25519.c)
    target_include_directories(btgw PRIVATE third_party/wireguard-lwip/src)
    target_link_libraries(btgw pico_rand)
    # wireguardif.h opens with "lwip/arch.h", and lwIP's arch.h includes
    # arch/cc.h WITHOUT first including lwipopts.h. The pico_lwip port
    # typedefs sys_prot_t only "#if NO_SYS", so on that path it is not
    # defined, cc.h's include guard then blocks the later correct include,
    # and lwip/sys.h fails on a type nobody declared. Our own sources never
    # hit it because they include lwip/netif.h (which does pull in opt.h)
    # first. Forcing opt.h ahead of everything fixes it for the vendored
    # translation units without editing them -- see VENDORED.txt, which says
    # they carry no local changes, and should go on being able to say so.
    set_source_files_properties(
        third_party/wireguard-lwip/src/wireguard.c
        third_party/wireguard-lwip/src/wireguardif.c
        PROPERTIES COMPILE_OPTIONS "-include;lwip/opt.h")
endif()

target_sources(btgw PRIVATE src/usb/usb_role.c)
if(CONFIG_NET_USB_NCM)
    target_sources(btgw PRIVATE src/net/usb_ncm.c)
endif()
if(CONFIG_USB_DEVICE)
    target_sources(btgw PRIVATE src/usb/usb_descriptors.c)
    target_link_libraries(btgw tinyusb_device tinyusb_board)
endif()
if(CONFIG_USBH)
    # Build-time patch TinyUSB's usbh.c and hub.c (stale hub-port ghost cleanup,
    # per-port hub re-enumeration, full device descriptor cache) without
    # modifying the SDK tree.
    set(_usbh_btgw ${CMAKE_CURRENT_BINARY_DIR}/usbh_btgw.c)
    set(_hub_btgw  ${CMAKE_CURRENT_BINARY_DIR}/hub_btgw.c)
    add_custom_command(
        OUTPUT ${_usbh_btgw}
        COMMAND ${CMAKE_COMMAND} -E copy ${PICO_TINYUSB_PATH}/src/host/usbh.c ${_usbh_btgw}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/src/usb/patch_tinyusb.py usbh ${_usbh_btgw}
        DEPENDS ${PICO_TINYUSB_PATH}/src/host/usbh.c ${CMAKE_CURRENT_LIST_DIR}/src/usb/patch_tinyusb.py
        VERBATIM)
    add_custom_command(
        OUTPUT ${_hub_btgw}
        COMMAND ${CMAKE_COMMAND} -E copy ${PICO_TINYUSB_PATH}/src/host/hub.c ${_hub_btgw}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/src/usb/patch_tinyusb.py hub ${_hub_btgw}
        DEPENDS ${PICO_TINYUSB_PATH}/src/host/hub.c ${CMAKE_CURRENT_LIST_DIR}/src/usb/patch_tinyusb.py
        VERBATIM)
    set_source_files_properties(
        ${_usbh_btgw}
        ${_hub_btgw}
        PROPERTIES INCLUDE_DIRECTORIES "${PICO_TINYUSB_PATH}/src/host")
    set_source_files_properties(
        ${PICO_TINYUSB_PATH}/src/host/usbh.c
        ${PICO_TINYUSB_PATH}/src/host/hub.c
        ${PICO_TINYUSB_PATH}/hw/bsp/rp2040/family.c
        PROPERTIES HEADER_FILE_ONLY TRUE)
    set(_usbh_srcs
        src/usb/usbh_core.c
        src/usb/usb_ops.c
        ${_usbh_btgw}
        ${_hub_btgw})
    target_link_libraries(btgw tinyusb_host tinyusb_board)
    if(CONFIG_USBH_BACKEND_NATIVE)
        list(APPEND _usbh_srcs
            src/usb/usbh_tusb_bridge.c
            src/usb/usbh_backend_native.c)
    elseif(CONFIG_USBH_BACKEND_MAX3421)
        list(APPEND _usbh_srcs
            src/usb/usbh_tusb_bridge.c
            src/usb/usbh_backend_max3421.c
            ${PICO_TINYUSB_PATH}/src/portable/analog/max3421/hcd_max3421.c)
    elseif(CONFIG_USBH_BACKEND_PIO)
        add_subdirectory(third_party/Pico-PIO-USB)
        math(EXPR _pio_usb_dev_cnt "${CONFIG_USBH_MAX_DEVICES} + 1 + ${CONFIG_USBH_MAX_HUBS}")
        list(APPEND _usbh_srcs
            src/usb/usbh_backend_pio.c
            src/usb/usbh_pio_flashsafe.c
            src/usb/usbh_pio_ramfuncs.c
            ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c)
        target_link_libraries(btgw pico_pio_usb pico_multicore hardware_clocks hardware_timer)
        target_compile_definitions(btgw PRIVATE
            PIO_USB_USE_TINYUSB=1
            PIO_USB_DEVICE_CNT=${_pio_usb_dev_cnt}
            APP_SYS_CLOCK_KHZ=${CONFIG_USBH_PIO_SYSCLK_KHZ}
            PICO_MEM_IN_RAM=1)
        if(PICO_RP2040)
            target_compile_definitions(btgw PRIVATE PIO_USB_EP_POOL_CNT=20)
        endif()
        target_link_options(btgw PRIVATE
            "LINKER:--wrap=calc_usb_crc16"
            "LINKER:--wrap=tu_fifo_write")
        include(CheckCCompilerFlag)
        check_c_compiler_flag(-fno-optimize-crc BTGW_CC_HAS_NO_OPTIMIZE_CRC)
        if(BTGW_CC_HAS_NO_OPTIMIZE_CRC)
            set_property(SOURCE src/usb/usbh_pio_ramfuncs.c
                APPEND PROPERTY COMPILE_OPTIONS -fno-optimize-crc)
        endif()
    endif()
    target_sources(btgw PRIVATE ${_usbh_srcs})
    set_property(SOURCE ${_usbh_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
    set_property(SOURCE src/usb/usb_role.c APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()
if(CONFIG_SERIAL_USB_CDC OR CONFIG_SERIAL_UART)
    target_sources(btgw PRIVATE src/net/serial_link.c)
    if(CONFIG_SERIAL_UART)
        target_link_libraries(btgw hardware_uart hardware_irq)
    endif()
    if(CONFIG_OTA OR CONFIG_OTA_RP2040)
        target_sources(btgw PRIVATE src/ota/smp_serial.c)
    endif()
endif()
if(CONFIG_OTA)
    # OTA: A/B firmware slots picked by the RP2350 boot ROM, driven over
    # MCUmgr/SMP on UDP 1337. See src/ota/ and partitions.json.
    target_sources(btgw PRIVATE
        src/ota/cbor.c src/ota/smp.c src/ota/smp_udp.c src/ota/ota_slot.c
        src/ota/delta.c src/ota/bundle.c src/ota/ota_pkg.c src/ota/ota_tbyb.c src/ota/ota_pkg_pico.c
        src/ota/ota_seq.c src/ota/img_mgmt.c src/ota/os_mgmt.c src/ota/fs_mgmt.c src/ota/stat_mgmt.c
        src/ota/ota_ops.c)
    if(NOT CONFIG_PROTO_ANKER_CRYPTO)
        target_sources(btgw PRIVATE src/crypto/sha256.c)
    endif()
    # micro-ecc for the signature check. pico_btstack_ble carries it already;
    # without BLE it is compiled in here.
    target_include_directories(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc)
    if(NOT CONFIG_BT_LE)
        target_sources(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc/uECC.c)
    endif()
    target_link_libraries(btgw pico_flash)
    # See __wrap_rom_pick_ab_partition_during_update in src/ota/ota_slot.c: the
    # SDK's version reads ROM work-area offsets that do not hold on this
    # silicon, and the CYW43 driver's firmware-partition lookup goes through it.
    target_link_options(btgw PRIVATE -Wl,--wrap=rom_pick_ab_partition_during_update)
    # BTstack's micro-ecc compiles ECDSA (uECC_verify) only behind this.
    # (both spellings: uECC.c:528 guards vli_numBits behind a typo.)
    target_compile_definitions(btgw PRIVATE ENABLE_MICRO_ECC_ECDSA=1 ENABLE_MICO_ECC_ECDSA=1)

    # The WiFi blob lives in its own partition (id 0x776966696669726d), never
    # OTA'd; this also builds btgw_wifi_firmware.uf2 to provision it once.
    # The blob is the CYW43439 firmware. A target without that radio has none.
    if(CONFIG_RADIO_CYW43)
        pico_use_wifi_firmware_partition(btgw NO_EMBEDDED_PT)
    endif()

    # Version: unified MAJOR.MINOR.PATCH packed losslessly into RP2350 picobin
    # u16.u16 as rp2_major = (MAJOR << 8) | MINOR, rp2_minor = PATCH.
    message(STATUS "btgw image version ${BTGW_VERSION_STR} (picobin ${BTGW_RP2_VER_MAJOR}.${BTGW_RP2_VER_MINOR})")
    pico_set_binary_version(btgw MAJOR ${BTGW_RP2_VER_MAJOR} MINOR ${BTGW_RP2_VER_MINOR})
    pico_hash_binary(btgw)
    # Try-before-you-buy: the image boots ONLY via a flash-update reboot and
    # reverts unless bought (ota_tick). OFF for the first image provisioned
    # over SWD, which the ROM boots normally.
    option(BTGW_TBYB "Build a try-before-you-buy image (OTA releases)" ON)
    if(BTGW_TBYB)
        target_compile_definitions(btgw PRIVATE PICO_CRT0_IMAGE_TYPE_TBYB=1)
    endif()
elseif(CONFIG_OTA_RP2040)
    # RP2040 dual static slots (576 KB each). Compile for size (-Os) so the
    # full feature set stays comfortably inside the slot ceiling.
    target_compile_options(btgw PRIVATE -Os)
    # Not the RP2350 ROM path above: no partition table, no QMI translation,
    # no TBYB image flag, no wifi-firmware partition.
    if(NOT (BTGW_RP2040_SLOT EQUAL 0 OR BTGW_RP2040_SLOT EQUAL 1))
        message(FATAL_ERROR "BTGW_RP2040_SLOT must be 0 or 1")
    endif()
    target_sources(btgw PRIVATE
        src/ota/cbor.c src/ota/smp.c src/ota/smp_udp.c
        src/ota/rp2040_slot.c src/ota/rp2040_logic.c src/ota/rp2040_img.c
        src/ota/delta.c src/ota/os_mgmt.c src/ota/fs_mgmt.c src/ota/stat_mgmt.c
        src/ota/ota_ops.c)
    if(NOT CONFIG_PROTO_ANKER_CRYPTO)
        target_sources(btgw PRIVATE src/crypto/sha256.c)
    endif()
    target_include_directories(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc)
    if(NOT CONFIG_BT_LE)
        target_sources(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc/uECC.c)
    endif()
    target_compile_definitions(btgw PRIVATE
        ENABLE_MICRO_ECC_ECDSA=1 ENABLE_MICO_ECC_ECDSA=1
        "CYW43_CHIPSET_FIRMWARE_INCLUDE_FILE=\"net/cyw43_rp2040_fw.h\"")
    # cyw43_ll.c polls this between firmware blocks. The header defines the hook.
    set_source_files_properties(
        ${PICO_SDK_PATH}/lib/cyw43-driver/src/cyw43_ll.c
        PROPERTIES COMPILE_OPTIONS
        "-include;${CMAKE_CURRENT_LIST_DIR}/src/net/btgw_boot_service.h")
    message(STATUS "btgw RP2040 slot ${BTGW_RP2040_SLOT} version ${BTGW_VERSION_STR} (BRV2 ${BTGW_RP2_VER_MAJOR}.${BTGW_RP2_VER_MINOR})")
    target_compile_definitions(btgw PRIVATE
        BTGW_VERSION_MAJOR=${BTGW_RP2_VER_MAJOR}
        BTGW_VERSION_MINOR=${BTGW_RP2_VER_MINOR})
endif()

# PEX native modules (docs/pex-format.md): the standalone runtime in pex/,
# the gateway's groups and ops in src/pex/, pexlua when there is Lua.
if(CONFIG_PEX)
    include(${CMAKE_CURRENT_LIST_DIR}/pex/runtime/pex_runtime.cmake)
    set(_pex_groups sys board bus fs net bt pio ui psram)
    if(CONFIG_IO_PINS)
        list(APPEND _pex_groups gpio)
    endif()
    if(CONFIG_PROTO_ANKER_CRYPTO)
        list(APPEND _pex_groups codec)
    endif()
    if(CONFIG_BT_CLASSIC)
        list(APPEND _pex_groups classic)
    endif()
    if(CONFIG_PEX_USB)
        list(APPEND _pex_groups usb)
    endif()
    pex_runtime_add(btgw GROUPS ${_pex_groups} NO_PICO_PORT SIG_UECC)
    target_sources(btgw PRIVATE ${CMAKE_CURRENT_LIST_DIR}/pex/runtime/port/pico/pex_port_pico.c
        src/pex/pex_gw.c src/pex/pex_gw_sys.c src/pex/pex_gw_bus.c src/pex/pex_gw_fs.c src/pex/pex_gw_xip.c
        src/pex/pex_gw_pio.c src/pex/pex_gw_ui.c src/pex/pex_gw_psram.c src/pex/pex_ui_tab.c src/pex/pex_sd_read.c)
    if(CONFIG_IO_PINS)
        target_sources(btgw PRIVATE src/pex/pex_gw_gpio.c)
        set_property(SOURCE src/pex/pex_gw_gpio.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    endif()
    if(CONFIG_PROTO_ANKER_CRYPTO)
        target_sources(btgw PRIVATE src/pex/pex_gw_codec.c)
    endif()
    if(PICO_RISCV)
        set(PEX_DRIVER_TARGETS h3)
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/pex/modules/drivers/drivers.cmake)
    if(CONFIG_NET_HTTP_CLIENT)
        target_sources(btgw PRIVATE src/pex/pex_gw_net.c)
    endif()
    if(CONFIG_BT_LE)
        target_sources(btgw PRIVATE src/pex/pex_gw_bt.c src/pex/pex_scan_sched.c)
    endif()
    if(CONFIG_BT_CLASSIC)
        target_sources(btgw PRIVATE src/pex/pex_gw_classic.c)
    endif()
    if(CONFIG_PEX_USB)
        target_sources(btgw PRIVATE src/pex/pex_gw_usb.c)
        set_property(SOURCE src/pex/pex_gw_usb.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    endif()
    if(NOT CONFIG_LUA_ENABLE)
        target_sources(btgw PRIVATE src/lua/lfile_path.c)
    endif()
    if(CONFIG_PEX_LUA)
        include(${CMAKE_CURRENT_LIST_DIR}/pex/lua/pexlua.cmake)
        pexlua_add(btgw)
        target_sources(btgw PRIVATE src/pex/pex_gw_lua.c)
    endif()
    # micro-ecc: the OTA key checks module signatures (spec 10).
    target_include_directories(btgw PRIVATE ${PICO_SDK_PATH}/lib/btstack/3rd-party/micro-ecc)
    set_property(SOURCE src/pex/pex_gw.c src/pex/pex_gw_sys.c src/pex/pex_gw_bus.c src/pex/pex_gw_fs.c src/pex/pex_gw_xip.c
        src/pex/pex_gw_pio.c src/pex/pex_gw_ui.c src/pex/pex_gw_psram.c src/pex/pex_ui_tab.c src/pex/pex_sd_read.c
        src/mem/psram.c src/mem/psram_ops.c
        src/pex/pex_gw_net.c src/pex/pex_gw_bt.c src/pex/pex_scan_sched.c src/pex/pex_gw_classic.c src/pex/pex_gw_lua.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    # Paying for PEX (~38 KB) in the 864 KiB slot, measured on the SD build
    # (2026-10-21; it had ~8 KB left): code that is not on a hot path goes
    # -Os. Lua's COMPILE-time half -- code generator, parser, lexer, (un)dump
    # -- and its cold libraries (-31 KB): scripts run from cached bytecode, and
    # the interpreter core (lvm, ldo, lgc, ltable, lapi, lstring, lobject, ltm)
    # and the string library stay -O3. The HTTP server (-6 KB) is bound by TCP
    # and flash, not by the CPU.
    if(CONFIG_LUA_ENABLE)
        foreach(_l lcode lparser llex ldump lundump lauxlib lbaselib lmathlib ltablib lutf8lib lcorolib ldebug)
            set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/third_party/lua/${_l}.c TARGET_DIRECTORY lua
                APPEND PROPERTY COMPILE_OPTIONS -Os)
        endforeach()
    endif()
    set_property(SOURCE src/net/http.c APPEND PROPERTY COMPILE_OPTIONS -Os)
    # XIP (0.7) took the SD build past its slot: with native modules doing
    # the work and Lua a launcher, the firmware's Lua glue (bindings, the
    # runtime, file/HTTP/JSON bridges; the interpreter core above and the
    # allocator, lheap.c, every Lua allocation goes through, stay -O3)
    # goes -Os, as do the cold paths -- OTA/SMP (bound by the link and the
    # flash), littlefs itself (bound by flash erase/program). The migration's
    # -Os is next to CONFIG_FS_MIGRATE, since that file is not always built.
    file(GLOB _lua_glue ${CMAKE_CURRENT_LIST_DIR}/src/lua/*.c)
    list(FILTER _lua_glue EXCLUDE REGEX "/lheap\\.c$")
    file(GLOB _ota_srcs ${CMAKE_CURRENT_LIST_DIR}/src/ota/*.c)
    set_property(SOURCE ${_lua_glue} ${_ota_srcs} src/fs/littlefs/lfs.c
        APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()

if(CONFIG_NET_MDNS)
    # lwIP's responder, vendored with one hook for the firmware's own record
    # groups (third_party/lwip-mdns/VENDORED.txt) -- in place of the SDK's
    # pico_lwip_mdns, which compiles the same three files unmodified.
    target_sources(btgw PRIVATE src/net/mdns.c src/net/mdns_browse.c src/net/mdns_records.c
        third_party/lwip-mdns/mdns.c
        third_party/lwip-mdns/mdns_out.c
        third_party/lwip-mdns/mdns_domain.c)
endif()

target_compile_definitions(btgw PRIVATE
    BTGW_VERSION_STR=\"${BTGW_VERSION_STR}\"
    PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=1
    PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1
    PICO_USB_RESET_MS_OS_20_DESCRIPTOR_ITF=2
    LFS_NO_DEBUG=1
    LFS_NAME_MAX=64
    CYW43_HOST_NAME=\"${CONFIG_NET_HOSTNAME}\"
)
btgw_set_build_info_defs(btgw)

# The console is RTT over SWD: no UART is wired from the probe, and CDC-ACM is
# off. See tools/debug.sh. The role-swap simulator build turns UART0 on so
# mcusim can send the test lines. The product image leaves it off.
pico_enable_stdio_rtt(btgw 1)
if(BTGW_ROLE_CON)
    pico_enable_stdio_uart(btgw 1)
    target_sources(btgw PRIVATE src/bt/le/role_con.c)
    target_compile_definitions(btgw PRIVATE BTGW_ROLE_CON=1)
    if(BTGW_ROLE_NET)
        target_compile_definitions(btgw PRIVATE BTGW_ROLE_NET=1)
    endif()
else()
    pico_enable_stdio_uart(btgw 0)
endif()
pico_enable_stdio_usb(btgw 0)

# Pico W flash map, 2 MB. linker/pico_w_flash_region.ld is the firmware region.
# HTTP on:  LittleFS 752 KiB, PEX 256 KiB, one file at most 256 KiB.
# HTTP off: LittleFS 256 KiB, PEX 752 KiB, one file at most 64 KiB.
set(BTGW_PICOW_FW_KB 1024)
set(BTGW_PICOW_BT_KB 16)
set(BTGW_PICOW_REGION_KB 1008)
set(BTGW_PICOW_HTTP_FS_KB 752)
set(BTGW_PICOW_HTTP_PEX_KB 256)
set(BTGW_PICOW_HTTP_FILE_KB 256)
set(BTGW_PICOW_NOHTTP_FS_KB 256)
set(BTGW_PICOW_NOHTTP_PEX_KB 752)
set(BTGW_PICOW_NOHTTP_FILE_KB 64)

# Caps the linker's view of FLASH so the image cannot grow over LittleFS.
# NOT pico_override_flash_size(), which also redefines PICO_FLASH_SIZE_BYTES
# and would then stop hardware_flash writing past the cap. The override file
# must be named pico_flash_region.ld; the Pico W script is copied to that name.
if(PICO_RP2040)
    if(CONFIG_BOARD_FEATHER_RP2040_USBH)
        # Adafruit Feather RP2040 USB Host (8 MB flash):
        # 1024 KiB firmware | 6640 KiB LittleFS | 512 KiB PEX | 16 KiB BT tail
        target_compile_options(btgw PRIVATE -Os)
        target_compile_definitions(btgw PRIVATE
            FS_FLASH_OFF=1048576
            FS_BT_TAIL=16384
            FS_REGION_SIZE=7323648
            FS_PEX_SIZE=524288
            FS_FILE_MAX=1048576)
        file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/feather_usbh_link)
        configure_file(${CMAKE_CURRENT_LIST_DIR}/linker/pico_w_flash_region.ld
            ${CMAKE_BINARY_DIR}/feather_usbh_link/pico_flash_region.ld COPYONLY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            ${CMAKE_CURRENT_LIST_DIR}/linker/pico_w_flash_region.ld)
        pico_add_linker_script_override_path(btgw ${CMAKE_BINARY_DIR}/feather_usbh_link
            FILES pico_flash_region.ld)
    elseif(CONFIG_OTA_RP2040)
        # One map for this symbol. Numbers are read from src/ota/rp2040_map.h
        # so the linker, the bootloader, and the packer cannot drift.
        file(READ "${CMAKE_CURRENT_LIST_DIR}/src/ota/rp2040_map.h" _rp2040_map)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            ${CMAKE_CURRENT_LIST_DIR}/src/ota/rp2040_map.h)
        foreach(_name RP2040_BOOT_CODE_BYTES RP2040_SLOT0_OFF RP2040_SLOT1_OFF RP2040_SLOT_BYTES RP2040_FS_OFF RP2040_PEX_OFF RP2040_CYW43_OFF)
            string(REGEX MATCH "#define ${_name}[ \t]+\\(?(0x[0-9A-Fa-f]+)u?" _hit "${_rp2040_map}")
            if(NOT _hit)
                message(FATAL_ERROR "rp2040_map.h has no ${_name}")
            endif()
            math(EXPR ${_name} "${CMAKE_MATCH_1}")
        endforeach()
        foreach(_name RP2040_FS_BYTES RP2040_PEX_BYTES RP2040_BT_BYTES)
            string(REGEX MATCH "#define ${_name}[ \t]+\\(([0-9]+)u \\* 1024u\\)" _hit "${_rp2040_map}")
            if(NOT _hit)
                message(FATAL_ERROR "rp2040_map.h has no ${_name}")
            endif()
            math(EXPR ${_name} "${CMAKE_MATCH_1} * 1024")
        endforeach()
        math(EXPR RP2040_IMAGE_MAX "${RP2040_SLOT_BYTES} - 4096")
        math(EXPR _rp2040_fs_region "${RP2040_FS_BYTES} + ${RP2040_PEX_BYTES}")
        math(EXPR _rp2040_end "${RP2040_FS_OFF} + ${_rp2040_fs_region} + ${RP2040_BT_BYTES}")
        if(NOT _rp2040_end EQUAL 2097152)
            message(FATAL_ERROR "RP2040 OTA map does not end at 2 MB")
        endif()
        if(BTGW_RP2040_SLOT EQUAL 0)
            set(_rp2040_slot_off ${RP2040_SLOT0_OFF})
        else()
            set(_rp2040_slot_off ${RP2040_SLOT1_OFF})
        endif()
        math(EXPR _rp2040_origin "0x10000000 + ${_rp2040_slot_off}" OUTPUT_FORMAT HEXADECIMAL)
        target_compile_definitions(btgw PRIVATE
            FS_FLASH_OFF=${RP2040_FS_OFF}
            FS_BT_TAIL=${RP2040_BT_BYTES}
            FS_REGION_SIZE=${_rp2040_fs_region}
            FS_PEX_SIZE=${RP2040_PEX_BYTES}
            FS_FILE_MAX=262144)
        file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/rp2040_slot_link)
        file(WRITE ${CMAKE_BINARY_DIR}/rp2040_slot_link/pico_flash_region.ld
            "/* Generated from src/ota/rp2040_map.h for slot ${BTGW_RP2040_SLOT}. */\nFLASH(rx) : ORIGIN = ${_rp2040_origin}, LENGTH = ${RP2040_IMAGE_MAX}\n")
        pico_add_linker_script_override_path(btgw ${CMAKE_BINARY_DIR}/rp2040_slot_link
            FILES pico_flash_region.ld)
        file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/rp2040_boot_link)
        file(WRITE ${CMAKE_BINARY_DIR}/rp2040_boot_link/pico_flash_region.ld
            "/* Generated from src/ota/rp2040_map.h. Code stops at the state sectors. */\nFLASH(rx) : ORIGIN = 0x10000000, LENGTH = ${RP2040_BOOT_CODE_BYTES}\n")
        add_executable(btgw_boot
            src/ota/rp2040_boot.c
            src/ota/rp2040_logic.c
            src/ota/crc32.c
            src/crypto/sha256.c)
        target_include_directories(btgw_boot PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
        target_compile_options(btgw_boot PRIVATE -Os)
        target_link_libraries(btgw_boot pico_stdlib hardware_flash hardware_watchdog pico_bootrom)
        pico_enable_stdio_usb(btgw_boot 0)
        pico_enable_stdio_uart(btgw_boot 0)
        pico_enable_stdio_rtt(btgw_boot 0)
        pico_add_linker_script_override_path(btgw_boot ${CMAKE_BINARY_DIR}/rp2040_boot_link
            FILES pico_flash_region.ld)
        pico_add_extra_outputs(btgw_boot)
        add_dependencies(btgw btgw_boot)
    else()
        math(EXPR _picow_http_sum "${BTGW_PICOW_HTTP_FS_KB} + ${BTGW_PICOW_HTTP_PEX_KB}")
        math(EXPR _picow_nohttp_sum "${BTGW_PICOW_NOHTTP_FS_KB} + ${BTGW_PICOW_NOHTTP_PEX_KB}")
        math(EXPR _picow_total "${BTGW_PICOW_FW_KB} + ${BTGW_PICOW_REGION_KB} + ${BTGW_PICOW_BT_KB}")
        if(NOT _picow_http_sum EQUAL BTGW_PICOW_REGION_KB)
            message(FATAL_ERROR "Pico W HTTP flash split does not add up")
        endif()
        if(NOT _picow_nohttp_sum EQUAL BTGW_PICOW_REGION_KB)
            message(FATAL_ERROR "Pico W headless flash split does not add up")
        endif()
        if(NOT _picow_total EQUAL 2048)
            message(FATAL_ERROR "Pico W flash map is not 2 MB")
        endif()
        math(EXPR _picow_off "${BTGW_PICOW_FW_KB} * 1024")
        math(EXPR _picow_tail "${BTGW_PICOW_BT_KB} * 1024")
        math(EXPR _picow_region "${BTGW_PICOW_REGION_KB} * 1024")
        if(CONFIG_NET_HTTP_SERVER)
            math(EXPR _picow_pex "${BTGW_PICOW_HTTP_PEX_KB} * 1024")
            math(EXPR _picow_file "${BTGW_PICOW_HTTP_FILE_KB} * 1024")
        else()
            math(EXPR _picow_pex "${BTGW_PICOW_NOHTTP_PEX_KB} * 1024")
            math(EXPR _picow_file "${BTGW_PICOW_NOHTTP_FILE_KB} * 1024")
        endif()
        target_compile_definitions(btgw PRIVATE
            FS_FLASH_OFF=${_picow_off}
            FS_BT_TAIL=${_picow_tail}
            FS_REGION_SIZE=${_picow_region}
            FS_PEX_SIZE=${_picow_pex}
            FS_FILE_MAX=${_picow_file})
        file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/pico_w_link)
        configure_file(${CMAKE_CURRENT_LIST_DIR}/linker/pico_w_flash_region.ld
            ${CMAKE_BINARY_DIR}/pico_w_link/pico_flash_region.ld COPYONLY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            ${CMAKE_CURRENT_LIST_DIR}/linker/pico_w_flash_region.ld)
        pico_add_linker_script_override_path(btgw ${CMAKE_BINARY_DIR}/pico_w_link
            FILES pico_flash_region.ld)
    endif()
else()
    if(CONFIG_BOARD_FRUIT_JAM)
        # Adafruit Fruit Jam (16 MB flash, see partitions_fruit_jam.json):
        # 64 KiB PT | 1536 KiB Main A | 1536 KiB Main B | 12208 KiB LittleFS | 1024 KiB PEX | 16 KiB BT tail
        target_compile_definitions(btgw PRIVATE
            FS_FLASH_OFF=3211264
            FS_BT_TAIL=16384
            FS_REGION_SIZE=13549568
            FS_PEX_SIZE=1048576
            FS_FILE_MAX=2097152)
        file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/fruit_jam_link)
        file(WRITE ${CMAKE_BINARY_DIR}/fruit_jam_link/pico_flash_region.ld
            "/* Adafruit Fruit Jam 16 MB A/B slot cap (partitions_fruit_jam.json). */\nFLASH(rx) : ORIGIN = 0x10000000, LENGTH = 1536 * 1024\n")
        pico_add_linker_script_override_path(btgw ${CMAKE_BINARY_DIR}/fruit_jam_link
            FILES pico_flash_region.ld)
    else()
        pico_add_linker_script_override_path(btgw ${CMAKE_CURRENT_LIST_DIR}/linker
            FILES pico_flash_region.ld)
    endif()
endif()

# Flash, measured: the SD build's slot is 864 KiB and HTTPS (mbedTLS) took
# most of what was left. BTstack (~105 KB at -O3) and FatFs (~27 KB) go -Os:
# both are protocol/bookkeeping code bound by the radio and the card, not by
# the CPU (the card worker yields every ~2 ms regardless, and BTstack's hot
# loop is waiting on HCI). Measured on the SD build: ~45 KB.
foreach(_lib pico_btstack_base pico_btstack_ble pico_btstack_cyw43 pico_btstack_flash_bank)
    if(TARGET ${_lib})
        get_target_property(_srcs ${_lib} INTERFACE_SOURCES)
        # ...except its crypto: micro-ecc is also Lua's crypto.ecdh (a P-256
        # handshake step is ~41 ms already) and rijndael its AES.
        list(FILTER _srcs EXCLUDE REGEX "micro-ecc|rijndael")
        if(_srcs)
            set_property(SOURCE ${_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
        endif()
    endif()
endforeach()
if(CONFIG_SD)
    set_property(SOURCE third_party/fatfs/ff.c third_party/fatfs/ffunicode.c APPEND PROPERTY COMPILE_OPTIONS -Os)
endif()

pico_add_extra_outputs(btgw)

if(CONFIG_USBH_BACKEND_PIO)
    add_custom_command(TARGET btgw POST_BUILD
        COMMAND bash ${CMAKE_CURRENT_LIST_DIR}/tools/ram_closure_check.sh $<TARGET_FILE:btgw>
        COMMENT "Checking PIO-USB RAM SOF/park closure"
        VERBATIM)
endif()
