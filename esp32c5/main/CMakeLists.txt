# One radio role per image. The Thread role has no stack yet, so selecting
# it fails here instead of linking a board that claims both.
if(CONFIG_C5_RADIO_THREAD)
    message(FATAL_ERROR "CONFIG_C5_RADIO_THREAD is specified and not built")
endif()
if(CONFIG_ESP_WIFI_ENABLED AND CONFIG_IEEE802154_ENABLED)
    message(FATAL_ERROR "ESP32-C5 radio is Wi-Fi or 802.15.4, not both")
endif()
if(CONFIG_IEEE802154_ENABLED)
    message(FATAL_ERROR "ESP32-C5 image does not enable 802.15.4")
endif()
# Wi-Fi + BLE uses the IDF software coexistence NimBLE expects. Anything
# else (coexistence with no BLE, or a Thread image) still fails configure.
if(CONFIG_ESP_COEX_SW_COEXIST_ENABLE AND NOT CONFIG_C5_BLE)
    message(FATAL_ERROR "ESP32-C5 software coexistence is off: one radio role per image")
endif()

set(c5_reqs
    app_update
    bootloader_support
    esp_wifi
    esp_netif
    esp_event
    nvs_flash
    mbedtls
    esp_http_server
    spi_flash
    esp_mm
    esp_driver_spi
    esp_driver_gpio
    esp_driver_usb_serial_jtag
    esp_timer
    esp_hw_support
    lwip
)
if(CONFIG_C5_BLE)
    list(APPEND c5_reqs bt esp_driver_uart)
elseif(CONFIG_BTGW_SERIAL_UART)
    list(APPEND c5_reqs esp_driver_uart)
endif()

set(c5_srcs
        "app_main.c"
        "board_init.c"
        "smp_udp.c"
        "img_mgmt.c"
        "fs_mgmt_esp.c"
        "os_mgmt.c"
        "groups_stub.c"
        "fs_lfs.c"
        "cfg_wifi.c"
        "wifi_sta.c"
        "serial_cli.c"
        "http_api.c"
        "../../src/api/json_escape.c"
        "../../src/api/topic_mask.c"
        "../../src/api/pipe_sub.c"
        "mdns_adv.c"
        "peer_fwd.c"
        "peer_http_proxy.c"
        "../../src/net/peer_fwd_msg.c"
        "pex_host.c"
        "launch_esp.c"
        "../../src/launch_core.c"
        "ble_pex.c"
        "ble_web.c"
        "pex_esp_groups.c"
        "pex_esp_gpio.c"
        "pex_esp_fs.c"
        "pex_esp_ui.c"
        "../../src/pex/pex_ui_tab.c"
        "psram_esp.c"
        "web_static.c"
        "crypto_psa/crypto_psa.c"
        "../../src/pex/pex_gw_codec.c"
        "../../src/pex/pex_scan_sched.c"
        "../../src/codec/anker_frame.c"
        "../../src/codec/anker_tlv.c"
        "../../src/crypto/anker_crypto.c"
        "../../src/crypto/ghash.c"
        "spibus_c5.c"
        "eth_port_esp.c"
        "../../src/io/spibus.c"
        "../../src/net/w5500.c"
        "../../src/net/eth_w5500.c"
        "../../src/net/eth_cfg.c"
        "../../src/net/gw_core.c"
        "../../src/net/dhcpserver.c"
        "../../src/ota/smp.c"
        "../../src/ota/smp_serial.c"
        "../../src/ota/cbor.c"
        "../../src/ota/delta.c"
        "../../src/ota/crc32.c"
        "../../src/ota/ota_pkg.c"
        "../../src/ota/ota_tbyb.c"
        "ota_pkg_esp.c"
        "../../src/crypto/sha256.c"
        "../../src/net/ws_link.c"
        "../../src/fs/fs_untar.c"
        "../../src/fs/littlefs/lfs.c"
        "../../src/fs/littlefs/lfs_util.c"
)
if(CONFIG_BTGW_ROLE_HW)
    list(APPEND c5_srcs "role_hw.c")
endif()
if(CONFIG_BTGW_USBH_MAX3421)
    set(usbh_srcs
        "usb/usbh_esp_max3421.c"
        "usb/usbh_esp_core.c"
        "usb/tinyusb/tusb.c"
        "usb/tinyusb/host/usbh.c"
        "usb/tinyusb/host/hub.c"
        "usb/tinyusb/portable/analog/max3421/hcd_max3421.c"
    )
    list(APPEND c5_srcs ${usbh_srcs})
    if(CONFIG_BTGW_PEX_USB)
        list(APPEND c5_srcs "pex_esp_usb.c")
    endif()
endif()
if(CONFIG_BTGW_SD_SPI)
    list(APPEND c5_srcs "sd_c5.c" "../../src/sd/sd_status_json.c")
    list(APPEND c5_reqs fatfs sdmmc)
endif()
if(CONFIG_BTGW_WIREGUARD)
    list(APPEND c5_srcs
        "wg_port_esp.c"
        "../../src/net/wg.c"
        "../../src/net/wg_cfg.c"
        "../../third_party/wireguard-lwip/src/wireguard.c"
        "../../third_party/wireguard-lwip/src/wireguardif.c"
        "../../third_party/wireguard-lwip/src/crypto.c"
        "../../third_party/wireguard-lwip/src/crypto/refc/blake2s.c"
        "../../third_party/wireguard-lwip/src/crypto/refc/chacha20.c"
        "../../third_party/wireguard-lwip/src/crypto/refc/chacha20poly1305.c"
        "../../third_party/wireguard-lwip/src/crypto/refc/poly1305-donna.c"
        "../../third_party/wireguard-lwip/src/crypto/refc/x25519.c"
    )
endif()

idf_component_register(
    SRCS ${c5_srcs}
    INCLUDE_DIRS
        "."
        # ESP versions of the few RP2350 headers that shared src/ files include
        # (bt/le/central.h for the scan scheduler, pico/time.h, autoconf.h).
        # Ahead of ../../src so they win.
        "gw_compat"
        "../../src"
        "../../src/fs/littlefs"
        "../../third_party/wireguard-lwip/src"
    REQUIRES ${c5_reqs}
)

# Requirement expansion runs before Kconfig, so CONFIG_C5_BLE is invisible
# there and cannot add bt to REQUIRES. The normal pass can. NimBLE include
# dirs exist only when the host choice is NimBLE, which select cannot set.
if(CONFIG_C5_BLE AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT CONFIG_BT_NIMBLE_ENABLED)
        message(FATAL_ERROR "CONFIG_C5_BLE requires CONFIG_BT_NIMBLE_ENABLED (the BT host choice ignores select)")
    endif()
    idf_component_optional_requires(PUBLIC bt)
    idf_component_optional_requires(PUBLIC esp_driver_uart)
elseif(CONFIG_BTGW_SERIAL_UART AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_optional_requires(PUBLIC esp_driver_uart)
endif()
if(CONFIG_BTGW_SD_SPI AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_optional_requires(PUBLIC fatfs)
    idf_component_optional_requires(PUBLIC sdmmc)
endif()

# wpa_supplicant already exports hmac_sha256. This image never calls the
# copy in sha256.c; the Pico build is unchanged.
set_source_files_properties(../../src/crypto/sha256.c ../../src/crypto/anker_crypto.c PROPERTIES
    COMPILE_DEFINITIONS "hmac_sha256=btgw_hmac_sha256")
# Shared sources compiled unchanged. -iquote is searched before -I for a
# quoted include: anker_crypto.c gets aes.h/uECC.h on PSA Crypto (no
# tiny-AES or micro-ecc), and pex_gw_codec.c gets a pex_gw.h and autoconf.h
# without the RP2350 API layer.
set_property(SOURCE ../../src/crypto/anker_crypto.c APPEND PROPERTY COMPILE_OPTIONS
    "-iquote" "${CMAKE_CURRENT_LIST_DIR}/crypto_psa")
set_property(SOURCE ../../src/pex/pex_gw_codec.c APPEND PROPERTY COMPILE_OPTIONS
    "-iquote" "${CMAKE_CURRENT_LIST_DIR}/gw_compat")
set_property(SOURCE ../../src/ota/ota_pkg.c ../../src/ota/ota_tbyb.c ota_pkg_esp.c
    APPEND PROPERTY COMPILE_OPTIONS -Os)
if(CONFIG_BTGW_WIREGUARD)
    set_source_files_properties(
        ../../third_party/wireguard-lwip/src/wireguard.c
        PROPERTIES COMPILE_OPTIONS "-include;lwip/opt.h;-Wno-unterminated-string-initialization")
    set_source_files_properties(
        ../../third_party/wireguard-lwip/src/wireguardif.c
        PROPERTIES COMPILE_OPTIONS "-include;lwip/opt.h")
    set_source_files_properties(
        ../../third_party/wireguard-lwip/src/crypto/refc/x25519.c
        PROPERTIES COMPILE_OPTIONS "-Wno-stringop-overread")
endif()

# Same on-disk name length the RP2350 volume uses. The host packer
# (tools/lfs_pack.c) must pass the same LFS_NAME_MAX.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    LFS_NO_DEBUG=1
    LFS_NO_WARN=1
    LFS_NO_ERROR=1
    LFS_NAME_MAX=64
    SPIBUS_C5=1)

# The PEX target id follows the chip: the loader accepts only its own.
if(IDF_TARGET STREQUAL "esp32c6")
    set(btgw_pex_arch c6)
    set(btgw_pex_target 0x0104u)
else()
    set(btgw_pex_arch c5)
    set(btgw_pex_target 0x0103u)
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE PEX_HOST_TARGET=${btgw_pex_target})
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    btgw_set_build_info_defs(${COMPONENT_LIB})
endif()

set(btgw_pex_groups bt sys bus codec fs ui gpio psram)
if(CONFIG_BTGW_PEX_USB)
    list(APPEND btgw_pex_groups usb)
endif()
if(CONFIG_BTGW_USBH_MAX3421)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/usb"
        "${CMAKE_CURRENT_LIST_DIR}/usb/tinyusb"
    )
    set_property(SOURCE ${usbh_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)
    if(CONFIG_BTGW_PEX_USB)
        set_property(SOURCE "pex_esp_usb.c" APPEND PROPERTY COMPILE_OPTIONS -Os)
    endif()
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../../pex/runtime/pex_runtime.cmake)
pex_runtime_add(${COMPONENT_LIB} NO_PICO_PORT GROUPS ${btgw_pex_groups})
pex_add_module(hello
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/../modules/hello/hello.c
    TARGETS ${btgw_pex_arch}
    MODEL reloc
    KIND app
    VERSION 0.1.0
    OUTPUT_DIR ${CMAKE_BINARY_DIR}/pex)
add_dependencies(${COMPONENT_LIB} pex_hello_reloc)

# anker and pinecil for this chip, into build/pex next to hello. They are
# uploaded to lfs:/pex/; they are not linked into the image.
set(PEX_DRIVER_TARGETS ${btgw_pex_arch})
set(PEX_DRIVER_OUT ${CMAKE_BINARY_DIR}/pex)
include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/drivers/drivers.cmake)
add_dependencies(${COMPONENT_LIB} pex_anker_reloc pex_pinecil_reloc)

# All 5 SWD targets (GPIO bit-bang PHY on c5/c6), Renesas RL78 TOOL0 (GPIO PHY),
# MCU Commander, and MCUmgr BLE for this chip (into build/pex).
set(SWD_TARGETS ${btgw_pex_arch})
set(SWD_OUT ${CMAKE_BINARY_DIR}/pex)
foreach(_swd_cfg efr32mg21 efr32mg24 rp2040 rp2350 samd21)
    set(SWD_DEFCONFIG "${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/swd/configs/${_swd_cfg}_defconfig")
    include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/swd/swd.cmake)
    add_dependencies(${COMPONENT_LIB} pex_swd_${_swd_cfg}_${btgw_pex_arch})
endforeach()

set(RL78_TARGETS ${btgw_pex_arch})
set(RL78_OUT ${CMAKE_BINARY_DIR}/pex)
include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/rl78/rl78.cmake)
add_dependencies(${COMPONENT_LIB} pex_rl78_tool0_reloc)

set(MCU_COMMANDER_TARGETS ${btgw_pex_arch})
set(PEX_MCU_COMMANDER_OUT ${CMAKE_BINARY_DIR}/pex)
include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/mcu_commander/mcu_commander.cmake)
add_dependencies(${COMPONENT_LIB} pex_mcu_commander_reloc)

set(MCUMGR_BLE_TARGETS ${btgw_pex_arch})
set(PEX_MCUMGR_OUT ${CMAKE_BINARY_DIR}/pex)
include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/mcumgr_ble/mcumgr_ble.cmake)
add_dependencies(${COMPONENT_LIB} pex_mcumgr_ble_reloc)

set(BLE_PERIPH_DEMO_TARGETS ${btgw_pex_arch})
set(PEX_BLE_DEMO_OUT ${CMAKE_BINARY_DIR}/pex)
include(${CMAKE_CURRENT_LIST_DIR}/../../pex/modules/ble_periph_demo/ble_periph_demo.cmake)
add_dependencies(${COMPONENT_LIB} pex_ble_periph_demo_reloc)
