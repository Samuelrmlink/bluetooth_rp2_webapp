#include "wifi_l2.h"
#include "spi_link.h"
#include "esp_c6_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"

static const char *TAG = "wifi_l2";

#define SCAN_MAX_RECORDS 16

static SemaphoreHandle_t s_lock = NULL;
static volatile bool     s_sta_up = false;
static volatile bool     s_ap_up = false;
static bool              s_scanning = false;

static char              s_sta_ssid[33];
static char              s_ap_ssid[33];
static uint8_t           s_ap_chan = 6;

void wifi_l2_json_append_escaped(char *dst, size_t cap, size_t *pos, const char *s)
{
    if (!dst || !pos || *pos >= cap || !s) {
        return;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (*pos + 2 >= cap) {
                break;
            }
            dst[(*pos)++] = '\\';
            dst[(*pos)++] = (char)c;
        } else if (c < 0x20u) {
            if (*pos + 6 >= cap) {
                break;
            }
            int n = snprintf(dst + *pos, cap - *pos, "\\u%04x", (unsigned)c);
            if (n > 0) {
                *pos += (size_t)n;
            }
        } else {
            if (*pos + 1 >= cap) {
                break;
            }
            dst[(*pos)++] = (char)c;
        }
    }
    if (*pos < cap) {
        dst[*pos] = '\0';
    }
}

static void json_append_raw(char *dst, size_t cap, size_t *pos, const char *s)
{
    if (!dst || !pos || *pos >= cap || !s) {
        return;
    }
    while (*s && *pos + 1 < cap) {
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = '\0';
}

static esp_err_t wifi_sta_rx_cb(void *buffer, uint16_t len, void *eb)
{
    if (buffer != NULL && len > 0 && len <= ESP_C6_MAX_PAYLOAD) {
        (void)spi_link_send(ESP_C6_CH_WIFI_STA, buffer, len);
    }
    if (eb != NULL) {
        esp_wifi_internal_free_rx_buffer(eb);
    }
    return ESP_OK;
}

static esp_err_t wifi_ap_rx_cb(void *buffer, uint16_t len, void *eb)
{
    if (buffer != NULL && len > 0 && len <= ESP_C6_MAX_PAYLOAD) {
        (void)spi_link_send(ESP_C6_CH_WIFI_AP, buffer, len);
    }
    if (eb != NULL) {
        esp_wifi_internal_free_rx_buffer(eb);
    }
    return ESP_OK;
}

static void emit_sta_event(bool up, const char *ssid, const uint8_t bssid[6],
                           int rssi, int chan, int reason)
{
    char buf[256];
    size_t pos = 0;

    json_append_raw(buf, sizeof(buf), &pos, "{\"evt\":\"wifi.sta\",\"up\":");
    json_append_raw(buf, sizeof(buf), &pos, up ? "true" : "false");
    json_append_raw(buf, sizeof(buf), &pos, ",\"ssid\":\"");
    wifi_l2_json_append_escaped(buf, sizeof(buf), &pos, ssid ? ssid : "");
    json_append_raw(buf, sizeof(buf), &pos, "\"");

    if (up && bssid != NULL) {
        int n = snprintf(buf + pos, sizeof(buf) - pos,
                         ",\"bssid\":\"" MACSTR "\",\"chan\":%d",
                         MAC2STR(bssid), chan);
        if (n > 0 && pos + (size_t)n < sizeof(buf)) {
            pos += (size_t)n;
        }
    }

    int n = snprintf(buf + pos, sizeof(buf) - pos,
                     ",\"rssi\":%d,\"reason\":%d}", rssi, reason);
    if (n > 0 && pos + (size_t)n < sizeof(buf)) {
        pos += (size_t)n;
    }

    (void)spi_link_send(ESP_C6_CH_CTRL, buf, (uint16_t)pos);
}

static void emit_ap_event(bool up, const char *ssid, uint8_t chan)
{
    char buf[160];
    size_t pos = 0;

    json_append_raw(buf, sizeof(buf), &pos, "{\"evt\":\"wifi.ap\",\"up\":");
    json_append_raw(buf, sizeof(buf), &pos, up ? "true" : "false");
    if (up) {
        json_append_raw(buf, sizeof(buf), &pos, ",\"ssid\":\"");
        wifi_l2_json_append_escaped(buf, sizeof(buf), &pos, ssid ? ssid : "");
        int n = snprintf(buf + pos, sizeof(buf) - pos, "\",\"chan\":%u", (unsigned)chan);
        if (n > 0 && pos + (size_t)n < sizeof(buf)) {
            pos += (size_t)n;
        }
    }
    json_append_raw(buf, sizeof(buf), &pos, "}");
    (void)spi_link_send(ESP_C6_CH_CTRL, buf, (uint16_t)pos);
}

static void handle_scan_done(void)
{
    uint16_t ap_num = 0;
    if (esp_wifi_scan_get_ap_num(&ap_num) != ESP_OK) {
        ap_num = 0;
    }

    uint16_t fetch = ap_num > SCAN_MAX_RECORDS ? SCAN_MAX_RECORDS : ap_num;
    wifi_ap_record_t *recs = NULL;
    if (fetch > 0) {
        recs = (wifi_ap_record_t *)calloc(fetch, sizeof(wifi_ap_record_t));
        if (!recs) {
            esp_wifi_clear_ap_list();
            fetch = 0;
        } else if (esp_wifi_scan_get_ap_records(&fetch, recs) != ESP_OK) {
            fetch = 0;
        }
    } else {
        esp_wifi_clear_ap_list();
    }

    char *out = (char *)malloc(ESP_C6_MAX_PAYLOAD + 1);
    if (!out) {
        free(recs);
        return;
    }

    size_t pos = 0;
    const size_t max_len = ESP_C6_MAX_PAYLOAD;
    json_append_raw(out, max_len + 1, &pos, "{\"evt\":\"wifi.scan_done\",\"aps\":[");

    char entry[192];
    for (uint16_t i = 0; i < fetch; i++) {
        char ssid_str[33];
        memcpy(ssid_str, recs[i].ssid, 32);
        ssid_str[32] = '\0';

        size_t epos = 0;
        json_append_raw(entry, sizeof(entry), &epos, i > 0 ? ",{\"ssid\":\"" : "{\"ssid\":\"");
        wifi_l2_json_append_escaped(entry, sizeof(entry), &epos, ssid_str);
        int n = snprintf(entry + epos, sizeof(entry) - epos,
                         "\",\"bssid\":\"" MACSTR "\",\"rssi\":%d,\"chan\":%u,\"auth\":%d}",
                         MAC2STR(recs[i].bssid),
                         (int)recs[i].rssi,
                         (unsigned)recs[i].primary,
                         (int)recs[i].authmode);
        if (n <= 0 || epos + (size_t)n >= sizeof(entry)) {
            continue;
        }
        epos += (size_t)n;

        /* Reserve 2 bytes for closing "]}" */
        if (pos + epos + 2u > max_len) {
            break;
        }
        memcpy(out + pos, entry, epos);
        pos += epos;
    }

    json_append_raw(out, max_len + 1, &pos, "]}");
    (void)spi_link_send(ESP_C6_CH_CTRL, out, (uint16_t)pos);

    free(out);
    free(recs);
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;

    switch (event_id) {
    case WIFI_EVENT_STA_START:
        ESP_LOGI(TAG, "Wi-Fi STA started");
        break;

    case WIFI_EVENT_STA_CONNECTED: {
        const wifi_event_sta_connected_t *ev = (const wifi_event_sta_connected_t *)event_data;
        esp_err_t rerr = esp_wifi_internal_reg_rxcb(WIFI_IF_STA, wifi_sta_rx_cb);
        if (rerr != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register STA RX callback: %s", esp_err_to_name(rerr));
        }

        char ssid_str[33] = {0};
        if (ev && ev->ssid_len > 0) {
            size_t n = ev->ssid_len > 32 ? 32 : ev->ssid_len;
            memcpy(ssid_str, ev->ssid, n);
            ssid_str[n] = '\0';
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        strncpy(s_sta_ssid, ssid_str, sizeof(s_sta_ssid) - 1);
        s_sta_ssid[sizeof(s_sta_ssid) - 1] = '\0';
        s_sta_up = true;
        xSemaphoreGive(s_lock);

        wifi_ap_record_t ap_info;
        int rssi = 0;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            rssi = ap_info.rssi;
        }

        ESP_LOGI(TAG, "STA connected to '%s' (ch=%u rssi=%d)",
                 ssid_str, ev ? (unsigned)ev->channel : 0u, rssi);
        emit_sta_event(true, ssid_str, ev ? ev->bssid : NULL,
                       rssi, ev ? (int)ev->channel : 0, 0);
        break;
    }

    case WIFI_EVENT_STA_DISCONNECTED: {
        const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)event_data;
        (void)esp_wifi_internal_reg_rxcb(WIFI_IF_STA, NULL);

        char ssid_str[33] = {0};
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_sta_up = false;
        if (ev && ev->ssid_len > 0) {
            size_t n = ev->ssid_len > 32 ? 32 : ev->ssid_len;
            memcpy(ssid_str, ev->ssid, n);
            ssid_str[n] = '\0';
        } else {
            strncpy(ssid_str, s_sta_ssid, sizeof(ssid_str) - 1);
        }
        xSemaphoreGive(s_lock);

        int reason = ev ? (int)ev->reason : 0;
        ESP_LOGI(TAG, "STA disconnected from '%s' (reason=%d)", ssid_str, reason);
        emit_sta_event(false, ssid_str, NULL, 0, 0, reason);
        break;
    }

    case WIFI_EVENT_AP_START: {
        esp_err_t rerr = esp_wifi_internal_reg_rxcb(WIFI_IF_AP, wifi_ap_rx_cb);
        if (rerr != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register AP RX callback: %s", esp_err_to_name(rerr));
        }

        char ssid_copy[33];
        uint8_t chan_copy;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ap_up = true;
        memcpy(ssid_copy, s_ap_ssid, sizeof(ssid_copy));
        chan_copy = s_ap_chan;
        xSemaphoreGive(s_lock);

        ESP_LOGI(TAG, "SoftAP started (ssid='%s' ch=%u)", ssid_copy, (unsigned)chan_copy);
        emit_ap_event(true, ssid_copy, chan_copy);
        break;
    }

    case WIFI_EVENT_AP_STOP:
        (void)esp_wifi_internal_reg_rxcb(WIFI_IF_AP, NULL);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ap_up = false;
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "SoftAP stopped");
        emit_ap_event(false, NULL, 0);
        break;

    case WIFI_EVENT_SCAN_DONE:
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_scanning = false;
        xSemaphoreGive(s_lock);
        handle_scan_done();
        break;

    default:
        break;
    }
}

esp_err_t wifi_l2_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Stateless co-processor: never persist Wi-Fi credentials in C6 NVS. */
    (void)esp_wifi_set_storage(WIFI_STORAGE_RAM);

    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_event_handler_register failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Software Wi-Fi + BLE coexistence requires modem sleep >= MIN_MODEM. */
    (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);

    uint8_t sta_mac[6] = {0}, ap_mac[6] = {0};
    wifi_l2_get_macs(sta_mac, ap_mac);
    ESP_LOGI(TAG, "Wi-Fi 6 L2 bridge ready (STA=" MACSTR " AP=" MACSTR ")",
             MAC2STR(sta_mac), MAC2STR(ap_mac));
    return ESP_OK;
}

esp_err_t wifi_l2_tx_sta(const uint8_t *frame, uint16_t len)
{
    if (!s_sta_up || !frame || len == 0 || len > ESP_C6_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_STATE;
    }
    return (esp_err_t)esp_wifi_internal_tx(WIFI_IF_STA, (void *)frame, len);
}

esp_err_t wifi_l2_tx_ap(const uint8_t *frame, uint16_t len)
{
    if (!s_ap_up || !frame || len == 0 || len > ESP_C6_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_STATE;
    }
    return (esp_err_t)esp_wifi_internal_tx(WIFI_IF_AP, (void *)frame, len);
}

esp_err_t wifi_l2_scan_start(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_scanning) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_scanning = true;
    xSemaphoreGive(s_lock);

    wifi_scan_config_t scan_cfg = {
        .ssid        = NULL,
        .bssid       = NULL,
        .channel     = 0,
        .show_hidden = false,
        .scan_type   = WIFI_SCAN_TYPE_ACTIVE,
    };

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, false);
    if (err != ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_scanning = false;
        xSemaphoreGive(s_lock);
    }
    return err;
}

esp_err_t wifi_l2_sta_join(const char *ssid, const char *pass, const uint8_t *bssid)
{
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    size_t ssid_len = strlen(ssid);
    size_t pass_len = pass ? strlen(pass) : 0;
    if (ssid_len > 32 || pass_len > 64) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Disconnect cleanly first if already associated or connecting. */
    (void)esp_wifi_disconnect();

    wifi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.sta.ssid, ssid, ssid_len);
    if (pass_len > 0) {
        memcpy(cfg.sta.password, pass, pass_len);
        cfg.sta.threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    } else {
        cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    cfg.sta.pmf_cfg.capable  = true;
    cfg.sta.pmf_cfg.required = false;

    if (bssid != NULL) {
        memcpy(cfg.sta.bssid, bssid, 6);
        cfg.sta.bssid_set = true;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_sta_ssid, ssid, ssid_len);
    s_sta_ssid[ssid_len] = '\0';
    xSemaphoreGive(s_lock);

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    return esp_wifi_connect();
}

esp_err_t wifi_l2_sta_disconnect(void)
{
    return esp_wifi_disconnect();
}

esp_err_t wifi_l2_ap_start(const char *ssid, const char *pass, uint8_t channel)
{
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    size_t ssid_len = strlen(ssid);
    size_t pass_len = pass ? strlen(pass) : 0;
    if (ssid_len > 32 || pass_len > 64 || (pass_len > 0 && pass_len < 8)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (channel < 1 || channel > 13) {
        channel = 6;
    }

    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    memcpy(ap_cfg.ap.ssid, ssid, ssid_len);
    ap_cfg.ap.ssid_len       = (uint8_t)ssid_len;
    ap_cfg.ap.channel        = channel;
    ap_cfg.ap.max_connection = 4;
    if (pass_len >= 8) {
        memcpy(ap_cfg.ap.password, pass, pass_len);
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }
    ap_cfg.ap.pmf_cfg.capable  = true;
    ap_cfg.ap.pmf_cfg.required = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_ap_ssid, ssid, ssid_len);
    s_ap_ssid[ssid_len] = '\0';
    s_ap_chan = channel;
    xSemaphoreGive(s_lock);

    wifi_mode_t cur_mode = WIFI_MODE_STA;
    (void)esp_wifi_get_mode(&cur_mode);

    esp_err_t err = ESP_OK;
    if (cur_mode != WIFI_MODE_APSTA) {
        err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (err != ESP_OK) {
            return err;
        }
    }

    err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (err != ESP_OK) {
        return err;
    }

    /* If already in APSTA mode, WIFI_EVENT_AP_START won't re-fire; ensure RXCB is bound. */
    if (cur_mode == WIFI_MODE_APSTA) {
        (void)esp_wifi_internal_reg_rxcb(WIFI_IF_AP, wifi_ap_rx_cb);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ap_up = true;
        xSemaphoreGive(s_lock);
        emit_ap_event(true, s_ap_ssid, channel);
    }

    return ESP_OK;
}

esp_err_t wifi_l2_ap_stop(void)
{
    (void)esp_wifi_internal_reg_rxcb(WIFI_IF_AP, NULL);
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ap_up = false;
        xSemaphoreGive(s_lock);
    }
    return err;
}

void wifi_l2_get_status(wifi_l2_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->sta_up  = s_sta_up;
    out->ap_up   = s_ap_up;
    out->ap_chan = s_ap_chan;
    memcpy(out->sta_ssid, s_sta_ssid, sizeof(out->sta_ssid));
    memcpy(out->ap_ssid, s_ap_ssid, sizeof(out->ap_ssid));
    xSemaphoreGive(s_lock);

    if (out->sta_up) {
        wifi_ap_record_t rec;
        if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
            out->sta_rssi = rec.rssi;
            out->sta_chan = rec.primary;
            memcpy(out->sta_bssid, rec.bssid, 6);
            memcpy(out->sta_ssid, rec.ssid, 32);
            out->sta_ssid[32] = '\0';
        }
    }

    if (out->ap_up) {
        wifi_sta_list_t stas;
        if (esp_wifi_ap_get_sta_list(&stas) == ESP_OK) {
            out->ap_clients = (uint8_t)stas.num;
        }
    }
}

bool wifi_l2_sta_is_up(void)
{
    return s_sta_up;
}

bool wifi_l2_ap_is_up(void)
{
    return s_ap_up;
}

void wifi_l2_get_macs(uint8_t sta_mac[6], uint8_t ap_mac[6])
{
    if (sta_mac) {
        memset(sta_mac, 0, 6);
        (void)esp_read_mac(sta_mac, ESP_MAC_WIFI_STA);
    }
    if (ap_mac) {
        memset(ap_mac, 0, 6);
        (void)esp_read_mac(ap_mac, ESP_MAC_WIFI_SOFTAP);
    }
}
