#include "pui_meter.h"
#include "pui_core.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#define snprintf pex_snprintf
#else
#include <stdio.h>
#endif
#include <string.h>

/* ---- Freestanding little-endian & JSON helpers ---- */

static uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static bool is_dig(char c) { return c >= '0' && c <= '9'; }

static const char *j_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *j_skip(const char *p) {
    p = j_ws(p);
    if (!p || !*p) return p;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        return *p == '"' ? p + 1 : p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') { p = j_skip(p); continue; }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static const char *j_find(const char *obj, const char *key) {
    if (!obj || !key) return NULL;
    const char *p = j_ws(obj);
    if (*p != '{') return NULL;
    p++;
    size_t klen = strlen(key);
    while (*p) {
        p = j_ws(p);
        if (*p == '}' || !*p) return NULL;
        if (*p == ',') { p++; continue; }
        if (*p != '"') return NULL;
        const char *ks = ++p;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        size_t len = (size_t)(p - ks);
        if (*p != '"') return NULL;
        p = j_ws(p + 1);
        if (*p != ':') return NULL;
        const char *val = j_ws(p + 1);
        if (len == klen && memcmp(ks, key, klen) == 0) return val;
        p = j_skip(val);
    }
    return NULL;
}

static bool j_str(const char *obj, const char *key, char *out, size_t cap) {
    if (!out || cap == 0u) return false;
    out[0] = '\0';
    const char *v = j_find(obj, key);
    if (!v || *v != '"') return false;
    v++;
    size_t o = 0;
    while (*v && *v != '"') {
        char c = *v++;
        if (c == '\\' && *v) {
            char e = *v++;
            if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else c = e;
        }
        if (o + 1u < cap) out[o++] = c;
    }
    out[o] = '\0';
    return true;
}

static bool j_u64(const char *obj, const char *key, uint64_t *out) {
    const char *v = j_find(obj, key);
    if (!v || !is_dig(*v)) return false;
    uint64_t acc = 0ull;
    while (is_dig(*v)) {
        acc = acc * 10ull + (uint64_t)(*v - '0');
        v++;
    }
    if (out) *out = acc;
    return true;
}

static bool j_i64(const char *obj, const char *key, int64_t *out) {
    const char *v = j_find(obj, key);
    if (!v) return false;
    bool neg = false;
    if (*v == '-') { neg = true; v++; }
    if (!is_dig(*v)) return false;
    uint64_t acc = 0ull;
    while (is_dig(*v)) {
        acc = acc * 10ull + (uint64_t)(*v - '0');
        v++;
    }
    if (out) *out = neg ? -(int64_t)acc : (int64_t)acc;
    return true;
}

static bool j_bool(const char *obj, const char *key, bool *out) {
    const char *v = j_find(obj, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0) { if (out) *out = true; return true; }
    if (strncmp(v, "false", 5) == 0) { if (out) *out = false; return true; }
    if (*v == '1') { if (out) *out = true; return true; }
    if (*v == '0') { if (out) *out = false; return true; }
    return false;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* ---- Public Helpers ---- */

void pui_meter_chmap_default(pui_meter_chmap_t *cm, uint8_t n_ch) {
    if (!cm) return;
    memset(cm, 0, sizeof *cm);
    if (n_ch == 0u || n_ch > PUI_METER_MAX_CH) n_ch = 6u;
    cm->n_ch     = n_ch;
    cm->vbus_idx = (n_ch > 0u) ? 0 : -1;
    cm->ibus_idx = (n_ch > 1u) ? 1 : -1;
    cm->dp_idx   = (n_ch > 2u) ? 2 : -1;
    cm->dm_idx   = (n_ch > 3u) ? 3 : -1;
    cm->cc1_idx  = (n_ch > 4u) ? 4 : -1;
    cm->cc2_idx  = (n_ch > 5u) ? 5 : -1;
    for (uint8_t i = 0; i < PUI_METER_MAX_CH; i++) {
        cm->scale_num[i] = 1;
        cm->scale_den[i] = 1000000;
    }
}

void pui_meter_sanitize_id(const char *in, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    size_t w = 0;
    if (in) {
        for (; *in && w + 1u < cap; in++) {
            char c = *in;
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                (c >= 'a' && c <= 'z') || c == '_' || c == '-') {
                out[w++] = c;
            } else {
                out[w++] = '_';
            }
        }
    }
    if (w == 0u) {
        snprintf(out, cap, "unknown");
        return;
    }
    out[w] = '\0';
}

static uint32_t raw_to_milli(int32_t raw, int32_t snum, int32_t sden) {
    int64_t mag = (raw < 0) ? -(int64_t)raw : (int64_t)raw;
    if (snum <= 0) snum = 1;
    if (sden <= 0) sden = 1000000;
    uint64_t v = ((uint64_t)mag * (uint64_t)snum * 1000ull) / (uint64_t)sden;
    return (v > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)v;
}

void pui_meter_raw_to_5ch(const int32_t *raw, uint8_t n_ch,
                          const pui_meter_chmap_t *chmap, uint32_t out_mv5[5]) {
    if (!out_mv5) return;
    out_mv5[0] = out_mv5[1] = out_mv5[2] = out_mv5[3] = out_mv5[4] = 0u;
    if (!raw || n_ch == 0u) return;

    pui_meter_chmap_t def;
    const pui_meter_chmap_t *cm = chmap;
    if (!cm || cm->n_ch == 0u) {
        pui_meter_chmap_default(&def, n_ch);
        cm = &def;
    }

    if (cm->vbus_idx >= 0 && (uint8_t)cm->vbus_idx < n_ch) {
        uint8_t i = (uint8_t)cm->vbus_idx;
        out_mv5[0] = raw_to_milli(raw[i], cm->scale_num[i], cm->scale_den[i]);
    }
    if (cm->ibus_idx >= 0 && (uint8_t)cm->ibus_idx < n_ch) {
        uint8_t i = (uint8_t)cm->ibus_idx;
        out_mv5[1] = raw_to_milli(raw[i], cm->scale_num[i], cm->scale_den[i]);
    }
    if (cm->cc1_idx >= 0 && (uint8_t)cm->cc1_idx < n_ch) {
        uint8_t i = (uint8_t)cm->cc1_idx;
        out_mv5[2] = raw_to_milli(raw[i], cm->scale_num[i], cm->scale_den[i]);
    }
    if (cm->cc2_idx >= 0 && (uint8_t)cm->cc2_idx < n_ch) {
        uint8_t i = (uint8_t)cm->cc2_idx;
        out_mv5[3] = raw_to_milli(raw[i], cm->scale_num[i], cm->scale_den[i]);
    }
    out_mv5[4] = (uint32_t)(((uint64_t)out_mv5[0] * (uint64_t)out_mv5[1]) / 1000ull);
}

static void parse_one_meter_obj(const char *m0, const char *log_dir, pui_meter_status_t *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->log_dir, sizeof out->log_dir, "%s",
             (log_dir && log_dir[0]) ? log_dir : "sd:/meter_logs");
    out->attached = true;

    (void)j_str(m0, "serial", out->serial, sizeof out->serial);
    (void)j_str(m0, "model", out->model, sizeof out->model);
    (void)j_str(m0, "log_session_id", out->log_session_id, sizeof out->log_session_id);

    uint64_t u64 = 0;
    if (j_u64(m0, "sps", &u64)) out->sps = (uint16_t)u64;
    (void)j_bool(m0, "streaming", &out->streaming);
    (void)j_i64(m0, "energy_nwh", &out->energy_nwh);
    (void)j_i64(m0, "charge_nah", &out->charge_nah);
    (void)j_u64(m0, "log_t_start_us", &out->log_t_start_us);
    (void)j_u64(m0, "log_t_end_us", &out->log_t_end_us);
    if (j_u64(m0, "tiers_mask", &u64)) out->tiers_mask = (uint8_t)u64;

    /* Parse dynamic channels[] map */
    out->chmap.vbus_idx = -1;
    out->chmap.ibus_idx = -1;
    out->chmap.cc1_idx  = -1;
    out->chmap.cc2_idx  = -1;
    out->chmap.dp_idx   = -1;
    out->chmap.dm_idx   = -1;
    out->chmap.n_ch     = 0u;
    for (uint8_t i = 0; i < PUI_METER_MAX_CH; i++) {
        out->chmap.scale_num[i] = 1;
        out->chmap.scale_den[i] = 1000000;
    }

    const char *chs = j_find(m0, "channels");
    if (chs && *chs == '[') {
        const char *cp = j_ws(chs + 1);
        uint8_t idx = 0u;
        while (*cp && *cp != ']' && idx < PUI_METER_MAX_CH) {
            cp = j_ws(cp);
            if (*cp == ',') { cp++; continue; }
            if (*cp != '{') { cp = j_skip(cp); continue; }
            char cid[16] = {0};
            (void)j_str(cp, "id", cid, sizeof cid);
            int64_t snum = 1, sden = 1000000;
            (void)j_i64(cp, "scale_num", &snum);
            (void)j_i64(cp, "scale_den", &sden);
            out->chmap.scale_num[idx] = (snum > 0) ? (int32_t)snum : 1;
            out->chmap.scale_den[idx] = (sden > 0) ? (int32_t)sden : 1000000;

            if (strcmp(cid, "vbus") == 0)      out->chmap.vbus_idx = (int8_t)idx;
            else if (strcmp(cid, "ibus") == 0) out->chmap.ibus_idx = (int8_t)idx;
            else if (strcmp(cid, "cc1") == 0)  out->chmap.cc1_idx  = (int8_t)idx;
            else if (strcmp(cid, "cc2") == 0)  out->chmap.cc2_idx  = (int8_t)idx;
            else if (strcmp(cid, "dp") == 0)   out->chmap.dp_idx   = (int8_t)idx;
            else if (strcmp(cid, "dm") == 0)   out->chmap.dm_idx   = (int8_t)idx;

            idx++;
            cp = j_skip(cp);
        }
        out->chmap.n_ch = idx;
    }

    /* Parse latest sample */
    const char *lat = j_find(m0, "latest");
    if (lat && *lat == '{') {
        (void)j_u64(lat, "ts_us", &out->latest_ts_us);
        const char *vals = j_find(lat, "values");
        if (vals && *vals == '[') {
            const char *vp = j_ws(vals + 1);
            uint8_t vi = 0u;
            while (*vp && *vp != ']' && vi < PUI_METER_MAX_CH) {
                vp = j_ws(vp);
                if (*vp == ',') { vp++; continue; }
                bool neg = false;
                if (*vp == '-') { neg = true; vp++; }
                if (!is_dig(*vp)) { vp = j_skip(vp); continue; }
                uint64_t acc = 0ull;
                while (is_dig(*vp)) { acc = acc * 10ull + (uint64_t)(*vp - '0'); vp++; }
                out->latest_raw[vi++] = neg ? -(int32_t)acc : (int32_t)acc;
            }
            if (vi > 0u) {
                out->have_latest = true;
                if (out->chmap.n_ch == 0u) {
                    pui_meter_chmap_default(&out->chmap, vi);
                }
                uint32_t mv5[5];
                pui_meter_raw_to_5ch(out->latest_raw, vi, &out->chmap, mv5);
                out->vbus_mv = mv5[0];
                out->ibus_ma = mv5[1];
                out->cc1_mv  = mv5[2];
                out->cc2_mv  = mv5[3];
                out->pwr_mw  = mv5[4];
            }
        }
    }
}

uint8_t pui_meter_parse_status_all(const char *json, pui_meter_status_t *out, uint8_t max_out) {
    if (!out || max_out == 0u) return 0u;
    if (!json || !json[0]) return 0u;

    /* Extract log.dir if present */
    char log_dir[48];
    snprintf(log_dir, sizeof log_dir, "sd:/meter_logs");
    const char *log_obj = j_find(json, "log");
    if (log_obj && *log_obj == '{') {
        char d[48];
        if (j_str(log_obj, "dir", d, sizeof d) && d[0]) {
            snprintf(log_dir, sizeof log_dir, "%s", d);
        }
    }

    /* Iterate every meter object inside meters[] */
    const char *meters = j_find(json, "meters");
    if (!meters || *meters != '[') return 0u;
    const char *p = j_ws(meters + 1);
    uint8_t n = 0u;
    while (*p && *p != ']' && n < max_out) {
        p = j_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == ']') break;
        if (*p != '{') { p = j_skip(p); continue; }
        parse_one_meter_obj(p, log_dir, &out[n]);
        n++;
        p = j_skip(p);
    }
    return n;
}

bool pui_meter_parse_status(const char *json, pui_meter_status_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->log_dir, sizeof out->log_dir, "sd:/meter_logs");
    return pui_meter_parse_status_all(json, out, 1u) > 0u;
}

int pui_meter_parse_ram_raw(const char *json, const pui_meter_chmap_t *chmap,
                            pui_meter_sec_cb cb, void *ctx) {
    if (!json || !cb) return -1;

    uint64_t fmt = 1u, n_ch_u = 0u, stride_u = 0u, n_pts_u = 0u;
    (void)j_u64(json, "fmt", &fmt);
    if (fmt != 1u) return -2;
    if (!j_u64(json, "n_ch", &n_ch_u) || n_ch_u == 0u || n_ch_u > PUI_METER_MAX_CH) return -3;
    uint8_t n_ch = (uint8_t)n_ch_u;
    (void)j_u64(json, "stride", &stride_u);
    (void)j_u64(json, "n", &n_pts_u);

    uint32_t rec_sz = (uint32_t)(12u + 4u * (uint32_t)n_ch);
    if (stride_u != 0u && stride_u != rec_sz) return -4;

    const char *b64_v = j_find(json, "b64");
    if (!b64_v || *b64_v != '"') return 0;
    const char *p = b64_v + 1;

    /* Streaming base64 decode into a single record buffer (max 12 + 32 = 44 bytes) */
    uint8_t  rec[12u + 4u * PUI_METER_MAX_CH];
    uint32_t rec_pos = 0u;
    uint32_t parsed_recs = 0u;

    /* 1-second chronological bucket accumulator */
    bool     have_bkt = false;
    uint64_t cur_sec  = 0ull;
    uint64_t sum[5]   = {0, 0, 0, 0, 0};
    uint32_t cnt      = 0u;
    int      emitted  = 0;

    int q[4];
    int qn = 0;

    while (*p && *p != '"') {
        char c = *p++;
        if (c == '=' || c == ' ' || c == '\r' || c == '\n' || c == '\t') {
            if (c == '=') {
                if (qn == 2) {
                    rec[rec_pos++] = (uint8_t)((q[0] << 2) | (q[1] >> 4));
                    qn = 0;
                } else if (qn == 3) {
                    rec[rec_pos++] = (uint8_t)((q[0] << 2) | (q[1] >> 4));
                    if (rec_pos < sizeof rec) {
                        rec[rec_pos++] = (uint8_t)(((q[1] & 0x0F) << 4) | (q[2] >> 2));
                    }
                    qn = 0;
                }
                while (*p && *p != '"') p++;
                break;
            }
            continue;
        }
        int v = b64_val(c);
        if (v < 0) continue;
        q[qn++] = v;
        if (qn == 4) {
            uint8_t out3[3];
            out3[0] = (uint8_t)((q[0] << 2) | (q[1] >> 4));
            out3[1] = (uint8_t)(((q[1] & 0x0F) << 4) | (q[2] >> 2));
            out3[2] = (uint8_t)(((q[2] & 0x03) << 6) | q[3]);
            qn = 0;

            for (int k = 0; k < 3; k++) {
                rec[rec_pos++] = out3[k];
                if (rec_pos == rec_sz) {
                    rec_pos = 0u;
                    parsed_recs++;
                    if (n_pts_u > 0u && parsed_recs > n_pts_u) continue;

                    uint64_t ts_us = rd_u64_le(rec);
                    int32_t raw[PUI_METER_MAX_CH];
                    for (uint8_t ch = 0; ch < n_ch; ch++) {
                        raw[ch] = (int32_t)rd_u32_le(rec + 12u + (size_t)ch * 4u);
                    }
                    uint32_t mv5[5];
                    pui_meter_raw_to_5ch(raw, n_ch, chmap, mv5);
                    uint64_t sec = ts_us / 1000000ull;

                    if (have_bkt && sec != cur_sec) {
                        cb((uint32_t)(sum[0] / cnt), (uint32_t)(sum[1] / cnt),
                           (uint32_t)(sum[2] / cnt), (uint32_t)(sum[3] / cnt),
                           (uint32_t)(sum[4] / cnt), ctx);
                        emitted++;
                        sum[0] = sum[1] = sum[2] = sum[3] = sum[4] = 0ull;
                        cnt = 0u;
                    }
                    have_bkt = true;
                    cur_sec = sec;
                    for (int ch = 0; ch < 5; ch++) sum[ch] += mv5[ch];
                    cnt++;
                }
            }
        }
    }

    /* Handle any trailing complete record completed by '=' padding */
    if (rec_pos == rec_sz && (n_pts_u == 0u || parsed_recs < n_pts_u)) {
        uint64_t ts_us = rd_u64_le(rec);
        int32_t raw[PUI_METER_MAX_CH];
        for (uint8_t ch = 0; ch < n_ch; ch++) {
            raw[ch] = (int32_t)rd_u32_le(rec + 12u + (size_t)ch * 4u);
        }
        uint32_t mv5[5];
        pui_meter_raw_to_5ch(raw, n_ch, chmap, mv5);
        uint64_t sec = ts_us / 1000000ull;
        if (have_bkt && sec != cur_sec) {
            cb((uint32_t)(sum[0] / cnt), (uint32_t)(sum[1] / cnt),
               (uint32_t)(sum[2] / cnt), (uint32_t)(sum[3] / cnt),
               (uint32_t)(sum[4] / cnt), ctx);
            emitted++;
            sum[0] = sum[1] = sum[2] = sum[3] = sum[4] = 0ull;
            cnt = 0u;
        }
        have_bkt = true;
        cur_sec = sec;
        for (int ch = 0; ch < 5; ch++) sum[ch] += mv5[ch];
        cnt++;
    }

    if (have_bkt && cnt > 0u) {
        cb((uint32_t)(sum[0] / cnt), (uint32_t)(sum[1] / cnt),
           (uint32_t)(sum[2] / cnt), (uint32_t)(sum[3] / cnt),
           (uint32_t)(sum[4] / cnt), ctx);
        emitted++;
    }

    return emitted;
}

int pui_meter_parse_sessions(const char *json, pui_meter_sess_t *out, uint8_t max_out) {
    if (!json || !out || max_out == 0u) return 0;
    const char *arr = j_find(json, "sessions");
    if (!arr || *arr != '[') return 0;

    const char *p = j_ws(arr + 1);
    uint8_t n = 0u;
    while (*p && *p != ']' && n < max_out) {
        p = j_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p != '{') { p = j_skip(p); continue; }

        pui_meter_sess_t *se = &out[n];
        memset(se, 0, sizeof *se);
        (void)j_str(p, "serial", se->serial, sizeof se->serial);
        (void)j_str(p, "session_id", se->session_id, sizeof se->session_id);
        (void)j_str(p, "model", se->model, sizeof se->model);
        (void)j_u64(p, "t_start_us", &se->t_start_us);
        (void)j_u64(p, "t_end_us", &se->t_end_us);
        uint64_t u = 0;
        if (j_u64(p, "samples", &u)) se->samples = (uint32_t)u;
        if (j_u64(p, "mlog_bytes", &u)) se->mlog_bytes = (uint32_t)u;
        if (j_u64(p, "rollup_bytes", &u)) se->rollup_bytes = (uint32_t)u;
        if (j_u64(p, "tiers_mask", &u)) se->tiers_mask = (uint8_t)u;
        (void)j_bool(p, "active", &se->active);
        char src[12] = {0};
        if (j_str(p, "source", src, sizeof src)) {
            se->on_sd = (strcmp(src, "sd") == 0);
        }

        if (se->session_id[0]) n++;
        p = j_skip(p);
    }
    return (int)n;
}

bool pui_meter_parse_mrol_hdr(const uint8_t buf[64], pui_mrol_hdr_t *out) {
    if (!buf || !out) return false;
    memset(out, 0, sizeof *out);
    out->magic      = rd_u32_le(buf + 0);
    out->version    = rd_u16_le(buf + 4);
    out->hdr_size   = rd_u16_le(buf + 6);
    out->rec_size   = rd_u16_le(buf + 8);
    out->tier_id    = buf[10];
    out->n_channels = buf[11];
    out->minmax_ch  = buf[12];
    out->flags      = buf[13];
    out->bucket_us  = rd_u32_le(buf + 16);
    out->t0_us      = rd_u64_le(buf + 24);
    memcpy(out->session_id, buf + 32, 31u);
    out->session_id[31] = '\0';

    if (out->magic != PUI_MROL_MAGIC || out->version != PUI_MROL_VERSION ||
        out->hdr_size != PUI_MROL_HDR_SIZE ||
        out->n_channels == 0u || out->n_channels > PUI_METER_MAX_CH ||
        out->minmax_ch > 2u || out->bucket_us == 0u) {
        return false;
    }
    uint16_t exp_rec = (uint16_t)(8u + 4u * (uint16_t)out->n_channels + 8u * (uint16_t)out->minmax_ch);
    if (out->rec_size != exp_rec) return false;
    return true;
}

uint32_t pui_meter_calc_mrol_dur_s(const pui_mrol_hdr_t *hdr, uint32_t file_size) {
    if (!hdr || file_size <= (uint32_t)hdr->hdr_size || hdr->rec_size == 0u ||
        hdr->bucket_us < 1000000u) {
        return 0u;
    }
    uint32_t recs = (file_size - (uint32_t)hdr->hdr_size) / (uint32_t)hdr->rec_size;
    return recs * (hdr->bucket_us / 1000000u);
}

uint32_t pui_meter_est_dur_s(const pui_meter_sess_t *s) {
    if (!s) return 0u;
    if (s->t_end_us > s->t_start_us) {
        return (uint32_t)((s->t_end_us - s->t_start_us) / 1000000ull);
    }
    return 0u;
}

bool pui_meter_unpack_mrol_mv(const uint8_t *rec, uint8_t n_ch,
                              const pui_meter_chmap_t *chmap,
                              uint32_t *bucket_idx_out, uint32_t mv5_out[5]) {
    if (!rec || n_ch == 0u || n_ch > PUI_METER_MAX_CH || !mv5_out) return false;
    if (bucket_idx_out) *bucket_idx_out = rd_u32_le(rec);
    int32_t mean[PUI_METER_MAX_CH];
    for (uint8_t c = 0; c < n_ch; c++) {
        mean[c] = (int32_t)rd_u32_le(rec + 8u + (size_t)c * 4u);
    }
    pui_meter_raw_to_5ch(mean, n_ch, chmap, mv5_out);
    return true;
}

bool pui_meter_unpack_mrol_rec(const uint8_t *rec, uint8_t n_ch,
                               const pui_meter_chmap_t *chmap,
                               uint32_t *bucket_idx_out, uint8_t q5_out[5]) {
    if (!q5_out) return false;
    uint32_t mv5[5];
    if (!pui_meter_unpack_mrol_mv(rec, n_ch, chmap, bucket_idx_out, mv5)) return false;
    for (uint8_t ch = 0; ch < 5u; ch++) {
        q5_out[ch] = pui_core_quant_meter_ch(ch, mv5[ch]);
    }
    return true;
}

bool pui_meter_pick_tier(uint16_t stride_s, uint8_t tiers_mask,
                         const char **ext_out, uint32_t *bucket_s_out) {
    if (tiers_mask == 0u) tiers_mask = PUI_TIER_BIT_1S;
    const char *ext = NULL;
    uint32_t bs = 0u;

    if (stride_s >= 60u && (tiers_mask & PUI_TIER_BIT_1M)) {
        ext = ".m1m";
        bs  = 60u;
    } else if (stride_s >= 10u && (tiers_mask & PUI_TIER_BIT_10S)) {
        ext = ".m10s";
        bs  = 10u;
    } else if (tiers_mask & PUI_TIER_BIT_1S) {
        ext = ".m1s";
        bs  = 1u;
    } else if (tiers_mask & PUI_TIER_BIT_10S) {
        ext = ".m10s";
        bs  = 10u;
    } else if (tiers_mask & PUI_TIER_BIT_1M) {
        ext = ".m1m";
        bs  = 60u;
    } else {
        return false;
    }

    if (ext_out) *ext_out = ext;
    if (bucket_s_out) *bucket_s_out = bs;
    return true;
}
