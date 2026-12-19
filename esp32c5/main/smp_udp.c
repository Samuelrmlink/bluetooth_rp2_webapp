/*
 * MCUmgr over UDP port 1337 and BLE GATT SMP service. One frame in, one frame
 * out. The handler may write flash; this task is the only caller, so UDP and
 * BLE writes are strictly serialized and share identical slot-arming & reset.
 */
#include "ota/smp.h"
#include "ble_pex.h"

#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

bool img_mgmt_test_armed(void);
const esp_partition_t *img_mgmt_test_partition(void);
bool smp_reset_requested(void);

static const char *TAG = "smp";

static void check_reset(void) {
    if (!smp_reset_requested()) return;
    vTaskDelay(pdMS_TO_TICKS(150));
    if (img_mgmt_test_armed()) {
        const esp_partition_t *p = img_mgmt_test_partition();
        if (!p || esp_ota_set_boot_partition(p) != ESP_OK) {
            ESP_LOGE(TAG, "could not arm the other slot; staying up");
            return;
        }
        ESP_LOGI(TAG, "otadata set to slot %c",
                 p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 ? 'A' : 'B');
    }
    esp_restart();
}

static void smp_task(void *arg) {
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd >= 0) {
        struct sockaddr_in addr = {
            .sin_family = AF_INET,
            .sin_port = htons(1337),
            .sin_addr.s_addr = htonl(INADDR_ANY),
        };
        if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
            ESP_LOGE(TAG, "bind 1337 failed");
            close(fd);
            fd = -1;
        } else {
            ESP_LOGI(TAG, "listening on udp :1337 + BLE SMP");
        }
    } else {
        ESP_LOGW(TAG, "UDP socket failed; BLE SMP only");
    }
    uint8_t rx[SMP_BUF], tx[SMP_BUF];
    for (;;) {
        uint16_t bconn = 0, bhandle = 0;
        size_t bn = ble_pex_smp_take(rx, sizeof rx, &bconn, &bhandle);
        if (bn > 0) {
            size_t out = smp_process(rx, bn, tx, sizeof tx);
            if (out) ble_pex_smp_send_rsp(bconn, bhandle, tx, out);
            check_reset();
            continue;
        }
        if (fd >= 0) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(fd, &rfds);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 5000 };
            int r = select(fd + 1, &rfds, NULL, NULL, &tv);
            if (r > 0 && FD_ISSET(fd, &rfds)) {
                struct sockaddr_in from;
                socklen_t flen = sizeof from;
                int n = recvfrom(fd, rx, sizeof rx, 0, (struct sockaddr *)&from, &flen);
                if (n > 0) {
                    size_t out = smp_process(rx, (size_t)n, tx, sizeof tx);
                    if (out) sendto(fd, tx, out, 0, (struct sockaddr *)&from, flen);
                    check_reset();
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        smp_fs_tick((uint32_t)(esp_timer_get_time() / 1000));
    }
}

void smp_udp_start(void) {
    xTaskCreate(smp_task, "smp", CONFIG_BTGW_SMP_TASK_STACK, NULL, 5, NULL);
}
