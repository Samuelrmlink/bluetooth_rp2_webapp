/*
 * Unified lwIP glue for the W5500 (src/net/w5500.c is the chip), shared across
 * RP2350 and ESP32-C5 / ESP32-C6.
 *
 * Locking discipline: eth_port_lock() / eth_port_unlock() is taken internally
 * around lwIP operations ONLY. LittleFS config reads/writes (load_cfg/save_cfg),
 * event emission (eth_port_emit_state), crashlog writes, and uplink_reselect()
 * ALWAYS run unlocked.
 */
#include "net/eth_w5500.h"

#if CONFIG_NET_ETH_W5500

#include <stdio.h>
#include <string.h>

#include "lwip/acd.h"
#include "lwip/autoip.h"
#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/igmp.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ethernet.h"
#include "netif/ethernet.h"

#include "dhcpserver.h"
#include "io/spibus.h"
#include "net/eth_cfg.h"
#include "net/eth_port.h"
#include "net/w5500.h"

#define ETH_CFG_PATH "cfg/eth.json"
#define ETH_TXQ 6

static w5500_t chip;
static struct netif eth_if;
static bool present, netif_added;
#if CONFIG_NET_GW_LAN
static struct netif eth_ll;
static bool ll_added;
static bool ll_had_addr;
#endif
static bool keep_ll;

static struct pbuf *txq[ETH_TXQ];
static uint8_t tx_head, tx_count;
static uint32_t txq_full, tx_dropped, rx_nomem;
static struct pbuf *rx_p;

/* Config: what is saved, and what eth.config staged for eth_poll(). */
static eth_cfg_t cfg, staged;
static bool staged_pending, cfg_dirty;

static bool had_addr;
static uint32_t ll_since;     /* link up, or lease lost: when DHCP was left alone */
static bool ll_active;        /* AutoIP started */
static bool had_lease;
static uint32_t last_kick;
static uint32_t ll_starts, leases;
static dhcp_server_t dsrv;
static bool srv_on;

/* Deferred callbacks collected while eth_port_lock() is held in eth_poll(). */
static bool pend_emit;
static bool pend_reselect;
static bool pend_link_down_log;

static void ip4_to_bytes(const ip4_addr_t *a, uint8_t out[4]) {
    uint32_t v = a ? ip4_addr_get_u32(a) : 0u;
    out[0] = (uint8_t)(v & 0xFFu);
    out[1] = (uint8_t)((v >> 8) & 0xFFu);
    out[2] = (uint8_t)((v >> 16) & 0xFFu);
    out[3] = (uint8_t)((v >> 24) & 0xFFu);
}

#if CONFIG_NET_GW_LAN
struct netif *eth_ll_netif(void) { return ll_added ? &eth_ll : NULL; }

static bool rx_share(const struct pbuf *p) {
    uint8_t hdr[14];
    if (pbuf_copy_partial(p, hdr, 14, 0) != 14) { return false; }
    if (hdr[0] & 0x01) { return true; }
    uint16_t et = (uint16_t)(((uint16_t)hdr[12] << 8) | hdr[13]);
    return et == ETHTYPE_ARP;
}

static void ll_note_addr_locked(void) {
    if (!ll_added) { return; }
    bool has = !ip4_addr_isany_val(*netif_ip4_addr(&eth_ll)) && netif_is_link_up(&eth_ll);
    if (has == ll_had_addr) { return; }
    ll_had_addr = has;
    if (has) {
        char ips[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(netif_ip4_addr(&eth_ll), ips, sizeof ips);
        eth_port_log("link-local %s", ips);
        eth_port_mdns_add(&eth_ll);
    } else {
        eth_port_mdns_remove(&eth_ll);
    }
}

static void ll_companion_down_locked(void) {
    if (!ll_added) { return; }
    autoip_stop(&eth_ll);
    struct autoip *a = netif_autoip_data(&eth_ll);
    if (a) { acd_stop(&a->acd); }
    netif_set_link_down(&eth_ll);
    ll_note_addr_locked();
}

static void ll_companion_up_locked(void) {
    if (!ll_added) { return; }
    netif_set_link_up(&eth_ll);
    autoip_start(&eth_ll);
    ll_starts++;
    eth_port_log("link-local companion up (kept beside any lease)");
}
#else
struct netif *eth_ll_netif(void) { return NULL; }
#endif

static void ll_stop_locked(void) {
    if (!ll_active) { return; }
    ll_active = false;
    autoip_stop(&eth_if);
    struct autoip *a = netif_autoip_data(&eth_if);
    if (a) { acd_stop(&a->acd); }
}

/* --- chip callbacks (invoked under eth_port_lock() during eth_poll()) ---- */

static int rx_begin(void *ctx, uint16_t len, w5500_buf_t *b, int max) {
    (void)ctx;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (!p) { rx_nomem++; return 0; }
    int n = 0;
    for (struct pbuf *q = p; q; q = q->next) {
        if (n >= max) { pbuf_free(p); rx_nomem++; return 0; }
        b[n].p = (uint8_t *)q->payload;
        b[n].len = q->len;
        n++;
    }
    rx_p = p;
    return n;
}

static void rx_deliver(struct netif *nif, struct pbuf *p) {
    if (!nif || nif->input(p, nif) != ERR_OK) { pbuf_free(p); }
}

static void rx_end(void *ctx, bool ok) {
    (void)ctx;
    struct pbuf *p = rx_p;
    rx_p = NULL;
    if (!p) { return; }
    if (!ok) { pbuf_free(p); return; }
    {
        uint8_t hdr[64];
        u16_t hn = pbuf_copy_partial(p, hdr, (u16_t)sizeof hdr, 0);
        if (eth_port_mdns_should_drop(hdr, hn)) { pbuf_free(p); return; }
    }
#if CONFIG_NET_GW_LAN
    struct netif *ll = eth_ll_netif();
    if (ll && rx_share(p)) {
        struct pbuf *c = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
        rx_deliver(&eth_if, p);
        if (c) { rx_deliver(ll, c); }
        return;
    }
#endif
    rx_deliver(&eth_if, p);
}

static int tx_peek(void *ctx, w5500_buf_t *b, int max) {
    (void)ctx; (void)max;
    if (!tx_count) { return 0; }
    struct pbuf *p = txq[tx_head];
    b[0].p = (uint8_t *)p->payload;
    b[0].len = p->len;
    return 1;
}

static void tx_done(void *ctx, bool ok) {
    (void)ctx;
    if (!tx_count) { return; }
    if (!ok) { tx_dropped++; }
    pbuf_free(txq[tx_head]);
    txq[tx_head] = NULL;
    tx_head = (uint8_t)((tx_head + 1) % ETH_TXQ);
    tx_count--;
}

static void on_link(void *ctx, bool up, int speed, bool full) {
    (void)ctx;
    eth_port_log("link %s%s", up ? "up " : "down",
                 up ? (speed == 100 ? (full ? "100/full" : "100/half")
                                    : (full ? "10/full" : "10/half")) : "");
    if (up) {
        netif_set_link_up(&eth_if);
        ll_since = eth_port_now_ms();
#if CONFIG_NET_GW_LAN
        if (keep_ll) { ll_companion_up_locked(); }
#endif
    } else {
        ll_stop_locked();
#if CONFIG_NET_GW_LAN
        ll_companion_down_locked();
#endif
        netif_set_link_down(&eth_if);
        pend_link_down_log = true;
    }
    pend_emit = true;
    pend_reselect = true;
}

static const w5500_ops_t chip_ops = { rx_begin, rx_end, tx_peek, tx_done, on_link };

/* --- netif --------------------------------------------------------------- */

static struct pbuf *tx_hold(struct pbuf *p) {
#ifdef pbuf_match_allocsrc
    if (p->next == NULL && p->len == p->tot_len &&
        (pbuf_match_allocsrc(p, PBUF_RAM) || pbuf_match_allocsrc(p, PBUF_POOL))) {
        pbuf_ref(p);
        return p;
    }
#endif
    return pbuf_clone(PBUF_RAW, PBUF_RAM, p);
}

static err_t eth_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (!present || !chip.link_up) { tx_dropped++; return ERR_IF; }
    if (tx_count >= ETH_TXQ) { txq_full++; return ERR_MEM; }
    struct pbuf *c = tx_hold(p);
    if (!c) { txq_full++; return ERR_MEM; }
    txq[(tx_head + tx_count) % ETH_TXQ] = c;
    tx_count++;
    return ERR_OK;
}

static err_t eth_netif_init(struct netif *netif) {
    netif->name[0] = 'e';
    netif->name[1] = '0';
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif->output = etharp_output;
    netif->linkoutput = eth_linkoutput;
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, chip.mac, 6);
    return ERR_OK;
}

#if CONFIG_NET_GW_LAN
static err_t eth_ll_netif_init(struct netif *netif) {
    err_t e = eth_netif_init(netif);
    if (e != ERR_OK) { return e; }
    netif->name[0] = 'e';
    netif->name[1] = 'l';
    return ERR_OK;
}
#endif

/* --- config -------------------------------------------------------------- */

static void to_ip4(const uint8_t a[4], ip4_addr_t *o) { IP4_ADDR(o, a[0], a[1], a[2], a[3]); }

/* Unlocked: reads LittleFS. */
static void load_cfg(void) {
    char buf[256];
    bool have = eth_port_cfg_read(ETH_CFG_PATH, buf, sizeof buf);
    eth_cfg_load(have ? buf : NULL, &cfg);
    if (have) { eth_port_log("%s -> mode %s", ETH_CFG_PATH, eth_mode_name(cfg.mode)); }
}

/* Unlocked: writes LittleFS. */
static void save_cfg(const eth_cfg_t *c) {
    char b[200];
    eth_cfg_json(c, b, sizeof b);
    if (eth_port_cfg_write(ETH_CFG_PATH, b)) { cfg_dirty = false; }
}

static void apply_cfg_locked(void) {
    if (!netif_added) { return; }
    if (srv_on) { dhcp_server_deinit(&dsrv); srv_on = false; }
    ll_stop_locked();
    ip4_addr_t ip, mask, gw;
    to_ip4(cfg.ip, &ip); to_ip4(cfg.mask, &mask); to_ip4(cfg.gw, &gw);
    char ips[IP4ADDR_STRLEN_MAX];
    switch (cfg.mode) {
    case ETH_MODE_MANUAL:
        dhcp_release_and_stop(&eth_if);
        netif_set_addr(&eth_if, &ip, &mask, &gw);
        ip4addr_ntoa_r(&ip, ips, sizeof ips);
        eth_port_log("manual %s", ips);
        break;
    case ETH_MODE_SERVER: {
        dhcp_release_and_stop(&eth_if);
        netif_set_addr(&eth_if, &ip, &mask, IP4_ADDR_ANY4);
        ip_addr_t sip, smask;
        ip_addr_copy_from_ip4(sip, ip);
        ip_addr_copy_from_ip4(smask, mask);
        dhcp_server_init(&dsrv, &eth_if, &sip, &smask);
        dsrv.no_router = !cfg.dhcp_router;
        srv_on = true;
        ip4addr_ntoa_r(&ip, ips, sizeof ips);
        eth_port_log("DHCP server on %s%s", ips,
                     cfg.dhcp_router ? " (advertising itself as router)" : "");
        break;
    }
    default:
        netif_set_addr(&eth_if, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        dhcp_start(&eth_if);
        ll_since = eth_port_now_ms();
        if (keep_ll) {
            eth_port_log("DHCP client (link-local stays on the companion)");
        } else {
            eth_port_log("DHCP client (link-local after %u s without a lease)",
                         ETH_LL_AFTER_MS / 1000u);
        }
        break;
    }
}

bool eth_configure(const char *json, const char **why) {
    eth_cfg_t c;
    if (!eth_cfg_parse(json, &c, why)) { return false; }
    eth_port_lock();
    staged = c;
    staged_pending = true;
    eth_port_unlock();
    return true;
}

/* --- lifecycle ----------------------------------------------------------- */

bool eth_init(void) {
    load_cfg();
    keep_ll = eth_port_gw_hold_ll();

    spibus_t *bus = spibus_init(CONFIG_ETH_W5500_SPI, CONFIG_ETH_W5500_SCK,
                                CONFIG_ETH_W5500_MOSI, CONFIG_ETH_W5500_MISO, "w5500");
    if (!bus) {
        eth_port_log("SPI%d unavailable", CONFIG_ETH_W5500_SPI);
        return false;
    }

    uint8_t mac[6];
    eth_port_mac(mac);

    bool ok = w5500_init(&chip, bus, CONFIG_ETH_W5500_CS, CONFIG_ETH_W5500_BAUD,
                         CONFIG_ETH_W5500_INT, CONFIG_ETH_W5500_RST, mac,
#if CONFIG_ETH_W5500_MAC_FILTER
                         true,
#else
                         false,
#endif
                         &chip_ops, NULL);
    if (!ok) {
        w5500_release(&chip, CONFIG_ETH_W5500_RST);
        spibus_deinit(bus);
        eth_port_log("W5500 not present (pins and SPI%d released)", CONFIG_ETH_W5500_SPI);
        return false;
    }

    eth_port_lock();
    present = true;
    if (!netif_add(&eth_if, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL,
                   eth_netif_init, ethernet_input)) {
        present = false;
        eth_port_unlock();
        w5500_release(&chip, CONFIG_ETH_W5500_RST);
        spibus_deinit(bus);
        eth_port_log("netif_add failed");
        return false;
    }
    netif_added = true;
    const char *hn = eth_port_hostname();
    if (hn) { netif_set_hostname(&eth_if, hn); }
    netif_set_up(&eth_if);
    /* DELIBERATELY NOT netif_set_default(): src/net/uplink.c decides. */
#if CONFIG_NET_GW_LAN
    if (keep_ll) {
        if (netif_add(&eth_ll, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL,
                      eth_ll_netif_init, ethernet_input)) {
            ll_added = true;
            netif_set_up(&eth_ll);
        } else {
            eth_port_log("link-local netif_add failed");
        }
    }
#endif
    apply_cfg_locked();
    eth_port_unlock();
    return true;
}

bool eth_present(void) { return present; }
struct netif *eth_netif(void) { return present ? &eth_if : NULL; }

void eth_poll(void) {
    /* 1. Apply staged config under lock, then persist to LittleFS UNLOCKED. */
    eth_cfg_t cfg_snap;
    bool do_save = false;

    eth_port_lock();
    if (staged_pending) {
        staged_pending = false;
        cfg = staged;
        cfg_dirty = true;
        apply_cfg_locked();
    }
    if (cfg_dirty) {
        cfg_snap = cfg;
        do_save = true;
    }
    eth_port_unlock();

    if (do_save) { save_cfg(&cfg_snap); }
    if (!present) { return; }

    /* 2. Step chip & lwIP state under lock, deferring emits/logs/crashlog. */
    bool do_emit = false, do_reselect = false;
    bool do_link_down_log = false, do_dhcp_lost_log = false;
    uint32_t dr = 0, dt = 0;
    bool snap_present = false, snap_link = false;
    uint8_t snap_ip[4] = {0};

    eth_port_lock();
    pend_emit = false;
    pend_reselect = false;
    pend_link_down_log = false;

    uint32_t now = eth_port_now_ms();
    for (int k = 0; k < 8; k++) {
        spibus_poll();
        if (!w5500_step(&chip, now)) { break; }
    }
    {
        static uint32_t prev_resyncs, prev_tx_to;
        if (chip.resyncs != prev_resyncs || chip.tx_timeouts != prev_tx_to) {
            dr = chip.resyncs - prev_resyncs;
            dt = chip.tx_timeouts - prev_tx_to;
            prev_resyncs = chip.resyncs;
            prev_tx_to = chip.tx_timeouts;
        }
    }

    if (cfg.mode == ETH_MODE_DHCP && netif_added) {
        now = eth_port_now_ms();
        bool lease = dhcp_supplied_address(&eth_if);
        if (lease != had_lease) {
            had_lease = lease;
            if (lease) {
                leases++;
                if (!keep_ll) { ll_stop_locked(); }
                char ips[IP4ADDR_STRLEN_MAX];
                ip4addr_ntoa_r(netif_ip4_addr(&eth_if), ips, sizeof ips);
                eth_port_log("DHCP lease %s", ips);
            } else {
                ll_since = now;
                do_dhcp_lost_log = true;
            }
        }
        if (!keep_ll && eth_ll_due(cfg.mode, chip.link_up, lease, ll_active, ll_since, now)) {
            ll_active = true;
            ll_starts++;
            eth_port_log("no DHCP lease after %u s -- adding link-local (DHCP keeps trying)",
                         ETH_LL_AFTER_MS / 1000u);
            autoip_start(&eth_if);
            last_kick = now;
        }
        if (eth_dhcp_kick_due(cfg.mode, ll_active, lease, last_kick, now)) {
            last_kick = now;
            dhcp_start(&eth_if);
        }
    }

#if CONFIG_NET_GW_LAN
    ll_note_addr_locked();
#endif

    bool has = !ip4_addr_isany_val(*netif_ip4_addr(&eth_if)) && netif_is_link_up(&eth_if);
    if (has != had_addr) {
        had_addr = has;
        if (has) {
            char ips[IP4ADDR_STRLEN_MAX];
            ip4addr_ntoa_r(netif_ip4_addr(&eth_if), ips, sizeof ips);
            eth_port_log("address %s", ips);
            eth_port_mdns_add(&eth_if);
        } else {
            eth_port_mdns_remove(&eth_if);
        }
        pend_emit = true;
        pend_reselect = true;
    }

    do_emit = pend_emit;
    do_reselect = pend_reselect;
    do_link_down_log = pend_link_down_log;
    if (do_emit) {
        snap_present = present;
        snap_link = chip.link_up;
        ip4_to_bytes(netif_ip4_addr(&eth_if), snap_ip);
    }
    eth_port_unlock();

    /* 3. Unlocked side effects. */
    if (do_link_down_log) {
        eth_port_crashlog("link_down", "Ethernet PHY link down");
    }
    if (dr || dt) {
        char detail[64];
        snprintf(detail, sizeof detail, "resyncs+%lu tx_timeouts+%lu",
                 (unsigned long)dr, (unsigned long)dt);
        eth_port_crashlog("chip_error", detail);
    }
    if (do_dhcp_lost_log) {
        eth_port_crashlog("dhcp_lost", "Ethernet DHCP lease lost");
    }
    if (do_emit) {
        char ev[96];
        eth_state_fmt_json(ev, sizeof ev, snap_present, snap_link, snap_ip);
        eth_port_emit_state(ev);
    }
    if (do_reselect) {
        eth_port_uplink_reselect();
    }
}

static const char *addr_source_locked(void) {
    if (!netif_added || ip4_addr_isany_val(*netif_ip4_addr(&eth_if))) { return "none"; }
    if (cfg.mode == ETH_MODE_MANUAL) { return "manual"; }
    if (cfg.mode == ETH_MODE_SERVER) { return "server"; }
    if (dhcp_supplied_address(&eth_if)) { return "dhcp"; }
    if (ip4_addr_islinklocal(netif_ip4_addr(&eth_if))) { return "link-local"; }
    return "dhcp";
}

struct netif *eth_uplink_netif(void) {
    return (present && cfg.mode != ETH_MODE_SERVER) ? &eth_if : NULL;
}

size_t eth_status_json(char *dst, size_t cap) {
    eth_status_info_t st;
    memset(&st, 0, sizeof st);

    eth_port_lock();
    st.present = present;
    st.link_up = chip.link_up;
    st.full_duplex = chip.full_duplex;
    st.speed = chip.speed;
    memcpy(st.mac, chip.mac, 6);
    st.cfg = cfg;
    if (netif_added) {
        ip4_to_bytes(netif_ip4_addr(&eth_if), st.ip);
        ip4_to_bytes(netif_ip4_netmask(&eth_if), st.mask);
        ip4_to_bytes(netif_ip4_gw(&eth_if), st.gw);
        const struct dhcp *dh = netif_dhcp_data(&eth_if);
        st.dhcp_state = dh ? (int)dh->state : -1;
        st.is_default_route = (netif_default == &eth_if);
    } else {
        st.dhcp_state = -1;
    }
    st.addr_source = addr_source_locked();
    st.rx_frames = chip.rx_frames;
    st.tx_frames = chip.tx_frames;
    st.rx_bytes = chip.rx_bytes;
    st.tx_bytes = chip.tx_bytes;
    st.rx_dropped = chip.rx_dropped;
    st.rx_nomem = rx_nomem;
    st.tx_dropped = tx_dropped;
    st.txq_full = txq_full;
    st.resyncs = chip.resyncs;
    st.tx_timeouts = chip.tx_timeouts;
    st.bus_busy = chip.bus_busy;
    st.link_local_starts = ll_starts;
    st.leases = leases;
    eth_port_unlock();

    return eth_status_fmt_json(dst, cap, &st);
}

void eth_diag_snap(eth_diag_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    eth_port_lock();
    out->present     = present;
    out->link_up     = chip.link_up;
    out->full_duplex = chip.full_duplex;
    out->speed       = (uint8_t)chip.speed;
    const struct dhcp *dh = netif_added ? netif_dhcp_data(&eth_if) : NULL;
    out->dhcp_state  = dh ? (int8_t)dh->state : -1;
    out->ip4         = netif_added ? ip4_addr_get_u32(netif_ip4_addr(&eth_if)) : 0u;
    out->tx_timeouts = chip.tx_timeouts;
    out->resyncs     = chip.resyncs;
    out->txq_full    = txq_full;
    out->tx_dropped  = tx_dropped;
    out->rx_nomem    = rx_nomem;
    eth_port_unlock();
}

#endif /* CONFIG_NET_ETH_W5500 */
