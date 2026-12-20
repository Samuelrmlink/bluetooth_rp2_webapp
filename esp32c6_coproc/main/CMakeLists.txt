idf_component_register(
    SRCS
        "app_main.c"
        "spi_link.c"
        "wifi_l2.c"
        "ble_hci_bridge.c"
        "ctrl.c"
    INCLUDE_DIRS
        "."
        "../../include"
    REQUIRES
        bt
        esp_app_format
        esp_coex
        esp_driver_gpio
        esp_driver_spi
        esp_event
        esp_hw_support
        esp_rom
        esp_timer
        esp_wifi
        nvs_flash
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
