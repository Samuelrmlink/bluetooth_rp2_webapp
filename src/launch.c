/* Boot launcher. See launch.h. */
#include "launch.h"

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

#define LAUNCH_PATH     "cfg/launch.json"
#define LAUNCH_ARM      0x4C41554Eu   /* 'LAUN' — scratch[2], free of crumb and the SDK */
#define LAUNCH_ASKED    0x41534B44u   /* 'ASKD' — scratch[3]. scratch[4..7] are the SDK reboot path */
#define LAUNCH_MAX      16
#define LAUNCH_GAP_MS   1000u   /* long enough for the entry to start scanning or issue its first connect */
#define LAUNCH_SETTLE_MS 2000u  /* idle must hold; Anker's other slot connects inside this */
#define LAUNCH_QUIET_MS 60000u  /* scanning BLE entry made no connect attempt: give up the wait */
#define LAUNCH_BUSY_MS  75000u  /* connect 15s + discovery 15s + handshake 45s */
#define LAUNCH_DISARM_MS 1000u

/* Unique ICMP echo IDs (distinct from ping.c 0xB750 and uplink.c 0xB7E0). */
#define LAUNCH_ICMP_ID_WIFI  0xB760u
#define LAUNCH_ICMP_ID_WG    0xB761u

/* Hysteresis, probe, and anti-flap bounds and defaults. */
#define GATE_PROBE_INT_MIN_MS  1000u
#define GATE_PROBE_INT_MAX_MS  300000u
#define GATE_PROBE_TO_MIN_MS   200u
#define GATE_PROBE_TO_MAX_MS   30000u
#define GATE_UP_MIN_MS         0u
#define GATE_UP_MAX_MS         300000u    /* 5 min */
#define GATE_DOWN_MIN_MS       1000u      /* 1 s */
#define GATE_DOWN_MAX_MS       3600000u   /* 60 min */
#define GATE_COOL_MIN_MS       0u
#define GATE_COOL_MAX_MS       3600000u   /* 60 min */

#define GATE_DEF_PROBE_INT_MS  5000u
#define GATE_DEF_PROBE_TO_MS   2000u
#define WIFI_DEF_UP_MS         5000u
#define WIFI_DEF_DOWN_MS       30000u
#define WIFI_DEF_COOL_MS       60000u
#define WG_DEF_UP_MS           5000u
#define WG_DEF_DOWN_MS         45000u
#define WG_DEF_COOL_MS         60000u

/* phase: 0 waiting on a gate, 1 running / settling between entries, 2 finished, 3 skipped */
enum { PH_WAIT = 0, PH_GAP, PH_DONE, PH_SKIP };
enum { PROBE_WIFI = 0, PROBE_WG = 1 };

typedef struct {
    char detect[16];          /* wifi: "icmp"|"link"; wg: "icmp"|"handshake"|"uplink" */
    char probe_ip[16];        /* "" = auto-default, or dotted-quad IPv4 */
    uint32_t probe_interval_ms;
    uint32_t probe_timeout_ms;
    uint32_t up_ms;
    uint32_t down_ms;
    uint32_t cooldown_ms;
} gate_cfg_t;

typedef struct {
    gate_cfg_t wifi;
    gate_cfg_t wg;
} gates_cfg_t;

typedef struct {
    bool up;            /* debounced state */
    uint32_t since_ms;  /* when raw first differed from `up`; 0 = matches `up` */
} gate_deb_t;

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

typedef struct {
    char kind;                      /* 'p' PEX, 'l' Lua */
    char name[33];
    char when[16];                  /* "boot" | "wifi" | "wireguard" | "meshtastic" | "none" */
    bool enabled;
    bool stop_on_loss;              /* wifi/wireguard only: stop & unload on sustained link loss */
    bool started;
    bool armed_loss;                /* debounced gate was seen UP while started */
    uint32_t stopped_ms;            /* when condition-loss last unloaded this entry; 0 = never */
    int src_index;                  /* modules[] index in the old PEX file, or -1 */
} entry_t;

static entry_t s_ent[LAUNCH_MAX];

/* One file buffer. The loop is cooperative, so the list load, the fallback
 * re-read at start, and launch.set share it. Replies go in api_scratch,
 * which already exists. A second 4 KB copy of each file does not fit in RAM. */
static char s_file[4096];

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void probe_reset(icmp_probe_t *pr) {
    pr->ok = false;
    pr->no_target = false;
    pr->inflight = false;
    pr->sent_ms = 0;
    pr->rtt_ms = -1;
}

static void gates_cfg_defaults(gates_cfg_t *c) {
    memset(c, 0, sizeof *c);
    snprintf(c->wifi.detect, sizeof c->wifi.detect, "icmp");
    c->wifi.probe_ip[0]       = '\0';
    c->wifi.probe_interval_ms = GATE_DEF_PROBE_INT_MS;
    c->wifi.probe_timeout_ms  = GATE_DEF_PROBE_TO_MS;
    c->wifi.up_ms             = WIFI_DEF_UP_MS;
    c->wifi.down_ms           = WIFI_DEF_DOWN_MS;
    c->wifi.cooldown_ms       = WIFI_DEF_COOL_MS;

    snprintf(c->wg.detect, sizeof c->wg.detect, "icmp");
    c->wg.probe_ip[0]         = '\0';
    c->wg.probe_interval_ms   = GATE_DEF_PROBE_INT_MS;
    c->wg.probe_timeout_ms    = GATE_DEF_PROBE_TO_MS;
    c->wg.up_ms               = WG_DEF_UP_MS;
    c->wg.down_ms             = WG_DEF_DOWN_MS;
    c->wg.cooldown_ms         = WG_DEF_COOL_MS;
}

static bool known_when(const char *w) {
    return strcmp(w, "boot") == 0 ||
           strcmp(w, "wifi") == 0 ||
           strcmp(w, "wireguard") == 0 ||
           strcmp(w, "meshtastic") == 0 ||
           strcmp(w, "none") == 0;
}

static bool known_wifi_detect(const char *d) {
    return strcmp(d, "icmp") == 0 || strcmp(d, "link") == 0;
}

static bool known_wg_detect(const char *d) {
    return strcmp(d, "icmp") == 0 || strcmp(d, "handshake") == 0 || strcmp(d, "uplink") == 0;
}

/* Strict dotted-quad IPv4 parser (rejects 0.0.0.0 and any trailing/leading junk). */
static bool parse_ipv4(const char *s, uint8_t out[4]) {
    if (!s || !s[0]) return false;
    const char *p = s;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') return false;
        unsigned v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10u + (unsigned)(*p - '0');
            if (v > 255u) return false;
            p++;
            digits++;
        }
        if (digits == 0 || digits > 3) return false;
        out[i] = (uint8_t)v;
        if (i < 3) {
            if (*p != '.') return false;
            p++;
        }
    }
    if (*p != '\0') return false;
    if (out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0) return false;
    return true;
}

static bool probe_ip_valid(const char *s) {
    if (!s || !s[0]) return true;
    uint8_t oct[4];
    return parse_ipv4(s, oct);
}

static bool loss_allowed_for(const char *w) {
    return strcmp(w, "wifi") == 0 || strcmp(w, "wireguard") == 0;
}

static bool entry_active(const entry_t *e) {
    return e->enabled && strcmp(e->when, "none") != 0;
}

static bool name_ok(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 32) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static bool have_name(const char *name) {
    for (int i = 0; i < s_n; i++) {
        if (strcmp(s_ent[i].name, name) == 0) return true;
    }
    return false;
}

static bool add_entry(char kind, const char *name, const char *when, bool enabled,
                      bool stop_on_loss, int src_index) {
    if (!name || !name[0] || s_n >= LAUNCH_MAX) return false;
    if (have_name(name)) {
        printf("launch: %s is already in the list\n", name);
        return false;
    }
    if (!enabled || !when || !when[0] || strcmp(when, "none") == 0) {
        enabled = false;
        when = "none";
    }
    if (!loss_allowed_for(when)) {
        stop_on_loss = false;
    }
    entry_t *e = &s_ent[s_n++];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    snprintf(e->name, sizeof e->name, "%s", name);
    snprintf(e->when, sizeof e->when, "%s", when);
    e->enabled = enabled;
    e->stop_on_loss = stop_on_loss;
    e->started = false;
    e->armed_loss = false;
    e->stopped_ms = 0;
    e->src_index = src_index;
    return true;
}

#if CONFIG_PEX
static uint32_t clamp_u32(int64_t v, uint32_t lo, uint32_t hi) {
    if (v < (int64_t)lo) return lo;
    if (v > (int64_t)hi) return hi;
    return (uint32_t)v;
}

static void load_gate_cfg(const char *buf, const char *which, bool is_wg, gate_cfg_t *g) {
    char key[48], str[24];
    int64_t v = 0;

    snprintf(key, sizeof key, "gates_cfg.%s.detect", which);
    if (pex_json_str(buf, key, str, sizeof str) && str[0]) {
        if (is_wg ? known_wg_detect(str) : known_wifi_detect(str)) {
            snprintf(g->detect, sizeof g->detect, "%.15s", str);
        }
    } else if (is_wg) {
        /* Backward compatibility for legacy wireguard.require_ping boolean. */
        int rp = 1;
        if (pex_json_bool(buf, "gates_cfg.wireguard.require_ping", &rp)) {
            snprintf(g->detect, sizeof g->detect, "%s", rp ? "uplink" : "handshake");
        }
    }

    snprintf(key, sizeof key, "gates_cfg.%s.probe_ip", which);
    if (pex_json_str(buf, key, str, sizeof str) && probe_ip_valid(str)) {
        snprintf(g->probe_ip, sizeof g->probe_ip, "%.15s", str);
    }

    snprintf(key, sizeof key, "gates_cfg.%s.probe_interval_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->probe_interval_ms = clamp_u32(v, GATE_PROBE_INT_MIN_MS, GATE_PROBE_INT_MAX_MS);
    }
    snprintf(key, sizeof key, "gates_cfg.%s.probe_timeout_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->probe_timeout_ms = clamp_u32(v, GATE_PROBE_TO_MIN_MS, GATE_PROBE_TO_MAX_MS);
    }
    snprintf(key, sizeof key, "gates_cfg.%s.up_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->up_ms = clamp_u32(v, GATE_UP_MIN_MS, GATE_UP_MAX_MS);
    }
    snprintf(key, sizeof key, "gates_cfg.%s.down_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->down_ms = clamp_u32(v, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS);
    }
    snprintf(key, sizeof key, "gates_cfg.%s.cooldown_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->cooldown_ms = clamp_u32(v, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS);
    }
}

static void load_launch_file(char *buf) {
    char when[16] = "";
    if (!pex_json_str(buf, "when", when, sizeof when) || !when[0]) {
        snprintf(s_when, sizeof s_when, "wifi");
    } else {
        snprintf(s_when, sizeof s_when, "%s", when);
        if (!known_when(s_when)) {
            printf("launch: %s when \"%s\" is not boot, wifi, wireguard, meshtastic or none\n",
                   LAUNCH_PATH, s_when);
        }
    }

    gates_cfg_defaults(&s_gates_cfg);
    load_gate_cfg(buf, "wifi", false, &s_gates_cfg.wifi);
    load_gate_cfg(buf, "wireguard", true, &s_gates_cfg.wg);

    int n = pex_json_len(buf, "entries");
    for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
        char key[48], kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "entries.%d.kind", i);
        if (!pex_json_str(buf, key, kind, sizeof kind)) continue;
        snprintf(key, sizeof key, "entries.%d.name", i);
        if (!pex_json_str(buf, key, name, sizeof name) || !name[0]) continue;
        int en = 1;
        snprintf(key, sizeof key, "entries.%d.enabled", i);
        pex_json_bool(buf, key, &en);
        ewhen[0] = '\0';
        snprintf(key, sizeof key, "entries.%d.when", i);
        bool has_when = pex_json_str(buf, key, ewhen, sizeof ewhen) && ewhen[0] != '\0';
        if (!has_when) {
            snprintf(ewhen, sizeof ewhen, "%s", en ? s_when : "none");
        } else if (!known_when(ewhen)) {
            printf("launch: %s entry %s when \"%s\" is unknown\n", LAUNCH_PATH, name, ewhen);
        }
        int sol = 0;
        snprintf(key, sizeof key, "entries.%d.stop_on_loss", i);
        pex_json_bool(buf, key, &sol);
        char k = 0;
        if (strcmp(kind, "pex") == 0) k = 'p';
        else if (strcmp(kind, "lua") == 0) k = 'l';
        else continue;
        add_entry(k, name, ewhen, en != 0, sol != 0, -1);
    }
}

static void load_fallback(void) {
    s_fallback = true;
    snprintf(s_when, sizeof s_when, "wifi");
    size_t sz = 0;
    if (fs_stat("cfg/pex_autostart.json", &sz) && sz > 0 && sz < sizeof s_file &&
        cfg_file_read("cfg/pex_autostart.json", s_file, sizeof s_file)) {
        int n = pex_json_len(s_file, "modules");
        for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
            char key[40], name[40];
            snprintf(key, sizeof key, "modules.%d.name", i);
            if (!pex_json_str(s_file, key, name, sizeof name) || !name[0]) continue;
            int start = 1;
            snprintf(key, sizeof key, "modules.%d.start", i);
            pex_json_bool(s_file, key, &start);
            add_entry('p', name, start ? "wifi" : "none", start != 0, false, i);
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
            add_entry('l', name, "wifi", true, false, -1);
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

/* Path and cfg from one row of cfg/pex_autostart.json. cfg points into s_file
 * and is valid until the next user of that buffer. NULL when the row has none. */
static void fallback_pex_args(int index, char *path, size_t pcap, const char **cfg) {
    path[0] = 0;
    *cfg = NULL;
    size_t sz = 0;
    if (!fs_stat("cfg/pex_autostart.json", &sz) || sz == 0 || sz >= sizeof s_file) return;
    if (!cfg_file_read("cfg/pex_autostart.json", s_file, sizeof s_file)) return;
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
        load_launch_file(s_file);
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

/* wifi_bt_hold_base() is the grace window only. wifi_bt_hold() also adds the
 * WireGuard extension, and that calls back here, so the boot fallback uses the
 * base. */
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
        if (!parse_ipv4(cfg->probe_ip, oct)) return false;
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
/* Host unit test hook: implemented in test/host/launch_test.c. */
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
    /* Never send ICMP probes unless the underlying connection is active and detect == "icmp". */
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
    /* detect == "icmp" */
    if (!wg_tunnel_active()) return false;
    if (s_wg_probe.no_target) return wg_uplink_ok();
    return s_wg_probe.ok;
#else
    return false;
#endif
}

static void debounce_update(gate_deb_t *d, bool raw, uint32_t up_ms, uint32_t down_ms, uint32_t now) {
    if (raw == d->up) {
        d->since_ms = 0;
        return;
    }
    uint32_t need = raw ? up_ms : down_ms;
    if (need == 0) {
        d->up = raw;
        d->since_ms = 0;
        return;
    }
    if (!d->since_ms) {
        d->since_ms = now ? now : 1;
        return;
    }
    if ((int32_t)(now - d->since_ms) >= (int32_t)need) {
        d->up = raw;
        d->since_ms = 0;
    }
}

static void poll_gates(uint32_t now) {
    icmp_probe_poll(PROBE_WIFI, &s_wifi_probe, wifi_is_up_hw(), &s_gates_cfg.wifi, now);
    icmp_probe_poll(PROBE_WG,   &s_wg_probe,   wg_tunnel_active(), &s_gates_cfg.wg, now);
    debounce_update(&s_wifi_deb, wifi_link_raw(),
                    s_gates_cfg.wifi.up_ms, s_gates_cfg.wifi.down_ms, now);
    debounce_update(&s_wg_deb, wg_link_raw(),
                    s_gates_cfg.wg.up_ms, s_gates_cfg.wg.down_ms, now);
}

/* Strict debounced link state for wifi/wireguard (used by stop_on_loss). */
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

/* Start-once gate evaluation. When Wi-Fi STA is active, waits for the
 * configured detection + wifi.up_ms window; when Wi-Fi is off or the boot
 * grace expired without STA joining (e.g. AP-only / USB-only board),
 * preserves the legacy fallback so start-once entries still start. */
static bool gate_open_for(const char *w) {
    if (!w || strcmp(w, "none") == 0) return false;
    if (s_now) return true;
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) {
        return s_wifi_deb.up || (!wifi_is_up_hw() && wifi_boot_gate());
    }
    if (strcmp(w, "wireguard") == 0) return s_wg_deb.up;
    return false;     /* meshtastic, and any other value: held */
}

static uint32_t gate_cooldown_ms(const char *w) {
    if (strcmp(w, "wifi") == 0) return s_gates_cfg.wifi.cooldown_ms;
    if (strcmp(w, "wireguard") == 0) return s_gates_cfg.wg.cooldown_ms;
    return 0;
}

static bool entry_ready(const entry_t *e, uint32_t now) {
    if (!entry_active(e) || e->started) return false;
    if (e->stop_on_loss) {
        if (e->stopped_ms) {
            if (!gate_deb_up(e->when)) return false;
            uint32_t cd = gate_cooldown_ms(e->when);
            if (cd && (int32_t)(now - e->stopped_ms) < (int32_t)cd) return false;
            return true;
        }
        if (s_now) return true;
        return gate_deb_up(e->when);
    }
    return gate_open_for(e->when);
}

bool launch_radio_hold(void) {
    if (s_skip || s_now || !s_loaded) return false;
    bool waiting_wg = false;
    for (int i = 0; i < s_n; i++) {
        const entry_t *e = &s_ent[i];
        if (!entry_active(e)) continue;
        /* Never let a "wireguard" entry hold BT when any active "boot" or
         * "wifi" entry exists (whether pending or already started). */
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
    /* The role console owns the controller. Anker would scan over it. */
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
    /* A settings reboot and an MCUmgr reset are watchdog resets too. The mark
     * is how this boot tells those apart from a hang. */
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
    char nm[80], ew[24], b[192];
    api_json_escape(nm, sizeof nm, e->name);
    api_json_escape(ew, sizeof ew, e->when);
    snprintf(b, sizeof b,
             "{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\",\"reason\":\"%s\"}",
             e->kind == 'l' ? "lua" : "pex", nm, ew, reason);
    api_emit("launch.stopped", b);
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

/* The entry in s_ent[s_last_started] has been started. The next one may follow
 * when this returns true.
 *
 * le_connect already refuses a second gap_connect while one is outstanding
 * or a link is still being discovered. It does not refuse during the
 * application handshake: the same driver's other slot connects in that
 * window, and a refusal there would be counted as a failed attempt. So the
 * wait lives here. Once an attempt has been seen, the next entry waits until
 * discovery and the negotiation hold have both been idle for a couple of
 * seconds. That covers the gap between one slot releasing and the next slot
 * connecting.
 *
 * A non-BLE entry (like SWD or RL78 starting at "boot") starts neither a BLE
 * scan nor a connect during LAUNCH_GAP_MS, so it settles after LAUNCH_GAP_MS
 * instead of stalling subsequent entries for LAUNCH_QUIET_MS. A BLE entry
 * that is actively scanning gets the full LAUNCH_QUIET_MS window to find and
 * connect to its peer, and a link that never finishes gives up after
 * LAUNCH_BUSY_MS. */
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
        if (!entry_active(e) || !e->stop_on_loss || !e->started) continue;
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

    /* Monitor stop_on_loss entries continuously even after initial boot finishes. */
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
        if (!entry_active(&s_ent[i])) continue;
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

static bool has_unstarted_active(void) {
    for (int i = 0; i < s_n; i++) {
        if (entry_active(&s_ent[i]) && !s_ent[i].started) return true;
    }
    return false;
}

static int fmt_gates_cfg(char *dst, size_t cap, const gates_cfg_t *c) {
    return snprintf(dst, cap,
        "{\"wifi\":{\"detect\":\"%s\",\"probe_ip\":\"%s\","
        "\"probe_interval_ms\":%lu,\"probe_timeout_ms\":%lu,"
        "\"up_ms\":%lu,\"down_ms\":%lu,\"cooldown_ms\":%lu},"
        "\"wireguard\":{\"detect\":\"%s\",\"probe_ip\":\"%s\","
        "\"probe_interval_ms\":%lu,\"probe_timeout_ms\":%lu,"
        "\"up_ms\":%lu,\"down_ms\":%lu,\"cooldown_ms\":%lu}}",
        c->wifi.detect, c->wifi.probe_ip,
        (unsigned long)c->wifi.probe_interval_ms,
        (unsigned long)c->wifi.probe_timeout_ms,
        (unsigned long)c->wifi.up_ms,
        (unsigned long)c->wifi.down_ms,
        (unsigned long)c->wifi.cooldown_ms,
        c->wg.detect, c->wg.probe_ip,
        (unsigned long)c->wg.probe_interval_ms,
        (unsigned long)c->wg.probe_timeout_ms,
        (unsigned long)c->wg.up_ms,
        (unsigned long)c->wg.down_ms,
        (unsigned long)c->wg.cooldown_ms);
}

size_t launch_status_json(char *dst, size_t cap) {
    if (!s_loaded) load_list();
    char when[24], reason[24], gcfg[384];
    api_json_escape(when, sizeof when, s_when);
    api_json_escape(reason, sizeof reason, s_skip ? s_skip : "");
    fmt_gates_cfg(gcfg, sizeof gcfg, &s_gates_cfg);
    int active = 0, started = 0;
    for (int i = 0; i < s_n; i++) {
        if (!entry_active(&s_ent[i])) continue;
        active++;
        if (s_ent[i].started) started++;
    }
    int hdr = snprintf(dst, cap,
        "{\"when\":\"%s\",\"source\":\"%s\",\"phase\":\"%s\",\"reason\":\"%s\","
        "\"safe_mode\":%s,\"watchdog\":%s,\"gate\":%s,"
        "\"gates\":{\"boot\":true,\"wifi\":%s,\"wireguard\":%s},"
        "\"gates_raw\":{\"wifi\":%s,\"wifi_rtt_ms\":%ld,\"wireguard\":%s,\"wireguard_rtt_ms\":%ld},"
        "\"gates_cfg\":%s,"
        "\"now\":%s,\"index\":%d,\"count\":%d,\"entries\":[",
        when, s_fallback ? "fallback" : "launch", phase_name(), reason,
        s_safe ? "true" : "false",
        boot_after_watchdog ? "true" : "false",
        (!s_skip && gate_open_for(s_when)) ? "true" : "false",
        s_wifi_deb.up ? "true" : "false",
        s_wg_deb.up ? "true" : "false",
        wifi_link_raw() ? "true" : "false",
        (long)s_wifi_probe.rtt_ms,
        wg_link_raw() ? "true" : "false",
        (long)s_wg_probe.rtt_ms,
        gcfg,
        s_now ? "true" : "false",
        started, active);
    if (hdr < 0 || (size_t)hdr >= cap) return cap ? cap - 1 : 0;
    size_t n = (size_t)hdr;
    for (int i = 0; i < s_n; i++) {
        char nm[80], ew[24], ent[256];
        api_json_escape(nm, sizeof nm, s_ent[i].name);
        api_json_escape(ew, sizeof ew, s_ent[i].when);
        int w = snprintf(ent, sizeof ent,
            "%s{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\","
            "\"enabled\":%s,\"stop_on_loss\":%s,\"started\":%s}",
            i ? "," : "", s_ent[i].kind == 'l' ? "lua" : "pex", nm, ew,
            s_ent[i].enabled ? "true" : "false",
            s_ent[i].stop_on_loss ? "true" : "false",
            s_ent[i].started ? "true" : "false");
        if (w < 0 || (size_t)w >= sizeof ent) break;
        if (n + (size_t)w + 3 > cap) break;
        memcpy(dst + n, ent, (size_t)w);
        n += (size_t)w;
        dst[n] = '\0';
    }
    int tail = snprintf(dst + n, cap - n, "]}");
    if (tail < 0 || n + (size_t)tail >= cap) return cap ? cap - 1 : 0;
    return n + (size_t)tail;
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
    if (!has_unstarted_active()) {
        s_phase = PH_DONE;
        api_reply_ok(reply, ctx, id, "{\"started\":false,\"reason\":\"done\"}");
        return;
    }
    s_now = true;
    /* Clear cooldown on unstarted entries so an explicit Launch Now starts them immediately. */
    for (int i = 0; i < s_n; i++) {
        if (!s_ent[i].started) s_ent[i].stopped_ms = 0;
    }
    if (s_phase == PH_DONE || s_phase == PH_WAIT) {
        s_phase = PH_GAP;
    }
    api_reply_ok(reply, ctx, id, "{\"started\":true}");
}

#if CONFIG_PEX
static bool parse_u32_opt(const char *params, const char *key, uint32_t lo, uint32_t hi,
                          uint32_t *out, api_reply_fn reply, void *ctx, long id,
                          const char *err_msg) {
    if (!pex_json_find(params, key, NULL)) return true;
    int64_t v = 0;
    if (!pex_json_int(params, key, &v) || v < (int64_t)lo || v > (int64_t)hi) {
        api_reply_err(reply, ctx, id, "bad_request", err_msg);
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_gate_cfg(const char *params, const char *which, bool is_wg, gate_cfg_t *g,
                           api_reply_fn reply, void *ctx, long id) {
    char key[48], str[24];
    snprintf(key, sizeof key, "gates_cfg.%s", which);
    const char *obj = pex_json_find(params, key, NULL);
    if (!obj) return true;
    if (*obj != '{') {
        api_reply_err(reply, ctx, id, "bad_request", "gates_cfg entry must be an object");
        return false;
    }

    snprintf(key, sizeof key, "gates_cfg.%s.detect", which);
    if (pex_json_find(params, key, NULL)) {
        if (!pex_json_str(params, key, str, sizeof str) ||
            !(is_wg ? known_wg_detect(str) : known_wifi_detect(str))) {
            api_reply_err(reply, ctx, id, "bad_request",
                is_wg ? "wireguard.detect is \"icmp\", \"handshake\" or \"uplink\""
                      : "wifi.detect is \"icmp\" or \"link\"");
            return false;
        }
        snprintf(g->detect, sizeof g->detect, "%.15s", str);
    } else if (is_wg && pex_json_find(params, "gates_cfg.wireguard.require_ping", NULL)) {
        int rp = 0;
        if (!pex_json_bool(params, "gates_cfg.wireguard.require_ping", &rp)) {
            api_reply_err(reply, ctx, id, "bad_request", "require_ping must be boolean");
            return false;
        }
        snprintf(g->detect, sizeof g->detect, "%s", rp ? "uplink" : "handshake");
    }

    snprintf(key, sizeof key, "gates_cfg.%s.probe_ip", which);
    if (pex_json_find(params, key, NULL)) {
        if (!pex_json_str(params, key, str, sizeof str) || !probe_ip_valid(str)) {
            api_reply_err(reply, ctx, id, "bad_request", "probe_ip must be empty or a valid IPv4 address");
            return false;
        }
        snprintf(g->probe_ip, sizeof g->probe_ip, "%.15s", str);
    }

    snprintf(key, sizeof key, "gates_cfg.%s.probe_interval_ms", which);
    if (!parse_u32_opt(params, key, GATE_PROBE_INT_MIN_MS, GATE_PROBE_INT_MAX_MS,
                       &g->probe_interval_ms, reply, ctx, id, "probe_interval_ms must be 1000..300000"))
        return false;
    snprintf(key, sizeof key, "gates_cfg.%s.probe_timeout_ms", which);
    if (!parse_u32_opt(params, key, GATE_PROBE_TO_MIN_MS, GATE_PROBE_TO_MAX_MS,
                       &g->probe_timeout_ms, reply, ctx, id, "probe_timeout_ms must be 200..30000"))
        return false;
    snprintf(key, sizeof key, "gates_cfg.%s.up_ms", which);
    if (!parse_u32_opt(params, key, GATE_UP_MIN_MS, GATE_UP_MAX_MS, &g->up_ms,
                       reply, ctx, id, "up_ms must be 0..300000"))
        return false;
    snprintf(key, sizeof key, "gates_cfg.%s.down_ms", which);
    if (!parse_u32_opt(params, key, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS, &g->down_ms,
                       reply, ctx, id, "down_ms must be 1000..3600000"))
        return false;
    snprintf(key, sizeof key, "gates_cfg.%s.cooldown_ms", which);
    if (!parse_u32_opt(params, key, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS, &g->cooldown_ms,
                       reply, ctx, id, "cooldown_ms must be 0..3600000"))
        return false;
    return true;
}

static bool parse_gates_cfg(const char *params, gates_cfg_t *cfg,
                            api_reply_fn reply, void *ctx, long id) {
    const char *obj = pex_json_find(params, "gates_cfg", NULL);
    if (!obj) return true;
    if (*obj != '{') {
        api_reply_err(reply, ctx, id, "bad_request", "gates_cfg must be an object");
        return false;
    }
    if (!parse_gate_cfg(params, "wifi", false, &cfg->wifi, reply, ctx, id)) return false;
    if (!parse_gate_cfg(params, "wireguard", true, &cfg->wg, reply, ctx, id)) return false;
    return true;
}

static bool write_launch(const char *when, const gates_cfg_t *gcfg,
                         api_reply_fn reply, void *ctx, long id, const char *params) {
    int n = pex_json_len(params, "entries");
    if (n < 0) {
        api_reply_err(reply, ctx, id, "bad_request", "need {\"entries\":[...]}");
        return false;
    }
    if (n > LAUNCH_MAX) {
        api_reply_err(reply, ctx, id, "bad_request", "at most 16 entries");
        return false;
    }
    /* The reply is this body plus a short prefix, and it has to fit in the
     * API scratch (WS_TX_MAX - 256). 16 worst-case entries + gates_cfg are
     * about 2.2 KB. */
    size_t max_file = api_scratch_size();
    if (max_file > sizeof s_file) max_file = sizeof s_file;
    max_file = max_file > 64 ? max_file - 64 : 0;
    if (max_file < 420) {
        api_reply_err(reply, ctx, id, "bad_request", "list too long");
        return false;
    }
    char gbuf[384];
    fmt_gates_cfg(gbuf, sizeof gbuf, gcfg);
    int hdr = snprintf(s_file, max_file, "{\"when\":\"%s\",\"gates_cfg\":%s,\"entries\":[",
                       when, gbuf);
    if (hdr < 0 || (size_t)hdr >= max_file - 3) {
        api_reply_err(reply, ctx, id, "bad_request", "list too long");
        return false;
    }
    size_t o = (size_t)hdr;
    static char seen[LAUNCH_MAX][33];
    int ns = 0;
    for (int i = 0; i < n; i++) {
        char key[48], kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "entries.%d.kind", i);
        if (!pex_json_str(params, key, kind, sizeof kind) ||
            (strcmp(kind, "pex") != 0 && strcmp(kind, "lua") != 0)) {
            api_reply_err(reply, ctx, id, "bad_request", "kind is \"pex\" or \"lua\"");
            return false;
        }
        snprintf(key, sizeof key, "entries.%d.name", i);
        if (!pex_json_str(params, key, name, sizeof name) || !name_ok(name)) {
            api_reply_err(reply, ctx, id, "bad_request", "name must be letters, digits, underscore or dash");
            return false;
        }
        for (int k = 0; k < ns; k++) {
            if (strcmp(seen[k], name) == 0) {
                api_reply_err(reply, ctx, id, "bad_request", "each name once");
                return false;
            }
        }
        snprintf(seen[ns], sizeof seen[ns], "%.32s", name);
        ns++;
        int en = 1;
        snprintf(key, sizeof key, "entries.%d.enabled", i);
        pex_json_bool(params, key, &en);
        snprintf(key, sizeof key, "entries.%d.when", i);
        if (pex_json_find(params, key, NULL)) {
            if (!pex_json_str(params, key, ewhen, sizeof ewhen) || !known_when(ewhen)) {
                api_reply_err(reply, ctx, id, "bad_request",
                    "entry when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\"");
                return false;
            }
        } else {
            snprintf(ewhen, sizeof ewhen, "%s", en ? when : "none");
        }
        if (strcmp(ewhen, "none") == 0) {
            en = 0;
        } else if (!en) {
            snprintf(ewhen, sizeof ewhen, "none");
        }
        int sol = 0;
        snprintf(key, sizeof key, "entries.%d.stop_on_loss", i);
        if (pex_json_find(params, key, NULL)) {
            if (!pex_json_bool(params, key, &sol)) {
                api_reply_err(reply, ctx, id, "bad_request", "stop_on_loss must be boolean");
                return false;
            }
        }
        if (!loss_allowed_for(ewhen)) {
            sol = 0;
        }
        int w = snprintf(s_file + o, max_file - o,
                         "%s{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\","
                         "\"enabled\":%s,\"stop_on_loss\":%s}",
                         i ? "," : "", kind, name, ewhen,
                         en ? "true" : "false", sol ? "true" : "false");
        if (w < 0 || o + (size_t)w >= max_file - 3) {
            api_reply_err(reply, ctx, id, "bad_request", "list too long");
            return false;
        }
        o += (size_t)w;
    }
    snprintf(s_file + o, max_file - o, "]}");
    if (!cfg_file_write(LAUNCH_PATH, s_file)) {
        api_reply_err(reply, ctx, id, "busy", "write failed, retry");
        return false;
    }
    /* Apply updated gate detection & hysteresis settings live immediately. */
    if (strcmp(s_gates_cfg.wifi.detect, gcfg->wifi.detect) != 0 ||
        strcmp(s_gates_cfg.wifi.probe_ip, gcfg->wifi.probe_ip) != 0) {
        probe_reset(&s_wifi_probe);
    }
    if (strcmp(s_gates_cfg.wg.detect, gcfg->wg.detect) != 0 ||
        strcmp(s_gates_cfg.wg.probe_ip, gcfg->wg.probe_ip) != 0) {
        probe_reset(&s_wg_probe);
    }
    s_gates_cfg = *gcfg;
    char *out = api_scratch();
    snprintf(out, api_scratch_size(), "{\"stored\":true,\"next_boot\":true,\"file\":%s}", s_file);
    api_reply_ok(reply, ctx, id, out);
    return true;
}
#endif

static void op_set(const char *params, api_reply_fn reply, void *ctx, long id) {
#if CONFIG_PEX
    if (!s_loaded) load_list();
    char when[16] = "wifi";
    if (pex_json_find(params, "when", NULL)) {
        if (!pex_json_str(params, "when", when, sizeof when) || !known_when(when)) {
            api_reply_err(reply, ctx, id, "bad_request",
                "when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\"");
            return;
        }
    }
    gates_cfg_t gcfg = s_gates_cfg;
    if (!parse_gates_cfg(params, &gcfg, reply, ctx, id)) return;
    write_launch(when, &gcfg, reply, ctx, id, params);
#else
    (void)params;
    api_reply_err(reply, ctx, id, "unavailable", "this firmware has no PEX");
#endif
}

static const op_def_t launch_ops[] = {
    { "launch.status", op_status },
    { "launch.set", op_set },
    { "launch.now", op_now },
    { NULL, NULL }
};

static const char *const launch_topics[] = { "launch.skipped", "launch.stopped", NULL };

const op_module_t op_module_launch = {
    .ns = "launch", .ops = launch_ops, .topics = launch_topics, .init = NULL
};
