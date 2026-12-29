/*
 * RP2350B Wi-Fi 6 driver over ESP32-C6 SPI1 RF Co-Processor (wifi.h contract).
 *
 * Exposes two lwIP Ethernet netifs:
 *   - w0 (STA, DHCP client + AutoIP fallback, mDNS, uplink candidate)
 *   - w1 (SoftAP at 192.168.4.1/24, dhcpserver, mDNS)
 *
 * Follows eth_w5500.c's zero-static-frame-buffer TX queue pattern (holding
 * lwIP pbuf references until esp_c6_spi copies them into its 1600 B DMA slot)
 * and wifi.h's async rule (no radio/flash I/O from lwIP/API callbacks; every
 * public entry point stages flags drained in wifi_poll()).
 *
 * DELIBERATELY NOT calling netif_set_default(): src/net/uplink.c owns the
 * default route.
 */
#include "net/wifi.h"

#include "autoconf.h"

#if CONFIG_NET_WIFI && CONFIG_RADIO_ESP_C6

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/time.h"
#include "pico/unique_id.h"

#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#include "lwip/autoip.h"
#include "lwip/acd.h"
#include "lwip/pbuf.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"

#include "api/api.h"
#include "api/ops.h"
#include "config/config.h"
#include "dhcpserver.h"
#include "launch.h"
#include "net/esp_c6_spi.h"
#include "net/eth_cfg.h"
#include "net/mdns.h"
#include "net/uplink.h"
#include "net/wg.h"
#include "util/crashlog.h"

#define AP_IP0 192
#define AP_IP1 168
#define AP_IP2 4
#define AP_IP3 1

#define WIFI_JOIN_MS         12000u
#define WIFI_DHCP_MS         10000u
#define WIFI_RETRY_MS        8000u
#define WIFI_SCAN_MS         10000u
#define WIFI_BOOT_MS         45000u
#define WIFI_IDLE_RESCAN_MS  60000u
#define WIFI_AP_GRACE_MS     15000u
#define WIFI_AP_HOLD_MS      5000u
#define WIFI_STATUS_POLL_MS  15000u
#define WIFI_AP_POLL_MS      4000u
#define WIFI_AUTOIP_MAX_MS   60000u

#define SCAN_MAX             24
#define WIFI_TXQ_LEN         8

typedef enum { ST_IDLE = 0, ST_JOIN, ST_UP } wifi_state_t;

typedef struct {
    char    ssid[CFG_SSID_MAX + 1];
    int16_t rssi;
    uint8_t chan;
    uint8_t auth;
} scan_ap_t;

typedef struct {
    uint8_t      ch;
    struct pbuf *p;
} tx_item_t;

static struct netif s_sta_if;
static struct netif s_ap_if;
static bool         s_sta_added;
static bool         s_ap_added;
static bool         s_driver_up;

static wifi_state_t s_state = ST_IDLE;
static bool         s_sta_assoc;
static bool         s_ap_up;
static bool         s_ap_req;
static bool         s_sta_ll;
static dhcp_server_t s_ap_dhcp;
static bool         s_ap_dhcp_on;

static uint32_t     s_last_epoch;
static uint64_t     s_boot_ms;
static uint64_t     s_recover_ms;
static uint64_t     s_join_start;
static uint64_t     s_last_fail;
static uint64_t     s_scan_start;
static uint64_t     s_last_scan_end;
static uint64_t     s_noip_since;
static uint64_t     s_ll_kick;
static uint64_t     s_sta_ll_up_since;
static uint64_t     s_ap_changed;
static uint64_t     s_status_poll_at;
static uint32_t     s_last_join_ms;

static char         s_ip_str[16] = "0.0.0.0";
static char         s_cur_ssid[CFG_SSID_MAX + 1] = "";
static char         s_last_error[56] = "";
static int          s_ap_clients;
static int          s_rssi;

static scan_ap_t    s_scan[SCAN_MAX];
static int          s_scan_n;
static pipe_ref_t   s_scan_origin;
static long         s_scan_rid;
static bool         s_scanning;
static bool         s_scan_done;

/* Deferred commands from API / callbacks. */
static bool         s_pending_scan;
static bool         s_pending_join;
static bool         s_pending_mode;
static char         s_pending_ssid[CFG_SSID_MAX + 1] = "";

/* Bounded pbuf TX ring shared between w0 and w1. */
static tx_item_t    s_txq[WIFI_TXQ_LEN];
static uint8_t      s_tx_head;
static uint8_t      s_tx_count;
static uint32_t     s_tx_dropped;
static uint32_t     s_txq_full;
static uint32_t     s_rx_nomem;

static uint64_t now_ms(void) {
    return time_us_64() / 1000ULL;
}

static bool timed_out(uint64_t now, uint64_t start, uint64_t ms) {
    return now >= start && (now - start) >= ms;
}

#if CONFIG_NET_WIFI_STA && CONFIG_NET_WIFI_AP
#define active_mode cfg_mode
#else
static const char *active_mode(void) {
    const char *m = cfg_mode();
    if (strcmp(m, "off") == 0) { return "off"; }
#if CONFIG_NET_WIFI_STA
    if (strcmp(m, "sta") == 0 || strcmp(m, "auto") == 0) { return m; }
    return "sta";
#elif CONFIG_NET_WIFI_AP
    if (strcmp(m, "ap") == 0) { return m; }
    return "ap";
#else
    (void)m;
    return "off";
#endif
}
#endif

static void emit_state(void) {
    char b[160];
    snprintf(b, sizeof b,
             "{\"mode\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\",\"ap\":%s}",
             !s_driver_up ? "down"
             : s_state == ST_UP ? "sta"
             : s_state == ST_JOIN ? "connecting"
             : s_ap_up ? "ap" : "idle",
             s_cur_ssid, s_ip_str, s_ap_up ? "true" : "false");
    api_emit("wifi.state", b);
}

static void wifi_ll_stop(void) {
    if (!s_sta_ll) { return; }
    s_sta_ll = false;
    s_sta_ll_up_since = 0;
    autoip_stop(&s_sta_if);
    struct autoip *a = netif_autoip_data(&s_sta_if);
    if (a) { acd_stop(&a->acd); }
}

static void txq_flush(uint8_t ch_filter) {
    /* Flush all entries (ch_filter == 0) or matching channel. */
    uint8_t kept = 0;
    tx_item_t tmp[WIFI_TXQ_LEN];
    for (uint8_t i = 0; i < s_tx_count; i++) {
        tx_item_t *it = &s_txq[(s_tx_head + i) % WIFI_TXQ_LEN];
        if (ch_filter == 0 || it->ch == ch_filter) {
            if (it->p) { pbuf_free(it->p); }
        } else {
            tmp[kept++] = *it;
        }
    }
    s_tx_head = 0;
    s_tx_count = kept;
    for (uint8_t i = 0; i < kept; i++) { s_txq[i] = tmp[i]; }
}

/* --- lwIP netifs (w0 STA, w1 SoftAP) ------------------------------------- */

static struct pbuf *tx_hold(struct pbuf *p) {
    if (p->next == NULL && p->len == p->tot_len &&
        (pbuf_match_allocsrc(p, PBUF_RAM) || pbuf_match_allocsrc(p, PBUF_POOL))) {
        pbuf_ref(p);
        return p;
    }
    return pbuf_clone(PBUF_RAW, PBUF_RAM, p);
}

static err_t wifi_enqueue_tx(uint8_t ch, struct pbuf *p) {
    if (!s_driver_up || !esp_c6_spi_ready()) { s_tx_dropped++; return ERR_IF; }
    if (p->tot_len == 0 || p->tot_len > ESP_C6_MAX_PAYLOAD) { s_tx_dropped++; return ERR_VAL; }
    if (s_tx_count >= WIFI_TXQ_LEN) { s_txq_full++; return ERR_MEM; }
    struct pbuf *c = tx_hold(p);
    if (!c) { s_txq_full++; return ERR_MEM; }
    uint8_t idx = (uint8_t)((s_tx_head + s_tx_count) % WIFI_TXQ_LEN);
    s_txq[idx].ch = ch;
    s_txq[idx].p  = c;
    s_tx_count++;
    return ERR_OK;
}

static err_t sta_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (!s_sta_assoc) { s_tx_dropped++; return ERR_IF; }
    return wifi_enqueue_tx(ESP_C6_CH_WIFI_STA, p);
}

static err_t ap_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (!s_ap_up) { s_tx_dropped++; return ERR_IF; }
    return wifi_enqueue_tx(ESP_C6_CH_WIFI_AP, p);
}

static void fallback_mac(uint8_t mac[6], uint8_t tag) {
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    mac[0] = tag;
    memcpy(mac + 1, id.id + 3, 5);
}

static err_t sta_netif_init(struct netif *netif) {
    netif->name[0]    = 'w';
    netif->name[1]    = '0';
    netif->mtu        = 1500;
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif->output     = etharp_output;
    netif->linkoutput = sta_linkoutput;
    netif->hwaddr_len = 6;
    fallback_mac(netif->hwaddr, 0x0Au);
    return ERR_OK;
}

static err_t ap_netif_init(struct netif *netif) {
    netif->name[0]    = 'w';
    netif->name[1]    = '1';
    netif->mtu        = 1500;
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif->output     = etharp_output;
    netif->linkoutput = ap_linkoutput;
    netif->hwaddr_len = 6;
    fallback_mac(netif->hwaddr, 0x0Eu);
    return ERR_OK;
}

/* Called by esp_c6_spi_poll() when preparing a TX frame (dst=NULL peeks). */
static uint16_t wifi_tx_pop(uint8_t *ch_out, uint8_t *dst, uint16_t cap) {
    if (s_tx_count == 0) { return 0; }
    if (!dst) { return 1; }
    tx_item_t it = s_txq[s_tx_head];
    s_txq[s_tx_head].p = NULL;
    s_tx_head = (uint8_t)((s_tx_head + 1u) % WIFI_TXQ_LEN);
    s_tx_count--;
    if (!it.p) { return 0; }
    uint16_t len = it.p->tot_len;
    if (len > cap) {
        pbuf_free(it.p);
        s_tx_dropped++;
        return 0;
    }
    pbuf_copy_partial(it.p, dst, len, 0);
    pbuf_free(it.p);
    if (ch_out) { *ch_out = it.ch; }
    return len;
}

/* Called by esp_c6_spi_poll() (main loop) when a raw 802.3 frame arrives. */
static void wifi_rx_frame(int itf, const uint8_t *frame, uint16_t len) {
    struct netif *nif = (itf == 0) ? (s_sta_added ? &s_sta_if : NULL)
                                   : (s_ap_added  ? &s_ap_if  : NULL);
    if (!nif || !netif_is_up(nif) || !frame || len < 14) { return; }
    if (mdns_should_drop(frame, len)) { return; }
    struct pbuf *p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (!p) {
        s_rx_nomem++;
        return;
    }
    if (pbuf_take(p, frame, len) != ERR_OK) {
        pbuf_free(p);
        return;
    }
    if (nif->input(p, nif) != ERR_OK) {
        pbuf_free(p);
    }
}

/* --- C6 CTRL JSON helpers ------------------------------------------------ */

static bool send_ctrl_cmd(const char *json) {
    if (!esp_c6_spi_ready()) { return false; }
    size_t n = strlen(json);
    if (n == 0 || n > ESP_C6_MAX_PAYLOAD) { return false; }
    return esp_c6_spi_send_ctrl(json, (uint16_t)n);
}

static void parse_scan_done(const char *json) {
    s_scan_n = 0;
    const char *p = strstr(json, "\"aps\"");
    if (p) { p = strchr(p, '['); }
    if (!p) {
        s_scanning = false;
        s_scan_done = true;
        s_last_scan_end = now_ms();
        return;
    }
    p++;
    while (*p && s_scan_n < SCAN_MAX) {
        const char *obj = strchr(p, '{');
        if (!obj) { break; }
        /* Find matching closing brace (respecting quoted strings). */
        const char *q = obj + 1;
        bool in_str = false;
        while (*q) {
            if (*q == '\\' && in_str && q[1]) { q += 2; continue; }
            if (*q == '"') { in_str = !in_str; }
            else if (!in_str && *q == '}') { break; }
            q++;
        }
        if (*q != '}') { break; }

        char slice[200];
        size_t slen = (size_t)(q - obj + 1);
        if (slen >= sizeof slice) { slen = sizeof(slice) - 1u; }
        memcpy(slice, obj, slen);
        slice[slen] = '\0';

        char ssid[CFG_SSID_MAX + 1] = "";
        long rssi = -100, chan = 0, auth = 0;
        if (api_json_str(slice, "ssid", ssid, sizeof ssid) && ssid[0]) {
            (void)api_json_int(slice, "rssi", &rssi);
            (void)api_json_int(slice, "chan", &chan);
            (void)api_json_int(slice, "auth", &auth);
            bool dup = false;
            for (int i = 0; i < s_scan_n; i++) {
                if (strcmp(s_scan[i].ssid, ssid) == 0) {
                    if ((int16_t)rssi > s_scan[i].rssi) {
                        s_scan[i].rssi = (int16_t)rssi;
                        s_scan[i].chan = (uint8_t)chan;
                        s_scan[i].auth = (uint8_t)auth;
                    }
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                snprintf(s_scan[s_scan_n].ssid, sizeof s_scan[s_scan_n].ssid, "%s", ssid);
                s_scan[s_scan_n].rssi = (int16_t)rssi;
                s_scan[s_scan_n].chan = (uint8_t)chan;
                s_scan[s_scan_n].auth = (uint8_t)auth;
                s_scan_n++;
            }
        }
        p = q + 1;
    }

    s_scanning = false;
    s_scan_done = true;
    s_last_scan_end = now_ms();
    char ev[64];
    snprintf(ev, sizeof ev, "{\"count\":%d}", s_scan_n);
    if (pipe_ref_valid(s_scan_origin)) {
        (void)api_emit_to(s_scan_origin, s_scan_rid, "wifi.scan_done", ev);
    } else {
        api_emit("wifi.scan_done", ev);
    }
}

static void on_sta_lost(const char *why) {
    bool was_up = (s_state == ST_UP);
    s_sta_assoc = false;
    s_state = ST_IDLE;
    s_noip_since = 0;
    s_last_fail = now_ms();
    if (why && why[0]) {
        snprintf(s_last_error, sizeof s_last_error, "%s", why);
    }
    wifi_ll_stop();
    if (s_sta_added) {
        if (was_up) { mdns_remove_netif(&s_sta_if); }
        dhcp_stop(&s_sta_if);
        netif_set_link_down(&s_sta_if);
        netif_set_addr(&s_sta_if, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    }
    txq_flush(ESP_C6_CH_WIFI_STA);
    strcpy(s_ip_str, "0.0.0.0");
    if (was_up) {
        printf("wifi: STA lost (%s)\n", s_last_error[0] ? s_last_error : "disconnected");
        crashlog_record(CRASHLOG_CAT_WIFI, "sta_lost", s_last_error);
        uplink_reselect();
        wg_set_uplink(uplink_active());
    }
    emit_state();
}

static void on_sta_up(void) {
    uint64_t now = now_ms();
    snprintf(s_ip_str, sizeof s_ip_str, "%s", ip4addr_ntoa(netif_ip4_addr(&s_sta_if)));
    s_last_error[0] = '\0';
    if (s_state == ST_JOIN) {
        s_last_join_ms = (uint32_t)(now - s_join_start);
    }
    s_state = ST_UP;
    s_sta_ll_up_since = s_sta_ll ? now : 0;
    mdns_add_netif(&s_sta_if);
    uplink_reselect();
    wg_set_uplink(uplink_active());
    printf("wifi: STA up '%s' ip=%s (%lu ms)\n",
           s_cur_ssid, s_ip_str, (unsigned long)s_last_join_ms);
    emit_state();
}

static void on_ctrl_rx(const char *json, uint16_t len) {
    (void)len;
    char evt[32] = "";
    if (api_json_str(json, "evt", evt, sizeof evt)) {
        if (strcmp(evt, "wifi.scan_done") == 0) {
            parse_scan_done(json);
            return;
        }
        if (strcmp(evt, "wifi.sta") == 0) {
            bool up = false;
            if (!api_json_bool(json, "up", &up)) { return; }
            if (up) {
                char ssid[CFG_SSID_MAX + 1] = "";
                if (api_json_str(json, "ssid", ssid, sizeof ssid) && ssid[0]) {
                    snprintf(s_cur_ssid, sizeof s_cur_ssid, "%s", ssid);
                }
                long rssi = 0;
                if (api_json_int(json, "rssi", &rssi)) { s_rssi = (int)rssi; }
                s_sta_assoc = true;
                s_noip_since = now_ms();
                if (s_sta_added) {
                    netif_set_up(&s_sta_if);
                    netif_set_link_up(&s_sta_if);
                    dhcp_start(&s_sta_if);
                }
                if (s_state == ST_IDLE) {
                    s_state = ST_JOIN;
                    s_join_start = now_ms();
                }
                printf("wifi: C6 STA associated to '%s' (rssi=%d)\n", s_cur_ssid, s_rssi);
            } else {
                long reason = 0;
                (void)api_json_int(json, "reason", &reason);
                char why[40];
                snprintf(why, sizeof why, "disconnected (reason %ld)", reason);
                on_sta_lost(why);
            }
            return;
        }
        if (strcmp(evt, "wifi.ap") == 0) {
            bool up = false;
            if (api_json_bool(json, "up", &up)) {
                s_ap_up = up;
            }
            return;
        }
        return;
    }

    char op[32] = "";
    if (api_json_str(json, "op", op, sizeof op)) {
        if (strcmp(op, "wifi.status") == 0) {
            long clients = 0, rssi = 0;
            if (api_json_int(json, "ap_clients", &clients)) { s_ap_clients = (int)clients; }
            if (api_json_int(json, "rssi", &rssi)) { s_rssi = (int)rssi; }
        } else if (strcmp(op, "wifi.scan") == 0) {
            bool ok = false;
            if (api_json_bool(json, "ok", &ok) && !ok) {
                s_scanning = false;
                s_last_scan_end = now_ms();
            }
        }
    }
}

/* --- SoftAP & STA control actions ---------------------------------------- */

static void start_ap(void) {
#if CONFIG_NET_WIFI_AP
    if (s_ap_req) { return; }
    const char *ssid = cfg_ap_ssid();
    const char *psk  = cfg_ap_psk();
    char esc_s[CFG_SSID_MAX * 2 + 4];
    char esc_p[CFG_PSK_MAX * 2 + 4];
    api_json_escape(esc_s, sizeof esc_s, ssid);
    api_json_escape(esc_p, sizeof esc_p, psk);
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "{\"op\":\"wifi.ap_start\",\"ssid\":\"%s\",\"pass\":\"%s\",\"chan\":6}",
             esc_s, esc_p);
    if (!send_ctrl_cmd(cmd)) { return; }

    ip4_addr_t gw, mask;
    IP4_ADDR(&gw, AP_IP0, AP_IP1, AP_IP2, AP_IP3);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    if (s_ap_added) {
        netif_set_addr(&s_ap_if, &gw, &mask, &gw);
        netif_set_up(&s_ap_if);
        netif_set_link_up(&s_ap_if);
        if (!s_ap_dhcp_on) {
            dhcp_server_init(&s_ap_dhcp, &s_ap_if, (const ip_addr_t *)&gw, (const ip_addr_t *)&mask);
            s_ap_dhcp_on = true;
        }
        mdns_add_netif(&s_ap_if);
    }
    s_ap_req = true;
    s_ap_up = true;
    s_ap_clients = 0;
    s_ap_changed = now_ms();
    uplink_reselect();
    printf("wifi: C6 SoftAP up '%s' at %d.%d.%d.%d\n", ssid, AP_IP0, AP_IP1, AP_IP2, AP_IP3);
    emit_state();
#endif
}

static void stop_ap(void) {
    if (!s_ap_req && !s_ap_up) { return; }
    s_ap_req = false;
    s_ap_up = false;
    s_ap_clients = 0;
    s_ap_changed = now_ms();
    if (s_ap_added) {
        mdns_remove_netif(&s_ap_if);
        if (s_ap_dhcp_on) {
            dhcp_server_deinit(&s_ap_dhcp);
            s_ap_dhcp_on = false;
        }
        netif_set_link_down(&s_ap_if);
        netif_set_down(&s_ap_if);
    }
    txq_flush(ESP_C6_CH_WIFI_AP);
    (void)send_ctrl_cmd("{\"op\":\"wifi.ap_stop\"}");
    printf("wifi: C6 SoftAP down\n");
    emit_state();
}

static bool ap_wanted(uint64_t now) {
#if !CONFIG_NET_WIFI_AP
    (void)now;
    return false;
#else
    const char *m = active_mode();
    if (strcmp(m, "ap") == 0 || strcmp(m, "both") == 0) { return true; }
    if (strcmp(m, "auto") != 0) { return false; }
    if (!timed_out(now, s_recover_ms, WIFI_AP_GRACE_MS)) { return false; }
    return s_state != ST_UP;
#endif
}

static void begin_scan(void) {
    if (s_scanning || !esp_c6_spi_ready()) { return; }
    if (!send_ctrl_cmd("{\"op\":\"wifi.scan\"}")) { return; }
    s_scan_n = 0;
    s_scan_done = false;
    s_scanning = true;
    s_scan_start = now_ms();
}

static void begin_join(const char *ssid, const char *psk) {
    if (!ssid || !ssid[0] || !esp_c6_spi_ready()) {
        s_state = ST_IDLE;
        return;
    }
    char esc_s[CFG_SSID_MAX * 2 + 4];
    char esc_p[CFG_PSK_MAX * 2 + 4];
    api_json_escape(esc_s, sizeof esc_s, ssid);
    api_json_escape(esc_p, sizeof esc_p, psk ? psk : "");
    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "{\"op\":\"wifi.join\",\"ssid\":\"%s\",\"pass\":\"%s\"}",
             esc_s, esc_p);
    if (!send_ctrl_cmd(cmd)) {
        snprintf(s_last_error, sizeof s_last_error, "c6 busy");
        s_last_fail = now_ms();
        s_state = ST_IDLE;
        return;
    }
    snprintf(s_cur_ssid, sizeof s_cur_ssid, "%s", ssid);
    s_sta_assoc = false;
    s_join_start = now_ms();
    s_noip_since = 0;
    wifi_ll_stop();
    s_state = ST_JOIN;
    printf("wifi: C6 joining '%s'\n", ssid);
    emit_state();
}

static const cfg_net_t *known_in_scan(void) {
    const cfg_net_t *best = NULL;
    int16_t best_rssi = -32768;
    for (int i = 0; i < s_scan_n; i++) {
        const cfg_net_t *k = cfg_net_find(s_scan[i].ssid);
        if (k && s_scan[i].rssi > best_rssi) {
            best = k;
            best_rssi = s_scan[i].rssi;
        }
    }
    return best;
}

static bool want_idle_scan(uint64_t now) {
    if (!timed_out(now, s_recover_ms, WIFI_BOOT_MS)) {
        return s_last_scan_end == 0 || timed_out(now, s_last_scan_end, 3000u);
    }
    return timed_out(now, s_last_scan_end, WIFI_IDLE_RESCAN_MS);
}

/* --- public wifi.h contract ---------------------------------------------- */

bool wifi_init(void) {
    cfg_seed_defaults();
    s_boot_ms = now_ms();
    s_recover_ms = s_boot_ms;

    esp_c6_spi_set_ctrl_cb(on_ctrl_rx);
    esp_c6_spi_set_wifi_cbs(wifi_rx_frame, wifi_tx_pop);

    if (!s_sta_added &&
        netif_add(&s_sta_if, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL,
                  sta_netif_init, ethernet_input)) {
        s_sta_added = true;
        netif_set_hostname(&s_sta_if, mdns_hostname());
    }
    if (!s_ap_added &&
        netif_add(&s_ap_if, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL,
                  ap_netif_init, ethernet_input)) {
        s_ap_added = true;
        netif_set_hostname(&s_ap_if, mdns_hostname());
    }

    s_driver_up = s_sta_added;
    printf("wifi: ESP32-C6 L2 netifs w0/w1 registered (waiting for C6 hello)\n");
    return s_driver_up;
}

void wifi_poll(void) {
    esp_c6_spi_poll();
    sys_check_timeouts();

    if (!s_driver_up) { return; }

    uint64_t now = now_ms();

    /* Detect C6 quiesce/offline vs fresh online handshake. */
    if (!esp_c6_spi_ready()) {
        if (s_state != ST_IDLE || s_sta_assoc) {
            on_sta_lost("c6 offline");
        }
        if (s_ap_req || s_ap_up) {
            stop_ap();
        }
        s_scanning = false;
        return;
    }

    uint32_t ep = esp_c6_spi_epoch();
    if (ep != s_last_epoch) {
        s_last_epoch = ep;
        uint8_t sta_m[6], ap_m[6];
        if (esp_c6_spi_get_macs(sta_m, ap_m, NULL)) {
            if (s_sta_added) { memcpy(s_sta_if.hwaddr, sta_m, 6); }
            if (s_ap_added)  { memcpy(s_ap_if.hwaddr,  ap_m,  6); }
        }
        s_state = ST_IDLE;
        s_sta_assoc = false;
        s_ap_req = false;
        s_ap_up = false;
        s_scanning = false;
        s_scan_done = false;
        s_last_fail = 0;
        s_last_scan_end = 0;
        s_recover_ms = now;
        s_pending_mode = true;
        if (!wifi_is_off() && cfg_net_count() > 0) {
            const char *m = active_mode();
            bool sta_ok = (strcmp(m, "sta") == 0 || strcmp(m, "auto") == 0 || strcmp(m, "both") == 0);
            if (sta_ok && s_cur_ssid[0] && cfg_net_find(s_cur_ssid)) {
                snprintf(s_pending_ssid, sizeof s_pending_ssid, "%s", s_cur_ssid);
                s_pending_join = true;
            } else {
                s_pending_scan = true;
            }
        }
    }

    /* Mode off: keep both STA and AP down. */
    if (wifi_is_off()) {
        if (s_ap_req || s_ap_up) { stop_ap(); }
        if (s_state != ST_IDLE || s_sta_assoc) {
            (void)send_ctrl_cmd("{\"op\":\"wifi.disconnect\"}");
            on_sta_lost("");
        }
        s_pending_scan = false;
        s_pending_join = false;
        s_pending_mode = false;
        return;
    }

    /* Apply explicit mode / AP config changes. */
    if (s_pending_mode) {
        s_pending_mode = false;
        s_ap_changed = 0;
        const char *m = active_mode();
        if (strcmp(m, "ap") == 0 && (s_state != ST_IDLE || s_sta_assoc)) {
            (void)send_ctrl_cmd("{\"op\":\"wifi.disconnect\"}");
            on_sta_lost("");
        }
    }

    /* Drive SoftAP service toward ap_wanted(). */
    bool want_ap = ap_wanted(now);
    if (want_ap != s_ap_req && (s_ap_changed == 0 || timed_out(now, s_ap_changed, WIFI_AP_HOLD_MS))) {
        if (want_ap) { start_ap(); }
        else         { stop_ap(); }
    }

    /* Scan timeout guard. */
    if (s_scanning && timed_out(now, s_scan_start, WIFI_SCAN_MS)) {
        s_scanning = false;
        s_last_scan_end = now;
    }

    /* Drain pending explicit scan. */
    if (s_pending_scan && !s_scanning) {
        s_pending_scan = false;
        begin_scan();
    }

    /* Drain pending explicit join. */
    if (s_pending_join && !s_scanning) {
        s_pending_join = false;
        const cfg_net_t *k = cfg_net_find(s_pending_ssid);
        if (k) { begin_join(k->ssid, k->psk); }
    }

    /* Periodic status poll for AP clients / RSSI. */
    uint64_t poll_iv = s_ap_up ? WIFI_AP_POLL_MS : WIFI_STATUS_POLL_MS;
    if ((s_state == ST_UP || s_ap_up) && !s_scanning && timed_out(now, s_status_poll_at, poll_iv)) {
        s_status_poll_at = now;
        (void)send_ctrl_cmd("{\"op\":\"wifi.status\"}");
    }

    /* Station state machine (runs in auto, sta, both). */
    const char *m = active_mode();
    bool sta_allowed = (strcmp(m, "sta") == 0 || strcmp(m, "auto") == 0 || strcmp(m, "both") == 0);
    if (!sta_allowed) { return; }

    switch (s_state) {
    case ST_IDLE:
        if (cfg_net_count() == 0) { break; }
        if (s_last_fail && !timed_out(now, s_last_fail, WIFI_RETRY_MS)) { break; }
        if (s_scan_done && !s_scanning) {
            s_scan_done = false;
            const cfg_net_t *k = known_in_scan();
            if (k) {
                begin_join(k->ssid, k->psk);
            } else if (want_idle_scan(now)) {
                s_pending_scan = true;
            }
        } else if (!s_scanning && want_idle_scan(now)) {
            s_pending_scan = true;
        }
        break;

    case ST_JOIN:
        if (s_sta_assoc && s_sta_added) {
            if (!ip4_addr_isany_val(*netif_ip4_addr(&s_sta_if))) {
                on_sta_up();
                break;
            }
            if (!s_noip_since) { s_noip_since = now; }
            if (!s_sta_ll && timed_out(now, s_noip_since, ETH_LL_AFTER_MS)) {
                s_sta_ll = true;
                s_ll_kick = now;
                autoip_start(&s_sta_if);
                printf("wifi: no DHCP lease after %u s -- adding link-local\n",
                       ETH_LL_AFTER_MS / 1000u);
            } else if (s_sta_ll && timed_out(now, s_ll_kick, ETH_DHCP_KICK_MS)) {
                s_ll_kick = now;
                dhcp_start(&s_sta_if);
            }
            if (!s_sta_ll && timed_out(now, s_join_start, WIFI_JOIN_MS + WIFI_DHCP_MS)) {
                (void)send_ctrl_cmd("{\"op\":\"wifi.disconnect\"}");
                on_sta_lost("dhcp timeout");
            }
        } else if (timed_out(now, s_join_start, WIFI_JOIN_MS)) {
            (void)send_ctrl_cmd("{\"op\":\"wifi.disconnect\"}");
            on_sta_lost("association timeout");
        }
        break;

    case ST_UP:
        if (!s_sta_assoc || !netif_is_link_up(&s_sta_if)) {
            on_sta_lost("link lost");
            break;
        }
        if (s_sta_ll && dhcp_supplied_address(&s_sta_if)) {
            wifi_ll_stop();
            snprintf(s_ip_str, sizeof s_ip_str, "%s", ip4addr_ntoa(netif_ip4_addr(&s_sta_if)));
            printf("wifi: DHCP lease %s replaced link-local\n", s_ip_str);
            mdns_announce_all();
            uplink_reselect();
        } else {
            char cur_ip[16];
            ip4addr_ntoa_r(netif_ip4_addr(&s_sta_if), cur_ip, sizeof cur_ip);
            if (strcmp(cur_ip, s_ip_str) != 0) {
                snprintf(s_ip_str, sizeof s_ip_str, "%s", cur_ip);
                printf("wifi: IP changed to %s\n", s_ip_str);
                mdns_announce_all();
                uplink_reselect();
            }
            if (s_sta_ll && s_sta_ll_up_since &&
                timed_out(now, s_sta_ll_up_since, WIFI_AUTOIP_MAX_MS) &&
                cfg_net_count() > 0) {
                (void)send_ctrl_cmd("{\"op\":\"wifi.disconnect\"}");
                on_sta_lost("autoip timeout");
                s_pending_scan = true;
                break;
            }
            if (s_sta_ll && timed_out(now, s_ll_kick, ETH_DHCP_KICK_MS)) {
                s_ll_kick = now;
                dhcp_start(&s_sta_if);
            }
        }
        break;
    }
}

bool        wifi_is_up(void)         { return s_state == ST_UP; }
bool        wifi_ap_up(void)         { return s_ap_up; }
const char *wifi_ip(void)            { return s_ip_str; }
bool        wifi_is_off(void)        { return strcmp(active_mode(), "off") == 0; }
bool        wifi_scanning(void)      { return s_scanning; }
const char *wifi_coex(void)          { return cfg_coex(); }
bool        wifi_set_coex(const char *name) { return cfg_set_coex(name); }

bool wifi_mode_built(const char *m) {
    if (!m) { return false; }
    if (strcmp(m, "off") == 0) { return true; }
#if CONFIG_NET_WIFI_STA
    if (strcmp(m, "sta") == 0 || strcmp(m, "auto") == 0) { return true; }
#endif
#if CONFIG_NET_WIFI_AP
    if (strcmp(m, "ap") == 0) { return true; }
#endif
#if CONFIG_NET_WIFI_STA && CONFIG_NET_WIFI_AP
    if (strcmp(m, "both") == 0) { return true; }
#endif
    return false;
}

bool wifi_scan_start(void) {
    s_scan_origin = api_current_pipe();
    s_scan_rid    = api_current_rpc_id();
    if (!s_driver_up || !esp_c6_spi_ready() || s_scanning || wifi_is_off()) { return false; }
    s_pending_scan = true;
    return true;
}

bool wifi_connect(const char *ssid, const char *psk) {
    if (!ssid || !ssid[0]) { return false; }
    if (!cfg_net_put(ssid, psk)) { return false; }
    snprintf(s_pending_ssid, sizeof s_pending_ssid, "%s", ssid);
    s_pending_join = true;
    return true;
}

void wifi_apply_mode(void) {
    s_pending_mode = true;
}

/* ESP32-C6 runs hardware Wi-Fi 6 + BLE 5.3 coexistence on-chip, so Wi-Fi does
 * not need to block BLE during boot or scans (only launch_radio_hold applies). */
bool wifi_bt_hold_base(void)  { return false; }
bool wifi_bt_hold(void)       { return launch_radio_hold(); }
bool wifi_bt_scan_pause(void) { return false; }

struct netif *wifi_uplink_netif(void) {
    return (s_state == ST_UP && s_sta_added) ? &s_sta_if : NULL;
}

struct netif *wifi_fallback_netif(void) {
    return (s_sta_added && !wifi_is_off()) ? &s_sta_if : NULL;
}

/* --- JSON & diagnostics -------------------------------------------------- */

static const char *auth_name(uint8_t a) {
    switch (a) {
    case 0: return "open";
    case 1: return "wep";
    case 2: return "wpa";
    case 3: return "wpa2";
    case 4: return "wpa2-mixed";
    case 6: return "wpa3";
    case 7: return "wpa2-wpa3";
    default: return "wpa2";
    }
}

static const char *mode_name(void) {
    if (!s_driver_up || !esp_c6_spi_ready()) { return "down"; }
    switch (s_state) {
    case ST_UP:   return "sta";
    case ST_JOIN: return "connecting";
    default:      return (s_ap_up && strcmp(active_mode(), "ap") == 0) ? "ap" : "idle";
    }
}

int wifi_status_json(char *buf, size_t cap) {
    return snprintf(buf, cap,
                    "{\"ok\":true,\"driver\":%s,\"mode\":\"%s\",\"want\":\"%s\","
                    "\"ssid\":\"%s\",\"ip\":\"%s\",\"ap\":%s,\"ap_ip\":\"%s\","
                    "\"ap_ssid\":\"%s\",\"ap_psk\":\"%s\","
                    "\"ap_clients\":%d,\"scanning\":%s,\"error\":\"%s\","
                    "\"radio_join\":\"0x%04x\",\"link\":%s,\"dhcp\":%d,"
                    "\"join_deferred\":false,\"fw_rejoins\":0,"
                    "\"bt_window\":\"n/a\",\"bt_windows\":0,\"bt_windows_ok\":0,"
                    "\"bt_window_next_s\":0,\"coex\":\"%s\",\"last_join_ms\":%lu,"
                    "\"last_join_links\":0,\"live_joins_ok\":0,\"live_joins_fail\":0}",
                    (s_driver_up && esp_c6_spi_ready()) ? "true" : "false",
                    mode_name(), cfg_mode(),
                    s_cur_ssid, s_ip_str,
                    s_ap_up ? "true" : "false", s_ap_up ? "192.168.4.1" : "",
                    cfg_ap_ssid(), cfg_ap_psk(),
                    s_ap_clients, s_scanning ? "true" : "false", s_last_error,
                    (unsigned)esp_c6_spi_flags(),
                    (s_sta_added && netif_is_link_up(&s_sta_if)) ? "true" : "false",
                    (s_sta_added && netif_dhcp_data(&s_sta_if)) ? (int)netif_dhcp_data(&s_sta_if)->state : -1,
                    wifi_coex(), (unsigned long)s_last_join_ms);
}

int wifi_networks_json(char *buf, size_t cap) {
    size_t n = 0;
    n += (size_t)snprintf(buf + n, cap - n, "{\"ok\":true,\"networks\":[");
    for (int i = 0; i < cfg_net_count() && n + 128 < cap; i++) {
        const cfg_net_t *k = cfg_net_at(i);
        n += (size_t)snprintf(buf + n, cap - n, "%s{\"ssid\":\"%s\",\"psk\":\"%s\",\"current\":%s}",
                              i ? "," : "", k->ssid, k->psk,
                              strcmp(k->ssid, s_cur_ssid) == 0 ? "true" : "false");
    }
    n += (size_t)snprintf(buf + n, cap - n, "]}");
    return (int)n;
}

int wifi_scan_json(char *buf, size_t cap) {
    size_t n = 0;
    n += (size_t)snprintf(buf + n, cap - n, "{\"ok\":true,\"scanning\":%s,\"aps\":[",
                          s_scanning ? "true" : "false");
    for (int i = 0; i < s_scan_n && n + 96 < cap; i++) {
        n += (size_t)snprintf(buf + n, cap - n,
                              "%s{\"ssid\":\"%s\",\"rssi\":%d,\"chan\":%u,\"auth\":\"%s\","
                              "\"known\":%s}",
                              i ? "," : "", s_scan[i].ssid, s_scan[i].rssi, s_scan[i].chan,
                              auth_name(s_scan[i].auth),
                              cfg_net_find(s_scan[i].ssid) ? "true" : "false");
    }
    n += (size_t)snprintf(buf + n, cap - n, "]}");
    return (int)n;
}

void wifi_diag_snap(wifi_diag_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    if (!s_driver_up || !esp_c6_spi_ready()) {
        out->mode = 0;
    } else if (s_state == ST_UP) {
        out->mode = 3;
    } else if (s_state == ST_JOIN) {
        out->mode = 2;
    } else if (s_ap_up) {
        out->mode = 4;
    } else {
        out->mode = 1;
    }
    out->driver_up        = s_driver_up && esp_c6_spi_ready();
    out->ap_up            = s_ap_up;
    out->scanning         = s_scanning;
    out->radio_join_state = (uint32_t)esp_c6_spi_flags();
    out->last_join_ms     = s_last_join_ms;
    if (s_sta_added) {
        out->link_up    = netif_is_link_up(&s_sta_if);
        out->ip4        = ip4_addr_get_u32(netif_ip4_addr(&s_sta_if));
        out->dhcp_state = netif_dhcp_data(&s_sta_if) ? (int8_t)netif_dhcp_data(&s_sta_if)->state : -1;
    } else {
        out->dhcp_state = -1;
    }
    snprintf(out->ssid, sizeof out->ssid, "%s", s_cur_ssid);
    snprintf(out->last_error, sizeof out->last_error, "%s", s_last_error);
}

#endif /* CONFIG_NET_WIFI && CONFIG_RADIO_ESP_C6 */
