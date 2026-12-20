#include "wifi_sta.h"

#include <stdio.h>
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

#define SCAN_TIMEOUT_MS    25000LL
#define JOIN_TIMEOUT_MS    20000LL
#define FAST_WINDOW_MS     45000LL
#define FAST_SCAN_MS       12000LL
#define SLOW_SCAN_MS       40000LL
#define FAIL_COOLDOWN_MS   90000LL
#define HIDDEN_RETRY_MS   180000LL
#define DHCP_KICK_AFTER_MS  8000LL
#define DHCP_KICK_GAP_MS   15000LL
#define DHCP_ROTATE_MS     45000LL
#define AUTO_AP_DELAY_MS   45000LL

static volatile bool wifi_started, sta_up, ap_up, scanning, scan_fresh, have_ip, sta_connected, sta_joining;
static volatile bool switching, boot_direct_join;
static bool auto_ap_active;
static esp_netif_t *sta_netif;
/* When the station address is missing or 169.254, wifi_poll restarts the DHCP
 * client and rotates to another saved SSID after DHCP_ROTATE_MS. AutoIP on
 * this netif would otherwise stick over a lease. */
static int64_t dhcp_bad_since, dhcp_kick_at;
static int64_t offline_since_ms, next_act_ms, hidden_due_ms, scan_started_ms, join_started_ms;
static int64_t fail_until_ms[CFG_MAX_NET];
/* Station brought up only so a sweep can run. AP-only mode rejects a scan. */
static bool scan_borrowed_sta;
static char cur_ssid[CFG_SSID_MAX + 1];
static char ip_str[16];
static char err_str[48];
static int scan_n;
typedef struct { char ssid[33]; int8_t rssi; uint8_t chan; uint8_t auth; } ap_t;
#define SCAN_MAX_APS 24
static ap_t scan_aps[SCAN_MAX_APS];
static int try_idx;
static int hidden_idx;
static volatile int pending_join_idx = -1;
static uint32_t fw_rejoins;

/* Strictly > 0 so 0 unambiguously means "unset". */
static int64_t now_ms(void) { return esp_timer_get_time() / 1000 + 1; }

static bool want_sta(void) {
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "ap")) return false;
    return cfg_net_count() > 0;
}
static bool want_ap(void) {
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "sta")) return false;
    if (!strcmp(m, "auto")) return cfg_net_count() == 0 || auto_ap_active;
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

static bool join_index(int idx, int64_t now) {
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
    sta.sta.pmf_cfg.capable = true;
    sta.sta.pmf_cfg.required = false;
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    snprintf(cur_ssid, sizeof cur_ssid, "%s", ssid);
    ESP_LOGI(TAG, "joining '%s' (%d/%d)", ssid, idx + 1, n);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect '%s' failed: %s", ssid, esp_err_to_name(err));
        return false;
    }
    sta_joining = true;
    join_started_ms = now;
    fw_rejoins++;
    return true;
}

static int pick_best_from_scan(int64_t now) {
    int n = cfg_net_count();
    int best = -1;
    int8_t best_rssi = -128;
    for (int i = 0; i < scan_n; i++) {
        for (int k = 0; k < n && k < CFG_MAX_NET; k++) {
            if (fail_until_ms[k] > now) continue;
            char ssid[CFG_SSID_MAX + 1];
            if (cfg_net_at(k, ssid, sizeof ssid, NULL, 0) && !strcmp(ssid, scan_aps[i].ssid)) {
                if (best < 0 || scan_aps[i].rssi > best_rssi) {
                    best = k;
                    best_rssi = scan_aps[i].rssi;
                }
            }
        }
    }
    return best;
}

static bool addr_is_ll(uint32_t addr) {
    return (lwip_ntohl(addr) & 0xffff0000u) == 0xa9fe0000u;
}

/* Back to the configured mode once the sweep's records are copied.
 * esp_wifi_set_mode from the SCAN_DONE handler deadlocks the Wi-Fi task,
 * so this runs on the poll task or the task that reads status or results. */
static void scan_release_sta(void) {
    if (!scan_borrowed_sta || scanning) return;
    scan_borrowed_sta = false;
    if (sta_up) return;
    wifi_mode_t mode = ap_up ? WIFI_MODE_AP : WIFI_MODE_NULL;
    esp_err_t err = esp_wifi_set_mode(mode);
    if (err != ESP_OK) ESP_LOGW(TAG, "scan restore %s", esp_err_to_name(err));
}

static void scan_check_timeout(int64_t now) {
    if (scanning && scan_started_ms && (now - scan_started_ms) >= SCAN_TIMEOUT_MS) {
        ESP_LOGW(TAG, "scan timed out");
        esp_wifi_scan_stop();
        scanning = false;
        scan_started_ms = 0;
        scan_release_sta();
    }
}

static bool start_scan(bool borrow_ok, int64_t now) {
    scan_check_timeout(now);
    if (scanning) return false;
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK) return false;
    /* A scan needs a station interface. Hotspot-only (this board, with no
     * saved network) is WIFI_MODE_AP, and scan_start is refused there. */
    if (mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA) {
        if (!borrow_ok) return false;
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
    scan_started_ms = now;
    return true;
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (want_sta()) {
            int64_t t = now_ms();
            if (!offline_since_ms) offline_since_ms = t;
            next_act_ms = 0;
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        sta_connected = true;
        sta_joining = false;
        dhcp_bad_since = 0;
        err_str[0] = 0;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        bool was_ip = have_ip;
        bool was_active = sta_joining || sta_connected;
        sta_connected = false;
        sta_joining = false;
        dhcp_bad_since = 0;
        have_ip = false;
        ip_str[0] = 0;
        scan_fresh = false;
        if (switching || pending_join_idx >= 0) {
            switching = false;
            if (pending_join_idx >= 0) next_act_ms = 0;
        } else if (!(scan_borrowed_sta && !want_sta())) {
            wifi_event_sta_disconnected_t *ev = data;
            snprintf(err_str, sizeof err_str, "disconnect %u", ev ? (unsigned)ev->reason : 0);
            ESP_LOGW(TAG, "%s (ssid='%s')", err_str, cur_ssid);
            int64_t t = now_ms();
            if (!offline_since_ms) offline_since_ms = t;
            if (!hidden_due_ms) hidden_due_ms = t + HIDDEN_RETRY_MS;
            if (!was_ip && was_active && try_idx >= 0 && try_idx < CFG_MAX_NET) {
                fail_until_ms[try_idx] = t + FAIL_COOLDOWN_MS;
            }
            int64_t gap = (t - offline_since_ms) < FAST_WINDOW_MS ? FAST_SCAN_MS : SLOW_SCAN_MS;
            next_act_ms = t + gap;
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        wifi_event_sta_scan_done_t *ev = data;
        uint16_t n = SCAN_MAX_APS;
        wifi_ap_record_t rec[SCAN_MAX_APS];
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
        scan_started_ms = 0;
        scan_fresh = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        snprintf(ip_str, sizeof ip_str, IPSTR, IP2STR(&ev->ip_info.ip));
        /* 169.254 is AutoIP, not a lease. wifi_poll clears it. */
        have_ip = !addr_is_ll(ev->ip_info.ip.addr);
        if (have_ip) {
            dhcp_bad_since = 0;
            offline_since_ms = 0;
            hidden_due_ms = 0;
            if (try_idx >= 0 && try_idx < CFG_MAX_NET) fail_until_ms[try_idx] = 0;
        }
        err_str[0] = 0;
        ESP_LOGI(TAG, "address %s%s", ip_str, have_ip ? "" : " (link-local)");
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        int64_t t = now_ms();
        have_ip = false;
        ip_str[0] = 0;
        if (!offline_since_ms) offline_since_ms = t;
        if (sta_connected && !dhcp_bad_since) dhcp_bad_since = t;
        ESP_LOGW(TAG, "lost IP address");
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
    if (!st) {
        sta_connected = false;
        sta_joining = false;
        have_ip = false;
        ip_str[0] = 0;
        cur_ssid[0] = 0;
        dhcp_bad_since = 0;
    }
}

void wifi_start_from_cfg(void) {
    sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_wifi, NULL));
    apply_radio();
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_started = true;
    if (want_sta()) {
        int64_t t = now_ms();
        offline_since_ms = t;
        hidden_due_ms = t + HIDDEN_RETRY_MS;
        next_act_ms = 0;
        boot_direct_join = true;
    }
    ESP_LOGI(TAG, "mode %s", cfg_mode());
}

void wifi_apply_cfg(void) {
    auto_ap_active = false;
    memset(fail_until_ms, 0, sizeof fail_until_ms);
    apply_radio();
    if (want_sta()) {
        if (!have_ip) {
            int64_t t = now_ms();
            offline_since_ms = t;
            hidden_due_ms = t + HIDDEN_RETRY_MS;
            next_act_ms = 0;
            boot_direct_join = true;
        }
    } else {
        pending_join_idx = -1;
        switching = false;
        offline_since_ms = 0;
        hidden_due_ms = 0;
    }
}

bool wifi_has_addr(void) { return have_ip; }

void wifi_poll(void) {
    if (!wifi_started) return;
    int64_t now = now_ms();

    scan_check_timeout(now);
    scan_release_sta();

    /* "auto" mode SoftAP fallback: enable APSTA after 45 s without a valid IP,
     * and drop back to STA once STA gets a DHCP lease. */
    bool auto_mode = !strcmp(cfg_mode(), "auto") && cfg_net_count() > 0;
    if (auto_mode && !scanning) {
        if (have_ip && auto_ap_active) {
            auto_ap_active = false;
            apply_radio();
            ESP_LOGI(TAG, "station online, fallback softap off");
        } else if (!have_ip && !auto_ap_active && offline_since_ms &&
                   (now - offline_since_ms) >= AUTO_AP_DELAY_MS) {
            auto_ap_active = true;
            apply_radio();
            ESP_LOGI(TAG, "offline 45s, fallback softap on");
        }
    }

    /* User-requested join (wifi_join) runs here to avoid disconnect races. */
    if (pending_join_idx >= 0) {
        if (scanning) return;
        if (sta_connected || sta_joining) {
            switching = true;
            sta_connected = false;
            sta_joining = false;
            have_ip = false;
            ip_str[0] = 0;
            dhcp_bad_since = 0;
            esp_wifi_disconnect();
            next_act_ms = now + 500;
            return;
        }
        if (switching && now < next_act_ms) return;
        int idx = pending_join_idx;
        pending_join_idx = -1;
        switching = false;
        scan_fresh = false;
        if (!offline_since_ms) offline_since_ms = now;
        if (!join_index(idx, now)) next_act_ms = now + 2000;
        return;
    }

    if (!want_sta() || cfg_net_count() < 1) return;

    /* Connected to an AP: keep DHCP running, drop 169.254, and rotate SSID if
     * no valid lease arrives within DHCP_ROTATE_MS. */
    if (sta_connected) {
        scan_fresh = false;
        if (!have_ip && !offline_since_ms) offline_since_ms = now;
        if (scan_borrowed_sta || !sta_netif) return;
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(sta_netif, &info) != ESP_OK) return;
        bool bad = info.ip.addr == 0 || addr_is_ll(info.ip.addr);
        if (!bad) {
            dhcp_bad_since = 0;
            return;
        }
        if (!dhcp_bad_since) dhcp_bad_since = now;
        if ((now - dhcp_bad_since) >= DHCP_ROTATE_MS) {
            if (try_idx >= 0 && try_idx < CFG_MAX_NET)
                fail_until_ms[try_idx] = now + FAIL_COOLDOWN_MS;
            ESP_LOGW(TAG, "no DHCP lease for 45s on '%s', rotating", cur_ssid);
            switching = true;
            sta_connected = false;
            sta_joining = false;
            have_ip = false;
            ip_str[0] = 0;
            dhcp_bad_since = 0;
            esp_wifi_disconnect();
            next_act_ms = now + 500;
            return;
        }
        if ((now - dhcp_bad_since) < DHCP_KICK_AFTER_MS) return;
        if (dhcp_kick_at && (now - dhcp_kick_at) < DHCP_KICK_GAP_MS) return;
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
        return;
    }

    /* Join in progress: guard against stuck state if no event arrives. */
    if (sta_joining) {
        if (join_started_ms && (now - join_started_ms) >= JOIN_TIMEOUT_MS) {
            ESP_LOGW(TAG, "join timed out for '%s'", cur_ssid);
            if (try_idx >= 0 && try_idx < CFG_MAX_NET)
                fail_until_ms[try_idx] = now + FAIL_COOLDOWN_MS;
            sta_joining = false;
            esp_wifi_disconnect();
            next_act_ms = now + 2000;
        }
        return;
    }

    if (scanning) return;

    /* Offline & idle: scan-then-join with coex-friendly backoff plus periodic
     * direct join fallback for hidden SSIDs. */
    if (!offline_since_ms) offline_since_ms = now;
    if (!hidden_due_ms) hidden_due_ms = now + HIDDEN_RETRY_MS;
    int64_t scan_gap = (now - offline_since_ms) < FAST_WINDOW_MS ? FAST_SCAN_MS : SLOW_SCAN_MS;

    if (scan_fresh) {
        scan_fresh = false;
        int best = pick_best_from_scan(now);
        if (best >= 0) {
            if (!join_index(best, now)) next_act_ms = now + 2000;
            return;
        }
        next_act_ms = now + scan_gap;
        return;
    }

    if (now >= hidden_due_ms) {
        int n = cfg_net_count();
        hidden_due_ms = now + HIDDEN_RETRY_MS;
        int pick = -1;
        for (int i = 0; i < n; i++) {
            int k = (hidden_idx + i) % n;
            if (k < CFG_MAX_NET && fail_until_ms[k] <= now) { pick = k; break; }
        }
        if (pick < 0) pick = hidden_idx % n;
        hidden_idx = (pick + 1) % n;
        if (!join_index(pick, now)) next_act_ms = now + 2000;
        else next_act_ms = now + scan_gap;
        return;
    }

    if (now >= next_act_ms) {
        switching = false;
        if (boot_direct_join) {
            boot_direct_join = false;
            if (!join_index(0, now)) next_act_ms = now + 2000;
            return;
        }
        if (!start_scan(false, now)) next_act_ms = now + 2000;
    }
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
    const char *m = cfg_mode();
    if (!strcmp(m, "off") || !strcmp(m, "ap")) cfg_set_mode("sta");
    auto_ap_active = false;
    apply_radio();
    int pick = 0;
    for (int i = 0; i < cfg_net_count(); i++) {
        char s[CFG_SSID_MAX + 1];
        if (cfg_net_at(i, s, sizeof s, NULL, 0) && !strcmp(s, ssid)) { pick = i; break; }
    }
    if (pick >= 0 && pick < CFG_MAX_NET) fail_until_ms[pick] = 0;
    err_str[0] = 0;
    pending_join_idx = pick;
    next_act_ms = 0;
    return true;
}

bool wifi_scan_start(void) {
    int64_t now = now_ms();
    scan_check_timeout(now);
    if (scanning) return false;
    if (sta_joining && !sta_connected) {
        switching = true;
        sta_joining = false;
        esp_wifi_disconnect();
    }
    return start_scan(true, now);
}

int wifi_status_json(char *buf, size_t cap) {
    scan_release_sta();
    return snprintf(buf, cap,
        "{\"ok\":true,\"driver\":true,\"mode\":\"%s\",\"want\":\"%s\","
        "\"ssid\":\"%s\",\"ip\":\"%s\",\"ap\":%s,\"ap_ip\":\"%s\","
        "\"ap_ssid\":\"%s\",\"ap_psk\":\"%s\",\"ap_clients\":0,"
        "\"scanning\":%s,\"error\":\"%s\","
        "\"radio_join\":\"0x0\",\"link\":%s,\"dhcp\":%d,"
        "\"join_deferred\":false,\"fw_rejoins\":%lu}",
        sta_up && ap_up ? "apsta" : sta_up ? "sta" : ap_up ? "ap" : "off",
        cfg_mode(), cur_ssid, ip_str,
        ap_up ? "true" : "false", ap_up ? "192.168.4.1" : "",
        cfg_ap_ssid(), cfg_ap_psk(),
        scanning ? "true" : "false", err_str,
        have_ip ? "true" : "false", have_ip ? 10 : 0,
        (unsigned long)fw_rejoins);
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
