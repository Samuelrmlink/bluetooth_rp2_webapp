/*
 * WireGuard VPN tunnel (wireguard-lwip) on ESP32-C5 / ESP32-C6.
 *
 * Mirrors src/net/wg.c:
 *   - Config lives in cfg/wireguard.json on LittleFS (hidden from /api/fs).
 *   - Persisted boot counter in var/wg_epoch.bin offsets TAI64N so OTA reboots
 *     never trigger anti-replay lockout on the server.
 *   - NEVER calls netif_set_default(&wg_netif): Wi-Fi, Ethernet, and BLE stay
 *     reachable regardless of tunnel state.
 *   - All lwIP calls run under LOCK_TCPIP_CORE() / UNLOCK_TCPIP_CORE().
 */
#include "wg_c5.h"

#if CONFIG_BTGW_WIREGUARD

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"

#include "wireguard.h"
#include "wireguardif.h"

#include "fs_lfs.h"
#include "http_api.h"
#include "wifi_sta.h"

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_int(const char *json, const char *path, int64_t *out);

static const char *TAG = "wg_c5";

#define WG_CFG_PATH            "cfg/wireguard.json"
#define WG_EPOCH_PATH          "var/wg_epoch.bin"
#define WG_EPOCH_SHIFT         26
#define WG_KEY_B64             48
#define WG_PASSIVE_KEEPALIVE_S 10
#define WG_CONFIRM_MARGIN_S    3
#define WG_RETRY_MS            15000u

static uint64_t s_tai64n_offset_s;
static uint32_t s_boot_count;

/* ---- Platform hooks required by wireguard-lwip ---------------------------- */

uint32_t wireguard_sys_now(void) {
    return sys_now();
}

void wireguard_random_bytes(void *bytes, size_t size) {
    esp_fill_random(bytes, size);
}

void wireguard_tai64n_now(uint8_t *output) {
    uint64_t millis  = (uint64_t)esp_timer_get_time() / 1000ULL;
    uint64_t seconds = 0x400000000000000aULL + s_tai64n_offset_s + (millis / 1000ULL);
    uint32_t nanos   = (uint32_t)((millis % 1000ULL) * 1000000ULL);
    for (int i = 0; i < 8; i++) { output[i] = (uint8_t)(seconds >> (56 - 8 * i)); }
    for (int i = 0; i < 4; i++) { output[8 + i] = (uint8_t)(nanos >> (24 - 8 * i)); }
}

bool wireguard_is_under_load(void) {
    return false;
}

static uint32_t now_ms(void) {
    return (uint32_t)((uint64_t)esp_timer_get_time() / 1000ULL);
}

static void wg_bump_epoch(void) {
    uint32_t count = 0;
    uint8_t b[4] = {0};
    size_t got = 0;
    if (fs_read_file(WG_EPOCH_PATH, b, sizeof b, &got) == 0 && got == 4u) {
        count = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    }
    count++;
    b[0] = (uint8_t)count;
    b[1] = (uint8_t)(count >> 8);
    b[2] = (uint8_t)(count >> 16);
    b[3] = (uint8_t)(count >> 24);
    if (fs_write_file(WG_EPOCH_PATH, b, sizeof b) != 0) {
        ESP_LOGW(TAG, "could not persist %s (epoch offset still applied)", WG_EPOCH_PATH);
    }
    s_boot_count      = count;
    s_tai64n_offset_s = (uint64_t)count << WG_EPOCH_SHIFT;
    ESP_LOGI(TAG, "boot #%lu, tai64n offset %llu s",
             (unsigned long)count, (unsigned long long)s_tai64n_offset_s);
}

/* ---- Config & state ------------------------------------------------------- */

typedef struct {
    bool      present;
    char      private_key[WG_KEY_B64];
    char      peer_public_key[WG_KEY_B64];
    uint8_t   psk[32];
    bool      have_psk;
    ip_addr_t address, netmask;
    ip_addr_t allowed_ip, allowed_mask;
    ip_addr_t endpoint;
    uint16_t  endpoint_port;
    uint16_t  listen_port;
    uint16_t  keepalive;
    ip_addr_t probe_ip;
} wg_cfg_t;

static wg_cfg_t        s_cfg;
static struct netif    s_netif;
static bool            s_netif_added;
static bool            s_boot_tried;
static uint8_t         s_peer_idx = WIREGUARDIF_INVALID_INDEX;
static uint64_t        s_rx_bytes, s_tx_bytes;
static uint32_t        s_connect_attempts, s_handshakes;
static uint32_t        s_last_handshake_ms;
static uint32_t        s_last_keypair_ms;
static uint32_t        s_last_connect_try;
static uint32_t        s_last_probe_ms;
static bool            s_was_connected;
static bool            s_was_confirmed;
static bool            s_uplink_paused;
static netif_output_fn s_inner_output;
static struct udp_pcb *s_probe_pcb;

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

static bool b64_decode32(const char *in, uint8_t out[32]) {
    uint32_t acc = 0;
    int bits = 0, n = 0;
    for (const char *p = in; *p && *p != '='; p++) {
        int v = b64_val(*p);
        if (v < 0) { return false; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= 32) { return false; }
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    return n == 32;
}

static bool ip_field(const char *json, const char *key, ip_addr_t *out, const char *dflt) {
    char s[48];
    if (!pex_json_str(json, key, s, sizeof s)) {
        if (!dflt) { return false; }
        snprintf(s, sizeof s, "%s", dflt);
    }
    return ipaddr_aton(s, out) != 0;
}

static bool load_cfg(void) {
    memset(&s_cfg, 0, sizeof s_cfg);
    char *buf = (char *)malloc(768u);
    if (!buf) {
        ESP_LOGW(TAG, "out of memory reading %s", WG_CFG_PATH);
        return false;
    }
    size_t got = 0;
    if (fs_read_file(WG_CFG_PATH, buf, 767u, &got) != 0 || got == 0u) {
        free(buf);
        return false;
    }
    buf[got] = '\0';

    if (!pex_json_str(buf, "private_key", s_cfg.private_key, sizeof s_cfg.private_key)) {
        ESP_LOGW(TAG, "%s missing private_key", WG_CFG_PATH);
        memset(buf, 0, got);
        free(buf);
        return false;
    }
    if (!pex_json_str(buf, "peer_public_key", s_cfg.peer_public_key, sizeof s_cfg.peer_public_key)) {
        ESP_LOGW(TAG, "%s missing peer_public_key", WG_CFG_PATH);
        memset(buf, 0, got);
        free(buf);
        return false;
    }
    char psk_b64[WG_KEY_B64];
    if (pex_json_str(buf, "preshared_key", psk_b64, sizeof psk_b64) && psk_b64[0]) {
        if (!b64_decode32(psk_b64, s_cfg.psk)) {
            ESP_LOGW(TAG, "invalid preshared_key");
            memset(psk_b64, 0, sizeof psk_b64);
            memset(buf, 0, got);
            free(buf);
            return false;
        }
        memset(psk_b64, 0, sizeof psk_b64);
        s_cfg.have_psk = true;
    }

    if (!ip_field(buf, "address", &s_cfg.address, NULL)) {
        ESP_LOGW(TAG, "%s missing address", WG_CFG_PATH);
        memset(buf, 0, got);
        free(buf);
        return false;
    }
    ip_field(buf, "netmask", &s_cfg.netmask, "255.255.255.0");
    ip_field(buf, "allowed_ip", &s_cfg.allowed_ip, "0.0.0.0");
    ip_field(buf, "allowed_mask", &s_cfg.allowed_mask, "0.0.0.0");
    if (!ip_field(buf, "endpoint", &s_cfg.endpoint, NULL)) {
        ESP_LOGW(TAG, "%s endpoint must be an IPv4 address", WG_CFG_PATH);
        memset(buf, 0, got);
        free(buf);
        return false;
    }

    int64_t iv = 0;
    s_cfg.endpoint_port = pex_json_int(buf, "endpoint_port", &iv) ? (uint16_t)iv : WIREGUARDIF_DEFAULT_PORT;
    s_cfg.listen_port   = pex_json_int(buf, "listen_port", &iv)   ? (uint16_t)iv : WIREGUARDIF_DEFAULT_PORT;
    s_cfg.keepalive     = pex_json_int(buf, "keepalive", &iv)     ? (uint16_t)iv : 25u;

    {
        ip4_addr_t d;
        ip4_addr_set_u32(&d, (ip4_addr_get_u32(ip_2_ip4(&s_cfg.address)) &
                              ip4_addr_get_u32(ip_2_ip4(&s_cfg.netmask))) | PP_HTONL(1u));
        char dflt[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(&d, dflt, sizeof dflt);
        ip_field(buf, "probe_ip", &s_cfg.probe_ip, dflt);
        if (ip_addr_cmp(&s_cfg.probe_ip, &s_cfg.address)) {
            ip_addr_set_any(false, &s_cfg.probe_ip);
        }
    }
    memset(buf, 0, got);
    free(buf);
    s_cfg.present = true;
    return true;
}

static err_t wg_count_input(struct pbuf *p, struct netif *inp) {
    if (p) { s_rx_bytes += p->tot_len; }
    return ip_input(p, inp);
}

static err_t wg_count_output(struct netif *netif, struct pbuf *p, const ip4_addr_t *ipaddr) {
    if (p) { s_tx_bytes += p->tot_len; }
    return s_inner_output ? s_inner_output(netif, p, ipaddr) : ERR_IF;
}

/* Caller holds LOCK_TCPIP_CORE(). */
static struct wireguard_peer *peer0_locked(void) {
    if (!s_netif_added || !s_netif.state) { return NULL; }
    struct wireguard_device *dev = (struct wireguard_device *)s_netif.state;
    struct wireguard_peer *pr = &dev->peers[0];
    return pr->valid ? pr : NULL;
}

/* Caller holds LOCK_TCPIP_CORE(). */
static bool any_uplink_up_locked(void) {
    if (wifi_has_addr()) { return true; }
    for (struct netif *n = netif_list; n != NULL; n = n->next) {
        if (n == &s_netif) { continue; }
        if (n->name[0] == 'l' && n->name[1] == 'o') { continue; }
        if (n->name[0] == 'a' && n->name[1] == 'p') { continue; }
        if (netif_is_up(n) && netif_is_link_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n))) {
            return true;
        }
    }
    return false;
}

/* Caller holds LOCK_TCPIP_CORE(). */
static bool is_confirmed_locked(void) {
    if (!s_cfg.present || !s_netif_added || s_peer_idx == WIREGUARDIF_INVALID_INDEX) { return false; }
    if (s_cfg.keepalive == 0u) { return false; }
    const struct wireguard_peer *pr = peer0_locked();
    if (!pr) { return false; }
    uint32_t last = pr->last_rx;
    if (pr->curr_keypair.valid && (int32_t)(pr->curr_keypair.keypair_millis - last) > 0) {
        last = pr->curr_keypair.keypair_millis;
    }
    if (!last) { return false; }
    uint32_t window = ((uint32_t)s_cfg.keepalive + WG_PASSIVE_KEEPALIVE_S + WG_CONFIRM_MARGIN_S) * 1000u;
    return (uint32_t)(sys_now() - last) < window;
}

static void emit_state(bool connected, bool confirmed) {
    char buf[64];
    snprintf(buf, sizeof buf, "{\"connected\":%s,\"confirmed\":%s}",
             connected ? "true" : "false", confirmed ? "true" : "false");
    http_api_emit("wg.state", buf);
}

static void wg_down_locked(void) {
    if (!s_netif_added || s_peer_idx == WIREGUARDIF_INVALID_INDEX) { return; }
    wireguardif_disconnect(&s_netif, s_peer_idx);
    wireguardif_remove_peer(&s_netif, s_peer_idx);
    s_peer_idx = WIREGUARDIF_INVALID_INDEX;
    netif_set_down(&s_netif);
    s_was_connected    = false;
    s_was_confirmed    = false;
    s_uplink_paused    = false;
    s_last_connect_try = 0u;
    s_last_keypair_ms  = 0u;
}

void wg_c5_down(void) {
    LOCK_TCPIP_CORE();
    wg_down_locked();
    UNLOCK_TCPIP_CORE();
}

static bool attach_peer_locked(void) {
    struct wireguardif_peer peer;
    wireguardif_peer_init(&peer);
    peer.public_key    = s_cfg.peer_public_key;
    peer.preshared_key = s_cfg.have_psk ? s_cfg.psk : NULL;
    peer.allowed_ip    = s_cfg.allowed_ip;
    peer.allowed_mask  = s_cfg.allowed_mask;
    peer.endpoint_ip   = s_cfg.endpoint;
    peer.endport_port  = s_cfg.endpoint_port;
    peer.keep_alive    = s_cfg.keepalive;

    if (wireguardif_add_peer(&s_netif, &peer, &s_peer_idx) != ERR_OK ||
        s_peer_idx == WIREGUARDIF_INVALID_INDEX) {
        ESP_LOGW(TAG, "add_peer failed");
        s_peer_idx = WIREGUARDIF_INVALID_INDEX;
        return false;
    }
    netif_set_up(&s_netif);
    return true;
}

bool wg_c5_up(void) {
    s_boot_tried = true;
    wg_c5_down();
    if (!load_cfg()) { return false; }

    if (s_boot_count == 0u) {
        wg_bump_epoch();
    }

    LOCK_TCPIP_CORE();
    if (!s_netif_added) {
        static struct wireguardif_init_data init;
        init.private_key = s_cfg.private_key;
        init.listen_port = s_cfg.listen_port;
        init.bind_netif  = NULL;

        if (!netif_add(&s_netif, ip_2_ip4(&s_cfg.address), ip_2_ip4(&s_cfg.netmask),
                       ip_2_ip4(&s_cfg.address), &init, &wireguardif_init, &wg_count_input)) {
            UNLOCK_TCPIP_CORE();
            ESP_LOGW(TAG, "netif_add failed");
            return false;
        }
        s_netif_added  = true;
        s_inner_output = s_netif.output;
        s_netif.output = wg_count_output;

        s_probe_pcb = udp_new();
        if (s_probe_pcb) { udp_bind(s_probe_pcb, IP_ADDR_ANY, 0); }
        /* Deliberately NEVER call netif_set_default(&s_netif). */
    } else {
        netif_set_addr(&s_netif, ip_2_ip4(&s_cfg.address), ip_2_ip4(&s_cfg.netmask),
                       ip_2_ip4(&s_cfg.address));
    }

    bool ok = attach_peer_locked();
    UNLOCK_TCPIP_CORE();
    if (!ok) { return false; }

    char a[IP4ADDR_STRLEN_MAX], m[IP4ADDR_STRLEN_MAX], e[IP4ADDR_STRLEN_MAX];
    ip4addr_ntoa_r(ip_2_ip4(&s_cfg.address), a, sizeof a);
    ip4addr_ntoa_r(ip_2_ip4(&s_cfg.netmask), m, sizeof m);
    ip4addr_ntoa_r(ip_2_ip4(&s_cfg.endpoint), e, sizeof e);
    ESP_LOGI(TAG, "tunnel up: local %s/%s peer %s:%u keepalive %us (not default route)",
             a, m, e, (unsigned)s_cfg.endpoint_port, (unsigned)s_cfg.keepalive);
    return true;
}

bool wg_c5_init(void) {
    s_boot_tried = true;
    s_rx_bytes = s_tx_bytes = 0u;
    s_connect_attempts = s_handshakes = 0u;
    s_peer_idx = WIREGUARDIF_INVALID_INDEX;
    if (!fs_stat(WG_CFG_PATH, NULL)) {
        ESP_LOGI(TAG, "no %s, tunnel not configured", WG_CFG_PATH);
        return false;
    }
    wg_bump_epoch();
    return wg_c5_up();
}

bool wg_c5_is_configured(void) {
    return s_cfg.present && s_netif_added;
}

bool wg_c5_is_connected(void) {
    LOCK_TCPIP_CORE();
    bool up = (s_netif_added && s_peer_idx != WIREGUARDIF_INVALID_INDEX) &&
              (wireguardif_peer_is_up(&s_netif, s_peer_idx, NULL, NULL) == ERR_OK);
    UNLOCK_TCPIP_CORE();
    return up;
}

bool wg_c5_is_confirmed(void) {
    LOCK_TCPIP_CORE();
    bool ok = is_confirmed_locked();
    UNLOCK_TCPIP_CORE();
    return ok;
}

static void send_probe_locked(void) {
    if (!s_probe_pcb || ip_addr_isany(&s_cfg.probe_ip)) { return; }
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, 1, PBUF_RAM);
    if (!p) { return; }
    ((uint8_t *)p->payload)[0] = 0u;
    udp_sendto_if(s_probe_pcb, p, &s_cfg.probe_ip, 9, &s_netif);
    pbuf_free(p);
}

void wg_c5_tick(void) {
    if (!s_boot_tried) {
        if (now_ms() < 1500u) { return; }
        (void)wg_c5_init();
    }
    if (!s_netif_added || s_peer_idx == WIREGUARDIF_INVALID_INDEX) { return; }

    bool do_emit = false;
    bool emit_up = false, emit_conf = false;

    LOCK_TCPIP_CORE();
    if (!any_uplink_up_locked()) {
        if (s_was_connected || s_was_confirmed) {
            s_was_connected = false;
            s_was_confirmed = false;
            do_emit = true;
            emit_up = false;
            emit_conf = false;
        }
        struct wireguard_peer *pr = peer0_locked();
        if (pr && (pr->active || pr->send_handshake)) {
            pr->active = false;
            pr->send_handshake = false;
            s_uplink_paused = true;
        }
        UNLOCK_TCPIP_CORE();
        if (do_emit) { emit_state(emit_up, emit_conf); }
        return;
    }

    uint32_t now = now_ms();
    if (s_uplink_paused) {
        s_uplink_paused = false;
        s_last_connect_try = 0u;
        struct wireguard_peer *pr = peer0_locked();
        if (pr) {
            if (wireguardif_peer_is_up(&s_netif, s_peer_idx, NULL, NULL) == ERR_OK) {
                pr->active = true;
                wireguardif_send_keepalive_now(&s_netif, s_peer_idx);
            } else {
                wireguardif_connect(&s_netif, s_peer_idx);
                s_connect_attempts++;
                s_last_connect_try = now ? now : 1u;
            }
        }
    }

    bool up   = (wireguardif_peer_is_up(&s_netif, s_peer_idx, NULL, NULL) == ERR_OK);
    bool conf = is_confirmed_locked();

    if (up && !s_was_connected) {
        const struct wireguard_peer *pr = peer0_locked();
        uint32_t kp_ms = (pr && pr->curr_keypair.valid) ? pr->curr_keypair.keypair_millis : 0u;
        if (!s_last_keypair_ms || (kp_ms && kp_ms != s_last_keypair_ms)) {
            s_handshakes++;
            s_last_handshake_ms = now;
            if (kp_ms) { s_last_keypair_ms = kp_ms; }
            ESP_LOGI(TAG, "handshake complete with endpoint");
        }
    }
    if (up != s_was_connected || conf != s_was_confirmed) {
        do_emit = true;
        emit_up = up;
        emit_conf = conf;
    }
    s_was_connected = up;
    s_was_confirmed = conf;

    uint32_t now_sys = sys_now();
    if (up && s_cfg.keepalive) {
        const struct wireguard_peer *pr = peer0_locked();
        uint32_t ka = (uint32_t)s_cfg.keepalive * 1000u;
        if (pr && (uint32_t)(now_sys - pr->last_rx) >= ka &&
            (uint32_t)(now_sys - s_last_probe_ms) >= ka) {
            s_last_probe_ms = now_sys;
            send_probe_locked();
        }
    }

    if (!up && (!s_last_connect_try || (uint32_t)(now - s_last_connect_try) > WG_RETRY_MS)) {
        s_last_connect_try = now ? now : 1u;
        wireguardif_connect(&s_netif, s_peer_idx);
        s_connect_attempts++;
    }
    UNLOCK_TCPIP_CORE();

    if (do_emit) { emit_state(emit_up, emit_conf); }
}

size_t wg_c5_status_json(char *dst, size_t cap) {
    ip_addr_t cur_ip;
    ip_addr_set_zero(&cur_ip);
    u16_t cur_port = 0;
    bool up = false, conf = false, nif_up = false, is_def = false;
    bool peer_active = false, hs_in_progress = false, session_valid = false;
    uint32_t last_init_tx = 0, last_rx = 0;
    char tx_if[3] = "";

    LOCK_TCPIP_CORE();
    if (s_netif_added) {
        nif_up = netif_is_up(&s_netif);
        is_def = (netif_default == &s_netif);
        if (s_peer_idx != WIREGUARDIF_INVALID_INDEX) {
            up = (wireguardif_peer_is_up(&s_netif, s_peer_idx, &cur_ip, &cur_port) == ERR_OK);
        }
        conf = is_confirmed_locked();
        const struct wireguard_peer *pr = peer0_locked();
        if (pr) {
            peer_active    = pr->active;
            hs_in_progress = pr->handshake.valid;
            session_valid  = pr->curr_keypair.valid || pr->prev_keypair.valid;
            last_init_tx   = pr->last_initiation_tx;
            last_rx        = pr->last_rx;
        }
        struct netif *t = wireguardif_get_tx_netif();
        if (t) { tx_if[0] = t->name[0]; tx_if[1] = t->name[1]; }
    }
    uint32_t now_sys = sys_now();
    UNLOCK_TCPIP_CORE();

    uint32_t now = now_ms();
    char s_addr[IP4ADDR_STRLEN_MAX] = "", s_ep[IP4ADDR_STRLEN_MAX] = "", s_cur[IP4ADDR_STRLEN_MAX] = "";
    if (s_cfg.present) {
        ip4addr_ntoa_r(ip_2_ip4(&s_cfg.address), s_addr, sizeof s_addr);
        ip4addr_ntoa_r(ip_2_ip4(&s_cfg.endpoint), s_ep, sizeof s_ep);
    }
    if (up) {
        ip4addr_ntoa_r(ip_2_ip4(&cur_ip), s_cur, sizeof s_cur);
    }

    return (size_t)snprintf(dst, cap,
        "{\"configured\":%s,\"netif_up\":%s,\"connected\":%s,\"confirmed\":%s,"
        "\"address\":\"%s\",\"endpoint\":\"%s\",\"endpoint_port\":%u,"
        "\"current_endpoint\":\"%s\",\"current_port\":%u,"
        "\"handshakes\":%lu,\"connect_attempts\":%lu,"
        "\"last_handshake_age_ms\":%lu,"
        "\"rx_bytes\":%llu,\"tx_bytes\":%llu,"
        "\"peer_active\":%s,\"handshake_in_progress\":%s,\"session_valid\":%s,"
        "\"initiation_sent_ms_ago\":%ld,\"last_rx_ms_ago\":%ld,"
        "\"boot_count\":%lu,\"tai64n_offset_s\":%llu,"
        "\"uplink\":\"%s\",\"is_default_route\":%s}",
        s_cfg.present ? "true" : "false",
        nif_up ? "true" : "false",
        up ? "true" : "false",
        conf ? "true" : "false",
        s_addr, s_ep, (unsigned)s_cfg.endpoint_port,
        s_cur, (unsigned)cur_port,
        (unsigned long)s_handshakes, (unsigned long)s_connect_attempts,
        (unsigned long)(s_handshakes ? now - s_last_handshake_ms : 0u),
        (unsigned long long)s_rx_bytes, (unsigned long long)s_tx_bytes,
        peer_active ? "true" : "false",
        hs_in_progress ? "true" : "false",
        session_valid ? "true" : "false",
        last_init_tx ? (long)(now_sys - last_init_tx) : -1L,
        last_rx ? (long)(now_sys - last_rx) : -1L,
        (unsigned long)s_boot_count,
        (unsigned long long)s_tai64n_offset_s,
        tx_if,
        is_def ? "true" : "false");
}

#endif /* CONFIG_BTGW_WIREGUARD */
