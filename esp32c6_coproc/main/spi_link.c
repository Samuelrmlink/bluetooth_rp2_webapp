#include "spi_link.h"
#include "esp_c6_proto.h"

#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_slave.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "spi_link";

typedef struct {
    uint8_t  channel;
    uint16_t len;
    uint8_t *data;
} spi_tx_item_t;

static QueueHandle_t       s_tx_hi_q = NULL;
static QueueHandle_t       s_tx_lo_q = NULL;
static spi_link_rx_cb_t    s_rx_cb = NULL;
static spi_link_flags_cb_t s_flags_cb = NULL;

static portMUX_TYPE        s_mux = portMUX_INITIALIZER_UNLOCKED;
static spi_link_stats_t    s_stats;
static uint16_t            s_tx_seq = 0;

static void IRAM_ATTR spi_post_setup_cb(spi_slave_transaction_t *trans)
{
    (void)trans;
    gpio_set_level((gpio_num_t)CONFIG_COPROC_BUSY_GPIO, 1);
}

static void IRAM_ATTR spi_post_trans_cb(spi_slave_transaction_t *trans)
{
    (void)trans;
    gpio_set_level((gpio_num_t)CONFIG_COPROC_BUSY_GPIO, 0);
}

static inline void irq_set_high(void)
{
    portENTER_CRITICAL(&s_mux);
    gpio_set_level((gpio_num_t)CONFIG_COPROC_IRQ_GPIO, 1);
    portEXIT_CRITICAL(&s_mux);
}

static uint32_t queued_tx_count(void)
{
    return (uint32_t)(uxQueueMessagesWaiting(s_tx_hi_q) + uxQueueMessagesWaiting(s_tx_lo_q));
}

static bool dequeue_tx_item(spi_tx_item_t *out)
{
    if (xQueueReceive(s_tx_hi_q, out, 0) == pdTRUE) {
        return true;
    }
    if (xQueueReceive(s_tx_lo_q, out, 0) == pdTRUE) {
        return true;
    }
    return false;
}

/* Reserve headroom in s_tx_hi_q so bursts of droppable BLE Advertising Reports
 * can never starve CTRL JSON or critical HCI events (Command Complete/Status,
 * Disconnection Complete, ACL). Losing a single Command Complete permanently
 * stalls BTstack's num_cmd_packets credit on the RP2350 host. */
#define SPI_TX_HI_RESERVE ((CONFIG_COPROC_TX_HI_QUEUE_LEN >= 16) ? 8u : (CONFIG_COPROC_TX_HI_QUEUE_LEN / 2u))

static esp_err_t spi_link_send_internal(uint8_t channel, const void *payload,
                                        uint16_t len, bool droppable)
{
    if (!s_tx_hi_q || !s_tx_lo_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (len > ESP_C6_MAX_PAYLOAD || (len > 0 && payload == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    QueueHandle_t q = (channel == ESP_C6_CH_CTRL || channel == ESP_C6_CH_BLE_HCI)
                          ? s_tx_hi_q
                          : s_tx_lo_q;

    if (droppable && q == s_tx_hi_q &&
        uxQueueSpacesAvailable(s_tx_hi_q) <= SPI_TX_HI_RESERVE) {
        portENTER_CRITICAL(&s_mux);
        s_stats.adv_drops++;
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_NO_MEM;
    }

    uint8_t *copy = NULL;
    if (len > 0) {
        copy = (uint8_t *)malloc(len);
        if (!copy) {
            portENTER_CRITICAL(&s_mux);
            if (droppable) {
                s_stats.adv_drops++;
            } else {
                s_stats.drops++;
            }
            portEXIT_CRITICAL(&s_mux);
            return ESP_ERR_NO_MEM;
        }
        memcpy(copy, payload, len);
    }

    spi_tx_item_t item = {
        .channel = channel,
        .len = len,
        .data = copy,
    };

    if (xQueueSend(q, &item, 0) != pdTRUE) {
        free(copy);
        portENTER_CRITICAL(&s_mux);
        if (droppable) {
            s_stats.adv_drops++;
        } else {
            s_stats.drops++;
        }
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_NO_MEM;
    }

    irq_set_high();
    return ESP_OK;
}

esp_err_t spi_link_send(uint8_t channel, const void *payload, uint16_t len)
{
    return spi_link_send_internal(channel, payload, len, false);
}

esp_err_t spi_link_send_droppable(uint8_t channel, const void *payload, uint16_t len)
{
    return spi_link_send_internal(channel, payload, len, true);
}

void spi_link_get_stats(spi_link_stats_t *out)
{
    if (!out) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    *out = s_stats;
    portEXIT_CRITICAL(&s_mux);
}

static void spi_link_task(void *arg)
{
    (void)arg;

    uint8_t *tx_buf = (uint8_t *)heap_caps_calloc(1, ESP_C6_SPI_FRAME_BYTES,
                                                  MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    uint8_t *rx_buf = (uint8_t *)heap_caps_calloc(1, ESP_C6_SPI_FRAME_BYTES,
                                                  MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!tx_buf || !rx_buf) {
        ESP_LOGE(TAG, "Failed to allocate 1600B SPI DMA buffers");
        free(tx_buf);
        free(rx_buf);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "SPI2 slave task active (frame=%uB MOSI=%d MISO=%d SCK=%d CS=%d BUSY=%d IRQ=%d)",
             (unsigned)ESP_C6_SPI_FRAME_BYTES,
             CONFIG_COPROC_SPI_MOSI_GPIO, CONFIG_COPROC_SPI_MISO_GPIO,
             CONFIG_COPROC_SPI_SCK_GPIO, CONFIG_COPROC_SPI_CS_GPIO,
             CONFIG_COPROC_BUSY_GPIO, CONFIG_COPROC_IRQ_GPIO);

    for (;;) {
        spi_tx_item_t item = {0};
        bool has_tx = false;

        for (;;) {
            if (dequeue_tx_item(&item)) {
                has_tx = true;
                break;
            }
            /* Atomically drop IRQ=0 only if both TX queues are still empty. */
            portENTER_CRITICAL(&s_mux);
            if (uxQueueMessagesWaiting(s_tx_hi_q) == 0 &&
                uxQueueMessagesWaiting(s_tx_lo_q) == 0) {
                gpio_set_level((gpio_num_t)CONFIG_COPROC_IRQ_GPIO, 0);
                portEXIT_CRITICAL(&s_mux);
                break;
            }
            portEXIT_CRITICAL(&s_mux);
            /* Producer enqueued concurrently — loop around and dequeue it. */
        }

        esp_c6_hdr_t *tx_hdr = (esp_c6_hdr_t *)tx_buf;
        uint8_t *tx_payload = tx_buf + sizeof(esp_c6_hdr_t);

        uint16_t status_flags = s_flags_cb ? s_flags_cb() : 0;

        tx_hdr->magic   = ESP_C6_PROTO_MAGIC;
        tx_hdr->version = ESP_C6_PROTO_VERSION;
        tx_hdr->seq     = s_tx_seq++;

        if (has_tx) {
            /* Keep IRQ HIGH while a real frame is armed in tx_buf. */
            irq_set_high();

            if (item.len > 0 && item.data != NULL) {
                memcpy(tx_payload, item.data, item.len);
            }
            free(item.data);

            uint32_t rem = queued_tx_count();
            tx_hdr->channel  = item.channel;
            tx_hdr->len      = item.len;
            tx_hdr->flags    = status_flags | (rem > 0 ? ESP_C6_FLAG_MORE : 0);
            tx_hdr->rx_avail = (uint16_t)(rem > 0xFFFFu ? 0xFFFFu : rem);
            tx_hdr->crc32    = (item.channel == ESP_C6_CH_CTRL && item.len > 0)
                                   ? esp_crc32_le(0, tx_payload, item.len)
                                   : 0;
        } else {
            tx_hdr->channel  = ESP_C6_CH_NOP;
            tx_hdr->len      = 0;
            tx_hdr->flags    = status_flags;
            tx_hdr->rx_avail = 0;
            tx_hdr->crc32    = 0;
        }

        spi_slave_transaction_t trans = {
            .length    = ESP_C6_SPI_FRAME_BYTES * 8u,
            .tx_buffer = tx_buf,
            .rx_buffer = rx_buf,
        };

        esp_err_t err = spi_slave_transmit(SPI2_HOST, &trans, portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "spi_slave_transmit error: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        if (has_tx) {
            portENTER_CRITICAL(&s_mux);
            s_stats.tx_frames++;
            portEXIT_CRITICAL(&s_mux);
        }

        if (trans.trans_len < sizeof(esp_c6_hdr_t) * 8u) {
            continue;
        }

        const esp_c6_hdr_t *rx_hdr = (const esp_c6_hdr_t *)rx_buf;
        if (rx_hdr->magic == 0x0000u || rx_hdr->magic == 0xFFFFu) {
            /* Idle clock / uninitialized master buffer. */
            continue;
        }
        if (rx_hdr->magic != ESP_C6_PROTO_MAGIC ||
            rx_hdr->version != ESP_C6_PROTO_VERSION ||
            rx_hdr->len > ESP_C6_MAX_PAYLOAD) {
            portENTER_CRITICAL(&s_mux);
            s_stats.bad_magic++;
            portEXIT_CRITICAL(&s_mux);
            continue;
        }

        if (rx_hdr->channel == ESP_C6_CH_NOP) {
            continue;
        }

        const uint8_t *rx_payload = rx_buf + sizeof(esp_c6_hdr_t);
        if (rx_hdr->crc32 != 0u) {
            uint32_t calc = esp_crc32_le(0, rx_payload, rx_hdr->len);
            if (calc != rx_hdr->crc32) {
                portENTER_CRITICAL(&s_mux);
                s_stats.crc_err++;
                portEXIT_CRITICAL(&s_mux);
                continue;
            }
        }

        portENTER_CRITICAL(&s_mux);
        s_stats.rx_frames++;
        portEXIT_CRITICAL(&s_mux);

        if (s_rx_cb) {
            s_rx_cb(rx_hdr->channel, rx_payload, rx_hdr->len);
        }
    }
}

esp_err_t spi_link_init(spi_link_rx_cb_t rx_cb, spi_link_flags_cb_t flags_cb)
{
    s_rx_cb    = rx_cb;
    s_flags_cb = flags_cb;
    memset(&s_stats, 0, sizeof(s_stats));
    s_tx_seq = 0;

    s_tx_hi_q = xQueueCreate(CONFIG_COPROC_TX_HI_QUEUE_LEN, sizeof(spi_tx_item_t));
    s_tx_lo_q = xQueueCreate(CONFIG_COPROC_TX_LO_QUEUE_LEN, sizeof(spi_tx_item_t));
    if (!s_tx_hi_q || !s_tx_lo_q) {
        return ESP_ERR_NO_MEM;
    }

    /* Configure BUSY and IRQ handshake outputs (initially LOW). */
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_COPROC_BUSY_GPIO) |
                        (1ULL << CONFIG_COPROC_IRQ_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io_cfg);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level((gpio_num_t)CONFIG_COPROC_BUSY_GPIO, 0);
    gpio_set_level((gpio_num_t)CONFIG_COPROC_IRQ_GPIO, 0);

    /* Ensure clean idle state on SPI CS and SCK lines. */
    gpio_set_pull_mode((gpio_num_t)CONFIG_COPROC_SPI_CS_GPIO, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode((gpio_num_t)CONFIG_COPROC_SPI_SCK_GPIO, GPIO_PULLDOWN_ONLY);
    gpio_set_pull_mode((gpio_num_t)CONFIG_COPROC_SPI_MOSI_GPIO, GPIO_PULLDOWN_ONLY);

    spi_bus_config_t bus_cfg = {
        .mosi_io_num     = CONFIG_COPROC_SPI_MOSI_GPIO,
        .miso_io_num     = CONFIG_COPROC_SPI_MISO_GPIO,
        .sclk_io_num     = CONFIG_COPROC_SPI_SCK_GPIO,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = ESP_C6_SPI_FRAME_BYTES,
    };

    spi_slave_interface_config_t slv_cfg = {
        .spics_io_num  = CONFIG_COPROC_SPI_CS_GPIO,
        .flags         = 0,
        .queue_size    = 1,
        .mode          = CONFIG_COPROC_SPI_MODE,
        .post_setup_cb = spi_post_setup_cb,
        .post_trans_cb = spi_post_trans_cb,
    };

    err = spi_slave_initialize(SPI2_HOST, &bus_cfg, &slv_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_slave_initialize failed: %s", esp_err_to_name(err));
        return err;
    }

    BaseType_t ok = xTaskCreate(spi_link_task, "spi_link", 4096, NULL, 10, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}
