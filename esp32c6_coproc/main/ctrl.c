#include "ctrl.h"
#include "spi_link.h"
#include "wifi_l2.h"
#include "ble_hci_bridge.h"
#include "esp_c6_proto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"

static const char *TAG = "ctrl";

#define CTRL_RX_QUEUE_DEPTH 8

typedef struct {
    uint16_t len;
    char    *json;
} ctrl_msg_t;

static QueueHandle_t s_ctrl_q = NULL;

/* ---------- Minimal zero-dependency flat JSON field extractors ---------- */

static const char *json_find_value(const char *json, size_t len, const char *key)
{
    size_t key_len = strlen(key);
    size_t i = 0;

    while (i < len) {
        if (json[i] != '"') {
            i++;
            continue;
        }
        size_t start = ++i;
        while (i < len && json[i] != '"') {
            if (json[i] == '\\' && i + 1 < len) {
                i += 2;
            } else {
                i++;
            }
        }
        size_t slen = i - start;
        if (i < len && json[i] == '"') {
            i++;
        }

        size_t j = i;
        while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) {
            j++;
        }
        if (j < len && json[j] == ':') {
            j++;
            while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) {
                j++;
            }
            if (slen == key_len && memcmp(json + start, key, key_len) == 0) {
                return json + j;
            }
            i = j;
        }
    }
    return NULL;
}

static bool json_get_str(const char *json, size_t len, const char *key,
                         char *out, size_t out_cap)
{
    if (!out || out_cap == 0) {
        return false;
    }
    out[0] = '\0';

    const char *v = json_find_value(json, len, key);
    const char *end = json + len;
    if (!v || v >= end || *v != '"') {
        return false;
    }
    v++;

    size_t pos = 0;
    while (v < end && *v != '"') {
        char c = *v++;
        if (c == '\\' && v < end) {
            char esc = *v++;
            switch (esc) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            default:   c = esc;  break;
            }
        }
        if (pos + 1 < out_cap) {
            out[pos++] = c;
        }
    }
    out[pos] = '\0';
    return true;
}

static bool json_get_int(const char *json, size_t len, const char *key, int *out)
{
    const char *v = json_find_value(json, len, key);
    const char *end = json + len;
    if (!v || v >= end) {
        return false;
    }

    int sign = 1;
    if (*v == '-') {
        sign = -1;
        v++;
    }
    if (v >= end || !isdigit((unsigned char)*v)) {
        return false;
    }
    int val = 0;
    while (v < end && isdigit((unsigned char)*v)) {
        val = val * 10 + (*v - '0');
        v++;
    }
    *out = val * sign;
    return true;
}

static bool parse_mac(const char *s, uint8_t mac[6])
{
    if (!s || strlen(s) != 17) {
        return false;
    }
    unsigned int b[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)b[i];
    }
    return true;
}

static void send_json(const char *s)
{
    if (!s) {
        return;
    }
    size_t n = strlen(s);
    if (n > ESP_C6_MAX_PAYLOAD) {
        n = ESP_C6_MAX_PAYLOAD;
    }
    (void)spi_link_send(ESP_C6_CH_CTRL, s, (uint16_t)n);
}

static void send_simple_reply(const char *op, esp_err_t err)
{
    char buf[160];
    if (err == ESP_OK) {
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"op\":\"%s\"}", op);
    } else {
        snprintf(buf, sizeof(buf), "{\"ok\":false,\"op\":\"%s\",\"err\":\"%s\"}",
                 op, esp_err_to_name(err));
    }
    send_json(buf);
}

static void handle_hello_or_ping(const char *op)
{
    uint8_t sta_mac[6] = {0}, ap_mac[6] = {0}, bt_mac[6] = {0};
    wifi_l2_get_macs(sta_mac, ap_mac);
    ble_hci_bridge_get_mac(bt_mac);

    spi_link_stats_t st;
    spi_link_get_stats(&st);

    const esp_app_desc_t *desc = esp_app_get_description();
    const char *ver = (desc && desc->version[0]) ? desc->version : "1.0.0";

    char buf[448];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"op\":\"%s\",\"fw\":\"btgw-c6-coproc\",\"ver\":\"%s\","
             "\"sta_mac\":\"" MACSTR "\",\"ap_mac\":\"" MACSTR "\",\"bt_mac\":\"" MACSTR "\","
             "\"wifi_up\":%s,\"ap_up\":%s,\"ble_up\":%s,\"free_heap\":%lu,"
             "\"tx_frames\":%lu,\"rx_frames\":%lu,\"crc_err\":%lu,\"drops\":%lu,\"adv_drops\":%lu}",
             op, ver,
             MAC2STR(sta_mac), MAC2STR(ap_mac), MAC2STR(bt_mac),
             wifi_l2_sta_is_up() ? "true" : "false",
             wifi_l2_ap_is_up() ? "true" : "false",
             ble_hci_bridge_is_up() ? "true" : "false",
             (unsigned long)esp_get_free_heap_size(),
             (unsigned long)st.tx_frames,
             (unsigned long)st.rx_frames,
             (unsigned long)st.crc_err,
             (unsigned long)st.drops,
             (unsigned long)st.adv_drops);
    send_json(buf);
}

static void handle_wifi_status(void)
{
    wifi_l2_status_t st;
    wifi_l2_get_status(&st);

    char buf[384];
    size_t pos = 0;

    int n = snprintf(buf, sizeof(buf), "{\"ok\":true,\"op\":\"wifi.status\",\"wifi_up\":%s,\"ssid\":\"",
                     st.sta_up ? "true" : "false");
    if (n > 0) {
        pos = (size_t)n;
    }
    wifi_l2_json_append_escaped(buf, sizeof(buf), &pos, st.sta_ssid);

    n = snprintf(buf + pos, sizeof(buf) - pos,
                 "\",\"bssid\":\"" MACSTR "\",\"rssi\":%d,\"chan\":%u,\"ap_up\":%s,\"ap_ssid\":\"",
                 MAC2STR(st.sta_bssid), (int)st.sta_rssi, (unsigned)st.sta_chan,
                 st.ap_up ? "true" : "false");
    if (n > 0 && pos + (size_t)n < sizeof(buf)) {
        pos += (size_t)n;
    }
    wifi_l2_json_append_escaped(buf, sizeof(buf), &pos, st.ap_ssid);

    n = snprintf(buf + pos, sizeof(buf) - pos, "\",\"ap_chan\":%u,\"ap_clients\":%u}",
                 (unsigned)st.ap_chan, (unsigned)st.ap_clients);
    if (n > 0 && pos + (size_t)n < sizeof(buf)) {
        pos += (size_t)n;
    }

    (void)spi_link_send(ESP_C6_CH_CTRL, buf, (uint16_t)pos);
}

static void dispatch_ctrl_json(const char *json, size_t len)
{
    char op[32];
    if (!json_get_str(json, len, "op", op, sizeof(op)) || op[0] == '\0') {
        send_json("{\"ok\":false,\"err\":\"missing_op\"}");
        return;
    }

    if (strcmp(op, "hello") == 0 || strcmp(op, "ping") == 0) {
        handle_hello_or_ping(op);
        return;
    }

    if (strcmp(op, "wifi.scan") == 0) {
        send_simple_reply(op, wifi_l2_scan_start());
        return;
    }

    if (strcmp(op, "wifi.join") == 0) {
        char ssid[33] = {0};
        char pass[65] = {0};
        char bssid_str[20] = {0};
        uint8_t bssid[6];
        const uint8_t *bssid_ptr = NULL;

        if (!json_get_str(json, len, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0') {
            send_json("{\"ok\":false,\"op\":\"wifi.join\",\"err\":\"missing_ssid\"}");
            return;
        }
        (void)json_get_str(json, len, "pass", pass, sizeof(pass));
        if (json_get_str(json, len, "bssid", bssid_str, sizeof(bssid_str)) &&
            parse_mac(bssid_str, bssid)) {
            bssid_ptr = bssid;
        }

        esp_err_t err = wifi_l2_sta_join(ssid, pass, bssid_ptr);
        send_simple_reply(op, err);
        return;
    }

    if (strcmp(op, "wifi.disconnect") == 0) {
        send_simple_reply(op, wifi_l2_sta_disconnect());
        return;
    }

    if (strcmp(op, "wifi.ap_start") == 0) {
        char ssid[33] = {0};
        char pass[65] = {0};
        int chan = 6;

        if (!json_get_str(json, len, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0') {
            send_json("{\"ok\":false,\"op\":\"wifi.ap_start\",\"err\":\"missing_ssid\"}");
            return;
        }
        (void)json_get_str(json, len, "pass", pass, sizeof(pass));
        (void)json_get_int(json, len, "chan", &chan);
        if (chan < 1 || chan > 13) {
            chan = 6;
        }

        esp_err_t err = wifi_l2_ap_start(ssid, pass, (uint8_t)chan);
        send_simple_reply(op, err);
        return;
    }

    if (strcmp(op, "wifi.ap_stop") == 0) {
        send_simple_reply(op, wifi_l2_ap_stop());
        return;
    }

    if (strcmp(op, "wifi.status") == 0) {
        handle_wifi_status();
        return;
    }

    if (strcmp(op, "ble.reset") == 0) {
        esp_err_t err = ble_hci_bridge_reset();
        char buf[128];
        if (err == ESP_OK) {
            snprintf(buf, sizeof(buf), "{\"ok\":true,\"op\":\"ble.reset\",\"ble_up\":%s}",
                     ble_hci_bridge_is_up() ? "true" : "false");
        } else {
            snprintf(buf, sizeof(buf), "{\"ok\":false,\"op\":\"ble.reset\",\"err\":\"%s\"}",
                     esp_err_to_name(err));
        }
        send_json(buf);
        return;
    }

    ESP_LOGW(TAG, "Unknown control op: %s", op);
    send_json("{\"ok\":false,\"err\":\"unknown_op\"}");
}

static void ctrl_task(void *arg)
{
    (void)arg;
    ctrl_msg_t msg;

    for (;;) {
        if (xQueueReceive(s_ctrl_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (msg.json) {
            dispatch_ctrl_json(msg.json, msg.len);
            free(msg.json);
        }
    }
}

esp_err_t ctrl_init(void)
{
    s_ctrl_q = xQueueCreate(CTRL_RX_QUEUE_DEPTH, sizeof(ctrl_msg_t));
    if (!s_ctrl_q) {
        return ESP_ERR_NO_MEM;
    }
    BaseType_t ok = xTaskCreate(ctrl_task, "coproc_ctrl", 4096, NULL, 5, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ctrl_enqueue(const uint8_t *payload, uint16_t len)
{
    if (!s_ctrl_q || !payload || len == 0 || len > ESP_C6_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_ARG;
    }

    char *copy = (char *)malloc((size_t)len + 1u);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, payload, len);
    copy[len] = '\0';

    ctrl_msg_t msg = {
        .len  = len,
        .json = copy,
    };
    if (xQueueSend(s_ctrl_q, &msg, 0) != pdTRUE) {
        free(copy);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
