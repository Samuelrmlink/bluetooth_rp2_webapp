/*
 * MCUmgr over UDP port 1337, BLE GATT SMP, JSON-RPC smp.call, and Serial SMP.
 * One frame in, one frame out. The handler may write flash; smp_task is the
 * SOLE caller of smp_process(), so all transports are strictly serialized and
 * share identical slot-arming & deferred reset.
 */
#include "smp_udp.h"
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
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

bool img_mgmt_test_armed(void);
const esp_partition_t *img_mgmt_test_partition(void);
bool smp_reset_requested(void);

static const char *TAG = "smp";

static SemaphoreHandle_t s_rpc_mu;
static SemaphoreHandle_t s_rpc_done;
static TaskHandle_t s_smp_task;
static portMUX_TYPE s_rpc_mux = portMUX_INITIALIZER_UNLOCKED;

static struct {
    bool pending;
    bool busy;
    bool cancelled;
    const uint8_t *req;
    size_t req_len;
    uint8_t *rsp;
    size_t rsp_cap;
    size_t rsp_len;
    int rc;
} s_rpc;

static void check_reset(void) {
    if (!smp_reset_requested()) return;
    vTaskDelay(pdMS_TO_TICKS(150));
    if (img_mgmt_test_armed()) {
        const esp_partition_t *p = img_mgmt_test_partition();
        if (!p || esp_ota_set_boot_partition(p) != ESP_OK) {
            ESP_LOGE(TAG, "arm slot failed");
            return;
        }
        ESP_LOGI(TAG, "otadata -> slot %c",
                 p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 ? 'A' : 'B');
    }
    esp_restart();
}

int smp_exec_sync(const uint8_t *req, size_t req_len,
                  uint8_t *rsp, size_t rsp_cap, size_t *rsp_len,
                  uint32_t timeout_ms) {
    if (!req || req_len < 8u || req_len > SMP_BUF || !rsp || rsp_cap < 8u || !rsp_len) return -1;
    if (!s_rpc_mu || !s_rpc_done) return -1;
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (timeout_ms && ticks == 0) ticks = 1;
    if (xSemaphoreTake(s_rpc_mu, ticks) != pdTRUE) return -2;

    taskENTER_CRITICAL(&s_rpc_mux);
    if (s_rpc.busy) {
        taskEXIT_CRITICAL(&s_rpc_mux);
        xSemaphoreGive(s_rpc_mu);
        return -2;
    }
    taskEXIT_CRITICAL(&s_rpc_mux);

    xSemaphoreTake(s_rpc_done, 0);

    taskENTER_CRITICAL(&s_rpc_mux);
    s_rpc.req = req;
    s_rpc.req_len = req_len;
    s_rpc.rsp = rsp;
    s_rpc.rsp_cap = rsp_cap;
    s_rpc.rsp_len = 0;
    s_rpc.rc = -1;
    s_rpc.cancelled = false;
    s_rpc.pending = true;
    taskEXIT_CRITICAL(&s_rpc_mux);

    if (s_smp_task) xTaskNotifyGive(s_smp_task);

    if (xSemaphoreTake(s_rpc_done, ticks) != pdTRUE) {
        taskENTER_CRITICAL(&s_rpc_mux);
        s_rpc.cancelled = true;
        s_rpc.pending = false;
        taskEXIT_CRITICAL(&s_rpc_mux);
        xSemaphoreGive(s_rpc_mu);
        return -2;
    }

    taskENTER_CRITICAL(&s_rpc_mux);
    int rc = s_rpc.rc;
    size_t n = s_rpc.rsp_len;
    taskEXIT_CRITICAL(&s_rpc_mux);
    xSemaphoreGive(s_rpc_mu);

    if (rc == 0) *rsp_len = n;
    return rc;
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
            ESP_LOGI(TAG, "udp :1337 + rpc/serial/ble");
        }
    }
    uint8_t rx[SMP_BUF], tx[SMP_BUF];
    for (;;) {
        size_t rlen = 0;
        taskENTER_CRITICAL(&s_rpc_mux);
        if (s_rpc.pending && !s_rpc.cancelled) {
            rlen = s_rpc.req_len;
            if (rlen > sizeof rx) rlen = sizeof rx;
            memcpy(rx, s_rpc.req, rlen);
            s_rpc.pending = false;
            s_rpc.busy = true;
        }
        taskEXIT_CRITICAL(&s_rpc_mux);
        if (rlen > 0) {
            size_t out = smp_process(rx, rlen, tx, sizeof tx);
            bool give = false;
            taskENTER_CRITICAL(&s_rpc_mux);
            if (!s_rpc.cancelled) {
                if (out > 0 && out <= s_rpc.rsp_cap) {
                    memcpy(s_rpc.rsp, tx, out);
                    s_rpc.rsp_len = out;
                    s_rpc.rc = 0;
                } else {
                    s_rpc.rsp_len = 0;
                    s_rpc.rc = -1;
                }
                give = true;
            }
            s_rpc.busy = false;
            taskEXIT_CRITICAL(&s_rpc_mux);
            if (give) xSemaphoreGive(s_rpc_done);
            check_reset();
            continue;
        }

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
            TickType_t w = pdMS_TO_TICKS(5);
            ulTaskNotifyTake(pdTRUE, w ? w : 1);
        }
        smp_fs_tick((uint32_t)(esp_timer_get_time() / 1000));
    }
}

void smp_udp_start(void) {
    if (!s_rpc_mu) s_rpc_mu = xSemaphoreCreateMutex();
    if (!s_rpc_done) s_rpc_done = xSemaphoreCreateBinary();
    xTaskCreate(smp_task, "smp", CONFIG_BTGW_SMP_TASK_STACK, NULL, 5, &s_smp_task);
}
