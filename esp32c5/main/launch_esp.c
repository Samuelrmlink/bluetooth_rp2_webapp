/* Multi-layer startup launcher for ESP32-C5 / ESP32-C6. See launch_esp.h. */
#include "launch_esp.h"

#include <stdio.h>
#include <string.h>

#ifndef LAUNCH_ESP_HOST_TEST
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip4_addr.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#include "lwip/raw.h"
#include "lwip/tcpip.h"

#include "fs_lfs.h"
#include "http_api.h"
#include "wg_c5.h"
#include "wifi_sta.h"
#define LAUNCH_ESP_USE_LWIP_ICMP 1
#else
#define LAUNCH_ESP_USE_LWIP_ICMP 0
static inline bool wg_c5_is_confirmed(void) { return false; }
#endif

/* PEX runtime JSON helpers (pex/runtime/groups/pex_json.c). */
int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_bool(const char *json, const char *path, int *out);
int pex_json_len(const char *json, const char *path);
int pex_json_int(const char *json, const char *path, int64_t *out);
const char *pex_json_find(const char *json, const char *path, size_t *len);

#ifndef LAUNCH_ESP_HOST_TEST
static const char *TAG = "launch";
#endif

#define LAUNCH_PATH            "cfg/launch.json"
#define LAUNCH_FALLBACK_PATH   "cfg/pex_autostart.json"
#define LAUNCH_MAX             16
#define LAUNCH_GAP_MS          1000u

/* Unique ICMP echo ID (matches src/launch.c). */
#define LAUNCH_ICMP_ID_WIFI    0xB760u

/* Hysteresis, probe, and anti-flap bounds and defaults (parity with src/launch.c
 * and web/js/settings/startup.js). */
#define GATE_PROBE_INT_MIN_MS  1000u
#define GATE_PROBE_INT_MAX_MS  300000u
#define GATE_PROBE_TO_MIN_MS   200u
#define GATE_PROBE_TO_MAX_MS   30000u
#define GATE_UP_MIN_MS         0u
#define GATE_UP_MAX_MS         300000u
#define GATE_DOWN_MIN_MS       1000u
#define GATE_DOWN_MAX_MS       3600000u
#define GATE_COOL_MIN_MS       0u
#define GATE_COOL_MAX_MS       3600000u

#define GATE_DEF_PROBE_INT_MS  5000u
#define GATE_DEF_PROBE_TO_MS   2000u
#define WIFI_DEF_UP_MS         5000u
#define WIFI_DEF_DOWN_MS       30000u
#define WIFI_DEF_COOL_MS       60000u
#define WG_DEF_UP_MS           5000u
#define WG_DEF_DOWN_MS         45000u
#define WG_DEF_COOL_MS         60000u

enum { PH_WAIT = 0, PH_GAP, PH_DONE };

typedef struct {
    char detect[16];          /* wifi: "icmp"|"link"; wg: "icmp"|"handshake"|"uplink" */
    char probe_ip[16];        /* "" = Wi-Fi default gateway, or dotted-quad IPv4 */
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
    bool up;                  /* debounced state */
    uint32_t since_ms;        /* when raw first differed from `up`; 0 = matches `up` */
} gate_deb_t;

typedef struct {
    bool ok;                  /* true after echo reply within timeout */
    bool no_target;           /* no probe IP / gateway available -> fall back to link */
    bool inflight;            /* echo request awaiting reply */
    uint16_t seq;             /* last sent sequence number */
    uint32_t sent_ms;         /* when current/last probe was sent; 0 = none yet */
    int32_t rtt_ms;           /* >= 0 on reply, -1 when not probing / timed out / link down */
    uint32_t target_be;       /* expected reply source IPv4 in network byte order */
} icmp_probe_t;

typedef struct {
    char name[33];
    char when[16];            /* "boot" | "wifi" | "wireguard" | "meshtastic" | "none" */
    bool enabled;
    bool stop_on_loss;
    bool started;
    bool armed_loss;          /* debounced gate was seen UP while started */
    uint32_t stopped_ms;      /* when stop_on_loss last unloaded this entry; 0 = never */
} entry_t;

static launch_esp_ops_t s_ops;
static gates_cfg_t s_gates_cfg;
static gate_deb_t s_wifi_deb;
static icmp_probe_t s_wifi_probe = { .rtt_ms = -1 };
static bool s_wifi_link_cached;

#if LAUNCH_ESP_USE_LWIP_ICMP
static struct raw_pcb *s_icmp_pcb;
static SemaphoreHandle_t s_mu;
#endif

static bool s_loaded;
static bool s_fallback;
static bool s_now;
static char s_when[16] = "wifi";
static int s_phase = PH_WAIT;
static uint32_t s_started_ms;
static int s_last_started = -1;
static int s_n;
static entry_t s_ent[LAUNCH_MAX];

/* Shared file/serialize buffer (off the 4 KB poll task stack). Protected by s_mu. */
static char s_file[3072];

#ifndef LAUNCH_ESP_HOST_TEST
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void launch_lock(void) { if (s_mu) xSemaphoreTakeRecursive(s_mu, portMAX_DELAY); }
static void launch_unlock(void) { if (s_mu) xSemaphoreGiveRecursive(s_mu); }
static void emit_event(const char *topic, const char *json) { http_api_emit(topic, json); }
#else
static uint32_t launch_esp_test_now_ms(void);
static void launch_esp_test_emit(const char *topic, const char *json);
static bool launch_esp_test_icmp_send(uint32_t target_be, uint16_t seq, bool *has_target);
static uint32_t now_ms(void) { return launch_esp_test_now_ms(); }
static void launch_lock(void) {}
static void launch_unlock(void) {}
static void emit_event(const char *topic, const char *json) { launch_esp_test_emit(topic, json); }
#endif

/* ---- helpers -------------------------------------------------------------- */

static size_t json_escape(char *dst, size_t cap, const char *s) {
    if (!dst || cap == 0) return 0;
    if (!s) { dst[0] = '\0'; return 0; }
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (o + 2 >= cap) break;
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20u) {
            if (o + 6 >= cap) break;
            int w = snprintf(dst + o, cap - o, "\\u%04x", (unsigned)c);
            if (w <= 0) break;
            o += (size_t)w;
        } else {
            if (o + 1 >= cap) break;
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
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

static void probe_reset_nolock(icmp_probe_t *pr) {
    pr->ok = false;
    pr->no_target = false;
    pr->inflight = false;
    pr->sent_ms = 0;
    pr->rtt_ms = -1;
    pr->target_be = 0;
}

static void probe_reset(void) {
#if LAUNCH_ESP_USE_LWIP_ICMP
    LOCK_TCPIP_CORE();
    probe_reset_nolock(&s_wifi_probe);
    UNLOCK_TCPIP_CORE();
#else
    probe_reset_nolock(&s_wifi_probe);
#endif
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

static uint32_t ipv4_octets_to_be(const uint8_t oct[4]) {
    /* Network byte order: oct[0] at lowest address in memory. */
    uint32_t be = 0;
    memcpy(&be, oct, 4);
    return be;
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

static uint32_t clamp_u32(int64_t v, uint32_t lo, uint32_t hi) {
    if (v < (int64_t)lo) return lo;
    if (v > (int64_t)hi) return hi;
    return (uint32_t)v;
}

static bool add_entry(const char *name, const char *when, bool enabled, bool stop_on_loss) {
    if (!name || !name[0] || s_n >= LAUNCH_MAX) return false;
    if (have_name(name)) return false;
    if (!enabled || !when || !when[0] || strcmp(when, "none") == 0) {
        enabled = false;
        when = "none";
    }
    if (!loss_allowed_for(when)) {
        stop_on_loss = false;
    }
    entry_t *e = &s_ent[s_n++];
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%s", name);
    snprintf(e->when, sizeof e->when, "%s", when);
    e->enabled = enabled;
    e->stop_on_loss = stop_on_loss;
    return true;
}

/* ---- config loading ------------------------------------------------------- */

static void load_gate_cfg(const char *buf, const char *which, bool is_wg, gate_cfg_t *g) {
    char key[64], str[24];
    int64_t v = 0;

    snprintf(key, sizeof key, "gates_cfg.%s.detect", which);
    if (pex_json_str(buf, key, str, sizeof str) && str[0]) {
        if (is_wg ? known_wg_detect(str) : known_wifi_detect(str)) {
            snprintf(g->detect, sizeof g->detect, "%.15s", str);
        }
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.mode", which);
        if (pex_json_str(buf, key, str, sizeof str) && str[0]) {
            if (is_wg ? known_wg_detect(str) : known_wifi_detect(str)) {
                snprintf(g->detect, sizeof g->detect, "%.15s", str);
            }
        } else if (is_wg) {
            int rp = 1;
            if (pex_json_bool(buf, "gates_cfg.wireguard.require_ping", &rp)) {
                snprintf(g->detect, sizeof g->detect, "%s", rp ? "uplink" : "handshake");
            }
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
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.up_debounce_ms", which);
        if (pex_json_int(buf, key, &v)) {
            g->up_ms = clamp_u32(v, GATE_UP_MIN_MS, GATE_UP_MAX_MS);
        }
    }

    snprintf(key, sizeof key, "gates_cfg.%s.down_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->down_ms = clamp_u32(v, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS);
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.down_grace_ms", which);
        if (pex_json_int(buf, key, &v)) {
            g->down_ms = clamp_u32(v, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS);
        }
    }

    snprintf(key, sizeof key, "gates_cfg.%s.cooldown_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->cooldown_ms = clamp_u32(v, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS);
    }
}

static void load_launch_file(const char *buf) {
    char when[16] = "";
    if (!pex_json_str(buf, "when", when, sizeof when) || !when[0]) {
        snprintf(s_when, sizeof s_when, "wifi");
    } else {
        snprintf(s_when, sizeof s_when, "%.15s", when);
    }

    gates_cfg_defaults(&s_gates_cfg);
    load_gate_cfg(buf, "wifi", false, &s_gates_cfg.wifi);
    load_gate_cfg(buf, "wireguard", true, &s_gates_cfg.wg);

    int n = pex_json_len(buf, "entries");
    for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
        char key[48], kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "entries.%d.kind", i);
        if (!pex_json_str(buf, key, kind, sizeof kind)) continue;
        if (strcmp(kind, "pex") != 0) {
#ifndef LAUNCH_ESP_HOST_TEST
            if (strcmp(kind, "lua") == 0) {
                ESP_LOGW(TAG, "lua is not in this image; skipping entry %d", i);
            }
#endif
            continue;
        }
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
        }
        int sol = 0;
        snprintf(key, sizeof key, "entries.%d.stop_on_loss", i);
        pex_json_bool(buf, key, &sol);
        add_entry(name, ewhen, en != 0, sol != 0);
    }
}

static void load_list_locked(void) {
    s_loaded = true;
    s_n = 0;
    s_last_started = -1;
    s_fallback = false;
    snprintf(s_when, sizeof s_when, "wifi");
    gates_cfg_defaults(&s_gates_cfg);

    size_t got = 0;
    if (fs_read_file(LAUNCH_PATH, s_file, sizeof s_file - 1, &got) == 0 && got > 0) {
        s_file[got] = '\0';
        if (pex_json_len(s_file, "entries") < 0) {
#ifndef LAUNCH_ESP_HOST_TEST
            ESP_LOGW(TAG, "%s is unreadable, nothing starts from it", LAUNCH_PATH);
#endif
            return;
        }
        load_launch_file(s_file);
        return;
    }

    got = 0;
    if (fs_read_file(LAUNCH_FALLBACK_PATH, s_file, sizeof s_file - 1, &got) == 0 && got > 0) {
        s_file[got] = '\0';
        s_fallback = true;
        int n = pex_json_len(s_file, "modules");
        for (int i = 0; i < n && s_n < LAUNCH_MAX; i++) {
            char key[40], name[40];
            snprintf(key, sizeof key, "modules.%d.name", i);
            if (!pex_json_str(s_file, key, name, sizeof name) || !name[0]) continue;
            int start = 1;
            snprintf(key, sizeof key, "modules.%d.start", i);
            pex_json_bool(s_file, key, &start);
            add_entry(name, start ? "wifi" : "none", start != 0, false);
        }
    }
}

/* ---- Wi-Fi link & non-blocking lwIP ICMP echo probe ----------------------- */

static bool query_wifi_link(uint32_t *gw_ip_be_out) {
    uint32_t gw = 0;
    bool up = false;
    if (s_ops.wifi_link_up) {
        up = s_ops.wifi_link_up(&gw);
    }
#ifndef LAUNCH_ESP_HOST_TEST
    else {
        up = wifi_has_addr();
    }
    if (up && gw == 0) {
        esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t info;
        if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK) {
            gw = info.gw.addr;
        }
    }
#endif
    if (gw_ip_be_out) *gw_ip_be_out = gw;
    return up;
}

static bool resolve_probe_target_be(const gate_cfg_t *cfg, uint32_t gw_ip_be, uint32_t *target_be_out) {
    if (cfg->probe_ip[0]) {
        uint8_t oct[4];
        if (!parse_ipv4(cfg->probe_ip, oct)) return false;
        *target_be_out = ipv4_octets_to_be(oct);
        return *target_be_out != 0;
    }
    if (gw_ip_be == 0) return false;
    *target_be_out = gw_ip_be;
    return true;
}

#if LAUNCH_ESP_USE_LWIP_ICMP
/* Runs on the lwIP tcpip thread (tcpip core lock already held). */
static u8_t launch_icmp_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr) {
    (void)arg; (void)pcb;
    if (!addr || !IP_IS_V4(addr)) return 0;
    struct ip_hdr iph;
    if (pbuf_copy_partial(p, &iph, sizeof iph, 0) != sizeof iph) return 0;
    u16_t hl = (u16_t)(IPH_HL(&iph) * 4u);
    struct icmp_echo_hdr e;
    if (pbuf_copy_partial(p, &e, sizeof e, hl) != sizeof e) return 0;
    if (ICMPH_TYPE(&e) != ICMP_ER) return 0;
    if (lwip_ntohs(e.id) != LAUNCH_ICMP_ID_WIFI) return 0;

    if (s_wifi_probe.inflight &&
        lwip_ntohs(e.seqno) == s_wifi_probe.seq &&
        ip_2_ip4(addr)->addr == s_wifi_probe.target_be) {
        s_wifi_probe.inflight = false;
        s_wifi_probe.ok = true;
        int32_t rtt = (int32_t)(now_ms() - s_wifi_probe.sent_ms);
        s_wifi_probe.rtt_ms = rtt >= 0 ? rtt : 0;
    }
    pbuf_free(p);
    return 1;
}

/* Caller holds LOCK_TCPIP_CORE(). */
static bool icmp_ensure_pcb_locked(void) {
    if (s_icmp_pcb) return true;
    s_icmp_pcb = raw_new(IP_PROTO_ICMP);
    if (!s_icmp_pcb) return false;
    raw_recv(s_icmp_pcb, launch_icmp_recv, NULL);
    raw_bind(s_icmp_pcb, IP4_ADDR_ANY);
    return true;
}

/* Sends one ICMP echo request over the Wi-Fi STA netif. Caller holds LOCK_TCPIP_CORE(). */
static bool icmp_send_probe_locked(struct netif *sta_nif, uint32_t target_be, uint32_t now) {
    if (!icmp_ensure_pcb_locked()) return false;

    const u16_t len = (u16_t)(sizeof(struct icmp_echo_hdr) + 8u);
    struct pbuf *p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
    if (!p) return false;

    struct icmp_echo_hdr *e = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(e, ICMP_ECHO);
    ICMPH_CODE_SET(e, 0);
    e->id = lwip_htons(LAUNCH_ICMP_ID_WIFI);
    e->seqno = lwip_htons(++s_wifi_probe.seq);
    memset((uint8_t *)e + sizeof *e, 0x5a, 8);
    e->chksum = 0;
    e->chksum = inet_chksum(e, len);

    ip4_addr_t target4;
    target4.addr = target_be;
    ip_addr_t dst;
    ip_addr_copy_from_ip4(dst, target4);

    err_t err;
    if (sta_nif && netif_is_up(sta_nif) && !ip4_addr_isany_val(*netif_ip4_addr(sta_nif))) {
        ip_addr_t src;
        ip_addr_copy_from_ip4(src, *netif_ip4_addr(sta_nif));
        err = raw_sendto_if_src(s_icmp_pcb, p, &dst, sta_nif, &src);
    } else {
        err = raw_sendto(s_icmp_pcb, p, &dst);
    }
    pbuf_free(p);
    if (err != ERR_OK) return false;

    s_wifi_probe.target_be = target_be;
    s_wifi_probe.inflight = true;
    s_wifi_probe.sent_ms = now ? now : 1;
    return true;
}
#endif

static void icmp_probe_poll(bool link_up, uint32_t gw_ip_be, const gate_cfg_t *cfg,
                            uint32_t now, bool *ok_out, bool *no_target_out) {
    bool want_icmp = link_up && strcmp(cfg->detect, "icmp") == 0;
    uint32_t target_be = 0;
    bool has_target = want_icmp && resolve_probe_target_be(cfg, gw_ip_be, &target_be);

#if LAUNCH_ESP_USE_LWIP_ICMP
    /* Look up STA netif outside TCPIP core lock to avoid nested netif locks. */
    struct netif *sta_nif = NULL;
    if (has_target) {
        esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (sta) sta_nif = (struct netif *)esp_netif_get_netif_impl(sta);
    }

    LOCK_TCPIP_CORE();
    if (!want_icmp) {
        probe_reset_nolock(&s_wifi_probe);
    } else if (s_wifi_probe.inflight) {
        if ((int32_t)(now - s_wifi_probe.sent_ms) >= (int32_t)cfg->probe_timeout_ms) {
            s_wifi_probe.inflight = false;
            s_wifi_probe.ok = false;
            s_wifi_probe.rtt_ms = -1;
        }
    } else if (!s_wifi_probe.sent_ms ||
               (int32_t)(now - s_wifi_probe.sent_ms) >= (int32_t)cfg->probe_interval_ms) {
        if (!has_target) {
            s_wifi_probe.no_target = true;
            s_wifi_probe.ok = false;
            s_wifi_probe.rtt_ms = -1;
            s_wifi_probe.sent_ms = now ? now : 1;
        } else if (!icmp_send_probe_locked(sta_nif, target_be, now)) {
            s_wifi_probe.no_target = false;
            s_wifi_probe.sent_ms = now ? now : 1;
        } else {
            s_wifi_probe.no_target = false;
        }
    }
    *ok_out = s_wifi_probe.ok;
    *no_target_out = s_wifi_probe.no_target;
    UNLOCK_TCPIP_CORE();
#else
    if (!want_icmp) {
        probe_reset_nolock(&s_wifi_probe);
    } else if (s_wifi_probe.inflight) {
        if ((int32_t)(now - s_wifi_probe.sent_ms) >= (int32_t)cfg->probe_timeout_ms) {
            s_wifi_probe.inflight = false;
            s_wifi_probe.ok = false;
            s_wifi_probe.rtt_ms = -1;
        }
    } else if (!s_wifi_probe.sent_ms ||
               (int32_t)(now - s_wifi_probe.sent_ms) >= (int32_t)cfg->probe_interval_ms) {
        bool ht = has_target;
        uint16_t next_seq = (uint16_t)(s_wifi_probe.seq + 1u);
        if (!has_target || !launch_esp_test_icmp_send(target_be, next_seq, &ht)) {
            s_wifi_probe.no_target = !ht;
            if (!ht) {
                s_wifi_probe.ok = false;
                s_wifi_probe.rtt_ms = -1;
            }
            s_wifi_probe.sent_ms = now ? now : 1;
        } else {
            s_wifi_probe.seq = next_seq;
            s_wifi_probe.target_be = target_be;
            s_wifi_probe.inflight = true;
            s_wifi_probe.sent_ms = now ? now : 1;
            s_wifi_probe.no_target = false;
        }
    }
    *ok_out = s_wifi_probe.ok;
    *no_target_out = s_wifi_probe.no_target;
#endif
}

static void probe_snapshot(bool *ok_out, bool *no_target_out, int32_t *rtt_out) {
#if LAUNCH_ESP_USE_LWIP_ICMP
    LOCK_TCPIP_CORE();
    *ok_out = s_wifi_probe.ok;
    *no_target_out = s_wifi_probe.no_target;
    *rtt_out = s_wifi_probe.rtt_ms;
    UNLOCK_TCPIP_CORE();
#else
    *ok_out = s_wifi_probe.ok;
    *no_target_out = s_wifi_probe.no_target;
    *rtt_out = s_wifi_probe.rtt_ms;
#endif
}

/* ---- raw & debounced gate tracking ---------------------------------------- */

static bool wifi_raw_eval(bool link_up, bool probe_ok, bool probe_no_target) {
    if (!link_up) return false;
    if (strcmp(s_gates_cfg.wifi.detect, "link") == 0) return true;
    if (probe_no_target) return true;
    return probe_ok;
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

static bool gate_deb_up(const char *w) {
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) return s_wifi_deb.up;
    if (strcmp(w, "wireguard") == 0) return wg_c5_is_confirmed();
    return false;
}

static bool gate_open_for(const char *w) {
    if (!w || strcmp(w, "none") == 0) return false;
    if (s_now) return true;
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) return s_wifi_deb.up;
    if (strcmp(w, "wireguard") == 0) return wg_c5_is_confirmed();
    return false;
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

static bool has_unstarted_active(void) {
    for (int i = 0; i < s_n; i++) {
        if (entry_active(&s_ent[i]) && !s_ent[i].started) return true;
    }
    return false;
}

static void emit_stopped(const char *name, const char *when, const char *reason) {
    char nm[80], ew[24], b[192];
    json_escape(nm, sizeof nm, name);
    json_escape(ew, sizeof ew, when);
    snprintf(b, sizeof b,
             "{\"kind\":\"pex\",\"name\":\"%s\",\"when\":\"%s\",\"reason\":\"%s\"}",
             nm, ew, reason);
    emit_event("launch.stopped", b);
}

/* ---- public lifecycle ----------------------------------------------------- */

bool launch_esp_wifi_up(void) {
    return s_wifi_deb.up;
}

void launch_esp_init(const launch_esp_ops_t *ops) {
#if LAUNCH_ESP_USE_LWIP_ICMP
    if (!s_mu) {
        s_mu = xSemaphoreCreateRecursiveMutex();
    }
#endif
    launch_lock();
    if (ops) {
        s_ops = *ops;
    } else {
        memset(&s_ops, 0, sizeof s_ops);
    }
    s_loaded = false;
    s_fallback = false;
    s_now = false;
    snprintf(s_when, sizeof s_when, "wifi");
    s_phase = PH_WAIT;
    s_started_ms = 0;
    s_last_started = -1;
    s_n = 0;
    memset(s_ent, 0, sizeof s_ent);
    gates_cfg_defaults(&s_gates_cfg);
    memset(&s_wifi_deb, 0, sizeof s_wifi_deb);
    s_wifi_link_cached = false;
    probe_reset();
    launch_unlock();
}

void launch_esp_poll(void) {
    uint32_t gw_ip_be = 0;
    bool link_up = query_wifi_link(&gw_ip_be);
    uint32_t now = now_ms();

    /* Collect at most one stop action and one start action to invoke outside s_mu. */
    char stop_name[33] = "";
    char stop_when[16] = "";
    bool do_stop = false;

    char start_name[33] = "";
    bool do_start = false;
    int start_idx = -1;

    launch_lock();
    if (!s_loaded) load_list_locked();

    s_wifi_link_cached = link_up;
    gate_cfg_t wcfg = s_gates_cfg.wifi;
    bool probe_ok = false, probe_no_target = false;
    icmp_probe_poll(link_up, gw_ip_be, &wcfg, now, &probe_ok, &probe_no_target);
    bool raw_up = wifi_raw_eval(link_up, probe_ok, probe_no_target);
    debounce_update(&s_wifi_deb, raw_up, wcfg.up_ms, wcfg.down_ms, now);

    /* Monitor stop_on_loss entries continuously even after initial boot finishes. */
    for (int i = 0; i < s_n; i++) {
        entry_t *e = &s_ent[i];
        if (!entry_active(e) || !e->stop_on_loss || !e->started) continue;
        if (gate_deb_up(e->when)) {
            e->armed_loss = true;
            continue;
        }
        if (!e->armed_loss) continue;
        snprintf(stop_name, sizeof stop_name, "%.32s", e->name);
        snprintf(stop_when, sizeof stop_when, "%.15s", e->when);
        do_stop = true;
        e->started = false;
        e->armed_loss = false;
        e->stopped_ms = now ? now : 1;
        if (s_last_started == i) {
            s_started_ms = 0;
            s_last_started = -1;
        }
        if (s_phase == PH_DONE) {
            s_phase = PH_WAIT;
        }
        break;
    }

    if (!do_stop && s_phase != PH_DONE) {
        bool settling = false;
        if (s_started_ms) {
            if ((int32_t)(now - s_started_ms) < (int32_t)LAUNCH_GAP_MS) {
                s_phase = PH_GAP;
                settling = true;
            } else {
                s_started_ms = 0;
            }
        }
        if (!settling) {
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
                snprintf(start_name, sizeof start_name, "%s", e->name);
                do_start = true;
                start_idx = pick;
                e->started = true;
                e->armed_loss = e->stop_on_loss && gate_deb_up(e->when);
                e->stopped_ms = 0;
                started++;
                s_last_started = pick;
                if (started < active) {
                    s_started_ms = now ? now : 1;
                }
            }

            if (started >= active) {
                s_phase = PH_DONE;
                s_started_ms = 0;
            } else if (s_started_ms) {
                s_phase = PH_GAP;
            } else {
                bool any_ready = false;
                for (int i = 0; i < s_n; i++) {
                    if (entry_ready(&s_ent[i], now)) { any_ready = true; break; }
                }
                s_phase = any_ready ? PH_GAP : PH_WAIT;
            }
        }
    }
    launch_unlock();

    if (do_stop) {
        if (s_ops.stop_unload_pex && (!s_ops.is_loaded_pex || s_ops.is_loaded_pex(stop_name))) {
            int rc = s_ops.stop_unload_pex(stop_name);
#ifndef LAUNCH_ESP_HOST_TEST
            ESP_LOGI(TAG, "stop+unload pex %s (condition lost, rc=%d)", stop_name, rc);
#endif
            (void)rc;
        }
        emit_stopped(stop_name, stop_when, "condition_lost");
        return;
    }

    if (do_start) {
        bool already = s_ops.is_loaded_pex && s_ops.is_loaded_pex(start_name);
        int rc = 0;
        if (!already && s_ops.start_pex) {
            rc = s_ops.start_pex(start_name);
        }
        if (rc != 0) {
#ifndef LAUNCH_ESP_HOST_TEST
            ESP_LOGW(TAG, "start %s failed (rc=%d)", start_name, rc);
#endif
            launch_lock();
            if (s_last_started == start_idx) {
                s_started_ms = 0;
            }
            launch_unlock();
        } else {
#ifndef LAUNCH_ESP_HOST_TEST
            ESP_LOGI(TAG, "%s %s", already ? "already loaded" : "started", start_name);
#endif
        }
    }
}

void launch_esp_now(void) {
    launch_lock();
    if (!s_loaded) load_list_locked();
    if (!has_unstarted_active()) {
        s_phase = PH_DONE;
        launch_unlock();
        return;
    }
    s_now = true;
    for (int i = 0; i < s_n; i++) {
        if (!s_ent[i].started) s_ent[i].stopped_ms = 0;
    }
    if (s_phase == PH_DONE || s_phase == PH_WAIT) {
        s_phase = PH_GAP;
    }
    launch_unlock();
}

/* ---- JSON formatting & launch.set ----------------------------------------- */

static const char *phase_name(void) {
    if (s_phase == PH_DONE) return "done";
    if (s_phase == PH_GAP) return "running";
    return "waiting";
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

size_t launch_esp_status_json(char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;

    launch_lock();
    if (!s_loaded) load_list_locked();

    bool probe_ok = false, probe_no_target = false;
    int32_t wifi_rtt = -1;
    probe_snapshot(&probe_ok, &probe_no_target, &wifi_rtt);
    bool wifi_raw = wifi_raw_eval(s_wifi_link_cached, probe_ok, probe_no_target);

    char when[24], gcfg[384];
    json_escape(when, sizeof when, s_when);
    fmt_gates_cfg(gcfg, sizeof gcfg, &s_gates_cfg);

    int active = 0, started = 0;
    for (int i = 0; i < s_n; i++) {
        if (!entry_active(&s_ent[i])) continue;
        active++;
        if (s_ent[i].started) started++;
    }

    bool wg_ok = wg_c5_is_confirmed();
    int hdr = snprintf(dst, cap,
        "{\"when\":\"%s\",\"source\":\"%s\",\"phase\":\"%s\",\"reason\":\"\","
        "\"safe_mode\":false,\"watchdog\":false,\"gate\":%s,"
        "\"gates\":{\"boot\":true,\"wifi\":%s,\"wireguard\":%s},"
        "\"gates_raw\":{\"wifi\":%s,\"wifi_rtt_ms\":%ld,\"wireguard\":%s,\"wireguard_rtt_ms\":-1},"
        "\"gates_cfg\":%s,"
        "\"now\":%s,\"index\":%d,\"count\":%d,\"entries\":[",
        when, s_fallback ? "fallback" : "launch", phase_name(),
        gate_open_for(s_when) ? "true" : "false",
        s_wifi_deb.up ? "true" : "false",
        wg_ok ? "true" : "false",
        wifi_raw ? "true" : "false",
        (long)wifi_rtt,
        wg_ok ? "true" : "false",
        gcfg,
        s_now ? "true" : "false",
        started, active);
    if (hdr < 0 || (size_t)hdr >= cap) {
        launch_unlock();
        dst[cap - 1] = '\0';
        return cap - 1;
    }

    size_t n = (size_t)hdr;
    for (int i = 0; i < s_n; i++) {
        char nm[80], ew[24], ent[256];
        json_escape(nm, sizeof nm, s_ent[i].name);
        json_escape(ew, sizeof ew, s_ent[i].when);
        int w = snprintf(ent, sizeof ent,
            "%s{\"kind\":\"pex\",\"name\":\"%s\",\"when\":\"%s\","
            "\"enabled\":%s,\"stop_on_loss\":%s,\"started\":%s}",
            i ? "," : "", nm, ew,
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
    launch_unlock();
    if (tail < 0 || n + (size_t)tail >= cap) return cap - 1;
    return n + (size_t)tail;
}

static bool parse_u32_opt(const char *frame, const char *pfx, const char *key,
                          const char *alias, uint32_t lo, uint32_t hi,
                          uint32_t *out, const char **err, const char *err_msg) {
    char path[80];
    snprintf(path, sizeof path, "%s%s", pfx, key);
    if (!pex_json_find(frame, path, NULL)) {
        if (!alias) return true;
        snprintf(path, sizeof path, "%s%s", pfx, alias);
        if (!pex_json_find(frame, path, NULL)) return true;
    }
    int64_t v = 0;
    if (!pex_json_int(frame, path, &v) || v < (int64_t)lo || v > (int64_t)hi) {
        *err = err_msg;
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_gate_cfg(const char *frame, const char *pfx, const char *which,
                           bool is_wg, gate_cfg_t *g, const char **err) {
    char path[80], sub[64], alias[64], str[24];
    snprintf(path, sizeof path, "%sgates_cfg.%s", pfx, which);
    const char *obj = pex_json_find(frame, path, NULL);
    if (!obj) return true;
    if (*obj != '{') {
        *err = "gates_cfg entry must be an object";
        return false;
    }

    snprintf(path, sizeof path, "%sgates_cfg.%s.detect", pfx, which);
    snprintf(alias, sizeof alias, "%sgates_cfg.%s.mode", pfx, which);
    const char *det_path = pex_json_find(frame, path, NULL) ? path
                         : pex_json_find(frame, alias, NULL) ? alias : NULL;
    if (det_path) {
        if (!pex_json_str(frame, det_path, str, sizeof str) ||
            !(is_wg ? known_wg_detect(str) : known_wifi_detect(str))) {
            *err = is_wg ? "wireguard.detect is \"icmp\", \"handshake\" or \"uplink\""
                         : "wifi.detect is \"icmp\" or \"link\"";
            return false;
        }
        snprintf(g->detect, sizeof g->detect, "%.15s", str);
    } else if (is_wg) {
        snprintf(path, sizeof path, "%sgates_cfg.wireguard.require_ping", pfx);
        if (pex_json_find(frame, path, NULL)) {
            int rp = 0;
            if (!pex_json_bool(frame, path, &rp)) {
                *err = "require_ping must be boolean";
                return false;
            }
            snprintf(g->detect, sizeof g->detect, "%s", rp ? "uplink" : "handshake");
        }
    }

    snprintf(path, sizeof path, "%sgates_cfg.%s.probe_ip", pfx, which);
    if (pex_json_find(frame, path, NULL)) {
        if (!pex_json_str(frame, path, str, sizeof str) || !probe_ip_valid(str)) {
            *err = "probe_ip must be empty or a valid IPv4 address";
            return false;
        }
        snprintf(g->probe_ip, sizeof g->probe_ip, "%.15s", str);
    }

    snprintf(sub, sizeof sub, "gates_cfg.%s.probe_interval_ms", which);
    if (!parse_u32_opt(frame, pfx, sub, NULL, GATE_PROBE_INT_MIN_MS, GATE_PROBE_INT_MAX_MS,
                       &g->probe_interval_ms, err, "probe_interval_ms must be 1000..300000"))
        return false;

    snprintf(sub, sizeof sub, "gates_cfg.%s.probe_timeout_ms", which);
    if (!parse_u32_opt(frame, pfx, sub, NULL, GATE_PROBE_TO_MIN_MS, GATE_PROBE_TO_MAX_MS,
                       &g->probe_timeout_ms, err, "probe_timeout_ms must be 200..30000"))
        return false;

    snprintf(sub, sizeof sub, "gates_cfg.%s.up_ms", which);
    snprintf(alias, sizeof alias, "gates_cfg.%s.up_debounce_ms", which);
    if (!parse_u32_opt(frame, pfx, sub, alias, GATE_UP_MIN_MS, GATE_UP_MAX_MS,
                       &g->up_ms, err, "up_ms must be 0..300000"))
        return false;

    snprintf(sub, sizeof sub, "gates_cfg.%s.down_ms", which);
    snprintf(alias, sizeof alias, "gates_cfg.%s.down_grace_ms", which);
    if (!parse_u32_opt(frame, pfx, sub, alias, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS,
                       &g->down_ms, err, "down_ms must be 1000..3600000"))
        return false;

    snprintf(sub, sizeof sub, "gates_cfg.%s.cooldown_ms", which);
    if (!parse_u32_opt(frame, pfx, sub, NULL, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS,
                       &g->cooldown_ms, err, "cooldown_ms must be 0..3600000"))
        return false;

    return true;
}

int launch_esp_set_json(const char *frame, char *dst, size_t cap, const char **err) {
    const char *dummy_err = NULL;
    if (!err) err = &dummy_err;
    if (!frame || !dst || cap == 0) {
        *err = "bad request";
        return -1;
    }

    const char *pfx = pex_json_find(frame, "params", NULL) ? "params." : "";

    launch_lock();
    if (!s_loaded) load_list_locked();

    char key[80];
    char when[16] = "wifi";
    snprintf(key, sizeof key, "%swhen", pfx);
    if (pex_json_find(frame, key, NULL)) {
        if (!pex_json_str(frame, key, when, sizeof when) || !known_when(when)) {
            launch_unlock();
            *err = "when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\"";
            return -1;
        }
    }

    gates_cfg_t gcfg = s_gates_cfg;
    snprintf(key, sizeof key, "%sgates_cfg", pfx);
    const char *gobj = pex_json_find(frame, key, NULL);
    if (gobj) {
        if (*gobj != '{') {
            launch_unlock();
            *err = "gates_cfg must be an object";
            return -1;
        }
        if (!parse_gate_cfg(frame, pfx, "wifi", false, &gcfg.wifi, err) ||
            !parse_gate_cfg(frame, pfx, "wireguard", true, &gcfg.wg, err)) {
            launch_unlock();
            return -1;
        }
    }

    snprintf(key, sizeof key, "%sentries", pfx);
    int nent = pex_json_len(frame, key);
    if (nent < 0) {
        launch_unlock();
        *err = "need {\"entries\":[...]}";
        return -1;
    }
    if (nent > LAUNCH_MAX) {
        launch_unlock();
        *err = "at most 16 entries";
        return -1;
    }

    size_t max_file = sizeof s_file;
    if (cap > 64 && cap - 64 < max_file) max_file = cap - 64;
    if (max_file < 420) {
        launch_unlock();
        *err = "list too long";
        return -1;
    }

    char gbuf[384];
    fmt_gates_cfg(gbuf, sizeof gbuf, &gcfg);
    int hdr = snprintf(s_file, max_file, "{\"when\":\"%s\",\"gates_cfg\":%s,\"entries\":[",
                       when, gbuf);
    if (hdr < 0 || (size_t)hdr >= max_file - 3) {
        launch_unlock();
        *err = "list too long";
        return -1;
    }
    size_t o = (size_t)hdr;

    static char seen[LAUNCH_MAX][33];
    int ns = 0;
    for (int i = 0; i < nent; i++) {
        char kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "%sentries.%d.kind", pfx, i);
        if (!pex_json_str(frame, key, kind, sizeof kind) || strcmp(kind, "pex") != 0) {
            launch_unlock();
            *err = "this image starts PEX apps only";
            return -1;
        }
        snprintf(key, sizeof key, "%sentries.%d.name", pfx, i);
        if (!pex_json_str(frame, key, name, sizeof name) || !name_ok(name)) {
            launch_unlock();
            *err = "name must be letters, digits, underscore or dash";
            return -1;
        }
        for (int k = 0; k < ns; k++) {
            if (strcmp(seen[k], name) == 0) {
                launch_unlock();
                *err = "each name once";
                return -1;
            }
        }
        snprintf(seen[ns], sizeof seen[ns], "%.32s", name);
        ns++;

        int en = 1;
        snprintf(key, sizeof key, "%sentries.%d.enabled", pfx, i);
        pex_json_bool(frame, key, &en);

        snprintf(key, sizeof key, "%sentries.%d.when", pfx, i);
        if (pex_json_find(frame, key, NULL)) {
            if (!pex_json_str(frame, key, ewhen, sizeof ewhen) || !known_when(ewhen)) {
                launch_unlock();
                *err = "entry when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\"";
                return -1;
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
        snprintf(key, sizeof key, "%sentries.%d.stop_on_loss", pfx, i);
        if (pex_json_find(frame, key, NULL)) {
            if (!pex_json_bool(frame, key, &sol)) {
                launch_unlock();
                *err = "stop_on_loss must be boolean";
                return -1;
            }
        }
        if (!loss_allowed_for(ewhen)) {
            sol = 0;
        }

        int w = snprintf(s_file + o, max_file - o,
                         "%s{\"kind\":\"pex\",\"name\":\"%s\",\"when\":\"%s\","
                         "\"enabled\":%s,\"stop_on_loss\":%s}",
                         i ? "," : "", name, ewhen,
                         en ? "true" : "false", sol ? "true" : "false");
        if (w < 0 || o + (size_t)w >= max_file - 3) {
            launch_unlock();
            *err = "list too long";
            return -1;
        }
        o += (size_t)w;
    }
    snprintf(s_file + o, max_file - o, "]}");

    if (fs_write_file(LAUNCH_PATH, s_file, strlen(s_file)) != 0) {
        launch_unlock();
        *err = "write failed";
        return -1;
    }

    /* Apply updated gate detection & hysteresis settings live immediately. */
    if (strcmp(s_gates_cfg.wifi.detect, gcfg.wifi.detect) != 0 ||
        strcmp(s_gates_cfg.wifi.probe_ip, gcfg.wifi.probe_ip) != 0) {
        probe_reset();
    }
    s_gates_cfg = gcfg;

    int rw = snprintf(dst, cap, "{\"stored\":true,\"next_boot\":true,\"file\":%s}", s_file);
    launch_unlock();
    if (rw < 0 || (size_t)rw >= cap) {
        *err = "list too long";
        return -1;
    }
    return 0;
}
