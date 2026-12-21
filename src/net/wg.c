/*
 * Unified WireGuard tunnel engine (wireguard-lwip) shared across RP2350 and
 * ESP32-C5 / ESP32-C6. Platform specifics live in wg_port_pico.c / wg_port_esp.c;
 * pure-C config parsing, TAI64N encoding, and confirmation math live in wg_cfg.c.
 */
#include "net/wg.h"

#if CONFIG_NET_WIREGUARD

#include <stdio.h>
#include <string.h>

#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "lwip/udp.h"

#include "wireguard.h"
#include "wireguardif.h"

#include "net/wg_cfg.h"
#include "net/wg_port.h"

/* ------------------------------------------------------------------ *
 * The four hooks wireguard-platform.h asks the platform to provide.
 * ------------------------------------------------------------------ */

uint32_t wireguard_sys_now(void) { return sys_now(); }

void wireguard_random_bytes(void *bytes, size_t size) {
    wg_port_random(bytes, size);
}

static uint64_t tai64n_offset_s;
static uint32_t wg_boot_count;

static void wg_bump_epoch(void) {
    uint32_t count = 0;
    uint8_t b[4] = {0};
    if (wg_port_fs_read(WG_EPOCH_PATH, b, sizeof b) == 4) {
        count = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    }
    count++;
    b[0] = (uint8_t)count;
    b[1] = (uint8_t)(count >> 8);
    b[2] = (uint8_t)(count >> 16);
    b[3] = (uint8_t)(count >> 24);
    if (!wg_port_fs_write(WG_EPOCH_PATH, b, sizeof b)) {
        wg_port_log("could not persist boot counter (tai64n offset still applied)");
    }
    wg_boot_count = count;
    tai64n_offset_s = (uint64_t)count << WG_EPOCH_SHIFT;
    wg_port_log("boot #%lu, tai64n epoch offset %llu s",
                (unsigned long)count, (unsigned long long)tai64n_offset_s);
}

void wireguard_tai64n_now(uint8_t *output) {
    wg_tai64n_encode(wg_port_uptime_us(), tai64n_offset_s, output);
}

bool wireguard_is_under_load(void) { return false; }

static uint32_t now_ms(void) {
    return (uint32_t)(wg_port_uptime_us() / 1000ULL);
}

/* ------------------------------------------------------------------ *
 * Config & state
 * ------------------------------------------------------------------ */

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

static wg_cfg_t cfg;
static struct netif wg_netif;
static bool netif_added;
static bool boot_tried;
static uint8_t peer_index = WIREGUARDIF_INVALID_INDEX;

static uint64_t rx_bytes, tx_bytes;
static uint32_t connect_attempts, handshakes;
static uint32_t last_handshake_ms;
static uint32_t last_keypair_ms;
static uint32_t last_connect_try;
static uint32_t last_tx_sys;
static bool was_connected;
static bool was_confirmed;
static bool uplink_paused;
static netif_output_fn inner_output;

static struct udp_pcb *probe_pcb;
static uint32_t last_probe_ms;

static void bytes_to_ip(const uint8_t a[4], ip_addr_t *out) {
    IP_ADDR4(out, a[0], a[1], a[2], a[3]);
}

static bool load_cfg(void) {
    wg_memzero(&cfg, sizeof cfg);
    const size_t cap = 768u;
    char *buf = wg_port_cfg_buf_alloc(cap);
    if (!buf) {
        wg_port_log("out of memory reading %s", WG_CFG_PATH);
        return false;
    }
    int n = wg_port_fs_read(WG_CFG_PATH, buf, cap - 1u);
    if (n <= 0) {
        wg_port_cfg_buf_free(buf, cap);
        return false;
    }
    buf[n] = '\0';

    wg_cfg_raw_t raw;
    const char *err = NULL;
    bool ok = wg_cfg_parse_json(buf, &raw, &err);
    wg_port_cfg_buf_free(buf, cap);
    if (!ok) {
        wg_port_log("%s: %s", WG_CFG_PATH, err ? err : "invalid config");
        return false;
    }

    memcpy(cfg.private_key, raw.private_key, sizeof cfg.private_key);
    memcpy(cfg.peer_public_key, raw.peer_public_key, sizeof cfg.peer_public_key);
    memcpy(cfg.psk, raw.psk, sizeof cfg.psk);
    cfg.have_psk = raw.have_psk;
    bytes_to_ip(raw.address, &cfg.address);
    bytes_to_ip(raw.netmask, &cfg.netmask);
    bytes_to_ip(raw.allowed_ip, &cfg.allowed_ip);
    bytes_to_ip(raw.allowed_mask, &cfg.allowed_mask);
    bytes_to_ip(raw.endpoint, &cfg.endpoint);
    bytes_to_ip(raw.probe_ip, &cfg.probe_ip);
    cfg.endpoint_port = raw.endpoint_port;
    cfg.listen_port = raw.listen_port;
    cfg.keepalive = raw.keepalive;
    wg_memzero(&raw, sizeof raw);

    if (cfg.keepalive == 0u) {
        wg_port_log("keepalive 0 -- tunnel is never confirmed");
    }
    cfg.present = true;
    return true;
}

/* ------------------------------------------------------------------ *
 * Counting wrappers
 * ------------------------------------------------------------------ */

static err_t wg_count_input(struct pbuf *p, struct netif *inp) {
    if (p) { rx_bytes += p->tot_len; }
    return ip_input(p, inp);
}

static err_t wg_count_output(struct netif *netif, struct pbuf *p, const ip4_addr_t *ipaddr) {
    if (p) { tx_bytes += p->tot_len; }
    last_tx_sys = sys_now();
    return inner_output ? inner_output(netif, p, ipaddr) : ERR_IF;
}

/* ------------------------------------------------------------------ *
 * Lifecycle (locked helpers require wg_port_lock())
 * ------------------------------------------------------------------ */

static struct wireguard_peer *peer0_locked(void) {
    if (!netif_added || !wg_netif.state) { return NULL; }
    struct wireguard_device *dev = (struct wireguard_device *)wg_netif.state;
    struct wireguard_peer *pr = &dev->peers[0];
    return pr->valid ? pr : NULL;
}

static bool is_confirmed_locked(void) {
    if (!cfg.present || !netif_added || peer_index == WIREGUARDIF_INVALID_INDEX) { return false; }
    const struct wireguard_peer *pr = peer0_locked();
    if (!pr) { return false; }
    return wg_confirm_window_ok(cfg.keepalive, pr->last_rx,
                                pr->curr_keypair.valid, pr->curr_keypair.keypair_millis,
                                sys_now());
}

static void wg_down_locked(void) {
    if (!netif_added || peer_index == WIREGUARDIF_INVALID_INDEX) { return; }
    wireguardif_disconnect(&wg_netif, peer_index);
    wireguardif_remove_peer(&wg_netif, peer_index);
    peer_index = WIREGUARDIF_INVALID_INDEX;
    netif_set_down(&wg_netif);
    was_connected = false;
    was_confirmed = false;
    uplink_paused = false;
    last_connect_try = 0u;
    last_keypair_ms = 0u;
}

void wg_down(void) {
    wg_port_lock();
    bool was = netif_added && peer_index != WIREGUARDIF_INVALID_INDEX;
    wg_down_locked();
    wg_port_unlock();
    if (was) {
        wg_port_log("peer disconnected (the netif stays; see wg.c)");
    }
}

static bool attach_peer_locked(void) {
    struct wireguardif_peer peer;
    wireguardif_peer_init(&peer);
    peer.public_key    = cfg.peer_public_key;
    peer.preshared_key = cfg.have_psk ? cfg.psk : NULL;
    peer.allowed_ip    = cfg.allowed_ip;
    peer.allowed_mask  = cfg.allowed_mask;
    peer.endpoint_ip   = cfg.endpoint;
    peer.endport_port  = cfg.endpoint_port;
    peer.keep_alive    = cfg.keepalive;

    if (wireguardif_add_peer(&wg_netif, &peer, &peer_index) != ERR_OK ||
        peer_index == WIREGUARDIF_INVALID_INDEX) {
        peer_index = WIREGUARDIF_INVALID_INDEX;
        return false;
    }
    netif_set_up(&wg_netif);
    return true;
}

bool wg_up(void) {
    boot_tried = true;
    wg_down();
    if (!load_cfg()) { return false; }
    if (wg_boot_count == 0u) {
        wg_bump_epoch();
    }

    wg_port_lock();
    if (!netif_added) {
        static struct wireguardif_init_data init;
        init.private_key = cfg.private_key;
        init.listen_port = cfg.listen_port;
        init.bind_netif  = NULL;

        if (!netif_add(&wg_netif, ip_2_ip4(&cfg.address), ip_2_ip4(&cfg.netmask),
                       ip_2_ip4(&cfg.address), &init, &wireguardif_init,
                       &wg_count_input)) {
            wg_port_unlock();
            wg_port_log("netif_add failed");
            return false;
        }
        netif_added = true;
        inner_output = wg_netif.output;
        wg_netif.output = wg_count_output;

        probe_pcb = udp_new();
        if (probe_pcb) { udp_bind(probe_pcb, IP_ADDR_ANY, 0); }

        /*
         * DELIBERATELY NOT netif_set_default(&wg_netif).
         * WireGuard is an additive path; tools/run_tests.py asserts this.
         */
    } else {
        netif_set_addr(&wg_netif, ip_2_ip4(&cfg.address), ip_2_ip4(&cfg.netmask),
                       ip_2_ip4(&cfg.address));
    }

    bool ok = attach_peer_locked();
    wg_port_unlock();
    if (!ok) {
        wg_port_log("add_peer failed");
        return false;
    }

    char a[IP4ADDR_STRLEN_MAX], m[IP4ADDR_STRLEN_MAX], e[IP4ADDR_STRLEN_MAX];
    ip4addr_ntoa_r(ip_2_ip4(&cfg.address), a, sizeof a);
    ip4addr_ntoa_r(ip_2_ip4(&cfg.netmask), m, sizeof m);
    ip4addr_ntoa_r(ip_2_ip4(&cfg.endpoint), e, sizeof e);
    wg_port_log("tunnel up, local %s/%s, peer %s:%u, keepalive %us (NOT the default route)",
                a, m, e, (unsigned)cfg.endpoint_port, (unsigned)cfg.keepalive);
    return true;
}

bool wg_init(void) {
    boot_tried = true;
    rx_bytes = tx_bytes = 0;
    connect_attempts = handshakes = 0;
    peer_index = WIREGUARDIF_INVALID_INDEX;
    if (!wg_port_fs_exists(WG_CFG_PATH)) {
        wg_port_log("no %s, tunnel not configured", WG_CFG_PATH);
        return false;
    }
    wg_bump_epoch();
    return wg_up();
}

bool wg_is_configured(void) { return cfg.present && netif_added; }

bool wg_is_connected(void) {
    wg_port_lock();
    bool up = (netif_added && peer_index != WIREGUARDIF_INVALID_INDEX) &&
              (wireguardif_peer_is_up(&wg_netif, peer_index, NULL, NULL) == ERR_OK);
    wg_port_unlock();
    return up;
}

bool wg_is_confirmed(void) {
    wg_port_lock();
    bool ok = is_confirmed_locked();
    wg_port_unlock();
    return ok;
}

static void send_probe_locked(void) {
    if (!probe_pcb || ip_addr_isany(&cfg.probe_ip)) { return; }
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, 1, PBUF_RAM);
    if (!p) { return; }
    ((uint8_t *)p->payload)[0] = 0u;
    udp_sendto_if(probe_pcb, p, &cfg.probe_ip, 9, &wg_netif);
    pbuf_free(p);
}

static void emit_state(bool connected, bool confirmed) {
    char buf[64];
    snprintf(buf, sizeof buf, "{\"connected\":%s,\"confirmed\":%s}",
             connected ? "true" : "false", confirmed ? "true" : "false");
    wg_port_emit_state(buf);
}

#define WG_RETRY_MS 15000u

void wg_tick(void) {
    if (!boot_tried) {
        uint32_t delay = wg_port_lazy_init_ms();
        if (delay > 0u) {
            if (now_ms() < delay) { return; }
            (void)wg_init();
        }
    }
    if (!netif_added || peer_index == WIREGUARDIF_INVALID_INDEX) { return; }

    bool do_emit = false, emit_up = false, emit_conf = false;
    bool log_pause = false, log_hs = false, log_resume = false;
    bool log_lost = false, log_conf_change = false, conf_now = false;

    wg_port_lock();
    if (!wg_port_uplink_up_locked(&wg_netif)) {
        if (was_connected || was_confirmed) {
            was_connected = false;
            was_confirmed = false;
            log_pause = true;
            do_emit = true;
            emit_up = false;
            emit_conf = false;
        }
        struct wireguard_peer *pr = peer0_locked();
        if (pr && (pr->active || pr->send_handshake)) {
            pr->active = false;
            pr->send_handshake = false;
            uplink_paused = true;
        }
        wg_port_unlock();
        if (log_pause) { wg_port_log("uplink down -- pausing tunnel"); }
        if (do_emit) { emit_state(emit_up, emit_conf); }
        return;
    }

    uint32_t now = now_ms();
    if (uplink_paused) {
        uplink_paused = false;
        last_connect_try = 0u;
        struct wireguard_peer *pr = peer0_locked();
        if (pr) {
            if (wireguardif_peer_is_up(&wg_netif, peer_index, NULL, NULL) == ERR_OK) {
                pr->active = true;
                wireguardif_send_keepalive_now(&wg_netif, peer_index);
            } else {
                wireguardif_connect(&wg_netif, peer_index);
                connect_attempts++;
                last_connect_try = now ? now : 1u;
            }
        }
    }

    bool up = (wireguardif_peer_is_up(&wg_netif, peer_index, NULL, NULL) == ERR_OK);
    bool confirmed = is_confirmed_locked();

    if (up && !was_connected) {
        const struct wireguard_peer *pr = peer0_locked();
        uint32_t kp_ms = (pr && pr->curr_keypair.valid) ? pr->curr_keypair.keypair_millis : 0u;
        if (!last_keypair_ms || (kp_ms && kp_ms != last_keypair_ms)) {
            handshakes++;
            last_handshake_ms = now;
            if (kp_ms) { last_keypair_ms = kp_ms; }
            log_hs = true;
        } else {
            log_resume = true;
        }
    } else if (!up && was_connected) {
        log_lost = true;
    }
    if (confirmed != was_confirmed) {
        log_conf_change = true;
        conf_now = confirmed;
    }
    if (up != was_connected || confirmed != was_confirmed) {
        do_emit = true;
        emit_up = up;
        emit_conf = confirmed;
    }
    was_connected = up;
    was_confirmed = confirmed;

    uint32_t now_sys = sys_now();
    if (up && cfg.keepalive) {
        const struct wireguard_peer *pr = peer0_locked();
        uint32_t ka = (uint32_t)cfg.keepalive * 1000u;
        if (pr && (uint32_t)(now_sys - pr->last_rx) >= ka &&
            (uint32_t)(now_sys - last_probe_ms) >= ka) {
            last_probe_ms = now_sys;
            send_probe_locked();
        }
    }

    if (!up && (!last_connect_try || (uint32_t)(now - last_connect_try) > WG_RETRY_MS)) {
        last_connect_try = now ? now : 1u;
        wireguardif_connect(&wg_netif, peer_index);
        connect_attempts++;
    }
    wg_port_unlock();

    if (log_hs || log_resume) {
        char e[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(ip_2_ip4(&cfg.endpoint), e, sizeof e);
        wg_port_log("%s with %s:%u",
                    log_hs ? "handshake complete" : "uplink back; existing session resumed",
                    e, (unsigned)cfg.endpoint_port);
    } else if (log_lost) {
        wg_port_log("peer went away");
        wg_port_crashlog("peer_lost", "WireGuard peer disconnected");
    }
    if (log_conf_change) {
        wg_port_log("%s", conf_now ? "CONFIRMED -- the server is answering"
                                   : "no longer confirmed -- nothing valid received in the window");
        if (!conf_now) {
            wg_port_crashlog("confirm_lost", "WireGuard confirmation timed out");
        }
    }
    if (do_emit) { emit_state(emit_up, emit_conf); }
}

bool wg_endpoint(ip4_addr_t *out) {
    if (!cfg.present) { return false; }
    if (out) { ip4_addr_copy(*out, *ip_2_ip4(&cfg.endpoint)); }
    return true;
}

struct netif *wg_netif_get(void) {
    wg_port_lock();
    struct netif *nif = (netif_added && netif_is_up(&wg_netif)) ? &wg_netif : NULL;
    wg_port_unlock();
    return nif;
}

bool wg_probe_ip(ip4_addr_t *out) {
    if (!cfg.present || ip_addr_isany(&cfg.probe_ip)) { return false; }
    if (out) { ip4_addr_copy(*out, *ip_2_ip4(&cfg.probe_ip)); }
    return true;
}

int wg_output(struct pbuf *p, const ip4_addr_t *dest) {
    if (!p || !dest) { return 0; }
    wg_port_lock();
    if (!netif_added || peer_index == WIREGUARDIF_INVALID_INDEX ||
        !netif_is_up(&wg_netif) || !netif_is_link_up(&wg_netif)) {
        wg_port_unlock();
        return 0;
    }
    err_t e = wireguardif_output_peer(&wg_netif, p, dest, peer_index);
    if (e == ERR_OK) {
        tx_bytes += p->tot_len;
        last_tx_sys = sys_now();
    }
    wg_port_unlock();
    return e == ERR_OK ? 1 : 0;
}

void wg_set_uplink(struct netif *nif) {
    wg_port_lock();
    if (!netif_added) {
        wg_port_unlock();
        return;
    }
    struct netif *was = wireguardif_get_tx_netif();
    wireguardif_set_tx_netif(nif);
    bool sent = false;
    err_t e = ERR_OK;
    char n0 = 0, n1 = 0;
    if (nif && nif != was && peer_index != WIREGUARDIF_INVALID_INDEX) {
        e = wireguardif_send_keepalive_now(&wg_netif, peer_index);
        n0 = nif->name[0];
        n1 = nif->name[1];
        sent = true;
    }
    wg_port_unlock();
    if (sent) {
        wg_port_log("outer UDP now via %c%c%s", n0, n1,
                    e == ERR_OK ? ", keepalive sent" : " (no session yet; next handshake goes there)");
    }
}

uint32_t wg_last_tx_ms(void) { return last_tx_sys; }

uint32_t wg_last_rx_ms(void) {
    wg_port_lock();
    const struct wireguard_peer *pr = peer0_locked();
    uint32_t v = pr ? pr->last_rx : 0u;
    wg_port_unlock();
    return v;
}

size_t wg_status_json(char *dst, size_t cap) {
    ip_addr_t cur_ip;
    ip_addr_set_zero(&cur_ip);
    u16_t cur_port = 0;
    bool up = false, conf = false, nif_up = false, is_def = false;
    bool peer_active = false, hs_in_progress = false, session_valid = false;
    uint32_t last_init_tx = 0, last_rx = 0;
    char tx_if[3] = "";

    wg_port_lock();
    if (netif_added) {
        nif_up = netif_is_up(&wg_netif);
        is_def = (netif_default == &wg_netif);
        if (peer_index != WIREGUARDIF_INVALID_INDEX) {
            up = (wireguardif_peer_is_up(&wg_netif, peer_index, &cur_ip, &cur_port) == ERR_OK);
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
    wg_port_unlock();

    uint32_t now = now_ms();
    char s_addr[IP4ADDR_STRLEN_MAX] = "", s_ep[IP4ADDR_STRLEN_MAX] = "", s_cur[IP4ADDR_STRLEN_MAX] = "";
    if (cfg.present) {
        ip4addr_ntoa_r(ip_2_ip4(&cfg.address), s_addr, sizeof s_addr);
        ip4addr_ntoa_r(ip_2_ip4(&cfg.endpoint), s_ep, sizeof s_ep);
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
        cfg.present ? "true" : "false",
        nif_up ? "true" : "false",
        up ? "true" : "false",
        conf ? "true" : "false",
        s_addr, s_ep, (unsigned)cfg.endpoint_port,
        s_cur, (unsigned)cur_port,
        (unsigned long)handshakes, (unsigned long)connect_attempts,
        (unsigned long)(handshakes ? now - last_handshake_ms : 0u),
        (unsigned long long)rx_bytes, (unsigned long long)tx_bytes,
        peer_active ? "true" : "false",
        hs_in_progress ? "true" : "false",
        session_valid ? "true" : "false",
        last_init_tx ? (long)(now_sys - last_init_tx) : -1L,
        last_rx ? (long)(now_sys - last_rx) : -1L,
        (unsigned long)wg_boot_count,
        (unsigned long long)tai64n_offset_s,
        tx_if,
        is_def ? "true" : "false");
}

void wg_diag_snap(wg_diag_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    wg_port_lock();
    out->configured    = cfg.present;
    out->connected     = (netif_added && peer_index != WIREGUARDIF_INVALID_INDEX) &&
                         (wireguardif_peer_is_up(&wg_netif, peer_index, NULL, NULL) == ERR_OK);
    out->confirmed     = is_confirmed_locked();
    out->boot_count    = wg_boot_count;
    out->handshakes    = handshakes;
    out->tx_bytes      = (uint32_t)tx_bytes;
    out->rx_bytes      = (uint32_t)rx_bytes;
    out->endpoint_ip4  = cfg.present ? ip4_addr_get_u32(ip_2_ip4(&cfg.endpoint)) : 0u;
    out->endpoint_port = cfg.endpoint_port;
    const struct wireguard_peer *pr = peer0_locked();
    if (pr && pr->last_rx) {
        out->last_rx_age_ms = sys_now() - pr->last_rx;
    }
    struct netif *t = wireguardif_get_tx_netif();
    if (t) {
        out->uplink[0] = t->name[0];
        out->uplink[1] = t->name[1];
        out->uplink[2] = '\0';
    }
    wg_port_unlock();
}

#endif /* CONFIG_NET_WIREGUARD */
