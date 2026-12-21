/* Platform-neutral startup launcher core (shared by RP2350 & ESP32). */
#include "launch_core.h"

#include <stdio.h>
#include <string.h>

#include "api/json_escape.h"
#ifndef LAUNCH_HOST_TEST
#include "autoconf.h"
#endif

#if CONFIG_PEX || defined(ESP_PLATFORM) || defined(LAUNCH_HOST_TEST) || defined(LAUNCH_ESP_HOST_TEST)
#define LAUNCH_CORE_HAVE_PEX_JSON 1
int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_bool(const char *json, const char *path, int *out);
int pex_json_len(const char *json, const char *path);
int pex_json_int(const char *json, const char *path, int64_t *out);
const char *pex_json_find(const char *json, const char *path, size_t *len);
#else
#define LAUNCH_CORE_HAVE_PEX_JSON 0
#endif

void launch_gates_cfg_defaults(launch_gates_cfg_t *c) {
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

bool launch_known_when(const char *w) {
    if (!w) { return false; }
    return strcmp(w, "boot") == 0 ||
           strcmp(w, "wifi") == 0 ||
           strcmp(w, "wireguard") == 0 ||
           strcmp(w, "meshtastic") == 0 ||
           strcmp(w, "none") == 0;
}

bool launch_known_wifi_detect(const char *d) {
    return d && (strcmp(d, "icmp") == 0 || strcmp(d, "link") == 0);
}

bool launch_known_wg_detect(const char *d) {
    return d && (strcmp(d, "icmp") == 0 || strcmp(d, "handshake") == 0 || strcmp(d, "uplink") == 0);
}

bool launch_parse_ipv4(const char *s, uint8_t out[4]) {
    if (!s || !s[0]) { return false; }
    const char *p = s;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') { return false; }
        unsigned v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10u + (unsigned)(*p - '0');
            if (v > 255u) { return false; }
            p++;
            digits++;
        }
        if (digits == 0 || digits > 3) { return false; }
        out[i] = (uint8_t)v;
        if (i < 3) {
            if (*p != '.') { return false; }
            p++;
        }
    }
    if (*p != '\0') { return false; }
    if (out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0) { return false; }
    return true;
}

bool launch_probe_ip_valid(const char *s) {
    if (!s || !s[0]) { return true; }
    uint8_t oct[4];
    return launch_parse_ipv4(s, oct);
}

bool launch_loss_allowed_for(const char *w) {
    return w && (strcmp(w, "wifi") == 0 || strcmp(w, "wireguard") == 0);
}

bool launch_name_ok(const char *s) {
    if (!s) { return false; }
    size_t n = strlen(s);
    if (n < 1 || n > 32) { return false; }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) { return false; }
    }
    return true;
}

bool launch_entry_active(const launch_entry_t *e) {
    return e && e->enabled && strcmp(e->when, "none") != 0;
}

uint32_t launch_clamp_u32(int64_t v, uint32_t lo, uint32_t hi) {
    if (v < (int64_t)lo) { return lo; }
    if (v > (int64_t)hi) { return hi; }
    return (uint32_t)v;
}

void launch_debounce_update(launch_gate_deb_t *d, bool raw,
                            uint32_t up_ms, uint32_t down_ms, uint32_t now) {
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

uint32_t launch_gate_cooldown_ms(const launch_gates_cfg_t *cfg, const char *w) {
    if (!cfg || !w) { return 0; }
    if (strcmp(w, "wifi") == 0) { return cfg->wifi.cooldown_ms; }
    if (strcmp(w, "wireguard") == 0) { return cfg->wg.cooldown_ms; }
    return 0;
}

bool launch_entry_ready(const launch_entry_t *e, bool now_flag,
                        bool deb_up, bool open_for,
                        uint32_t cooldown_ms, uint32_t now) {
    if (!launch_entry_active(e) || e->started) { return false; }
    if (e->stop_on_loss) {
        if (e->stopped_ms) {
            if (!deb_up) { return false; }
            if (cooldown_ms && (int32_t)(now - e->stopped_ms) < (int32_t)cooldown_ms) {
                return false;
            }
            return true;
        }
        if (now_flag) { return true; }
        return deb_up;
    }
    return open_for;
}

bool launch_has_unstarted_active(const launch_entry_t *ent, int n) {
    for (int i = 0; i < n; i++) {
        if (launch_entry_active(&ent[i]) && !ent[i].started) { return true; }
    }
    return false;
}

bool launch_add_entry(launch_entry_t *ent, int *n_inout, int max_ent,
                      char kind, const char *name, const char *when,
                      bool enabled, bool stop_on_loss, int src_index) {
    if (!ent || !n_inout || !name || !name[0] || *n_inout >= max_ent) { return false; }
    for (int i = 0; i < *n_inout; i++) {
        if (strcmp(ent[i].name, name) == 0) { return false; }
    }
    if (!enabled || !when || !when[0] || strcmp(when, "none") == 0) {
        enabled = false;
        when = "none";
    }
    if (!launch_loss_allowed_for(when)) {
        stop_on_loss = false;
    }
    launch_entry_t *e = &ent[(*n_inout)++];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    snprintf(e->name, sizeof e->name, "%s", name);
    snprintf(e->when, sizeof e->when, "%s", when);
    e->enabled = enabled;
    e->stop_on_loss = stop_on_loss;
    e->src_index = src_index;
    return true;
}

int launch_fmt_gates_cfg_json(char *dst, size_t cap, const launch_gates_cfg_t *c) {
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

size_t launch_fmt_status_json(char *dst, size_t cap, const launch_status_info_t *st) {
    if (!dst || cap == 0u || !st || !st->gates_cfg) { return 0u; }
    char when[24], reason[24], gcfg[384];
    api_json_escape(when, sizeof when, st->when ? st->when : "wifi");
    api_json_escape(reason, sizeof reason, st->reason ? st->reason : "");
    launch_fmt_gates_cfg_json(gcfg, sizeof gcfg, st->gates_cfg);

    int active = 0, started = 0;
    for (int i = 0; i < st->n_entries; i++) {
        if (!launch_entry_active(&st->entries[i])) { continue; }
        active++;
        if (st->entries[i].started) { started++; }
    }

    int hdr = snprintf(dst, cap,
        "{\"when\":\"%s\",\"source\":\"%s\",\"phase\":\"%s\",\"reason\":\"%s\","
        "\"safe_mode\":%s,\"watchdog\":%s,\"gate\":%s,"
        "\"gates\":{\"boot\":true,\"wifi\":%s,\"wireguard\":%s},"
        "\"gates_raw\":{\"wifi\":%s,\"wifi_rtt_ms\":%ld,\"wireguard\":%s,\"wireguard_rtt_ms\":%ld},"
        "\"gates_cfg\":%s,"
        "\"now\":%s,\"index\":%d,\"count\":%d,\"entries\":[",
        when, st->fallback ? "fallback" : "launch",
        st->phase_name ? st->phase_name : "waiting", reason,
        st->safe_mode ? "true" : "false",
        st->watchdog ? "true" : "false",
        st->gate_open ? "true" : "false",
        st->wifi_deb_up ? "true" : "false",
        st->wg_deb_up ? "true" : "false",
        st->wifi_raw ? "true" : "false",
        (long)st->wifi_rtt_ms,
        st->wg_raw ? "true" : "false",
        (long)st->wg_rtt_ms,
        gcfg,
        st->now_flag ? "true" : "false",
        started, active);
    if (hdr < 0 || (size_t)hdr >= cap) {
        dst[cap - 1] = '\0';
        return cap - 1;
    }

    size_t n = (size_t)hdr;
    for (int i = 0; i < st->n_entries; i++) {
        const launch_entry_t *e = &st->entries[i];
        char nm[80], ew[24], ent[256];
        api_json_escape(nm, sizeof nm, e->name);
        api_json_escape(ew, sizeof ew, e->when);
        int w = snprintf(ent, sizeof ent,
            "%s{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\","
            "\"enabled\":%s,\"stop_on_loss\":%s,\"started\":%s}",
            i ? "," : "", e->kind == 'l' ? "lua" : "pex", nm, ew,
            e->enabled ? "true" : "false",
            e->stop_on_loss ? "true" : "false",
            e->started ? "true" : "false");
        if (w < 0 || (size_t)w >= sizeof ent) { break; }
        if (n + (size_t)w + 3 > cap) { break; }
        memcpy(dst + n, ent, (size_t)w);
        n += (size_t)w;
        dst[n] = '\0';
    }

    int tail = snprintf(dst + n, cap - n, "]}");
    if (tail < 0 || n + (size_t)tail >= cap) {
        dst[cap - 1] = '\0';
        return cap - 1;
    }
    return n + (size_t)tail;
}

int launch_fmt_stopped_json(char *dst, size_t cap, char kind,
                            const char *name, const char *when, const char *reason) {
    char nm[80], ew[24];
    api_json_escape(nm, sizeof nm, name ? name : "");
    api_json_escape(ew, sizeof ew, when ? when : "");
    return snprintf(dst, cap,
                    "{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\",\"reason\":\"%s\"}",
                    kind == 'l' ? "lua" : "pex", nm, ew, reason ? reason : "");
}

#if LAUNCH_CORE_HAVE_PEX_JSON

void launch_load_gate_cfg(const char *buf, const char *which, bool is_wg, launch_gate_cfg_t *g) {
    char key[64], str[24];
    int64_t v = 0;

    snprintf(key, sizeof key, "gates_cfg.%s.detect", which);
    if (pex_json_str(buf, key, str, sizeof str) && str[0]) {
        if (is_wg ? launch_known_wg_detect(str) : launch_known_wifi_detect(str)) {
            snprintf(g->detect, sizeof g->detect, "%.15s", str);
        }
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.mode", which);
        if (pex_json_str(buf, key, str, sizeof str) && str[0]) {
            if (is_wg ? launch_known_wg_detect(str) : launch_known_wifi_detect(str)) {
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
    if (pex_json_str(buf, key, str, sizeof str) && launch_probe_ip_valid(str)) {
        snprintf(g->probe_ip, sizeof g->probe_ip, "%.15s", str);
    }

    snprintf(key, sizeof key, "gates_cfg.%s.probe_interval_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->probe_interval_ms = launch_clamp_u32(v, GATE_PROBE_INT_MIN_MS, GATE_PROBE_INT_MAX_MS);
    }
    snprintf(key, sizeof key, "gates_cfg.%s.probe_timeout_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->probe_timeout_ms = launch_clamp_u32(v, GATE_PROBE_TO_MIN_MS, GATE_PROBE_TO_MAX_MS);
    }

    snprintf(key, sizeof key, "gates_cfg.%s.up_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->up_ms = launch_clamp_u32(v, GATE_UP_MIN_MS, GATE_UP_MAX_MS);
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.up_debounce_ms", which);
        if (pex_json_int(buf, key, &v)) {
            g->up_ms = launch_clamp_u32(v, GATE_UP_MIN_MS, GATE_UP_MAX_MS);
        }
    }

    snprintf(key, sizeof key, "gates_cfg.%s.down_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->down_ms = launch_clamp_u32(v, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS);
    } else {
        snprintf(key, sizeof key, "gates_cfg.%s.down_grace_ms", which);
        if (pex_json_int(buf, key, &v)) {
            g->down_ms = launch_clamp_u32(v, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS);
        }
    }

    snprintf(key, sizeof key, "gates_cfg.%s.cooldown_ms", which);
    if (pex_json_int(buf, key, &v)) {
        g->cooldown_ms = launch_clamp_u32(v, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS);
    }
}

void launch_load_file_json(const char *buf, bool allow_lua,
                           char when_out[16], launch_gates_cfg_t *gcfg,
                           launch_entry_t *ent, int *n_out, int max_ent) {
    char when[16] = "";
    if (!pex_json_str(buf, "when", when, sizeof when) || !when[0]) {
        snprintf(when_out, 16, "wifi");
    } else {
        snprintf(when_out, 16, "%.15s", when);
    }

    launch_gates_cfg_defaults(gcfg);
    launch_load_gate_cfg(buf, "wifi", false, &gcfg->wifi);
    launch_load_gate_cfg(buf, "wireguard", true, &gcfg->wg);

    int n = pex_json_len(buf, "entries");
    for (int i = 0; i < n && *n_out < max_ent; i++) {
        char key[48], kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "entries.%d.kind", i);
        if (!pex_json_str(buf, key, kind, sizeof kind)) { continue; }
        char k = 0;
        if (strcmp(kind, "pex") == 0) {
            k = 'p';
        } else if (allow_lua && strcmp(kind, "lua") == 0) {
            k = 'l';
        } else {
            continue;
        }
        snprintf(key, sizeof key, "entries.%d.name", i);
        if (!pex_json_str(buf, key, name, sizeof name) || !name[0]) { continue; }
        int en = 1;
        snprintf(key, sizeof key, "entries.%d.enabled", i);
        pex_json_bool(buf, key, &en);
        ewhen[0] = '\0';
        snprintf(key, sizeof key, "entries.%d.when", i);
        bool has_when = pex_json_str(buf, key, ewhen, sizeof ewhen) && ewhen[0] != '\0';
        if (!has_when) {
            snprintf(ewhen, sizeof ewhen, "%s", en ? when_out : "none");
        }
        int sol = 0;
        snprintf(key, sizeof key, "entries.%d.stop_on_loss", i);
        pex_json_bool(buf, key, &sol);
        launch_add_entry(ent, n_out, max_ent, k, name, ewhen, en != 0, sol != 0, -1);
    }
}

static bool parse_u32_opt(const char *json, const char *pfx, const char *key,
                          const char *alias, uint32_t lo, uint32_t hi,
                          uint32_t *out, const char **err, const char *err_msg) {
    char path[80];
    snprintf(path, sizeof path, "%s%s", pfx, key);
    if (!pex_json_find(json, path, NULL)) {
        if (!alias) { return true; }
        snprintf(path, sizeof path, "%s%s", pfx, alias);
        if (!pex_json_find(json, path, NULL)) { return true; }
    }
    int64_t v = 0;
    if (!pex_json_int(json, path, &v) || v < (int64_t)lo || v > (int64_t)hi) {
        if (err) { *err = err_msg; }
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_gate_cfg_strict(const char *json, const char *pfx, const char *which,
                                  bool is_wg, launch_gate_cfg_t *g, const char **err) {
    char path[80], sub[64], alias[64], str[24];
    snprintf(path, sizeof path, "%sgates_cfg.%s", pfx, which);
    const char *obj = pex_json_find(json, path, NULL);
    if (!obj) { return true; }
    if (*obj != '{') {
        if (err) { *err = "gates_cfg entry must be an object"; }
        return false;
    }

    snprintf(path, sizeof path, "%sgates_cfg.%s.detect", pfx, which);
    snprintf(alias, sizeof alias, "%sgates_cfg.%s.mode", pfx, which);
    const char *det_path = pex_json_find(json, path, NULL) ? path
                         : pex_json_find(json, alias, NULL) ? alias : NULL;
    if (det_path) {
        if (!pex_json_str(json, det_path, str, sizeof str) ||
            !(is_wg ? launch_known_wg_detect(str) : launch_known_wifi_detect(str))) {
            if (err) {
                *err = is_wg ? "wireguard.detect is \"icmp\", \"handshake\" or \"uplink\""
                             : "wifi.detect is \"icmp\" or \"link\"";
            }
            return false;
        }
        snprintf(g->detect, sizeof g->detect, "%.15s", str);
    } else if (is_wg) {
        snprintf(path, sizeof path, "%sgates_cfg.wireguard.require_ping", pfx);
        if (pex_json_find(json, path, NULL)) {
            int rp = 0;
            if (!pex_json_bool(json, path, &rp)) {
                if (err) { *err = "require_ping must be boolean"; }
                return false;
            }
            snprintf(g->detect, sizeof g->detect, "%s", rp ? "uplink" : "handshake");
        }
    }

    snprintf(path, sizeof path, "%sgates_cfg.%s.probe_ip", pfx, which);
    if (pex_json_find(json, path, NULL)) {
        if (!pex_json_str(json, path, str, sizeof str) || !launch_probe_ip_valid(str)) {
            if (err) { *err = "probe_ip must be empty or a valid IPv4 address"; }
            return false;
        }
        snprintf(g->probe_ip, sizeof g->probe_ip, "%.15s", str);
    }

    snprintf(sub, sizeof sub, "gates_cfg.%s.probe_interval_ms", which);
    if (!parse_u32_opt(json, pfx, sub, NULL, GATE_PROBE_INT_MIN_MS, GATE_PROBE_INT_MAX_MS,
                       &g->probe_interval_ms, err, "probe_interval_ms must be 1000..300000")) {
        return false;
    }
    snprintf(sub, sizeof sub, "gates_cfg.%s.probe_timeout_ms", which);
    if (!parse_u32_opt(json, pfx, sub, NULL, GATE_PROBE_TO_MIN_MS, GATE_PROBE_TO_MAX_MS,
                       &g->probe_timeout_ms, err, "probe_timeout_ms must be 200..30000")) {
        return false;
    }
    snprintf(sub, sizeof sub, "gates_cfg.%s.up_ms", which);
    snprintf(alias, sizeof alias, "gates_cfg.%s.up_debounce_ms", which);
    if (!parse_u32_opt(json, pfx, sub, alias, GATE_UP_MIN_MS, GATE_UP_MAX_MS,
                       &g->up_ms, err, "up_ms must be 0..300000")) {
        return false;
    }
    snprintf(sub, sizeof sub, "gates_cfg.%s.down_ms", which);
    snprintf(alias, sizeof alias, "gates_cfg.%s.down_grace_ms", which);
    if (!parse_u32_opt(json, pfx, sub, alias, GATE_DOWN_MIN_MS, GATE_DOWN_MAX_MS,
                       &g->down_ms, err, "down_ms must be 1000..3600000")) {
        return false;
    }
    snprintf(sub, sizeof sub, "gates_cfg.%s.cooldown_ms", which);
    if (!parse_u32_opt(json, pfx, sub, NULL, GATE_COOL_MIN_MS, GATE_COOL_MAX_MS,
                       &g->cooldown_ms, err, "cooldown_ms must be 0..3600000")) {
        return false;
    }
    return true;
}

bool launch_parse_gates_cfg_strict(const char *json, const char *pfx,
                                   launch_gates_cfg_t *cfg, const char **err) {
    char key[64];
    snprintf(key, sizeof key, "%sgates_cfg", pfx ? pfx : "");
    const char *obj = pex_json_find(json, key, NULL);
    if (!obj) { return true; }
    if (*obj != '{') {
        if (err) { *err = "gates_cfg must be an object"; }
        return false;
    }
    const char *p = pfx ? pfx : "";
    if (!parse_gate_cfg_strict(json, p, "wifi", false, &cfg->wifi, err)) { return false; }
    if (!parse_gate_cfg_strict(json, p, "wireguard", true, &cfg->wg, err)) { return false; }
    return true;
}

bool launch_build_set_file_json(const char *json, const char *pfx, bool allow_lua,
                                const launch_gates_cfg_t *cur_gcfg,
                                char *file_buf, size_t file_cap,
                                launch_gates_cfg_t *out_gcfg, const char **err) {
    const char *p = pfx ? pfx : "";
    char key[80];
    char when[16] = "wifi";
    snprintf(key, sizeof key, "%swhen", p);
    if (pex_json_find(json, key, NULL)) {
        if (!pex_json_str(json, key, when, sizeof when) || !launch_known_when(when)) {
            if (err) { *err = "when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\""; }
            return false;
        }
    }

    launch_gates_cfg_t gcfg = *cur_gcfg;
    if (!launch_parse_gates_cfg_strict(json, p, &gcfg, err)) {
        return false;
    }

    snprintf(key, sizeof key, "%sentries", p);
    int n = pex_json_len(json, key);
    if (n < 0) {
        if (err) { *err = "need {\"entries\":[...]}"; }
        return false;
    }
    if (n > LAUNCH_MAX) {
        if (err) { *err = "at most 16 entries"; }
        return false;
    }
    if (file_cap < 420u) {
        if (err) { *err = "list too long"; }
        return false;
    }

    char gbuf[384];
    launch_fmt_gates_cfg_json(gbuf, sizeof gbuf, &gcfg);
    int hdr = snprintf(file_buf, file_cap, "{\"when\":\"%s\",\"gates_cfg\":%s,\"entries\":[",
                       when, gbuf);
    if (hdr < 0 || (size_t)hdr >= file_cap - 3u) {
        if (err) { *err = "list too long"; }
        return false;
    }
    size_t o = (size_t)hdr;

    char seen[LAUNCH_MAX][33];
    int ns = 0;
    for (int i = 0; i < n; i++) {
        char kind[8], name[40], ewhen[16];
        snprintf(key, sizeof key, "%sentries.%d.kind", p, i);
        if (!pex_json_str(json, key, kind, sizeof kind) ||
            (strcmp(kind, "pex") != 0 && (!allow_lua || strcmp(kind, "lua") != 0))) {
            if (err) {
                *err = allow_lua ? "kind is \"pex\" or \"lua\"" : "this image starts PEX apps only";
            }
            return false;
        }
        snprintf(key, sizeof key, "%sentries.%d.name", p, i);
        if (!pex_json_str(json, key, name, sizeof name) || !launch_name_ok(name)) {
            if (err) { *err = "name must be letters, digits, underscore or dash"; }
            return false;
        }
        for (int k = 0; k < ns; k++) {
            if (strcmp(seen[k], name) == 0) {
                if (err) { *err = "each name once"; }
                return false;
            }
        }
        snprintf(seen[ns], sizeof seen[ns], "%.32s", name);
        ns++;

        int en = 1;
        snprintf(key, sizeof key, "%sentries.%d.enabled", p, i);
        pex_json_bool(json, key, &en);

        snprintf(key, sizeof key, "%sentries.%d.when", p, i);
        if (pex_json_find(json, key, NULL)) {
            if (!pex_json_str(json, key, ewhen, sizeof ewhen) || !launch_known_when(ewhen)) {
                if (err) { *err = "entry when is \"boot\", \"wifi\", \"wireguard\", \"meshtastic\" or \"none\""; }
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
        snprintf(key, sizeof key, "%sentries.%d.stop_on_loss", p, i);
        if (pex_json_find(json, key, NULL)) {
            if (!pex_json_bool(json, key, &sol)) {
                if (err) { *err = "stop_on_loss must be boolean"; }
                return false;
            }
        }
        if (!launch_loss_allowed_for(ewhen)) {
            sol = 0;
        }

        int w = snprintf(file_buf + o, file_cap - o,
                         "%s{\"kind\":\"%s\",\"name\":\"%s\",\"when\":\"%s\","
                         "\"enabled\":%s,\"stop_on_loss\":%s}",
                         i ? "," : "", kind, name, ewhen,
                         en ? "true" : "false", sol ? "true" : "false");
        if (w < 0 || o + (size_t)w >= file_cap - 3u) {
            if (err) { *err = "list too long"; }
            return false;
        }
        o += (size_t)w;
    }
    snprintf(file_buf + o, file_cap - o, "]}");
    if (out_gcfg) { *out_gcfg = gcfg; }
    return true;
}

#endif /* LAUNCH_CORE_HAVE_PEX_JSON */
