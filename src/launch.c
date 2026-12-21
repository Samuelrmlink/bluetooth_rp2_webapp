/* Boot launcher (RP2350 / RP2040). Shared gate/config/status logic lives in launch_core.c. */
#include "launch.h"
#include "launch_core.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "api/api.h"
#include "api/ops.h"
#include "config/config.h"
#include "fs/fs.h"
#ifndef LAUNCH_HOST_TEST
#include "hardware/watchdog.h"
#include "pico/stdlib.h"
#endif

#if CONFIG_PEX
#include "pex/pex_gw.h"
#endif
#if CONFIG_LUA_ENABLE
#include "lua/lrt.h"
#endif
#if CONFIG_NET_WIFI
#include "net/wifi.h"
#endif
#if CONFIG_NET_WIREGUARD
#include "net/wg.h"
#endif
#if CONFIG_NET_UPLINK
#include "net/uplink.h"
#endif
#if CONFIG_BT_LE
#include "bt/le/central.h"
#endif

#if !defined(LAUNCH_HOST_TEST) && (CONFIG_NET_WIFI || CONFIG_NET_WIREGUARD)
#define LAUNCH_USE_LWIP_ICMP 1
#include "lwip/netif.h"
#include "lwip/raw.h"
#include "lwip/pbuf.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#endif

#define LAUNCH_ARM       0x4C41554Eu   /* 'LAUN' — scratch[2], free of crumb and the SDK */
#define LAUNCH_ASKED     0x41534B44u   /* 'ASKD' — scratch[3]. scratch[4..7] are the SDK reboot path */
#define LAUNCH_SETTLE_MS 2000u         /* idle must hold; Anker's other slot connects inside this */
#define LAUNCH_QUIET_MS  60000u        /* scanning BLE entry made no connect attempt: give up the wait */
#define LAUNCH_BUSY_MS   75000u        /* connect 15s + discovery 15s + handshake 45s */
#define LAUNCH_DISARM_MS 1000u

/* phase: 0 waiting on a gate, 1 running / settling between entries, 2 finished, 3 skipped */
enum { PH_WAIT = 0, PH_GAP, PH_DONE, PH_SKIP };
enum { PROBE_WIFI = LAUNCH_PROBE_WIFI, PROBE_WG = LAUNCH_PROBE_WG };

typedef launch_gate_cfg_t  gate_cfg_t;
typedef launch_gates_cfg_t gates_cfg_t;
typedef launch_gate_deb_t  gate_deb_t;
typedef launch_entry_t     entry_t;

typedef struct {
    bool ok;            /* true after echo reply within timeout; false on timeout / link down */
    bool no_target;     /* no probe IP or auto-default available; fall back to link/uplink */
    bool inflight;      /* an echo request is awaiting reply */
    uint16_t seq;       /* last sent seqno */
    uint32_t sent_ms;   /* when current/last probe was sent; 0 = none yet */
    int32_t rtt_ms;     /* >= 0 on reply, -1 when not probed / timed out / link down */
#if LAUNCH_USE_LWIP_ICMP
    ip4_addr_t target;  /* expected reply source IPv4 */
#endif
} icmp_probe_t;

static gates_cfg_t s_gates_cfg = {
    .wifi = { "icmp", "", GATE_DEF_PROBE_INT_MS, GATE_DEF_PROBE_TO_MS,
              WIFI_DEF_UP_MS, WIFI_DEF_DOWN_MS, WIFI_DEF_COOL_MS },
    .wg   = { "icmp", "", GATE_DEF_PROBE_INT_MS, GATE_DEF_PROBE_TO_MS,
              WG_DEF_UP_MS,   WG_DEF_DOWN_MS,   WG_DEF_COOL_MS },
};
static gate_deb_t s_wifi_deb;
static gate_deb_t s_wg_deb;
static icmp_probe_t s_wifi_probe = { .rtt_ms = -1 };
static icmp_probe_t s_wg_probe   = { .rtt_ms = -1 };

#if LAUNCH_USE_LWIP_ICMP
static struct raw_pcb *s_icmp_pcb;
#endif

static bool s_armed;
static bool s_safe;
static const char *s_skip;          /* "watchdog" | "safe" | "role" | NULL */
static bool s_skip_emitted;
static bool s_now;                  /* launch.now: this boot, leave the file alone */
static bool s_loaded;
static bool s_fallback;
static char s_when[16];
static uint32_t s_loop_ms;
static uint32_t s_started_ms;       /* when the entry we are settling was started; 0 = none */
static uint32_t s_busy_ms;          /* first moment that entry had a connect in flight */
static uint32_t s_idle_ms;          /* when that attempt went idle */
static bool s_saw_ble;              /* entry started scanning or connecting over BLE */
static int s_phase;
static int s_last_started = -1;
static int s_n;
static entry_t s_ent[LAUNCH_MAX];

/* One file buffer shared between load, fallback re-read, and launch.set. */
static char s_file[4096];

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void gates_cfg_defaults(gates_cfg_t *c) { launch_gates_cfg_defaults(c); }

static void probe_reset(icmp_probe_t *pr) {
    pr->ok = false;
    pr->no_target = false;
    pr->inflight = false;
    pr->sent_ms = 0;
    pr->rtt_ms = -1;
}

#if CONFIG_PEX
static void load_fallback(void) {
    s_fallback = true;
    snprintf(s_when, sizeof s_when, "wifi");
    size_t sz = 0;
    if (fs_stat(LAUNCH_FALLBACK_PATH, &sz) && sz > 0 && sz < sizeof s_file &&
        cfg_file_read(LAUNCH_FALLBACK_PATH, s_file, sizeof s_file)) {
        int n = pex_json_len(s_file, "modules");
        for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
            char key[40], name[40];
            snprintf(key, sizeof key, "modules.%d.name", i);
            if (!pex_json_str(s_file, key, name, sizeof name) || !name[0]) continue;
            int start = 1;
            snprintf(key, sizeof key, "modules.%d.start", i);
            pex_json_bool(s_file, key, &start);
            launch_add_entry(s_ent, &s_n, LAUNCH_MAX, 'p', name, start ? "wifi" : "none", start != 0, false, i);
        }
    }
    sz = 0;
    if (fs_stat("cfg/autostart.json", &sz) && sz > 0 && sz < sizeof s_file &&
        cfg_file_read("cfg/autostart.json", s_file, sizeof s_file)) {
        int n = pex_json_len(s_file, "scripts");
        for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
            char key[24], name[40];
            snprintf(key, sizeof key, "scripts.%d", i);
            if (!pex_json_str(s_file, key, name, sizeof name) || !name[0]) continue;
            launch_add_entry(s_ent, &s_n, LAUNCH_MAX, 'l', name, "wifi", true, false, -1);
        }
    }
}

/* A JSON string, unescaped over itself. Output is never longer than input. */
static void unescape_inplace(char *s) {
    char *o = s;
    const char *p = s + 1;
    while (*p && *p != '"') {
        if (*p != '\\') { *o++ = *p++; continue; }
        p++;
        switch (*p) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u': {
            unsigned cp = 0;
            for (int k = 1; k <= 4 && p[k]; k++) {
                char c = p[k];
                cp = cp * 16 + (unsigned)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
            }
            p += 4;
            if (cp < 0x80) { *o++ = (char)cp; }
            else if (cp < 0x800) { *o++ = (char)(0xC0 | cp >> 6); *o++ = (char)(0x80 | (cp & 63)); }
            else { *o++ = (char)(0xE0 | cp >> 12); *o++ = (char)(0x80 | ((cp >> 6) & 63)); *o++ = (char)(0x80 | (cp & 63)); }
            break;
        }
        default: *o++ = *p; break;
        }
        if (*p) p++;
    }
    *o = 0;
}

static void fallback_pex_args(int index, char *path, size_t pcap, const char **cfg) {
    path[0] = 0;
    *cfg = NULL;
    size_t sz = 0;
    if (!fs_stat(LAUNCH_FALLBACK_PATH, &sz) || sz == 0 || sz >= sizeof s_file) return;
    if (!cfg_file_read(LAUNCH_FALLBACK_PATH, s_file, sizeof s_file)) return;
    char key[40];
    snprintf(key, sizeof key, "modules.%d.path", index);
    pex_json_str(s_file, key, path, pcap);
    snprintf(key, sizeof key, "modules.%d.cfg", index);
    size_t cl = 0;
    const char *c = pex_json_find(s_file, key, &cl);
    if (!c || cl == 0 || cl + 1 > sizeof s_file) return;
    if (*c != '"' && *c != '{' && *c != '[') return;
    char *dst = s_file + sizeof s_file - cl - 1;
    memmove(dst, c, cl);
    dst[cl] = 0;
    if (*dst == '"') unescape_inplace(dst);
    *cfg = dst;
}
#endif

static void load_list(void) {
    s_loaded = true;
    s_n = 0;
    s_last_started = -1;
    s_fallback = false;
    snprintf(s_when, sizeof s_when, "wifi");
    gates_cfg_defaults(&s_gates_cfg);
#if CONFIG_PEX
    size_t sz = 0;
    if (fs_stat(LAUNCH_PATH, &sz) && sz > 0) {
        if (sz >= sizeof s_file || !cfg_file_read(LAUNCH_PATH, s_file, sizeof s_file) ||
            pex_json_len(s_file, "entries") < 0) {
            printf("launch: %s is unreadable, nothing starts from it\n", LAUNCH_PATH);
            return;
        }
        launch_load_file_json(s_file, true, s_when, &s_gates_cfg, s_ent, &s_n, LAUNCH_MAX);
        return;
    }
    load_fallback();
#else
    printf("launch: this firmware has no PEX, so it cannot read the list\n");
#endif
}

/* ---- underlying link checks & ICMP probing -------------------------------- */

static bool wifi_is_up_hw(void) {
#if CONFIG_NET_WIFI
    return wifi_is_up();
#else
    return true;
#endif
}

static bool wifi_boot_gate(void) {
#if CONFIG_NET_WIFI
    return !wifi_bt_hold_base();
#else
    return true;
#endif
}

static bool wg_uplink_ok(void) {
#if CONFIG_NET_WIREGUARD && CONFIG_NET_UPLINK
    return wg_is_confirmed() && uplink_ping_recent();
#else
    return false;
#endif
}

static bool wg_tunnel_active(void) {
#if CONFIG_NET_WIREGUARD
    return (wg_is_confirmed() || wg_is_connected()) && wg_netif_get() != NULL;
#else
    return false;
#endif
}

#if LAUNCH_USE_LWIP_ICMP
static u8_t launch_icmp_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr) {
    (void)arg; (void)pcb;
    struct ip_hdr iph;
    if (pbuf_copy_partial(p, &iph, sizeof iph, 0) != sizeof iph) { return 0; }
    u16_t hl = (u16_t)(IPH_HL_BYTES(&iph));
    struct icmp_echo_hdr e;
    if (pbuf_copy_partial(p, &e, sizeof e, hl) != sizeof e) { return 0; }
    if (ICMPH_TYPE(&e) != ICMP_ER) { return 0; }
    u16_t id = lwip_ntohs(e.id);
    icmp_probe_t *pr = NULL;
    if (id == LAUNCH_ICMP_ID_WIFI) { pr = &s_wifi_probe; }
    else if (id == LAUNCH_ICMP_ID_WG) { pr = &s_wg_probe; }
    else { return 0; }

    if (pr->inflight && lwip_ntohs(e.seqno) == pr->seq &&
        ip4_addr_eq(ip_2_ip4(addr), &pr->target)) {
        pr->inflight = false;
        pr->ok = true;
        int32_t rtt = (int32_t)(now_ms() - pr->sent_ms);
        pr->rtt_ms = rtt >= 0 ? rtt : 0;
    }
    pbuf_free(p);
    return 1;
}

static bool icmp_ensure_pcb(void) {
    if (s_icmp_pcb) return true;
    s_icmp_pcb = raw_new(IP_PROTO_ICMP);
    if (!s_icmp_pcb) return false;
    raw_recv(s_icmp_pcb, launch_icmp_recv, NULL);
    raw_bind(s_icmp_pcb, IP4_ADDR_ANY);
    return true;
}

static bool icmp_resolve_target(int which, const gate_cfg_t *cfg, struct netif **nif_out, ip4_addr_t *dst_out) {
    struct netif *nif = NULL;
    if (which == PROBE_WIFI) {
#if CONFIG_NET_WIFI
        nif = wifi_uplink_netif();
#endif
    } else {
#if CONFIG_NET_WIREGUARD
        nif = wg_netif_get();
#endif
    }
    if (!nif || !netif_is_up(nif)) return false;

    ip4_addr_t target;
    ip4_addr_set_any(&target);
    if (cfg->probe_ip[0]) {
        uint8_t oct[4];
        if (!launch_parse_ipv4(cfg->probe_ip, oct)) return false;
        IP4_ADDR(&target, oct[0], oct[1], oct[2], oct[3]);
    } else if (which == PROBE_WIFI) {
        ip4_addr_copy(target, *netif_ip4_gw(nif));
    } else {
#if CONFIG_NET_WIREGUARD
        if (!wg_probe_ip(&target)) return false;
#else
        return false;
#endif
    }
    if (ip4_addr_isany_val(target)) return false;
    *nif_out = nif;
    ip4_addr_copy(*dst_out, target);
    return true;
}

static bool icmp_send_probe(int which, icmp_probe_t *pr, const gate_cfg_t *cfg, uint32_t now, bool *has_target) {
    struct netif *nif = NULL;
    ip4_addr_t target;
    if (!icmp_resolve_target(which, cfg, &nif, &target)) {
        *has_target = false;
        return false;
    }
    *has_target = true;
    if (!icmp_ensure_pcb()) return false;

    const u16_t len = (u16_t)(sizeof(struct icmp_echo_hdr) + 8u);
    struct pbuf *p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
    if (!p) return false;
    struct icmp_echo_hdr *e = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(e, ICMP_ECHO);
    ICMPH_CODE_SET(e, 0);
    e->id = lwip_htons((u16_t)(which == PROBE_WIFI ? LAUNCH_ICMP_ID_WIFI : LAUNCH_ICMP_ID_WG));
    e->seqno = lwip_htons(++pr->seq);
    memset((uint8_t *)e + sizeof *e, 0x5a, 8);
    e->chksum = 0;
    e->chksum = inet_chksum(e, len);

    ip_addr_t dst, src;
    ip_addr_copy_from_ip4(dst, target);
    ip_addr_copy_from_ip4(src, *netif_ip4_addr(nif));
    err_t err = raw_sendto_if_src(s_icmp_pcb, p, &dst, nif, &src);
    pbuf_free(p);
    if (err != ERR_OK) return false;

    ip4_addr_copy(pr->target, target);
    pr->inflight = true;
    pr->sent_ms = now ? now : 1;
    return true;
}
#elif defined(LAUNCH_HOST_TEST)
static bool launch_test_icmp_send(int which, const char *probe_ip, uint16_t seq, bool *has_target);

static bool icmp_send_probe(int which, icmp_probe_t *pr, const gate_cfg_t *cfg, uint32_t now, bool *has_target) {
    uint16_t next_seq = (uint16_t)(pr->seq + 1u);
    if (!launch_test_icmp_send(which, cfg->probe_ip, next_seq, has_target)) {
        return false;
    }
    pr->seq = next_seq;
    pr->inflight = true;
    pr->sent_ms = now ? now : 1;
    return true;
}

static void launch_icmp_on_reply(int which, uint16_t seq, uint32_t now) {
    icmp_probe_t *pr = (which == PROBE_WIFI) ? &s_wifi_probe : &s_wg_probe;
    if (!pr->inflight || pr->seq != seq) return;
    pr->inflight = false;
    pr->ok = true;
    int32_t rtt = (int32_t)(now - pr->sent_ms);
    pr->rtt_ms = rtt >= 0 ? rtt : 0;
}
#else
static bool icmp_send_probe(int which, icmp_probe_t *pr, const gate_cfg_t *cfg, uint32_t now, bool *has_target) {
    (void)which; (void)pr; (void)cfg; (void)now;
    *has_target = false;
    return false;
}
#endif

static void icmp_probe_poll(int which, icmp_probe_t *pr, bool link_up, const gate_cfg_t *cfg, uint32_t now) {
    if (!link_up || strcmp(cfg->detect, "icmp") != 0) {
        probe_reset(pr);
        return;
    }
    if (pr->inflight) {
        if ((int32_t)(now - pr->sent_ms) >= (int32_t)cfg->probe_timeout_ms) {
            pr->inflight = false;
            pr->ok = false;
            pr->rtt_ms = -1;
        }
        return;
    }
    if (pr->sent_ms && (int32_t)(now - pr->sent_ms) < (int32_t)cfg->probe_interval_ms) {
        return;
    }
    bool has_target = false;
    if (!icmp_send_probe(which, pr, cfg, now, &has_target)) {
        pr->no_target = !has_target;
        if (!has_target) {
            pr->ok = false;
            pr->rtt_ms = -1;
        }
        pr->sent_ms = now ? now : 1;
    } else {
        pr->no_target = false;
    }
}

/* ---- raw & debounced gate tracking ---------------------------------------- */

static bool wifi_link_raw(void) {
    if (!wifi_is_up_hw()) return false;
    if (strcmp(s_gates_cfg.wifi.detect, "link") == 0) return true;
    if (s_wifi_probe.no_target) return true;
    return s_wifi_probe.ok;
}

static bool wg_link_raw(void) {
#if CONFIG_NET_WIREGUARD
    if (strcmp(s_gates_cfg.wg.detect, "handshake") == 0) {
        return wg_is_confirmed();
    }
    if (strcmp(s_gates_cfg.wg.detect, "uplink") == 0) {
        return wg_uplink_ok();
    }
    if (!wg_tunnel_active()) return false;
    if (s_wg_probe.no_target) return wg_uplink_ok();
    return s_wg_probe.ok;
#else
    return false;
#endif
}

static void poll_gates(uint32_t now) {
    icmp_probe_poll(PROBE_WIFI, &s_wifi_probe, wifi_is_up_hw(), &s_gates_cfg.wifi, now);
    icmp_probe_poll(PROBE_WG,   &s_wg_probe,   wg_tunnel_active(), &s_gates_cfg.wg, now);
    launch_debounce_update(&s_wifi_deb, wifi_link_raw(),
                           s_gates_cfg.wifi.up_ms, s_gates_cfg.wifi.down_ms, now);
    launch_debounce_update(&s_wg_deb, wg_link_raw(),
                           s_gates_cfg.wg.up_ms, s_gates_cfg.wg.down_ms, now);
}

static bool gate_deb_up(const char *w) {
    if (strcmp(w, "wifi") == 0) return s_wifi_deb.up;
    if (strcmp(w, "wireguard") == 0) return s_wg_deb.up;
    if (strcmp(w, "boot") == 0) return true;
    return false;
}

bool launch_gate_wifi_up(void) {
    return s_loaded ? s_wifi_deb.up : wifi_is_up_hw();
}

bool launch_gate_wg_up(void) {
    return s_loaded ? s_wg_deb.up : wg_tunnel_active();
}

static bool gate_open_for(const char *w) {
    if (!w || strcmp(w, "none") == 0) return false;
    if (s_now) return true;
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) {
        return s_wifi_deb.up || (!wifi_is_up_hw() && wifi_boot_gate());
    }
    if (strcmp(w, "wireguard") == 0) return s_wg_deb.up;
    return false;
}

static bool entry_ready(const entry_t *e, uint32_t now) {
    return launch_entry_ready(e, s_now, gate_deb_up(e->when), gate_open_for(e->when),
                              launch_gate_cooldown_ms(&s_gates_cfg, e->when), now);
}

bool launch_radio_hold(void) {
    if (s_skip || s_now || !s_loaded) return false;
    bool waiting_wg = false;
    for (int i = 0; i < s_n; i++) {
        const entry_t *e = &s_ent[i];
        if (!launch_entry_active(e)) continue;
        if (strcmp(e->when, "boot") == 0 || strcmp(e->when, "wifi") == 0) {
            return false;
        }
        if (!e->started && strcmp(e->when, "wireguard") == 0) {
            waiting_wg = true;
        }
    }
    if (!waiting_wg) return false;
    return !s_wg_deb.up;
}

static bool s_requested_boot;
bool launch_safe_mode(void) { return s_safe; }
bool launch_was_requested(void) { return s_requested_boot; }

void launch_mark_requested(void) {
    watchdog_hw->scratch[3] = LAUNCH_ASKED;
}

void launch_boot(void) {
#ifdef BTGW_ROLE_NET
    s_skip = "role";
    s_phase = PH_SKIP;
    printf("launch: role console image, starting nothing\n");
    return;
#endif
    s_phase = PH_WAIT;
    s_last_started = -1;
    snprintf(s_when, sizeof s_when, "wifi");
    gates_cfg_defaults(&s_gates_cfg);
    memset(&s_wifi_deb, 0, sizeof s_wifi_deb);
    memset(&s_wg_deb, 0, sizeof s_wg_deb);
    probe_reset(&s_wifi_probe);
    probe_reset(&s_wg_probe);
    bool asked = watchdog_hw->scratch[3] == LAUNCH_ASKED;
    watchdog_hw->scratch[3] = 0;
    s_requested_boot = asked;
    if (boot_after_watchdog && !asked) {
        watchdog_hw->scratch[2] = 0;
        s_skip = "watchdog";
        s_phase = PH_SKIP;
        printf("launch: watchdog boot, starting nothing\n");
        return;
    }
    if (watchdog_hw->scratch[2] == LAUNCH_ARM) {
        watchdog_hw->scratch[2] = 0;
        s_safe = true;
        s_skip = "safe";
        s_phase = PH_SKIP;
        printf("launch: safe mode (reset again before the arm cleared), starting nothing\n");
        return;
    }
    if (asked) printf("launch: requested reboot, starting the list\n");
    watchdog_hw->scratch[2] = LAUNCH_ARM;
    s_armed = true;
}

static void disarm(void) {
    if (!s_armed) return;
    uint32_t now = now_ms();
    if (!s_loop_ms) {
        s_loop_ms = now ? now : 1;
        return;
    }
    if ((int32_t)(now - s_loop_ms) >= (int32_t)LAUNCH_DISARM_MS) {
        watchdog_hw->scratch[2] = 0;
        s_armed = false;
    }
}

static void emit_skip(void) {
    if (s_skip_emitted || !s_skip) return;
    s_skip_emitted = true;
    char b[48];
    snprintf(b, sizeof b, "{\"reason\":\"%s\"}", s_skip);
    api_emit("launch.skipped", b);
}

static void emit_stopped(const entry_t *e, const char *reason) {
    char b[192];
    if (launch_fmt_stopped_json(b, sizeof b, e->kind, e->name, e->when, reason) > 0) {
        api_emit("launch.stopped", b);
    }
}

static bool start_lua(const char *name) {
#if CONFIG_LUA_ENABLE
    if (lrt_script_running(name)) {
        printf("launch: lua %s already running\n", name);
        return false;
    }
    const char *err = NULL;
    if (lrt_start(name, &err)) {
        printf("launch: lua %s\n", name);
        return true;
    }
    printf("launch: lua %s failed: %s\n", name, err ? err : "?");
    char msg[200];
    size_t k = (size_t)snprintf(msg, sizeof msg, "{\"script\":\"%s\",\"autostart\":true,\"error\":\"", name);
    k += api_json_escape(msg + k, sizeof msg - k - 4, err ? err : "?");
    snprintf(msg + k, sizeof msg - k, "\"}");
    api_emit("script.error", msg);
    return false;
#else
    (void)name;
    printf("launch: lua is not in this firmware\n");
    return false;
#endif
}

static bool start_pex(const entry_t *e) {
#if CONFIG_PEX
    char path[128];
    const char *cfg = NULL;
    path[0] = 0;
    if (s_fallback && e->src_index >= 0) fallback_pex_args(e->src_index, path, sizeof path, &cfg);
    pex_gw_record_boot_fault();
    return pex_gw_launch_one(e->name, path[0] ? path : NULL, cfg) == 0;
#else
    (void)e;
    printf("launch: pex is not in this firmware\n");
    return false;
#endif
}

static bool start_one(const entry_t *e) {
    if (e->kind == 'l') return start_lua(e->name);
    return start_pex(e);
}

static void stop_one(const entry_t *e) {
    if (e->kind == 'l') {
#if CONFIG_LUA_ENABLE
        if (lrt_script_running(e->name)) {
            lrt_stop(e->name);
        }
        printf("launch: stopped lua %s (condition lost)\n", e->name);
#else
        (void)e;
#endif
    } else {
#if CONFIG_PEX
        int rc = pex_gw_stop_unload(e->name);
        printf("launch: stop+unload pex %s (condition lost, rc=%d)\n", e->name, rc);
#else
        (void)e;
#endif
    }
}

static bool entry_settled(uint32_t now) {
#if !CONFIG_BT_LE
    return (int32_t)(now - s_started_ms) >= (int32_t)LAUNCH_GAP_MS;
#else
    bool busy = le_bringup_busy() || le_negotiation_pending();
    const char *who = (s_last_started >= 0 && s_last_started < s_n)
                      ? s_ent[s_last_started].name : "?";
    if (busy) {
        s_saw_ble = true;
        if (!s_busy_ms) { s_busy_ms = now ? now : 1; }
        s_idle_ms = 0;
        if ((int32_t)(now - s_busy_ms) >= (int32_t)LAUNCH_BUSY_MS) {
            printf("launch: %s still bringing a link up; continuing\n", who);
            return true;
        }
        return false;
    }
    if (s_busy_ms) {
        if (!s_idle_ms) { s_idle_ms = now ? now : 1; }
        return (int32_t)(now - s_idle_ms) >= (int32_t)LAUNCH_SETTLE_MS &&
               (int32_t)(now - s_started_ms) >= (int32_t)LAUNCH_GAP_MS;
    }
    if (le_scanning()) {
        s_saw_ble = true;
    }
    if (!s_saw_ble) {
        return (int32_t)(now - s_started_ms) >= (int32_t)LAUNCH_GAP_MS;
    }
    if ((int32_t)(now - s_started_ms) >= (int32_t)LAUNCH_QUIET_MS) {
        printf("launch: %s made no connection attempt; continuing\n", who);
        return true;
    }
    return false;
#endif
}

static void check_loss(uint32_t now) {
    for (int i = 0; i < s_n; i++) {
        entry_t *e = &s_ent[i];
        if (!launch_entry_active(e) || !e->stop_on_loss || !e->started) continue;
        if (gate_deb_up(e->when)) {
            e->armed_loss = true;
            continue;
        }
        if (!e->armed_loss) continue;
        stop_one(e);
        e->started = false;
        e->armed_loss = false;
        e->stopped_ms = now ? now : 1;
        if (s_last_started == i) {
            s_started_ms = 0;
            s_busy_ms = 0;
            s_idle_ms = 0;
            s_saw_ble = false;
            s_last_started = -1;
        }
        emit_stopped(e, "condition_lost");
        if (s_phase == PH_DONE) {
            s_phase = PH_WAIT;
        }
    }
}

static void step(uint32_t now) {
    if (s_phase == PH_SKIP) return;

    check_loss(now);
    if (s_phase == PH_DONE) return;

    if (s_started_ms) {
        if (!entry_settled(now)) {
            s_phase = PH_GAP;
            return;
        }
        s_started_ms = 0;
        s_busy_ms = 0;
        s_idle_ms = 0;
        s_saw_ble = false;
    }

    int pick = -1;
    int active = 0, started = 0;
    for (int i = 0; i < s_n; i++) {
        if (!launch_entry_active(&s_ent[i])) continue;
        active++;
        if (s_ent[i].started) {
            started++;
            continue;
        }
        if (pick < 0 && entry_ready(&s_ent[i], now)) {
            pick = i;
        }
    }

    if (pick >= 0) {
        entry_t *e = &s_ent[pick];
        bool launched = start_one(e);
        e->started = true;
        e->armed_loss = e->stop_on_loss && gate_deb_up(e->when);
        e->stopped_ms = 0;
        started++;
        s_last_started = pick;
        if (launched && started < active) {
            s_started_ms = now_ms();
            if (!s_started_ms) { s_started_ms = 1; }
            s_busy_ms = 0;
            s_idle_ms = 0;
            s_saw_ble = false;
        }
    }

    if (started >= active) {
        if (s_phase != PH_DONE) {
            printf("launch: list finished (%d/%d entries)\n", started, active);
        }
        s_phase = PH_DONE;
        s_started_ms = 0;
        return;
    }

    if (s_started_ms) {
        s_phase = PH_GAP;
        return;
    }
    for (int i = 0; i < s_n; i++) {
        if (entry_ready(&s_ent[i], now)) {
            s_phase = PH_GAP;
            return;
        }
    }
    s_phase = PH_WAIT;
}

void launch_poll(void) {
    disarm();
    if (!s_loaded) load_list();
    uint32_t now = now_ms();
    poll_gates(now);
    if (s_skip) {
        emit_skip();
        return;
    }
    step(now);
}

static const char *phase_name(void) {
    if (s_skip) return "skipped";
    if (s_phase == PH_DONE) return "done";
    if (s_phase == PH_GAP) return "running";
    return "waiting";
}

size_t launch_status_json(char *dst, size_t cap) {
    if (!s_loaded) load_list();
    launch_status_info_t info = {
        .when        = s_when,
        .fallback    = s_fallback,
        .phase_name  = phase_name(),
        .reason      = s_skip ? s_skip : "",
        .safe_mode   = s_safe,
        .watchdog    = boot_after_watchdog,
        .gate_open   = !s_skip && gate_open_for(s_when),
        .wifi_deb_up = s_wifi_deb.up,
        .wg_deb_up   = s_wg_deb.up,
        .wifi_raw    = wifi_link_raw(),
        .wifi_rtt_ms = s_wifi_probe.rtt_ms,
        .wg_raw      = wg_link_raw(),
        .wg_rtt_ms   = s_wg_probe.rtt_ms,
        .gates_cfg   = &s_gates_cfg,
        .now_flag    = s_now,
        .entries     = s_ent,
        .n_entries   = s_n,
    };
    return launch_fmt_status_json(dst, cap, &info);
}

/* ---- ops ---------------------------------------------------------------------- */

static void op_status(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char *b = api_scratch();
    launch_status_json(b, api_scratch_size());
    api_reply_ok(reply, ctx, id, b);
}

static void op_now(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    if (!s_loaded) load_list();
    if (s_skip) {
        char b[64];
        snprintf(b, sizeof b, "{\"started\":false,\"reason\":\"%s\"}", s_skip);
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    if (!launch_has_unstarted_active(s_ent, s_n)) {
        s_phase = PH_DONE;
        api_reply_ok(reply, ctx, id, "{\"started\":false,\"reason\":\"done\"}");
        return;
    }
    s_now = true;
    for (int i = 0; i < s_n; i++) {
        if (!s_ent[i].started) s_ent[i].stopped_ms = 0;
    }
    if (s_phase == PH_DONE || s_phase == PH_WAIT) {
        s_phase = PH_GAP;
    }
    api_reply_ok(reply, ctx, id, "{\"started\":true}");
}

static void op_set(const char *params, api_reply_fn reply, void *ctx, long id) {
#if CONFIG_PEX
    if (!s_loaded) load_list();
    size_t max_file = api_scratch_size();
    if (max_file > sizeof s_file) max_file = sizeof s_file;
    max_file = max_file > 64 ? max_file - 64 : 0;

    gates_cfg_t gcfg;
    const char *err = NULL;
    if (!launch_build_set_file_json(params, "", true, &s_gates_cfg, s_file, max_file, &gcfg, &err)) {
        api_reply_err(reply, ctx, id, "bad_request", err ? err : "invalid launch config");
        return;
    }
    if (!cfg_file_write(LAUNCH_PATH, s_file)) {
        api_reply_err(reply, ctx, id, "busy", "write failed, retry");
        return;
    }
    if (strcmp(s_gates_cfg.wifi.detect, gcfg.wifi.detect) != 0 ||
        strcmp(s_gates_cfg.wifi.probe_ip, gcfg.wifi.probe_ip) != 0) {
        probe_reset(&s_wifi_probe);
    }
    if (strcmp(s_gates_cfg.wg.detect, gcfg.wg.detect) != 0 ||
        strcmp(s_gates_cfg.wg.probe_ip, gcfg.wg.probe_ip) != 0) {
        probe_reset(&s_wg_probe);
    }
    s_gates_cfg = gcfg;
    char *out = api_scratch();
    snprintf(out, api_scratch_size(), "{\"stored\":true,\"next_boot\":true,\"file\":%s}", s_file);
    api_reply_ok(reply, ctx, id, out);
#else
    (void)params;
    api_reply_err(reply, ctx, id, "unavailable", "this firmware has no PEX");
#endif
}

static const op_def_t launch_ops[] = {
    { "launch.status", op_status },
    { "launch.set",    op_set },
    { "launch.now",    op_now },
    { NULL, NULL }
};

static const char *const launch_topics[] = { "launch.skipped", "launch.stopped", NULL };

const op_module_t op_module_launch = {
    .ns = "launch", .ops = launch_ops, .topics = launch_topics, .init = NULL
};
