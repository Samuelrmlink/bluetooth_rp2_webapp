#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool    sta_up;
    char    sta_ssid[33];
    uint8_t sta_bssid[6];
    int8_t  sta_rssi;
    uint8_t sta_chan;

    bool    ap_up;
    char    ap_ssid[33];
    uint8_t ap_chan;
    uint8_t ap_clients;
} wifi_l2_status_t;

/**
 * @brief Initialize ESP-IDF Wi-Fi 6 driver in raw L2 bridge mode (no lwIP netif,
 *        RAM-only stateless storage) and start STA interface.
 */
esp_err_t wifi_l2_init(void);

/**
 * @brief Transmit raw 802.3 Ethernet frame out over Wi-Fi STA interface.
 */
esp_err_t wifi_l2_tx_sta(const uint8_t *frame, uint16_t len);

/**
 * @brief Transmit raw 802.3 Ethernet frame out over Wi-Fi SoftAP interface.
 */
esp_err_t wifi_l2_tx_ap(const uint8_t *frame, uint16_t len);

/**
 * @brief Start an asynchronous Wi-Fi scan; results are emitted as a CTRL event
 *        {"evt":"wifi.scan_done","aps":[...]}.
 */
esp_err_t wifi_l2_scan_start(void);

/**
 * @brief Join a Wi-Fi AP on the STA interface.
 *        bssid may be NULL; pass may be NULL or empty for open networks.
 */
esp_err_t wifi_l2_sta_join(const char *ssid, const char *pass, const uint8_t *bssid);

/**
 * @brief Disconnect the STA interface.
 */
esp_err_t wifi_l2_sta_disconnect(void);

/**
 * @brief Start (or reconfigure) the SoftAP interface alongside STA (APSTA mode).
 */
esp_err_t wifi_l2_ap_start(const char *ssid, const char *pass, uint8_t channel);

/**
 * @brief Stop the SoftAP interface and return to STA-only mode.
 */
esp_err_t wifi_l2_ap_stop(void);

/**
 * @brief Query current STA + SoftAP status.
 */
void wifi_l2_get_status(wifi_l2_status_t *out);

bool wifi_l2_sta_is_up(void);
bool wifi_l2_ap_is_up(void);
void wifi_l2_get_macs(uint8_t sta_mac[6], uint8_t ap_mac[6]);

/**
 * @brief JSON string escaping helper shared with ctrl.c.
 */
void wifi_l2_json_append_escaped(char *dst, size_t cap, size_t *pos, const char *s);

#ifdef __cplusplus
}
#endif
