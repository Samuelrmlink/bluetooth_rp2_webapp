#include "wifi_sta.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "cfg_wifi.h"

#include "lwip/autoip.h"
#include "lwip/dhcp.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcpip.h"

static const char *TAG = "wifi";
static bool sta_up, ap_up, scanning, have_ip, sta_connected;
static esp_netif_t *sta_netif;
/* When the station address is missing or 169.254. wifi_dhcp_poll restarts
 * the client from there. AutoIP on this netif would replace a lease: the
 * IDF port starts it from the DHCP client and never stops it on bind. */
static uint32_t dhcp_bad_since, dhcp_kick_at;
/* Station brought up only so a sweep can run. AP-only mode rejects a scan. */
static bool scan_borrowed_sta;
static char cur_ssid[CFG_SSID_MAX + 1];
static char ip_str[16];
static char err_str[48];
static int scan_n;
typedef struct { char ssid[33]; int8_t rssi; uint8_t chan; uint8_t auth; } ap_t;
static ap_t scan_aps[16];

static bool want_sta(void) {
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "ap")) return false;
    if (!strcmp(m, "auto")) return cfg_net_count() > 0;
    return cfg_net_count() > 0;
}
static bool want_ap(void) {
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "sta")) return false;
    if (!strcmp(m, "auto")) return cfg_net_count() == 0;
    return true;
}

static const char *auth_name(uint8_t a) {
    switch (a) {
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WPA_PSK: return "wpa";
    case WIFI_AUTH_WPA2_PSK: return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "wpa";
    case WIFI_AUTH_WPA3_PSK: return "wpa3";
    default: return "other";
    }
}

static char prefer[CFG_SSID_MAX + 1];
static int try_idx;
static int try_fails;
static bool manual_switch;

static bool join_index(int idx) {
    int n = cfg_net_count();
    if (!want_sta() || n < 1) return false;
    if (idx < 0 || idx >= n) idx = 0;
    char ssid[CFG_SSID_MAX + 1], psk[CFG_PSK_MAX + 1];
    if (!cfg_net_at(idx, ssid, sizeof ssid, psk, sizeof psk)) return false;
    try_idx = idx;
    wifi_config_t sta = { 0 };
    memcpy(sta.sta.ssid, ssid, strlen(ssid));
    memcpy(sta.sta.password, psk, strlen(psk));
    sta.sta.threshold.authmode = psk[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    snprintf(cur_ssid, sizeof cur_ssid, "%s", ssid);
    ESP_LOGI(TAG, "joining '%s' (%d/%d)", ssid, idx + 1, n);
    return esp_wifi_connect() == ESP_OK;
}

static void join_current(void) {
    int n = cfg_net_count();
    if (!want_sta() || n < 1) return;
    char ssid[CFG_SSID_MAX + 1];
    int pick = 0;
    if (prefer[0]) {
        for (int i = 0; i < n; i++) {
            if (cfg_net_at(i, ssid, sizeof ssid, NULL, 0) && !strcmp(ssid, prefer)) { pick = i; break; }
        }
    }
    try_fails = 0;
    join_index(pick);
}

static bool addr_is_ll(uint32_t addr) {
    return (lwip_ntohl(addr) & 0xffff0000u) == 0xa9fe0000u;
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        join_current();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        sta_connected = true;
        dhcp_bad_since = 0;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        sta_connected = false;
        dhcp_bad_since = 0;
        have_ip = false;
        ip_str[0] = 0;
        /* The station interface exists only for the sweep. That drop is
         * not a failed join, and want_sta() is false so we must not reconnect. */
        if (manual_switch) {
            manual_switch = false;
        } else if (!(scan_borrowed_sta && !want_sta())) {
            wifi_event_sta_disconnected_t *ev = data;
            snprintf(err_str, sizeof err_str, "disconnect %u", ev ? (unsigned)ev->reason : 0);
            ESP_LOGW(TAG, "%s (ssid='%s')", err_str, cur_ssid);
            int n = cfg_net_count();
            if (want_sta() && n > 0) {
                try_fails++;
                if (n > 1 && try_fails >= 2) {
                    try_fails = 0;
                    join_index((try_idx + 1) % n);
                } else {
                    esp_wifi_connect();
                }
            }
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        wifi_event_sta_scan_done_t *ev = data;
        uint16_t n = 16;
        wifi_ap_record_t rec[16];
        if (!ev || ev->status != 0 || esp_wifi_scan_get_ap_records(&n, rec) != ESP_OK) {
            n = 0;
            esp_wifi_clear_ap_list();
        }
        scan_n = n;
        for (int i = 0; i < scan_n; i++) {
            snprintf(scan_aps[i].ssid, sizeof scan_aps[i].ssid, "%s", (char *)rec[i].ssid);
            scan_aps[i].rssi = rec[i].rssi;
            scan_aps[i].chan = rec[i].primary;
            scan_aps[i].auth = rec[i].authmode;
        }
        scanning = false;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        snprintf(ip_str, sizeof ip_str, IPSTR, IP2STR(&ev->ip_info.ip));
        /* 169.254 is AutoIP, not a lease. wifi_dhcp_poll clears it. */
        have_ip = !addr_is_ll(ev->ip_info.ip.addr);
        if (have_ip) {
            dhcp_bad_since = 0;
            try_fails = 0;
            if (cur_ssid[0]) snprintf(prefer, sizeof prefer, "%s", cur_ssid);
        }
        err_str[0] = 0;
        ESP_LOGI(TAG, "address %s%s", ip_str, have_ip ? "" : " (link-local)");
    }
}

static void apply_radio(void) {
    /* A config change owns the mode. Don't restore the pre-scan mode over it. */
    scan_borrowed_sta = false;
    bool st = want_sta(), ap = want_ap();
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (st && ap) mode = WIFI_MODE_APSTA;
    else if (st) mode = WIFI_MODE_STA;
    else if (ap) mode = WIFI_MODE_AP;
    esp_wifi_set_mode(mode);
    if (ap) {
        wifi_config_t ac = { 0 };
        const char *s = cfg_ap_ssid(), *p = cfg_ap_psk();
        memcpy(ac.ap.ssid, s, strlen(s));
        ac.ap.ssid_len = strlen(s);
        memcpy(ac.ap.password, p, strlen(p));
        ac.ap.authmode = p[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        ac.ap.max_connection = 4;
        ac.ap.channel = 6;
        esp_wifi_set_config(WIFI_IF_AP, &ac);
        ap_up = true;
        ESP_LOGI(TAG, "softap '%s'", s);
    } else {
        ap_up = false;
    }
    sta_up = st;
    if (!st) { have_ip = false; ip_str[0] = 0; cur_ssid[0] = 0; }
}

void wifi_start_from_cfg(void) {
    sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    apply_radio();
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "mode %s", cfg_mode());
}

void wifi_apply_cfg(void) {
    apply_radio();
    if (want_sta()) join_current();
}

bool wifi_has_addr(void) { return have_ip; }

/* A station with no lease, or only a 169.254 address, does not keep that
 * address. Restarting the client also drops AutoIP, which this IDF build
 * would otherwise leave in place over a lease. */
void wifi_dhcp_poll(void) {
    if (!sta_connected || scan_borrowed_sta || !sta_netif) return;
    esp_netif_ip_info_t info;
    if (esp_netif_get_ip_info(sta_netif, &info) != ESP_OK) return;
    bool bad = info.ip.addr == 0 || addr_is_ll(info.ip.addr);
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!bad) { dhcp_bad_since = 0; return; }
    if (!dhcp_bad_since) dhcp_bad_since = now;
    if ((uint32_t)(now - dhcp_bad_since) < 8000) return;
    if (dhcp_kick_at && (uint32_t)(now - dhcp_kick_at) < 15000) return;
    struct netif *nif = esp_netif_get_netif_impl(sta_netif);
    if (!nif) return;
    dhcp_kick_at = now;
    LOCK_TCPIP_CORE();
    autoip_stop(nif);
    dhcp_start(nif);
    UNLOCK_TCPIP_CORE();
    have_ip = false;
    if (addr_is_ll(info.ip.addr)) ip_str[0] = 0;
    ESP_LOGW(TAG, "no DHCP lease, restarting the client");
}

int wifi_ip(char *dst, size_t cap) { return snprintf(dst, cap, "%s", have_ip ? ip_str : ""); }
bool wifi_sta_link_up(uint32_t *gw_ip_be_out) {
    if (gw_ip_be_out) *gw_ip_be_out = 0;
    if (!have_ip || !sta_netif) return false;
    esp_netif_ip_info_t info;
    if (esp_netif_get_ip_info(sta_netif, &info) == ESP_OK && gw_ip_be_out) {
        *gw_ip_be_out = info.gw.addr;
    }
    return true;
}
const char *wifi_current_ssid(void) { return cur_ssid; }
bool wifi_scanning(void) { return scanning; }

/* Back to the configured mode once the sweep's records are copied.
 * esp_wifi_set_mode from the SCAN_DONE handler deadlocks the Wi-Fi task,
 * so this runs on the task that reads status or results. */
static void scan_release_sta(void) {
    if (!scan_borrowed_sta || scanning) return;
    scan_borrowed_sta = false;
    if (sta_up) return;
    wifi_mode_t mode = ap_up ? WIFI_MODE_AP : WIFI_MODE_NULL;
    esp_err_t err = esp_wifi_set_mode(mode);
    if (err != ESP_OK) ESP_LOGW(TAG, "scan restore %s", esp_err_to_name(err));
}

bool wifi_join(const char *ssid, const char *psk_or_null) {
    if (!ssid || !ssid[0]) return false;
    char psk[CFG_PSK_MAX + 1] = "";
    if (psk_or_null) {
        snprintf(psk, sizeof psk, "%s", psk_or_null);
    } else {
        bool found = false;
        for (int i = 0; i < cfg_net_count(); i++) {
            char s[CFG_SSID_MAX + 1];
            if (cfg_net_at(i, s, sizeof s, psk, sizeof psk) && !strcmp(s, ssid)) { found = true; break; }
        }
        if (!found) return false;
    }
    if (!cfg_net_upsert(ssid, psk)) return false;
    snprintf(prefer, sizeof prefer, "%s", ssid);
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "ap")) cfg_set_mode("sta");
    apply_radio();
    if (sta_up) {
        manual_switch = true;
        esp_wifi_disconnect();
    }
    int pick = 0;
    for (int i = 0; i < cfg_net_count(); i++) {
        char s[CFG_SSID_MAX + 1];
        if (cfg_net_at(i, s, sizeof s, NULL, 0) && !strcmp(s, ssid)) { pick = i; break; }
    }
    try_fails = 0;
    return join_index(pick);
}

bool wifi_scan_start(void) {
    if (scanning) return false;
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK) return false;
    /* A scan needs a station interface. Hotspot-only (this board, with no
     * saved network) is WIFI_MODE_AP, and scan_start is refused there. */
    if (mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA) {
        wifi_mode_t next = mode == WIFI_MODE_AP ? WIFI_MODE_APSTA : WIFI_MODE_STA;
        esp_err_t err = esp_wifi_set_mode(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan mode %s", esp_err_to_name(err));
            return false;
        }
        scan_borrowed_sta = true;
    }
    /* NULL scans every channel. A zeroed wifi_scan_config_t does not: bit 0
     * of each band bitmap means "scan the whole band", and 0 means "only the
     * bits that are set", so a cleared struct scans nothing. */
    esp_err_t err = esp_wifi_scan_start(NULL, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan start %s", esp_err_to_name(err));
        scan_release_sta();
        return false;
    }
    scanning = true;
    return true;
}

int wifi_status_json(char *buf, size_t cap) {
    scan_release_sta();
    return snprintf(buf, cap,
        "{\"ok\":true,\"driver\":true,\"mode\":\"%s\",\"want\":\"%s\","
        "\"ssid\":\"%s\",\"ip\":\"%s\",\"ap\":%s,\"ap_ip\":\"%s\","
        "\"ap_ssid\":\"%s\",\"ap_psk\":\"%s\",\"ap_clients\":0,"
        "\"scanning\":%s,\"error\":\"%s\","
        "\"radio_join\":\"0x0\",\"link\":%s,\"dhcp\":%d,"
        "\"join_deferred\":false,\"fw_rejoins\":0}",
        sta_up && ap_up ? "apsta" : sta_up ? "sta" : ap_up ? "ap" : "off",
        cfg_mode(), cur_ssid, ip_str,
        ap_up ? "true" : "false", ap_up ? "192.168.4.1" : "",
        cfg_ap_ssid(), cfg_ap_psk(),
        scanning ? "true" : "false", err_str,
        have_ip ? "true" : "false", have_ip ? 10 : 0);
}

int wifi_scan_json(char *buf, size_t cap) {
    scan_release_sta();
    size_t n = (size_t)snprintf(buf, cap, "{\"ok\":true,\"scanning\":%s,\"aps\":[", scanning ? "true" : "false");
    for (int i = 0; i < scan_n && n + 120 < cap; i++) {
        bool known = false;
        for (int k = 0; k < cfg_net_count(); k++) {
            char ssid[CFG_SSID_MAX + 1];
            if (cfg_net_at(k, ssid, sizeof ssid, NULL, 0) && !strcmp(ssid, scan_aps[i].ssid)) known = true;
        }
        n += (size_t)snprintf(buf + n, cap - n,
            "%s{\"ssid\":\"%s\",\"rssi\":%d,\"chan\":%u,\"auth\":\"%s\",\"known\":%s}",
            i ? "," : "", scan_aps[i].ssid, scan_aps[i].rssi, scan_aps[i].chan,
            auth_name(scan_aps[i].auth), known ? "true" : "false");
    }
    n += (size_t)snprintf(buf + n, cap - n, "]}");
    return (int)n;
}
