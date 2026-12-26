#include "ble_hci_bridge.h"
#include "spi_link.h"
#include "esp_c6_proto.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "esp_mac.h"

static const char *TAG = "ble_hci";

/* Espressif ESP32-C6 BLE LL runtime public BD_ADDR setter (takes 6B LE). */
extern int r_esp_ble_ll_set_public_addr(const uint8_t *addr);

#define BLE_HCI_TX_QUEUE_DEPTH 24
#define BLE_HCI_TX_CMD_RESERVE 4

typedef struct {
    uint16_t len;
    uint8_t *data;
} hci_tx_pkt_t;

static QueueHandle_t     s_hci_tx_q = NULL;
static SemaphoreHandle_t s_tx_avail_sem = NULL;
static SemaphoreHandle_t s_ctrl_lock = NULL;
static volatile bool     s_ble_up = false;
static uint8_t           s_public_mac[6] = {0};
static bool              s_have_custom_mac = false;

static void handle_write_bd_addr_locked(const uint8_t le_in[6])
{
    uint8_t le[6];
    bool all_zero = true;
    for (int i = 0; i < 6; i++) {
        if (le_in[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        uint8_t factory_be[6] = {0};
        (void)esp_read_mac(factory_be, ESP_MAC_BT);
        memcpy(s_public_mac, factory_be, 6);
        for (int i = 0; i < 6; i++) {
            le[i] = factory_be[5 - i];
        }
        s_have_custom_mac = false;
    } else {
        memcpy(le, le_in, 6);
        for (int i = 0; i < 6; i++) {
            s_public_mac[i] = le[5 - i];
        }
        s_have_custom_mac = true;
    }

    int rc = r_esp_ble_ll_set_public_addr(le);
    ESP_LOGI(TAG, "Public BD_ADDR %s to " MACSTR " (rc=%d)",
             all_zero ? "restored" : "set", MAC2STR(s_public_mac), rc);

    /* Synthesize standard HCI Command Complete for 0xFC01 (Write BD_ADDR). */
    uint8_t cc[7] = {
        0x04u, 0x0Eu, 0x04u, 0x01u,
        0x01u, 0xFCu, (rc == 0) ? 0x00u : 0x1Fu
    };
    (void)spi_link_send(ESP_C6_CH_BLE_HCI, cc, sizeof(cc));
}

static void vhci_notify_send_available(void)
{
    if (!s_tx_avail_sem) {
        return;
    }
    if (xPortInIsrContext()) {
        BaseType_t hp = pdFALSE;
        xSemaphoreGiveFromISR(s_tx_avail_sem, &hp);
        if (hp == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    } else {
        xSemaphoreGive(s_tx_avail_sem);
    }
}

static bool is_droppable_hci_rx(const uint8_t *data, uint16_t len)
{
    /* H4 Event (0x04), LE Meta Event (0x3E), subevent 0x02 (LE Advertising Report)
     * or 0x0D (LE Extended Advertising Report). Safe to shed under SPI queue load
     * so critical Command Complete / Command Status / Disconnection / ACL frames
     * are never lost. */
    if (len >= 4u && data[0] == 0x04u && data[1] == 0x3Eu) {
        uint8_t sub = data[3];
        if (sub == 0x02u || sub == 0x0Du) {
            return true;
        }
    }
    return false;
}

static int vhci_notify_host_recv(uint8_t *data, uint16_t len)
{
    if (data == NULL || len == 0 || len > ESP_C6_MAX_PAYLOAD) {
        return 0;
    }
    if (is_droppable_hci_rx(data, len)) {
        (void)spi_link_send_droppable(ESP_C6_CH_BLE_HCI, data, len);
    } else if (spi_link_send(ESP_C6_CH_BLE_HCI, data, len) != ESP_OK) {
        ESP_LOGW(TAG, "Dropped critical BLE HCI RX pkt (type=0x%02x evt=0x%02x len=%u)",
                 data[0], len > 1u ? data[1] : 0u, (unsigned)len);
    }
    return 0;
}

static const esp_vhci_host_callback_t s_vhci_cb = {
    .notify_host_send_available = vhci_notify_send_available,
    .notify_host_recv           = vhci_notify_host_recv,
};

static void ble_hci_tx_task(void *arg)
{
    (void)arg;
    hci_tx_pkt_t pkt;

    for (;;) {
        if (xQueueReceive(s_hci_tx_q, &pkt, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (!pkt.data || pkt.len == 0) {
            free(pkt.data);
            continue;
        }

        xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
        if (s_ble_up) {
            /* Intercept vendor Write BD_ADDR (0xFC01, 6B LE) so the RP2350
             * BTstack host can set/restore the C6 public BLE address with
             * strict HCI command ordering (identical opcode to CYW43439). */
            if (pkt.len == 10u &&
                pkt.data[0] == 0x01u &&
                pkt.data[1] == 0x01u &&
                pkt.data[2] == 0xFCu &&
                pkt.data[3] == 0x06u) {
                handle_write_bd_addr_locked(&pkt.data[4]);
                xSemaphoreGive(s_ctrl_lock);
                free(pkt.data);
                continue;
            }
            int retries = 0;
            while (s_ble_up && !esp_vhci_host_check_send_available()) {
                xSemaphoreGive(s_ctrl_lock);
                (void)xSemaphoreTake(s_tx_avail_sem, pdMS_TO_TICKS(20));
                xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
                if (++retries > 100) {
                    ESP_LOGW(TAG, "VHCI send timeout, dropping HCI packet (len=%u)", (unsigned)pkt.len);
                    break;
                }
            }
            if (s_ble_up && esp_vhci_host_check_send_available()) {
                esp_vhci_host_send_packet(pkt.data, pkt.len);
            }
        }
        xSemaphoreGive(s_ctrl_lock);

        free(pkt.data);
    }
}

static esp_err_t ble_controller_start_locked(void)
{
    esp_err_t err = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_bt_controller_enable failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_vhci_host_register_callback(&s_vhci_cb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_vhci_host_register_callback failed: %s", esp_err_to_name(err));
        (void)esp_bt_controller_disable();
        return err;
    }

    s_ble_up = true;
    xSemaphoreGive(s_tx_avail_sem);
    return ESP_OK;
}

esp_err_t ble_hci_bridge_init(void)
{
    s_hci_tx_q     = xQueueCreate(BLE_HCI_TX_QUEUE_DEPTH, sizeof(hci_tx_pkt_t));
    s_tx_avail_sem = xSemaphoreCreateBinary();
    s_ctrl_lock    = xSemaphoreCreateMutex();
    if (!s_hci_tx_q || !s_tx_avail_sem || !s_ctrl_lock) {
        return ESP_ERR_NO_MEM;
    }

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_bt_controller_init(&bt_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_bt_controller_init failed: %s", esp_err_to_name(err));
        return err;
    }

    xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
    err = ble_controller_start_locked();
    xSemaphoreGive(s_ctrl_lock);
    if (err != ESP_OK) {
        return err;
    }

    BaseType_t ok = xTaskCreate(ble_hci_tx_task, "ble_hci_tx", 3072, NULL, 9, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    uint8_t mac[6] = {0};
    ble_hci_bridge_get_mac(mac);
    ESP_LOGI(TAG, "BLE 5.3 controller VHCI bridge ready (MAC=" MACSTR ")", MAC2STR(mac));
    return ESP_OK;
}

esp_err_t ble_hci_bridge_rx_from_spi(const uint8_t *data, uint16_t len)
{
    if (!s_ble_up || !s_hci_tx_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!data || len == 0 || len > ESP_C6_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Accept standard H4 host-to-controller types: CMD (0x01), ACL (0x02), ISO (0x05). */
    if (data[0] != 0x01u && data[0] != 0x02u && data[0] != 0x05u) {
        ESP_LOGW(TAG, "Ignoring unexpected H4 packet type 0x%02x (len=%u)", data[0], (unsigned)len);
        return ESP_ERR_INVALID_ARG;
    }

    /* Reserve BLE_HCI_TX_CMD_RESERVE slots exclusively for H4 CMD (0x01) so
     * ACL TX bursts can never cause an HCI command to be dropped. */
    if (data[0] != 0x01u &&
        uxQueueSpacesAvailable(s_hci_tx_q) <= BLE_HCI_TX_CMD_RESERVE) {
        ESP_LOGW(TAG, "BLE HCI TX queue low (cmd reserve), dropping type=0x%02x", data[0]);
        return ESP_ERR_NO_MEM;
    }

    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, data, len);

    hci_tx_pkt_t pkt = {
        .len  = len,
        .data = copy,
    };
    if (xQueueSend(s_hci_tx_q, &pkt, 0) != pdTRUE) {
        free(copy);
        ESP_LOGW(TAG, "BLE HCI TX queue full, dropping packet");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ble_hci_bridge_reset(void)
{
    if (!s_ctrl_lock) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
    s_ble_up = false;

    /* Flush any queued host-to-controller HCI packets. */
    hci_tx_pkt_t pkt;
    while (xQueueReceive(s_hci_tx_q, &pkt, 0) == pdTRUE) {
        free(pkt.data);
    }

    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        esp_err_t derr = esp_bt_controller_disable();
        if (derr != ESP_OK) {
            ESP_LOGW(TAG, "esp_bt_controller_disable returned: %s", esp_err_to_name(derr));
        }
    }

    s_have_custom_mac = false;
    (void)esp_read_mac(s_public_mac, ESP_MAC_BT);
    esp_err_t err = ble_controller_start_locked();
    if (err == ESP_OK) {
        uint8_t le[6];
        for (int i = 0; i < 6; i++) {
            le[i] = s_public_mac[5 - i];
        }
        (void)r_esp_ble_ll_set_public_addr(le);
    }
    xSemaphoreGive(s_ctrl_lock);
    return err;
}

bool ble_hci_bridge_is_up(void)
{
    return s_ble_up;
}

void ble_hci_bridge_get_mac(uint8_t mac[6])
{
    memset(mac, 0, 6);
    if (s_have_custom_mac) {
        memcpy(mac, s_public_mac, 6);
        return;
    }
    (void)esp_read_mac(mac, ESP_MAC_BT);
}
