#include "esp_c6_proto.h"
#include "spi_link.h"
#include "wifi_l2.h"
#include "ble_hci_bridge.h"
#include "ctrl.h"

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"

static const char *TAG = "coproc";

static uint16_t get_status_flags(void)
{
    uint16_t flags = 0;
    if (wifi_l2_sta_is_up()) {
        flags |= ESP_C6_FLAG_WIFI_UP;
    }
    if (wifi_l2_ap_is_up()) {
        flags |= ESP_C6_FLAG_AP_UP;
    }
    if (ble_hci_bridge_is_up()) {
        flags |= ESP_C6_FLAG_BLE_UP;
    }
    return flags;
}

static void on_spi_rx(uint8_t channel, const uint8_t *payload, uint16_t len)
{
    switch (channel) {
    case ESP_C6_CH_CTRL:
        (void)ctrl_enqueue(payload, len);
        break;
    case ESP_C6_CH_WIFI_STA:
        (void)wifi_l2_tx_sta(payload, len);
        break;
    case ESP_C6_CH_WIFI_AP:
        (void)wifi_l2_tx_ap(payload, len);
        break;
    case ESP_C6_CH_BLE_HCI:
        (void)ble_hci_bridge_rx_from_spi(payload, len);
        break;
    default:
        break;
    }
}

void app_main(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "Starting %s v%s",
             desc ? desc->project_name : "btgw-c6-coproc",
             desc ? desc->version : "1.0.0");

    /* NVS is required for ESP32-C6 PHY RF calibration storage only. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(ctrl_init());
    ESP_ERROR_CHECK(wifi_l2_init());
    ESP_ERROR_CHECK(ble_hci_bridge_init());

    /* Bring up SPI2 slave last so BUSY only asserts once all radios are ready. */
    ESP_ERROR_CHECK(spi_link_init(on_spi_rx, get_status_flags));

    ESP_LOGI(TAG, "RF co-processor ready (free_heap=%lu B)",
             (unsigned long)esp_get_free_heap_size());
}
