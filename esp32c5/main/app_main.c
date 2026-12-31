/*
 * ESP32-C5 image. Station credentials come from cfg/wifi.json on the littlefs
 * partition, the same file the RP2350 store writes. An empty store does not
 * join. A pending OTA image stays pending until image state-write --confirm,
 * which does not reboot.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_init.h"
#include "cfg_wifi.h"
#include "fs_lfs.h"
#include "http_api.h"
#include "mdns_adv.h"
#include "net/eth_w5500.h"
#include "net/wg.h"
#include "ota_pkg_esp.h"
#include "peer_fwd.h"
#include "pex_host.h"
#include "role_hw.h"
#include "serial_cli.h"
#include "smp_udp.h"
#include "wifi_sta.h"
#if CONFIG_BTGW_USBH_MAX3421
#include "usb/usbh_esp_core.h"
#endif
#if CONFIG_BTGW_SD_SPI
#include "sd_c5.h"
#endif

#include "lwip/opt.h"
#include "lwip/tcpip.h"

#if !LWIP_TCPIP_CORE_LOCKING
#error "CONFIG_LWIP_TCPIP_CORE_LOCKING is required: eth_poll calls lwIP off the tcpip thread"
#endif

static const char *TAG = "btgw";

#if CONFIG_BTGW_ROLE_HW
static void note_poll(const char *what) {
    char msg[80];
    snprintf(msg, sizeof msg, "%s %s free=%u large=%u", what,
             esp_app_get_description()->version,
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    role_hw_note(msg);
}
#else
static inline void note_poll(const char *what) { (void)what; }
#endif

static bool s_eth_task_started;

static void eth_task(void *arg) {
    (void)arg;
    for (;;) {
        eth_poll();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void poll_task(void *arg) {
    (void)arg;
    peer_fwd_set_poll_task(xTaskGetCurrentTaskHandle());
    for (;;) {
        pex_host_poll();
        role_hw_poll();
        cfg_tick();
        mdns_adv_poll();
        wifi_poll();
        wg_tick();
        if (!s_eth_task_started) {
            eth_poll();
        }
        http_api_poll();
        ota_pkg_esp_poll((uint32_t)(esp_timer_get_time() / 1000LL));
        bool ser_act = serial_cli_poll();
        TickType_t d = pdMS_TO_TICKS(ser_act ? 2 : 15);
        if (d < 1) d = 1;
        ulTaskNotifyTake(pdTRUE, d);
    }
}

void app_main(void) {
    board_init();
    /* Claim USB-Serial/JTAG + enable EP1 OUT timeout as early as possible so
     * host writes never stall with Bulk OUT NAK even if early init panics. */
    serial_cli_init();
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    const esp_partition_t *me = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (me) esp_ota_get_state_partition(me, &st);
    ESP_LOGI(TAG, "slot %s version %s state %d",
             me ? me->label : "?", esp_app_get_description()->version, (int)st);
    if (st == ESP_OTA_IMG_PENDING_VERIFY)
        ESP_LOGW(TAG, "image is unconfirmed; a reboot before state-write --confirm rolls back");

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    if (fs_mount() != 0) ESP_LOGW(TAG, "littlefs did not mount");
    ota_pkg_esp_boot_recover();
    cfg_load();
    bool eth_up = eth_init();
    if (eth_up) {
        if (xTaskCreate(eth_task, "eth", CONFIG_BTGW_ETH_TASK_STACK, NULL, 4, NULL) == pdPASS) {
            s_eth_task_started = true;
        } else {
            ESP_LOGW(TAG, "ethernet poll task was not created");
        }
    }
#if CONFIG_BTGW_USBH_MAX3421
    (void)usbh_esp_init();
#endif
#if CONFIG_BTGW_SD_SPI
    (void)sd_c5_init();
#endif
    pex_host_init();
    smp_udp_start();
    wifi_start_from_cfg();
    http_api_start();
    mdns_adv_start();
    ota_pkg_esp_init();
    /* 1.0.11 had 6524 bytes free and a 6144-byte hole, so an 8192 stack
     * cannot be created. 4096 fits that hole and the TCB. WireGuard is
     * initialized lazily on poll_task once app_main() returns and frees its
     * stack back to internal SRAM. */
    note_poll("HEAP");
    if (xTaskCreate(poll_task, "poll", CONFIG_BTGW_POLL_TASK_STACK, NULL, 4, NULL) == pdPASS)
        note_poll("POLL created");
    else
        note_poll("POLL absent");
    ESP_LOGI(TAG, "wifi mode %s, %d saved network(s)", cfg_mode(), cfg_net_count());
}
