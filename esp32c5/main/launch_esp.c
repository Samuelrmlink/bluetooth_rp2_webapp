/*
 * Multi-layer startup launcher for ESP32-C5 / ESP32-C6.
 * Shared gate config, parser, debounce/cooldown FSM, and status JSON builders
 * live in src/launch_core.c. Supports both Wi-Fi and WireGuard ICMP probing
 * while strictly preserving ESP32's collect-then-invoke lock discipline
 * (s_mu is always dropped before start_pex / stop_unload_pex / http_api_emit).
 */
#include "launch_esp.h"
#include "launch_core.h"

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
#include "net/wg.h"
#include "wifi_sta.h"
#define LAUNCH_ESP_USE_LWIP_ICMP 1
#else
#define LAUNCH_ESP_USE_LWIP_ICMP 0
static inline bool wg_is_confirmed(void) { return false; }
static inline bool wg_is_connected(void) { return false; }
#endif

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_bool(const char *json, const char *path, int *out);
int pex_json_len(const char *json, const char *path);
const char *pex_json_find(const char *json, const char *path, size_t *len);

#ifndef LAUNCH_ESP_HOST_TEST
static const char *TAG = "launch";
#endif

enum { PH_WAIT = 0, PH_GAP, PH_DONE };

typedef struct {
    bool     ok;
    bool     no_target;
    bool     inflight;
    uint16_t seq;
    uint32_t sent_ms;
    int32_t  rtt_ms;
    uint32_t target_be;
} icmp_probe_t;

static launch_esp_ops_t   s_ops;
static launch_gates_cfg_t s_gates_cfg;
static launch_gate_deb_t  s_wifi_deb;
static launch_gate_deb_t  s_wg_deb;
static icmp_probe_t       s_wifi_probe = { .rtt_ms = -1 };
static icmp_probe_t       s_wg_probe   = { .rtt_ms = -1 };
static bool               s_wifi_link_cached;
static bool               s_wg_active_cached;
static bool               s_wg_confirmed_cached;

#if LAUNCH_ESP_USE_LWIP_ICMP
static struct raw_pcb    *s_icmp_pcb;
static SemaphoreHandle_t  s_mu;
#endif

static bool           s_loaded;
static bool           s_fallback;
static bool           s_now;
static char           s_when[16] = "wifi";
static int            s_phase = PH_WAIT;
static uint32_t       s_started_ms;
static int            s_last_started = -1;
static int            s_n;
static launch_entry_t s_ent[LAUNCH_MAX];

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

static void probe_reset_nolock(icmp_probe_t *pr) {
    pr->ok = false;
    pr->no_target = false;
    pr->inflight = false;
    pr->sent_ms = 0;
    pr->rtt_ms = -1;
    pr->target_be = 0;
}

static void probe_reset(icmp_probe_t *pr) {
#if LAUNCH_ESP_USE_LWIP_ICMP
    LOCK_TCPIP_CORE();
    probe_reset_nolock(pr);
    UNLOCK_TCPIP_CORE();
#else
    probe_reset_nolock(pr);
#endif
}

static uint32_t ipv4_octets_to_be(const uint8_t oct[4]) {
    uint32_t be = 0;
    memcpy(&be, oct, 4);
    return be;
}

static void load_list_locked(void) {
    s_loaded = true;
    s_n = 0;
    s_last_started = -1;
    s_fallback = false;
    snprintf(s_when, sizeof s_when, "wifi");
    launch_gates_cfg_defaults(&s_gates_cfg);

    size_t got = 0;
    if (fs_read_file(LAUNCH_PATH, s_file, sizeof s_file - 1, &got) == 0 && got > 0) {
        s_file[got] = '\0';
        if (pex_json_len(s_file, "entries") < 0) {
#ifndef LAUNCH_ESP_HOST_TEST
            ESP_LOGW(TAG, "%s is unreadable, nothing starts from it", LAUNCH_PATH);
#endif
            return;
        }
        launch_load_file_json(s_file, false, s_when, &s_gates_cfg, s_ent, &s_n, LAUNCH_MAX);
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
            launch_add_entry(s_ent, &s_n, LAUNCH_MAX, 'p', name, start ? "wifi" : "none", start != 0, false, -1);
        }
    }
}

/* ---- Wi-Fi & WireGuard link queries + non-blocking lwIP ICMP probes ------- */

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

static bool query_wg_link(bool *confirmed_out, uint32_t *probe_ip_be_out) {
    bool conf = wg_is_confirmed();
    if (confirmed_out) *confirmed_out = conf;
    uint32_t pip = 0;
    bool active = false;
#if LAUNCH_ESP_USE_LWIP_ICMP && CONFIG_BTGW_WIREGUARD
    struct netif *wnif = wg_netif_get();
    active = (conf || wg_is_connected()) && wnif != NULL;
    ip4_addr_t p4;
    if (active && wg_probe_ip(&p4)) {
        pip = ip4_addr_get_u32(&p4);
    }
#endif
    if (probe_ip_be_out) *probe_ip_be_out = pip;
    return active;
}

static bool resolve_probe_target_be(const launch_gate_cfg_t *cfg, uint32_t dflt_ip_be, uint32_t *target_be_out) {
    if (cfg->probe_ip[0]) {
        uint8_t oct[4];
        if (!launch_parse_ipv4(cfg->probe_ip, oct)) return false;
        *target_be_out = ipv4_octets_to_be(oct);
        return *target_be_out != 0;
    }
    if (dflt_ip_be == 0) return false;
    *target_be_out = dflt_ip_be;
    return true;
}

#if LAUNCH_ESP_USE_LWIP_ICMP
static u8_t launch_icmp_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr) {
    (void)arg; (void)pcb;
    if (!addr || !IP_IS_V4(addr)) return 0;
    struct ip_hdr iph;
    if (pbuf_copy_partial(p, &iph, sizeof iph, 0) != sizeof iph) return 0;
    u16_t hl = (u16_t)(IPH_HL(&iph) * 4u);
    struct icmp_echo_hdr e;
    if (pbuf_copy_partial(p, &e, sizeof e, hl) != sizeof e) return 0;
    if (ICMPH_TYPE(&e) != ICMP_ER) return 0;

    u16_t id = lwip_ntohs(e.id);
    icmp_probe_t *pr = NULL;
    if (id == LAUNCH_ICMP_ID_WIFI) pr = &s_wifi_probe;
    else if (id == LAUNCH_ICMP_ID_WG) pr = &s_wg_probe;
    else return 0;

    if (pr->inflight &&
        lwip_ntohs(e.seqno) == pr->seq &&
        ip_2_ip4(addr)->addr == pr->target_be) {
        pr->inflight = false;
        pr->ok = true;
        int32_t rtt = (int32_t)(now_ms() - pr->sent_ms);
        pr->rtt_ms = rtt >= 0 ? rtt : 0;
    }
    pbuf_free(p);
    return 1;
}

static bool icmp_ensure_pcb_locked(void) {
    if (s_icmp_pcb) return true;
    s_icmp_pcb = raw_new(IP_PROTO_ICMP);
    if (!s_icmp_pcb) return false;
    raw_recv(s_icmp_pcb, launch_icmp_recv, NULL);
    raw_bind(s_icmp_pcb, IP4_ADDR_ANY);
    return true;
}

static bool icmp_send_probe_locked(int which, icmp_probe_t *pr, struct netif *nif,
                                   uint32_t target_be, uint32_t now) {
    if (!icmp_ensure_pcb_locked()) return false;

    const u16_t len = (u16_t)(sizeof(struct icmp_echo_hdr) + 8u);
    struct pbuf *p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
    if (!p) return false;

    struct icmp_echo_hdr *e = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(e, ICMP_ECHO);
    ICMPH_CODE_SET(e, 0);
    e->id = lwip_htons((u16_t)(which == LAUNCH_PROBE_WIFI ? LAUNCH_ICMP_ID_WIFI : LAUNCH_ICMP_ID_WG));
    e->seqno = lwip_htons(++pr->seq);
    memset((uint8_t *)e + sizeof *e, 0x5a, 8);
    e->chksum = 0;
    e->chksum = inet_chksum(e, len);

    ip4_addr_t target4;
    target4.addr = target_be;
    ip_addr_t dst;
    ip_addr_copy_from_ip4(dst, target4);

    err_t err;
    if (nif && netif_is_up(nif) && !ip4_addr_isany_val(*netif_ip4_addr(nif))) {
        ip_addr_t src;
        ip_addr_copy_from_ip4(src, *netif_ip4_addr(nif));
        err = raw_sendto_if_src(s_icmp_pcb, p, &dst, nif, &src);
    } else if (which == LAUNCH_PROBE_WIFI) {
        err = raw_sendto(s_icmp_pcb, p, &dst);
    } else {
        pbuf_free(p);
        return false;
    }
    pbuf_free(p);
    if (err != ERR_OK) return false;

    pr->target_be = target_be;
    pr->inflight = true;
    pr->sent_ms = now ? now : 1;
    return true;
}
#endif

static void icmp_probe_poll(int which, icmp_probe_t *pr, bool link_up, uint32_t dflt_ip_be,
                            const launch_gate_cfg_t *cfg, uint32_t now,
                            bool *ok_out, bool *no_target_out) {
    bool want_icmp = link_up && strcmp(cfg->detect, "icmp") == 0;
    uint32_t target_be = 0;
    bool has_target = want_icmp && resolve_probe_target_be(cfg, dflt_ip_be, &target_be);

#if LAUNCH_ESP_USE_LWIP_ICMP
    struct netif *nif = NULL;
    if (has_target) {
        if (which == LAUNCH_PROBE_WIFI) {
            esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (sta) nif = (struct netif *)esp_netif_get_netif_impl(sta);
        } else {
            nif = wg_netif_get();
        }
    }

    LOCK_TCPIP_CORE();
    if (!want_icmp) {
        probe_reset_nolock(pr);
    } else if (pr->inflight) {
        if ((int32_t)(now - pr->sent_ms) >= (int32_t)cfg->probe_timeout_ms) {
            pr->inflight = false;
            pr->ok = false;
            pr->rtt_ms = -1;
        }
    } else if (!pr->sent_ms || (int32_t)(now - pr->sent_ms) >= (int32_t)cfg->probe_interval_ms) {
        if (!has_target) {
            pr->no_target = true;
            pr->ok = false;
            pr->rtt_ms = -1;
            pr->sent_ms = now ? now : 1;
        } else if (!icmp_send_probe_locked(which, pr, nif, target_be, now)) {
            pr->no_target = false;
            pr->sent_ms = now ? now : 1;
        } else {
            pr->no_target = false;
        }
    }
    *ok_out = pr->ok;
    *no_target_out = pr->no_target;
    UNLOCK_TCPIP_CORE();
#else
    if (!want_icmp) {
        probe_reset_nolock(pr);
    } else if (pr->inflight) {
        if ((int32_t)(now - pr->sent_ms) >= (int32_t)cfg->probe_timeout_ms) {
            pr->inflight = false;
            pr->ok = false;
            pr->rtt_ms = -1;
        }
    } else if (!pr->sent_ms || (int32_t)(now - pr->sent_ms) >= (int32_t)cfg->probe_interval_ms) {
        bool ht = has_target;
        uint16_t next_seq = (uint16_t)(pr->seq + 1u);
        if (!has_target || (which == LAUNCH_PROBE_WIFI && !launch_esp_test_icmp_send(target_be, next_seq, &ht))) {
            pr->no_target = !ht;
            if (!ht) {
                pr->ok = false;
                pr->rtt_ms = -1;
            }
            pr->sent_ms = now ? now : 1;
        } else {
            pr->seq = next_seq;
            pr->target_be = target_be;
            pr->inflight = true;
            pr->sent_ms = now ? now : 1;
            pr->no_target = false;
        }
    }
    *ok_out = pr->ok;
    *no_target_out = pr->no_target;
#endif
}

static void probe_snapshot(const icmp_probe_t *pr, bool *ok_out, bool *no_target_out, int32_t *rtt_out) {
#if LAUNCH_ESP_USE_LWIP_ICMP
    LOCK_TCPIP_CORE();
    *ok_out = pr->ok;
    *no_target_out = pr->no_target;
    *rtt_out = pr->rtt_ms;
    UNLOCK_TCPIP_CORE();
#else
    *ok_out = pr->ok;
    *no_target_out = pr->no_target;
    *rtt_out = pr->rtt_ms;
#endif
}

/* ---- raw & debounced gate tracking ---------------------------------------- */

static bool wifi_raw_eval(bool link_up, bool probe_ok, bool probe_no_target) {
    if (!link_up) return false;
    if (strcmp(s_gates_cfg.wifi.detect, "link") == 0) return true;
    if (probe_no_target) return true;
    return probe_ok;
}

static bool wg_raw_eval(bool active, bool confirmed, bool probe_ok, bool probe_no_target) {
    if (strcmp(s_gates_cfg.wg.detect, "handshake") == 0 ||
        strcmp(s_gates_cfg.wg.detect, "uplink") == 0) {
        return confirmed;
    }
    if (!active) return false;
    if (probe_no_target) return confirmed;
    return probe_ok;
}

static bool gate_deb_up(const char *w) {
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) return s_wifi_deb.up;
    if (strcmp(w, "wireguard") == 0) return s_wg_deb.up;
    return false;
}

static bool gate_open_for(const char *w) {
    if (!w || strcmp(w, "none") == 0) return false;
    if (s_now) return true;
    if (strcmp(w, "boot") == 0) return true;
    if (strcmp(w, "wifi") == 0) return s_wifi_deb.up;
    if (strcmp(w, "wireguard") == 0) return s_wg_deb.up;
    return false;
}

static bool entry_ready(const launch_entry_t *e, uint32_t now) {
    return launch_entry_ready(e, s_now, gate_deb_up(e->when), gate_open_for(e->when),
                              launch_gate_cooldown_ms(&s_gates_cfg, e->when), now);
}

static void emit_stopped(const char *name, const char *when, const char *reason) {
    char b[192];
    if (launch_fmt_stopped_json(b, sizeof b, 'p', name, when, reason) > 0) {
        emit_event("launch.stopped", b);
    }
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
    if (ops) s_ops = *ops;
    else memset(&s_ops, 0, sizeof s_ops);
    s_loaded = false;
    s_fallback = false;
    s_now = false;
    snprintf(s_when, sizeof s_when, "wifi");
    s_phase = PH_WAIT;
    s_started_ms = 0;
    s_last_started = -1;
    s_n = 0;
    memset(s_ent, 0, sizeof s_ent);
    launch_gates_cfg_defaults(&s_gates_cfg);
    memset(&s_wifi_deb, 0, sizeof s_wifi_deb);
    memset(&s_wg_deb, 0, sizeof s_wg_deb);
    s_wifi_link_cached = false;
    s_wg_active_cached = false;
    s_wg_confirmed_cached = false;
    probe_reset(&s_wifi_probe);
    probe_reset(&s_wg_probe);
    launch_unlock();
}

void launch_esp_poll(void) {
    uint32_t gw_ip_be = 0, wg_pip_be = 0;
    bool link_up = query_wifi_link(&gw_ip_be);
    bool wg_conf = false;
    bool wg_act = query_wg_link(&wg_conf, &wg_pip_be);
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
    s_wg_active_cached = wg_act;
    s_wg_confirmed_cached = wg_conf;

    launch_gate_cfg_t wcfg = s_gates_cfg.wifi;
    bool w_ok = false, w_nt = false;
    icmp_probe_poll(LAUNCH_PROBE_WIFI, &s_wifi_probe, link_up, gw_ip_be, &wcfg, now, &w_ok, &w_nt);
    launch_debounce_update(&s_wifi_deb, wifi_raw_eval(link_up, w_ok, w_nt),
                           wcfg.up_ms, wcfg.down_ms, now);

    launch_gate_cfg_t gcfg = s_gates_cfg.wg;
    bool g_ok = false, g_nt = false;
    icmp_probe_poll(LAUNCH_PROBE_WG, &s_wg_probe, wg_act, wg_pip_be, &gcfg, now, &g_ok, &g_nt);
    launch_debounce_update(&s_wg_deb, wg_raw_eval(wg_act, wg_conf, g_ok, g_nt),
                           gcfg.up_ms, gcfg.down_ms, now);

    for (int i = 0; i < s_n; i++) {
        launch_entry_t *e = &s_ent[i];
        if (!launch_entry_active(e) || !e->stop_on_loss || !e->started) continue;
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
                launch_entry_t *e = &s_ent[pick];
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
    if (!launch_has_unstarted_active(s_ent, s_n)) {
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

static const char *phase_name(void) {
    if (s_phase == PH_DONE) return "done";
    if (s_phase == PH_GAP) return "running";
    return "waiting";
}

size_t launch_esp_status_json(char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;

    launch_lock();
    if (!s_loaded) load_list_locked();

    bool w_ok = false, w_nt = false, g_ok = false, g_nt = false;
    int32_t wifi_rtt = -1, wg_rtt = -1;
    probe_snapshot(&s_wifi_probe, &w_ok, &w_nt, &wifi_rtt);
    probe_snapshot(&s_wg_probe, &g_ok, &g_nt, &wg_rtt);

    launch_status_info_t info = {
        .when        = s_when,
        .fallback    = s_fallback,
        .phase_name  = phase_name(),
        .reason      = "",
        .safe_mode   = false,
        .watchdog    = false,
        .gate_open   = gate_open_for(s_when),
        .wifi_deb_up = s_wifi_deb.up,
        .wg_deb_up   = s_wg_deb.up,
        .wifi_raw    = wifi_raw_eval(s_wifi_link_cached, w_ok, w_nt),
        .wifi_rtt_ms = wifi_rtt,
        .wg_raw      = wg_raw_eval(s_wg_active_cached, s_wg_confirmed_cached, g_ok, g_nt),
        .wg_rtt_ms   = wg_rtt,
        .gates_cfg   = &s_gates_cfg,
        .now_flag    = s_now,
        .entries     = s_ent,
        .n_entries   = s_n,
    };
    size_t n = launch_fmt_status_json(dst, cap, &info);
    launch_unlock();
    return n;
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

    size_t max_file = sizeof s_file;
    if (cap > 64 && cap - 64 < max_file) max_file = cap - 64;

    launch_gates_cfg_t gcfg;
    if (!launch_build_set_file_json(frame, pfx, false, &s_gates_cfg, s_file, max_file, &gcfg, err)) {
        launch_unlock();
        return -1;
    }

    if (fs_write_file(LAUNCH_PATH, s_file, strlen(s_file)) != 0) {
        launch_unlock();
        *err = "write failed";
        return -1;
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

    int rw = snprintf(dst, cap, "{\"stored\":true,\"next_boot\":true,\"file\":%s}", s_file);
    launch_unlock();
    if (rw < 0 || (size_t)rw >= cap) {
        *err = "list too long";
        return -1;
    }
    return 0;
}
