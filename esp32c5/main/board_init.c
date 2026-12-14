/*
 * Board pins that must be set before Wi-Fi or BLE starts.
 *
 * RF switch (Seeed XIAO ESP32-C6): GPIO3 powers the antenna switch and must
 * be low, or neither antenna path is switched in and the radio runs on
 * leakage through the switch. GPIO14 then picks the antenna: low is the
 * on-board ceramic antenna, high is the U.FL connector. ESP-IDF does not
 * drive either pin.
 */
#include "board_init.h"

#include "sdkconfig.h"
#include "driver/gpio.h"
#include "esp_log.h"

#if CONFIG_BTGW_BOARD_RF_ANT_EXTERNAL
#define ANT_EXT 1
#else
#define ANT_EXT 0
#endif

void board_init(void) {
#if CONFIG_BTGW_BOARD_RF_SWITCH
    const gpio_num_t en = (gpio_num_t)CONFIG_BTGW_BOARD_RF_SWITCH_EN_GPIO;
    const gpio_num_t sel = (gpio_num_t)CONFIG_BTGW_BOARD_RF_ANT_SEL_GPIO;
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << en) | (1ULL << sel),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(en, 0);
    gpio_set_level(sel, ANT_EXT ? 1 : 0);
    ESP_LOGI("board", "RF switch on (GPIO%d low), %s antenna (GPIO%d %s)", (int)en,
             ANT_EXT ? "external" : "on-board", (int)sel,
             ANT_EXT ? "high" : "low");
#endif
}
