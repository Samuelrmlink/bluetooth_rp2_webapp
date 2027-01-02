#include "meter_log.h"

#include <string.h>

_Static_assert(sizeof(mrol_file_hdr_t) == 64u, "mrol_file_hdr_t must be 64 bytes");

/* ---- Little-endian & string helpers (freestanding, no libc stdio) -------- */
static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd_u64(const uint8_t *p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}
static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static void wr_u64(uint8_t *p, uint64_t v) {
    wr_u32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32(p + 4, (uint32_t)(v >> 32));
}

static void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void str_append(char *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0u) { return; }
    size_t len = strlen(dst);
    size_t i = 0;
    while (src[i] && len + 1u < cap) { dst[len++] = src[i++]; }
    dst[len] = '\0';
}

static void u64_to_dec(uint64_t v, char *out, size_t cap) {
    if (!out || cap == 0u) { return; }
    char tmp[24];
    size_t n = 0;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    size_t i = 0;
    while (n > 0u && i + 1u < cap) {
        out[i++] = tmp[--n];
    }
    out[i] = '\0';
}

static void i64_to_dec(int64_t v, char *out, size_t cap) {
    if (!out || cap == 0u) { return; }
    if (v < 0) {
        if (cap < 2u) { out[0] = '\0'; return; }
        out[0] = '-';
        uint64_t mag = (uint64_t)(-(v + 1)) + 1ull;
        u64_to_dec(mag, out + 1, cap - 1u);
        return;
    }
    u64_to_dec((uint64_t)v, out, cap);
}

static void build_meta_path(const meter_logger_t *lg, const char *serial,
                            const char *session_id, char *out, size_t cap) {
    char safe_ser[32];
    meter_log_sanitize_id(serial, safe_ser, sizeof(safe_ser));
    str_copy(out, cap, lg->cfg.root_dir);
    str_append(out, cap, "/");
    str_append(out, cap, safe_ser);
    str_append(out, cap, "/");
    str_append(out, cap, session_id);
    str_append(out, cap, ".meta");
}

static uint16_t format_meta_json(const meter_log_stream_t *st, char *out, size_t cap) {
    char num[28];
    out[0] = '\0';
    str_copy(out, cap, "{\"v\":1,\"energy_nwh\":");
    i64_to_dec(st->energy_nwh, num, sizeof(num));
    str_append(out, cap, num);
    str_append(out, cap, ",\"charge_nah\":");
    i64_to_dec(st->charge_nah, num, sizeof(num));
    str_append(out, cap, num);
    str_append(out, cap, ",\"t_start_us\":");
    u64_to_dec(st->first_ts_us, num, sizeof(num));
    str_append(out, cap, num);
    str_append(out, cap, ",\"t_end_us\":");
    u64_to_dec(st->last_ts_us, num, sizeof(num));
    str_append(out, cap, num);
    str_append(out, cap, ",\"samples\":");
    u64_to_dec(st->total_samples, num, sizeof(num));
    str_append(out, cap, num);
    str_append(out, cap, ",\"pd\":");
    u64_to_dec((uint64_t)st->total_pd, num, sizeof(num));
    str_append(out, cap, num);
    if (st->desc.model[0]) {
        str_append(out, cap, ",\"model\":\"");
        for (const char *p = st->desc.model; *p; p++) {
            char c = *p;
            if (c == '"' || c == '\\' || (unsigned char)c < 0x20u) { continue; }
            char ch[2] = { c, '\0' };
            str_append(out, cap, ch);
        }
        str_append(out, cap, "\"");
    }
    str_append(out, cap, "}");
    return (uint16_t)strlen(out);
}

static const char *find_substr(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) { return NULL; }
    size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        if (*hay == needle[0] && strncmp(hay, needle, nlen) == 0) {
            return hay;
        }
    }
    return NULL;
}

static int meta_parse_i64(const char *json, const char *key, int64_t *out) {
    if (!json || !key || !out) { return 0; }
    char pat[36];
    pat[0] = '"';
    pat[1] = '\0';
    str_append(pat, sizeof(pat), key);
    str_append(pat, sizeof(pat), "\":");
    const char *p = find_substr(json, pat);
    if (!p) { return 0; }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') { p++; }
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    if (*p < '0' || *p > '9') { return 0; }
    uint64_t acc = 0u;
    while (*p >= '0' && *p <= '9') {
        acc = acc * 10u + (uint64_t)(*p - '0');
        p++;
    }
    *out = neg ? -(int64_t)acc : (int64_t)acc;
    return 1;
}

static int meta_parse_str(const char *json, const char *key, char *out, size_t cap) {
    if (!json || !key || !out || cap == 0u) { return 0; }
    char pat[36];
    pat[0] = '"';
    pat[1] = '\0';
    str_append(pat, sizeof(pat), key);
    str_append(pat, sizeof(pat), "\":\"");
    const char *p = find_substr(json, pat);
    if (!p) { return 0; }
    p += strlen(pat);
    size_t w = 0u;
    while (*p && *p != '"' && w + 1u < cap) {
        out[w++] = *p++;
    }
    out[w] = '\0';
    return w > 0u;
}

static void apply_meta_json(meter_log_session_t *se, const char *json) {
    if (!se || !json || !json[0]) { return; }
    int64_t iv = 0;
    if (meta_parse_i64(json, "energy_nwh", &iv)) {
        se->energy_nwh = iv;
        se->has_energy = 1u;
    }
    if (meta_parse_i64(json, "charge_nah", &iv)) {
        se->charge_nah = iv;
    }
    if (meta_parse_i64(json, "t_start_us", &iv) && iv > 0) {
        se->t_start_us = (uint64_t)iv;
    }
    if (meta_parse_i64(json, "t_end_us", &iv) && iv > 0) {
        se->t_end_us = (uint64_t)iv;
    }
    if (meta_parse_i64(json, "samples", &iv) && iv >= 0) {
        se->sample_count = (uint32_t)iv;
    }
    if (meta_parse_i64(json, "pd", &iv) && iv >= 0) {
        se->pd_count = (uint32_t)iv;
    }
    if (!se->model[0]) {
        (void)meta_parse_str(json, "model", se->model, sizeof(se->model));
    }
}

static int ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

void meter_log_sanitize_id(const char *in, char *out, size_t cap) {
    if (!out || cap == 0u) { return; }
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
    if (w == 0u && cap > 1u) {
        str_copy(out, cap, "unknown");
        return;
    }
    out[w] = '\0';
}

size_t meter_log_record_size(uint8_t n_channels) {
    if (n_channels > METER_MAX_CHANNELS) { n_channels = METER_MAX_CHANNELS; }
    return 12u + 4u * (size_t)n_channels;
}

size_t meter_log_pack_sample(uint8_t *dst, const meter_sample_t *s, uint8_t n_channels) {
    if (n_channels > METER_MAX_CHANNELS) { n_channels = METER_MAX_CHANNELS; }
    wr_u64(dst, s->ts_us);
    wr_u32(dst + 8, s->seq);
    for (uint8_t c = 0; c < n_channels; c++) {
        wr_u32(dst + 12u + (size_t)c * 4u, (uint32_t)s->values[c]);
    }
    return 12u + 4u * (size_t)n_channels;
}

void meter_log_unpack_sample(const uint8_t *src, uint8_t n_channels, meter_sample_t *out) {
    if (n_channels > METER_MAX_CHANNELS) { n_channels = METER_MAX_CHANNELS; }
    memset(out, 0, sizeof(*out));
    out->ts_us = rd_u64(src);
    out->seq = rd_u32(src + 8);
    for (uint8_t c = 0; c < n_channels; c++) {
        out->values[c] = (int32_t)rd_u32(src + 12u + (size_t)c * 4u);
    }
}

/* ---- Multi-rate LOD rollup metadata & pack/unpack helpers ---------------- */
static uint8_t mrol_minmax_ch(uint8_t n_ch) {
    return (n_ch >= MROL_MINMAX_CH) ? MROL_MINMAX_CH : n_ch;
}

static uint32_t mrol_tier_flush_ms(uint8_t ti) {
    static const uint32_t k_flush_ms[MLOG_NUM_ROLLUPS] = {
        15000u,  /* t100ms */
        30000u,  /* t1s    */
        60000u,  /* t10s   */
        300000u, /* t1m    */
    };
    return (ti < MLOG_NUM_ROLLUPS) ? k_flush_ms[ti] : 60000u;
}

const char *meter_log_tier_name(uint8_t tier_id) {
    switch (tier_id) {
    case MLOG_TIER_RAW:   return "raw";
    case MLOG_TIER_100MS: return "t100ms";
    case MLOG_TIER_1S:    return "t1s";
    case MLOG_TIER_10S:   return "t10s";
    case MLOG_TIER_1M:    return "t1m";
    default:              return "raw";
    }
}

const char *meter_log_tier_ext(uint8_t tier_id) {
    switch (tier_id) {
    case MLOG_TIER_RAW:   return ".mlog";
    case MLOG_TIER_100MS: return ".m100ms";
    case MLOG_TIER_1S:    return ".m1s";
    case MLOG_TIER_10S:   return ".m10s";
    case MLOG_TIER_1M:    return ".m1m";
    default:              return ".mlog";
    }
}

uint32_t meter_log_tier_bucket_us(uint8_t tier_id) {
    switch (tier_id) {
    case MLOG_TIER_100MS: return 100000u;
    case MLOG_TIER_1S:    return 1000000u;
    case MLOG_TIER_10S:   return 10000000u;
    case MLOG_TIER_1M:    return 60000000u;
    default:              return 0u;
    }
}

uint8_t meter_log_tier_from_name(const char *name) {
    if (!name || !name[0] || strcmp(name, "raw") == 0) { return MLOG_TIER_RAW; }
    if (strcmp(name, "auto") == 0)   { return MLOG_TIER_AUTO; }
    if (strcmp(name, "t100ms") == 0) { return MLOG_TIER_100MS; }
    if (strcmp(name, "t1s") == 0)    { return MLOG_TIER_1S; }
    if (strcmp(name, "t10s") == 0)   { return MLOG_TIER_10S; }
    if (strcmp(name, "t1m") == 0)    { return MLOG_TIER_1M; }
    return MLOG_TIER_INVALID;
}

size_t meter_log_mrol_rec_size(uint8_t n_channels, uint8_t minmax_ch) {
    if (n_channels > METER_MAX_CHANNELS) { n_channels = METER_MAX_CHANNELS; }
    if (minmax_ch > MROL_MINMAX_CH) { minmax_ch = MROL_MINMAX_CH; }
    return 8u + 4u * (size_t)n_channels + 8u * (size_t)minmax_ch;
}

size_t meter_log_pack_mrol(uint8_t *dst, const mrol_record_t *r,
                           uint8_t n_ch, uint8_t minmax_ch) {
    if (n_ch > METER_MAX_CHANNELS) { n_ch = METER_MAX_CHANNELS; }
    if (minmax_ch > MROL_MINMAX_CH) { minmax_ch = MROL_MINMAX_CH; }
    wr_u32(dst, r->bucket_idx);
    wr_u16(dst + 4, r->count);
    wr_u16(dst + 6, r->flags);
    uint8_t *p = dst + 8;
    for (uint8_t c = 0; c < n_ch; c++) {
        wr_u32(p, (uint32_t)r->mean[c]);
        p += 4;
    }
    for (uint8_t c = 0; c < minmax_ch; c++) {
        wr_u32(p, (uint32_t)r->min[c]);
        p += 4;
    }
    for (uint8_t c = 0; c < minmax_ch; c++) {
        wr_u32(p, (uint32_t)r->max[c]);
        p += 4;
    }
    return (size_t)(p - dst);
}

void meter_log_unpack_mrol(const uint8_t *src, uint8_t n_ch, uint8_t minmax_ch,
                           mrol_record_t *out) {
    if (n_ch > METER_MAX_CHANNELS) { n_ch = METER_MAX_CHANNELS; }
    if (minmax_ch > MROL_MINMAX_CH) { minmax_ch = MROL_MINMAX_CH; }
    memset(out, 0, sizeof(*out));
    out->bucket_idx = rd_u32(src);
    out->count = rd_u16(src + 4);
    out->flags = rd_u16(src + 6);
    const uint8_t *p = src + 8;
    for (uint8_t c = 0; c < n_ch; c++) {
        out->mean[c] = (int32_t)rd_u32(p);
        p += 4;
    }
    for (uint8_t c = 0; c < minmax_ch; c++) {
        out->min[c] = (int32_t)rd_u32(p);
        p += 4;
    }
    for (uint8_t c = 0; c < minmax_ch; c++) {
        out->max[c] = (int32_t)rd_u32(p);
        p += 4;
    }
}

void meter_log_build_tier_path(const meter_logger_t *lg, const char *serial,
                               const char *session_id, uint8_t tier_id,
                               char *out, size_t cap) {
    if (!lg || !out || cap == 0u) { return; }
    char safe_ser[32];
    meter_log_sanitize_id(serial, safe_ser, sizeof(safe_ser));
    str_copy(out, cap, lg->cfg.root_dir);
    str_append(out, cap, "/");
    str_append(out, cap, safe_ser);
    str_append(out, cap, "/");
    str_append(out, cap, session_id);
    str_append(out, cap, meter_log_tier_ext(tier_id));
}

size_t meter_log_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char k_b64[65] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!out || out_cap == 0u) { return 0u; }
    size_t need = ((in_len + 2u) / 3u) * 4u;
    if (need + 1u > out_cap) {
        out[0] = '\0';
        return 0u;
    }
    size_t i = 0, o = 0;
    while (i + 3u <= in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | (uint32_t)in[i + 2];
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = k_b64[(v >> 6) & 0x3Fu];
        out[o++] = k_b64[v & 0x3Fu];
        i += 3u;
    }
    size_t rem = in_len - i;
    if (rem == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = '=';
        out[o++] = '=';
    } else if (rem == 2u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = k_b64[(v >> 6) & 0x3Fu];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}

/* ---- Zero-drop live sample batch packer (v1 full & v2 delta-ts) ---------- */
void meter_live_batch_reset(meter_live_batch_t *b) {
    if (!b) { return; }
    b->pts = 0u;
    b->len = 0u;
}

uint16_t meter_live_batch_stride(uint8_t fmt, uint8_t n_ch) {
    if (n_ch > METER_MAX_CHANNELS) { n_ch = METER_MAX_CHANNELS; }
    return (fmt == 2u)
               ? (uint16_t)(2u + 4u * (uint16_t)n_ch)
               : (uint16_t)(12u + 4u * (uint16_t)n_ch);
}

void meter_live_batch_push(meter_live_batch_t *b, uint8_t n_ch, uint16_t eff_sps,
                           uint64_t ts_us, uint32_t seq, const int32_t *vals,
                           meter_live_flush_fn flush_fn, void *flush_ctx) {
    if (!b || !vals) { return; }
    if (n_ch == 0u) { n_ch = 2u; }
    if (n_ch > METER_MAX_CHANNELS) { n_ch = METER_MAX_CHANNELS; }

    uint8_t *raw_buf = meter_live_batch_buf(b);
    uint16_t raw_cap = meter_live_batch_cap(b);

    /* Check if adding this sample requires flushing the current batch first */
    if (b->pts > 0u) {
        uint8_t cur_fmt = (b->fmt == 2u) ? 2u : 1u;
        uint16_t cur_sz = meter_live_batch_stride(cur_fmt, n_ch);
        int need_flush = (b->n_ch != n_ch) || (b->len + cur_sz > raw_cap);
        if (!need_flush && cur_fmt == 2u) {
            if (ts_us < b->last_ts_us ||
                (ts_us - b->last_ts_us) > 65534ull ||
                seq != b->last_seq + 1u) {
                need_flush = 1;
            }
        }
        if (need_flush) {
            if (flush_fn) {
                flush_fn(flush_ctx);
            }
            /* Guarantee reset even if flush_fn is NULL or did not clear */
            b->pts = 0u;
            b->len = 0u;
        }
    }

    if (b->pts == 0u) {
        b->fmt = (eff_sps >= 20u) ? 2u : 1u;
        b->n_ch = n_ch;
        b->t0_us = ts_us;
        b->seq0 = seq;
        b->last_ts_us = ts_us;
        b->last_seq = seq;
        b->len = 0u;
    }

    uint16_t pt_sz = meter_live_batch_stride(b->fmt, n_ch);
    if (b->len + pt_sz > raw_cap) {
        return; /* Impossible for n_ch <= 8, defensive guard */
    }

    uint8_t *p = raw_buf + b->len;
    if (b->fmt == 2u) {
        uint16_t dt_us = (b->pts == 0u) ? 0u : (uint16_t)(ts_us - b->last_ts_us);
        wr_u16(p, dt_us);
        p += 2;
    } else {
        wr_u64(p, ts_us);
        wr_u32(p + 8, seq);
        p += 12;
    }
    for (uint8_t c = 0; c < n_ch; c++) {
        wr_u32(p, (uint32_t)vals[c]);
        p += 4;
    }
    b->len = (uint16_t)(b->len + pt_sz);
    b->last_ts_us = ts_us;
    b->last_seq = seq;
    b->pts++;
}

static uint32_t lg_now_ms(const meter_logger_t *lg) {
    return lg->fs.now_ms ? lg->fs.now_ms() : 0u;
}

static int64_t lg_unix_s(const meter_logger_t *lg) {
    return lg->fs.unix_s ? lg->fs.unix_s() : 0;
}

static void lg_refresh_media(meter_logger_t *lg) {
    if (!lg->fs.media) {
        lg->sd_present = 0;
        lg->sd_free_bytes = 0;
        lg->sd_total_bytes = 0;
        return;
    }
    meter_fs_media_t m;
    memset(&m, 0, sizeof(m));
    if (lg->fs.media(&m) == 0) {
        lg->sd_present = m.sd_ok ? 1u : 0u;
        lg->sd_free_bytes = m.sd_free;
        lg->sd_total_bytes = m.sd_total;
    } else {
        lg->sd_present = 0;
    }
}

/* ---- Session directory registry helpers ---------------------------------- */
static meter_log_session_t *session_upsert_ex(meter_logger_t *lg, const char *serial,
                                              const char *session_id, int allow_evict_inactive) {
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, serial) == 0 &&
            strcmp(lg->sessions[i].session_id, session_id) == 0) {
            return &lg->sessions[i];
        }
    }
    if (lg->n_sessions >= METER_LOG_MAX_SESSIONS) {
        if (!allow_evict_inactive) {
            return NULL;
        }
        /* Evict one inactive cached entry (without deleting any SD files) so
         * newly started active recordings always appear in the session table. */
        int victim = -1;
        for (uint32_t i = 0; i < lg->n_sessions; i++) {
            if (!lg->sessions[i].active) {
                victim = (int)i;
            }
        }
        if (victim < 0) {
            return NULL;
        }
        meter_log_session_t *s = &lg->sessions[victim];
        memset(s, 0, sizeof(*s));
        str_copy(s->serial, sizeof(s->serial), serial);
        str_copy(s->session_id, sizeof(s->session_id), session_id);
        return s;
    }
    meter_log_session_t *s = &lg->sessions[lg->n_sessions++];
    memset(s, 0, sizeof(*s));
    str_copy(s->serial, sizeof(s->serial), serial);
    str_copy(s->session_id, sizeof(s->session_id), session_id);
    return s;
}

static meter_log_session_t *session_upsert(meter_logger_t *lg, const char *serial,
                                           const char *session_id) {
    return session_upsert_ex(lg, serial, session_id, 0);
}

static void build_session_paths(const meter_logger_t *lg, const char *serial,
                                const char *session_id,
                                char *dir_out, size_t dir_cap,
                                char *mlog_out, size_t mlog_cap,
                                char *mpd_out, size_t mpd_cap) {
    char safe_ser[32];
    meter_log_sanitize_id(serial, safe_ser, sizeof(safe_ser));
    if (dir_out && dir_cap) {
        str_copy(dir_out, dir_cap, lg->cfg.root_dir);
        str_append(dir_out, dir_cap, "/");
        str_append(dir_out, dir_cap, safe_ser);
    }
    if (mlog_out && mlog_cap) {
        str_copy(mlog_out, mlog_cap, lg->cfg.root_dir);
        str_append(mlog_out, mlog_cap, "/");
        str_append(mlog_out, mlog_cap, safe_ser);
        str_append(mlog_out, mlog_cap, "/");
        str_append(mlog_out, mlog_cap, session_id);
        str_append(mlog_out, mlog_cap, ".mlog");
    }
    if (mpd_out && mpd_cap) {
        str_copy(mpd_out, mpd_cap, lg->cfg.root_dir);
        str_append(mpd_out, mpd_cap, "/");
        str_append(mpd_out, mpd_cap, safe_ser);
        str_append(mpd_out, mpd_cap, "/");
        str_append(mpd_out, mpd_cap, session_id);
        str_append(mpd_out, mpd_cap, ".mpd");
    }
}

/* ---- Freeing stream buffers ---------------------------------------------- */
/* Static 1-slot fallback staging buffers so the primary meter always gets
 * SD logging even when the dynamic PEX pool is tight. */
static uint8_t s_fb_sd_buf[METER_LOG_CHUNK_BYTES];
static uint8_t s_fb_sd_tx[METER_LOG_CHUNK_BYTES];
static uint8_t s_fb_pd_buf[METER_LOG_PD_BUF_CAP];
static uint8_t s_fb_pd_tx[METER_LOG_PD_BUF_CAP];
static uint8_t s_fb_sd_used;
static uint8_t s_fb_pd_used;

static void alloc_sd_pair(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->sd_buf && st->sd_tx) { return; }
    if (lg->fs.psram_alloc) {
        uint8_t *b = (uint8_t *)lg->fs.psram_alloc(METER_LOG_PSRAM_SD_CAP);
        uint8_t *t = b ? (uint8_t *)lg->fs.psram_alloc(METER_LOG_PSRAM_SD_TX_CAP) : NULL;
        if (b && t) {
            st->sd_buf = b;
            st->sd_tx = t;
            st->sd_cap = METER_LOG_PSRAM_SD_CAP;
            st->sd_tx_cap = METER_LOG_PSRAM_SD_TX_CAP;
            st->sd_rd = 0u;
            st->sd_fill = 0u;
            st->sd_in_psram = 1u;
            return;
        }
        if (b && lg->fs.psram_free) { lg->fs.psram_free(b); }
    }
    if (lg->fs.alloc) {
        uint8_t *b = (uint8_t *)lg->fs.alloc(METER_LOG_CHUNK_BYTES);
        uint8_t *t = b ? (uint8_t *)lg->fs.alloc(METER_LOG_CHUNK_BYTES) : NULL;
        if (b && t) {
            st->sd_buf = b;
            st->sd_tx = t;
            st->sd_cap = METER_LOG_CHUNK_BYTES;
            st->sd_tx_cap = METER_LOG_CHUNK_BYTES;
            st->sd_rd = 0u;
            st->sd_fill = 0u;
            st->sd_in_psram = 0u;
            return;
        }
        if (b && lg->fs.free) { lg->fs.free(b); }
    }
    if (!s_fb_sd_used) {
        s_fb_sd_used = 1u;
        st->sd_buf = s_fb_sd_buf;
        st->sd_tx = s_fb_sd_tx;
        st->sd_cap = METER_LOG_CHUNK_BYTES;
        st->sd_tx_cap = METER_LOG_CHUNK_BYTES;
        st->sd_rd = 0u;
        st->sd_fill = 0u;
        st->sd_in_psram = 0u;
    }
}

static void alloc_pd_pair(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->pd_buf && st->pd_tx) { return; }
    if (lg->fs.psram_alloc) {
        uint8_t *b = (uint8_t *)lg->fs.psram_alloc(METER_LOG_PSRAM_PD_CAP);
        uint8_t *t = b ? (uint8_t *)lg->fs.psram_alloc(METER_LOG_PSRAM_PD_TX_CAP) : NULL;
        if (b && t) {
            st->pd_buf = b;
            st->pd_tx = t;
            st->pd_buf_cap = METER_LOG_PSRAM_PD_CAP;
            st->pd_tx_cap = METER_LOG_PSRAM_PD_TX_CAP;
            st->pd_rd = 0u;
            st->pd_fill = 0u;
            st->pd_sd_in_psram = 1u;
            return;
        }
        if (b && lg->fs.psram_free) { lg->fs.psram_free(b); }
    }
    if (lg->fs.alloc) {
        uint8_t *b = (uint8_t *)lg->fs.alloc(METER_LOG_PD_BUF_CAP);
        uint8_t *t = b ? (uint8_t *)lg->fs.alloc(METER_LOG_PD_BUF_CAP) : NULL;
        if (b && t) {
            st->pd_buf = b;
            st->pd_tx = t;
            st->pd_buf_cap = METER_LOG_PD_BUF_CAP;
            st->pd_tx_cap = METER_LOG_PD_BUF_CAP;
            st->pd_rd = 0u;
            st->pd_fill = 0u;
            st->pd_sd_in_psram = 0u;
            return;
        }
        if (b && lg->fs.free) { lg->fs.free(b); }
    }
    if (!s_fb_pd_used) {
        s_fb_pd_used = 1u;
        st->pd_buf = s_fb_pd_buf;
        st->pd_tx = s_fb_pd_tx;
        st->pd_buf_cap = METER_LOG_PD_BUF_CAP;
        st->pd_tx_cap = METER_LOG_PD_BUF_CAP;
        st->pd_rd = 0u;
        st->pd_fill = 0u;
        st->pd_sd_in_psram = 0u;
    }
}

static void alloc_ram_ring(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->ram_ring) { return; }
    if (lg->fs.psram_alloc) {
        meter_sample_t *p = (meter_sample_t *)lg->fs.psram_alloc(
            METER_LOG_PSRAM_RAM_CAP * sizeof(meter_sample_t));
        if (p) {
            st->ram_ring = p;
            st->ram_cap = METER_LOG_PSRAM_RAM_CAP;
            st->ram_in_psram = 1u;
            return;
        }
    }
    if (lg->fs.alloc) {
        uint32_t rcap = METER_LOG_RAM_CAP;
        st->ram_ring = (meter_sample_t *)lg->fs.alloc(rcap * sizeof(meter_sample_t));
        if (!st->ram_ring && rcap > 32u) {
            rcap = 32u;
            st->ram_ring = (meter_sample_t *)lg->fs.alloc(rcap * sizeof(meter_sample_t));
        }
        if (st->ram_ring) {
            st->ram_cap = rcap;
            st->ram_in_psram = 0u;
        }
    }
}

static void alloc_pd_ring(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->pd_ring) { return; }
    if (lg->fs.psram_alloc) {
        meter_pd_event_t *p = (meter_pd_event_t *)lg->fs.psram_alloc(
            METER_LOG_PSRAM_PD_RAM * sizeof(meter_pd_event_t));
        if (p) {
            st->pd_ring = p;
            st->pd_cap = METER_LOG_PSRAM_PD_RAM;
            st->pd_ring_in_psram = 1u;
            return;
        }
    }
    if (lg->fs.alloc) {
        st->pd_ring = (meter_pd_event_t *)lg->fs.alloc(
            METER_LOG_PD_RAM_CAP * sizeof(meter_pd_event_t));
        if (st->pd_ring) {
            st->pd_cap = METER_LOG_PD_RAM_CAP;
            st->pd_ring_in_psram = 0u;
        }
    }
}

static void free_mrol_tx(meter_logger_t *lg) {
    if (!lg->mrol_tx) { return; }
    if (lg->mrol_tx_in_psram) {
        if (lg->fs.psram_free) { lg->fs.psram_free(lg->mrol_tx); }
    } else if (lg->fs.free) {
        lg->fs.free(lg->mrol_tx);
    }
    lg->mrol_tx = NULL;
    lg->mrol_tx_cap = 0u;
    lg->mrol_tx_len = 0u;
    lg->mrol_tx_off = 0u;
    lg->mrol_tx_in_psram = 0u;
}

static void maybe_free_mrol_tx(meter_logger_t *lg) {
    if (!lg->mrol_tx) { return; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use) { return; }
    }
    free_mrol_tx(lg);
}

static int ensure_mrol_tx(meter_logger_t *lg) {
    if (lg->mrol_tx) { return 1; }
    if (lg->fs.psram_alloc) {
        uint8_t *p = (uint8_t *)lg->fs.psram_alloc(MROL_PSRAM_TX_CAP);
        if (p) {
            lg->mrol_tx = p;
            lg->mrol_tx_cap = MROL_PSRAM_TX_CAP;
            lg->mrol_tx_len = 0u;
            lg->mrol_tx_off = 0u;
            lg->mrol_tx_in_psram = 1u;
            return 1;
        }
    }
    if (lg->fs.alloc) {
        uint8_t *p = (uint8_t *)lg->fs.alloc(MROL_SRAM_TX_CAP);
        if (p) {
            lg->mrol_tx = p;
            lg->mrol_tx_cap = MROL_SRAM_TX_CAP;
            lg->mrol_tx_len = 0u;
            lg->mrol_tx_off = 0u;
            lg->mrol_tx_in_psram = 0u;
            return 1;
        }
    }
    return 0;
}

static void sync_session_tiers_mask(meter_logger_t *lg, const meter_log_stream_t *st) {
    char safe_ser[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, safe_ser) == 0 &&
            strcmp(lg->sessions[i].session_id, st->session_id) == 0) {
            lg->sessions[i].tiers_mask |= st->tiers_mask;
            break;
        }
    }
}

static void reset_mrol_state(meter_logger_t *lg, meter_log_stream_t *st) {
    uint32_t now = lg_now_ms(lg);
    st->tiers_mask = MLOG_TIER_BIT_RAW;
    if (!st->mrol) { return; }
    for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
        mrol_tier_t *t = &st->mrol->tiers[ti];
        uint8_t *buf = t->buf;
        uint32_t cap = t->cap;
        memset(t, 0, sizeof(*t));
        t->buf = buf;
        t->cap = cap;
        t->last_flush_ms = now;
        if (ti == 0u) {
            t->active = (st->mrol_in_psram && buf != NULL && st->cur_sps > 10u) ? 1u : 0u;
        } else {
            t->active = (buf != NULL && cap > 0u) ? 1u : 0u;
        }
        if (t->active) {
            st->tiers_mask |= (uint8_t)(1u << (ti + 1u));
        }
    }
}

static void alloc_mrol_state(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->mrol) { return; }
    if (!ensure_mrol_tx(lg)) {
        st->tiers_mask = MLOG_TIER_BIT_RAW;
        return;
    }
    if (lg->fs.psram_alloc) {
        size_t total = sizeof(mrol_state_t) + MROL_PSRAM_CAP_100MS + MROL_PSRAM_CAP_1S +
                       MROL_PSRAM_CAP_10S + MROL_PSRAM_CAP_1M;
        uint8_t *mem = (uint8_t *)lg->fs.psram_alloc(total);
        if (mem) {
            memset(mem, 0, sizeof(mrol_state_t));
            mrol_state_t *ms = (mrol_state_t *)mem;
            uint8_t *p = mem + sizeof(mrol_state_t);
            ms->tiers[0].buf = p; ms->tiers[0].cap = MROL_PSRAM_CAP_100MS; p += MROL_PSRAM_CAP_100MS;
            ms->tiers[1].buf = p; ms->tiers[1].cap = MROL_PSRAM_CAP_1S;    p += MROL_PSRAM_CAP_1S;
            ms->tiers[2].buf = p; ms->tiers[2].cap = MROL_PSRAM_CAP_10S;   p += MROL_PSRAM_CAP_10S;
            ms->tiers[3].buf = p; ms->tiers[3].cap = MROL_PSRAM_CAP_1M;
            st->mrol = ms;
            st->mrol_in_psram = 1u;
            reset_mrol_state(lg, st);
            return;
        }
    }
    if (lg->fs.alloc) {
        size_t total = sizeof(mrol_state_t) + MROL_SRAM_CAP_1S + MROL_SRAM_CAP_10S + MROL_SRAM_CAP_1M;
        uint8_t *mem = (uint8_t *)lg->fs.alloc(total);
        if (mem) {
            memset(mem, 0, sizeof(mrol_state_t));
            mrol_state_t *ms = (mrol_state_t *)mem;
            uint8_t *p = mem + sizeof(mrol_state_t);
            ms->tiers[0].buf = NULL; ms->tiers[0].cap = 0u;
            ms->tiers[1].buf = p;    ms->tiers[1].cap = MROL_SRAM_CAP_1S;  p += MROL_SRAM_CAP_1S;
            ms->tiers[2].buf = p;    ms->tiers[2].cap = MROL_SRAM_CAP_10S; p += MROL_SRAM_CAP_10S;
            ms->tiers[3].buf = p;    ms->tiers[3].cap = MROL_SRAM_CAP_1M;
            st->mrol = ms;
            st->mrol_in_psram = 0u;
            reset_mrol_state(lg, st);
            return;
        }
    }
    st->tiers_mask = MLOG_TIER_BIT_RAW;
}

static void free_stream_buffers(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->mrol) {
        if (st->mrol_in_psram) {
            if (lg->fs.psram_free) { lg->fs.psram_free(st->mrol); }
        } else if (lg->fs.free) {
            lg->fs.free(st->mrol);
        }
        st->mrol = NULL;
        st->mrol_in_psram = 0u;
        st->tiers_mask = 0u;
    }
    if (st->ram_ring) {
        if (st->ram_in_psram) {
            if (lg->fs.psram_free) { lg->fs.psram_free(st->ram_ring); }
        } else if (lg->fs.free) {
            lg->fs.free(st->ram_ring);
        }
        st->ram_ring = NULL;
        st->ram_cap = 0u;
        st->ram_in_psram = 0u;
    }
    if (st->pd_ring) {
        if (st->pd_ring_in_psram) {
            if (lg->fs.psram_free) { lg->fs.psram_free(st->pd_ring); }
        } else if (lg->fs.free) {
            lg->fs.free(st->pd_ring);
        }
        st->pd_ring = NULL;
        st->pd_cap = 0u;
        st->pd_ring_in_psram = 0u;
    }
    if (st->sd_buf == s_fb_sd_buf) {
        s_fb_sd_used = 0u;
        st->sd_buf = NULL;
        st->sd_tx = NULL;
    } else if (st->sd_in_psram) {
        if (st->sd_buf && lg->fs.psram_free) { lg->fs.psram_free(st->sd_buf); }
        if (st->sd_tx && lg->fs.psram_free)  { lg->fs.psram_free(st->sd_tx); }
        st->sd_buf = NULL;
        st->sd_tx = NULL;
    } else {
        if (st->sd_buf) { if (lg->fs.free) { lg->fs.free(st->sd_buf); } st->sd_buf = NULL; }
        if (st->sd_tx)  { if (lg->fs.free) { lg->fs.free(st->sd_tx); }  st->sd_tx = NULL; }
    }
    st->sd_cap = 0u;
    st->sd_rd = 0u;
    st->sd_fill = 0u;
    st->sd_tx_cap = 0u;
    st->sd_in_psram = 0u;

    if (st->pd_buf == s_fb_pd_buf) {
        s_fb_pd_used = 0u;
        st->pd_buf = NULL;
        st->pd_tx = NULL;
    } else if (st->pd_sd_in_psram) {
        if (st->pd_buf && lg->fs.psram_free) { lg->fs.psram_free(st->pd_buf); }
        if (st->pd_tx && lg->fs.psram_free)  { lg->fs.psram_free(st->pd_tx); }
        st->pd_buf = NULL;
        st->pd_tx = NULL;
    } else {
        if (st->pd_buf) { if (lg->fs.free) { lg->fs.free(st->pd_buf); } st->pd_buf = NULL; }
        if (st->pd_tx)  { if (lg->fs.free) { lg->fs.free(st->pd_tx); }  st->pd_tx = NULL; }
    }
    st->pd_buf_cap = 0u;
    st->pd_rd = 0u;
    st->pd_fill = 0u;
    st->pd_tx_cap = 0u;
    st->pd_sd_in_psram = 0u;
}

static void release_stream(meter_logger_t *lg, meter_log_stream_t *st) {
    free_stream_buffers(lg, st);
    memset(st, 0, sizeof(*st));
    maybe_free_mrol_tx(lg);
}

static int ring_push(uint8_t *buf, uint32_t cap, uint32_t rd, uint32_t *fill,
                     const void *src, uint32_t len) {
    if (!buf || cap == 0u || *fill + len > cap) { return 0; }
    uint32_t wr = (rd + *fill) % cap;
    uint32_t first = cap - wr;
    if (first > len) { first = len; }
    memcpy(buf + wr, src, first);
    if (len > first) {
        memcpy(buf, (const uint8_t *)src + first, len - first);
    }
    *fill += len;
    return 1;
}

static uint32_t ring_pop(const uint8_t *buf, uint32_t cap, uint32_t *rd, uint32_t *fill,
                         uint8_t *dst, uint32_t max_len) {
    if (!buf || !dst || cap == 0u || *fill == 0u || max_len == 0u) { return 0u; }
    uint32_t n = (*fill < max_len) ? *fill : max_len;
    uint32_t first = cap - *rd;
    if (first > n) { first = n; }
    memcpy(dst, buf + *rd, first);
    if (n > first) {
        memcpy(dst + first, buf, n - first);
    }
    *rd = (*rd + n) % cap;
    *fill -= n;
    return n;
}

/* ---- Lifecycle ----------------------------------------------------------- */
void meter_log_init(meter_logger_t *lg, const meter_log_fs_t *fs) {
    memset(lg, 0, sizeof(*lg));
    if (fs) { lg->fs = *fs; }
    lg->cfg.auto_log = 1u;
    lg->cfg.ram_only = 0u;
    lg->cfg.pd_enabled = 1u;
    lg->cfg.min_free_pct = METER_LOG_DEFAULT_MIN_FREE_PCT;
    lg->cfg.flush_ms = 2000u;
    lg->cfg.default_sps = METER_LOG_DEFAULT_SPS;
    lg->cfg.quota_mb = METER_LOG_DEFAULT_QUOTA_MB;
    str_copy(lg->cfg.root_dir, sizeof(lg->cfg.root_dir), "sd:/meter_logs");
    lg->io_fd = -1;
    lg->io_slot = -1;
    lg_refresh_media(lg);
    if (lg->sd_present) {
        lg->scan_requested = 1u;
    }
}

void meter_log_deinit(meter_logger_t *lg) {
    if (lg->io_fd >= 0 && lg->fs.close) {
        lg->fs.close(lg->io_fd);
        lg->io_fd = -1;
    }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use) {
            free_stream_buffers(lg, &lg->streams[i]);
            memset(&lg->streams[i], 0, sizeof(lg->streams[i]));
        }
    }
    free_mrol_tx(lg);
    lg->io_state = MLOG_IO_IDLE;
    lg->io_slot = -1;
}

void meter_log_set_cfg(meter_logger_t *lg, const meter_log_cfg_t *cfg) {
    if (!cfg) { return; }
    lg->cfg.auto_log = cfg->auto_log ? 1u : 0u;
    lg->cfg.ram_only = cfg->ram_only ? 1u : 0u;
    lg->cfg.pd_enabled = cfg->pd_enabled ? 1u : 0u;
    lg->cfg.min_free_pct = (cfg->min_free_pct > 50u) ? 50u : cfg->min_free_pct;
    if (cfg->flush_ms >= 100u && cfg->flush_ms <= 60000u) {
        lg->cfg.flush_ms = cfg->flush_ms;
    }
    if (cfg->default_sps >= 1u && cfg->default_sps <= 1000u) {
        lg->cfg.default_sps = cfg->default_sps;
    }
    if (cfg->quota_mb >= 1u && cfg->quota_mb <= 16384u) {
        lg->cfg.quota_mb = cfg->quota_mb;
    }
    if (cfg->root_dir[0]) {
        str_copy(lg->cfg.root_dir, sizeof(lg->cfg.root_dir), cfg->root_dir);
    }
}

/* ---- Stream open / close / lookup ---------------------------------------- */
static int session_id_in_use(const meter_logger_t *lg, const char *prev_sid, const char *cand) {
    if (prev_sid && prev_sid[0] && strcmp(prev_sid, cand) == 0) { return 1; }
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].session_id, cand) == 0) { return 1; }
    }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use && strcmp(lg->streams[i].session_id, cand) == 0) { return 1; }
    }
    return 0;
}

static void make_session_id(meter_logger_t *lg, const char *prev_sid, char out[32]) {
    int64_t ux = lg_unix_s(lg);
    uint32_t now_ms = lg_now_ms(lg);
    char num[24];
    for (uint32_t attempt = 0; attempt < 64u; attempt++) {
        lg->session_seq++;
        out[0] = '\0';
        if (ux > 1700000000LL) {
            str_copy(out, 32, "s");
            u64_to_dec((uint64_t)ux, num, sizeof(num));
            str_append(out, 32, num);
            str_append(out, 32, "_");
            u64_to_dec(lg->session_seq, num, sizeof(num));
            str_append(out, 32, num);
        } else {
            str_copy(out, 32, "b");
            u64_to_dec(now_ms, num, sizeof(num));
            str_append(out, 32, num);
            str_append(out, 32, "_");
            u64_to_dec(lg->session_seq, num, sizeof(num));
            str_append(out, 32, num);
        }
        if (!session_id_in_use(lg, prev_sid, out)) {
            return;
        }
    }
}

static int sd_hw_ready(const meter_logger_t *lg) {
    return !lg->cfg.ram_only && lg->sd_present && !lg->sd_full &&
           lg->fs.open != NULL && lg->fs.write != NULL && lg->fs.close != NULL;
}

static void queue_mlog_header(meter_logger_t *lg, meter_log_stream_t *st, uint64_t start_ts_us) {
    if (st->sd_hdr_queued || !st->sd_buf) { return; }
    mlog_file_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = MLOG_MAGIC;
    hdr.version = MLOG_VERSION;
    hdr.hdr_size = (uint16_t)sizeof(mlog_file_hdr_t);
    hdr.rec_size = (uint16_t)meter_log_record_size(st->desc.n_channels);
    hdr.n_channels = st->desc.n_channels;
    hdr.start_ts_us = start_ts_us;
    hdr.start_unix_s = lg_unix_s(lg);
    str_copy(hdr.session_id, sizeof(hdr.session_id), st->session_id);
    hdr.desc = st->desc;

    if (sizeof(hdr) <= st->sd_cap && st->sd_fill == 0u) {
        st->sd_rd = 0u;
        if (ring_push(st->sd_buf, st->sd_cap, st->sd_rd, &st->sd_fill, &hdr, (uint32_t)sizeof(hdr))) {
            st->sd_hdr_queued = 1u;
            st->sd_dirty = 1u;
        }
    }
}

static void queue_mpd_header(meter_logger_t *lg, meter_log_stream_t *st) {
    if (st->pd_hdr_queued || !st->pd_buf) { return; }
    mpd_file_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = MPD_MAGIC;
    hdr.version = MPD_VERSION;
    hdr.hdr_size = (uint16_t)sizeof(mpd_file_hdr_t);
    hdr.rec_size = (uint16_t)sizeof(meter_pd_event_t);
    hdr.start_unix_s = lg_unix_s(lg);
    str_copy(hdr.serial, sizeof(hdr.serial), st->desc.serial);
    str_copy(hdr.session_id, sizeof(hdr.session_id), st->session_id);

    if (sizeof(hdr) <= st->pd_buf_cap && st->pd_fill == 0u) {
        st->pd_rd = 0u;
        if (ring_push(st->pd_buf, st->pd_buf_cap, st->pd_rd, &st->pd_fill, &hdr, (uint32_t)sizeof(hdr))) {
            st->pd_hdr_queued = 1u;
            st->pd_dirty = 1u;
        }
    }
}

/* ---- Multi-rate LOD Rollup Accumulator & Cascading Engine ---------------- */
static uint32_t mrol_flush_thresh(const mrol_tier_t *t) {
    if (!t || t->cap == 0u) { return 4096u; }
    return (t->cap >= 4096u) ? 4096u : (t->cap / 2u);
}

static int stream_mrol_has_pending_bytes(const meter_log_stream_t *st) {
    if (!st || !st->mrol) { return 0; }
    for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
        if (st->mrol->tiers[ti].active && st->mrol->tiers[ti].fill > 0u) {
            return 1;
        }
    }
    return 0;
}

uint32_t meter_log_stream_rollup_bytes(const meter_log_stream_t *st) {
    if (!st || !st->mrol) { return 0u; }
    uint32_t sum = 0u;
    for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
        sum += st->mrol->tiers[ti].bytes_written;
    }
    return sum;
}

static void mrol_emit_record(meter_logger_t *lg, meter_log_stream_t *st, uint8_t ti,
                             const mrol_record_t *rec) {
    if (!st->mrol || ti >= MLOG_NUM_ROLLUPS) { return; }
    mrol_tier_t *t = &st->mrol->tiers[ti];
    if (!t->active || !t->buf || t->cap == 0u) { return; }

    uint8_t n_ch = st->desc.n_channels;
    uint8_t mm = mrol_minmax_ch(n_ch);
    uint8_t tier_id = (uint8_t)(ti + 1u);
    size_t rec_sz = meter_log_mrol_rec_size(n_ch, mm);

    if (!t->hdr_queued) {
        mrol_file_hdr_t hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.magic = MROL_MAGIC;
        hdr.version = MROL_VERSION;
        hdr.hdr_size = (uint16_t)sizeof(mrol_file_hdr_t);
        hdr.rec_size = (uint16_t)rec_sz;
        hdr.tier_id = tier_id;
        hdr.n_channels = n_ch;
        hdr.minmax_ch = mm;
        hdr.flags = 0u;
        hdr.reserved = 0u;
        hdr.bucket_us = meter_log_tier_bucket_us(tier_id);
        hdr.reserved2 = 0u;
        hdr.t0_us = t->t0_us;
        str_copy(hdr.session_id, sizeof(hdr.session_id), st->session_id);
        if (t->fill == 0u && sizeof(hdr) <= t->cap) {
            t->rd = 0u;
            if (ring_push(t->buf, t->cap, t->rd, &t->fill, &hdr, (uint32_t)sizeof(hdr))) {
                t->hdr_queued = 1u;
                t->dirty = 1u;
            }
        }
    }
    if (!t->hdr_queued) { return; }

    if (t->fill + (uint32_t)rec_sz > t->cap) {
        lg->sd_drops++;
        return;
    }
    uint8_t packed[8u + 4u * METER_MAX_CHANNELS + 8u * MROL_MINMAX_CH];
    size_t wr = meter_log_pack_mrol(packed, rec, n_ch, mm);
    (void)ring_push(t->buf, t->cap, t->rd, &t->fill, packed, (uint32_t)wr);
    t->dirty = 1u;
}

static void mrol_tier_merge(meter_logger_t *lg, meter_log_stream_t *st, uint8_t ti,
                            uint64_t ts_us, uint32_t count,
                            const int64_t *sum, const int32_t *vmin, const int32_t *vmax) {
    if (!st->mrol || ti >= MLOG_NUM_ROLLUPS || count == 0u) { return; }
    mrol_tier_t *t = &st->mrol->tiers[ti];
    if (!t->active) {
        if (ti + 1u < MLOG_NUM_ROLLUPS) {
            mrol_tier_merge(lg, st, (uint8_t)(ti + 1u), ts_us, count, sum, vmin, vmax);
        }
        return;
    }

    uint8_t n_ch = st->desc.n_channels;
    uint8_t mm = mrol_minmax_ch(n_ch);
    uint32_t b_us = meter_log_tier_bucket_us((uint8_t)(ti + 1u));
    if (b_us == 0u) { return; }

    if (!t->hdr_queued && !t->has_open) {
        t->t0_us = ts_us - (ts_us % (uint64_t)b_us);
    }
    if (ts_us < t->t0_us) { return; }
    uint64_t b64 = (ts_us - t->t0_us) / (uint64_t)b_us;
    uint32_t bidx = (b64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)b64;

    if (t->has_open) {
        if (bidx < t->bucket_idx) { return; } /* guard monotonic bucket_idx */
        if (bidx != t->bucket_idx) {
            /* Rollover: emit completed bucket & cascade exact integer sums upward */
            mrol_record_t rec;
            memset(&rec, 0, sizeof(rec));
            rec.bucket_idx = t->bucket_idx;
            rec.count = (t->count > 65535u) ? 65535u : (uint16_t)t->count;
            rec.flags = 0u;
            for (uint8_t c = 0; c < n_ch; c++) {
                rec.mean[c] = (int32_t)(t->sum[c] / (int64_t)t->count);
            }
            for (uint8_t c = 0; c < mm; c++) {
                rec.min[c] = t->min[c];
                rec.max[c] = t->max[c];
            }
            mrol_emit_record(lg, st, ti, &rec);

            if (ti + 1u < MLOG_NUM_ROLLUPS) {
                uint64_t parent_ts = t->t0_us + (uint64_t)t->bucket_idx * (uint64_t)b_us;
                mrol_tier_merge(lg, st, (uint8_t)(ti + 1u), parent_ts,
                                t->count, t->sum, t->min, t->max);
            }
            t->has_open = 0u;
        }
    }

    if (!t->has_open) {
        t->has_open = 1u;
        t->bucket_idx = bidx;
        t->count = count;
        for (uint8_t c = 0; c < n_ch; c++) { t->sum[c] = sum[c]; }
        for (uint8_t c = 0; c < mm; c++) { t->min[c] = vmin[c]; t->max[c] = vmax[c]; }
    } else {
        t->count += count;
        for (uint8_t c = 0; c < n_ch; c++) { t->sum[c] += sum[c]; }
        for (uint8_t c = 0; c < mm; c++) {
            if (vmin[c] < t->min[c]) { t->min[c] = vmin[c]; }
            if (vmax[c] > t->max[c]) { t->max[c] = vmax[c]; }
        }
    }
}

static void mrol_push_sample(meter_logger_t *lg, meter_log_stream_t *st,
                             const meter_sample_t *s) {
    if (!st->mrol) { return; }
    uint8_t n_ch = st->desc.n_channels;
    uint8_t mm = mrol_minmax_ch(n_ch);
    int64_t sum[METER_MAX_CHANNELS];
    int32_t vmin[MROL_MINMAX_CH];
    int32_t vmax[MROL_MINMAX_CH];
    for (uint8_t c = 0; c < n_ch; c++) { sum[c] = (int64_t)s->values[c]; }
    for (uint8_t c = 0; c < mm; c++) { vmin[c] = s->values[c]; vmax[c] = s->values[c]; }
    mrol_tier_merge(lg, st, 0u, s->ts_us, 1u, sum, vmin, vmax);
}

static void mrol_finalize_stream(meter_logger_t *lg, meter_log_stream_t *st) {
    if (!st || !st->mrol) { return; }
    uint8_t n_ch = st->desc.n_channels;
    uint8_t mm = mrol_minmax_ch(n_ch);
    for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
        mrol_tier_t *t = &st->mrol->tiers[ti];
        if (!t->active) { continue; }
        if (t->has_open && t->count > 0u) {
            mrol_record_t rec;
            memset(&rec, 0, sizeof(rec));
            rec.bucket_idx = t->bucket_idx;
            rec.count = (t->count > 65535u) ? 65535u : (uint16_t)t->count;
            rec.flags = 0u;
            for (uint8_t c = 0; c < n_ch; c++) {
                rec.mean[c] = (int32_t)(t->sum[c] / (int64_t)t->count);
            }
            for (uint8_t c = 0; c < mm; c++) {
                rec.min[c] = t->min[c];
                rec.max[c] = t->max[c];
            }
            mrol_emit_record(lg, st, ti, &rec);
            if (ti + 1u < MLOG_NUM_ROLLUPS) {
                uint32_t b_us = meter_log_tier_bucket_us((uint8_t)(ti + 1u));
                uint64_t parent_ts = t->t0_us + (uint64_t)t->bucket_idx * (uint64_t)b_us;
                mrol_tier_merge(lg, st, (uint8_t)(ti + 1u), parent_ts,
                                t->count, t->sum, t->min, t->max);
            }
            t->has_open = 0u;
        }
        if (t->fill > 0u) {
            t->force_flush = 1u;
        }
    }
}

void meter_log_set_stream_sps(meter_logger_t *lg, uint32_t dev_id, uint16_t sps) {
    if (!lg || dev_id == 0u) { return; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return; }
    st->cur_sps = sps;
    /* Lazily activate t100ms when PSRAM is available and rate exceeds 10 SPS
     * (only while recording/paused so stopped sessions are never mutated) */
    if (st->rec_state != MLOG_REC_STOPPED &&
        sps > 10u && st->mrol && st->mrol_in_psram &&
        st->mrol->tiers[0].buf != NULL && !st->mrol->tiers[0].active) {
        st->mrol->tiers[0].active = 1u;
        st->mrol->tiers[0].last_flush_ms = lg_now_ms(lg);
        st->tiers_mask |= MLOG_TIER_BIT_100MS;
        sync_session_tiers_mask(lg, st);
    }
}

void meter_log_set_stream_energy(meter_logger_t *lg, uint32_t dev_id,
                                 int64_t energy_nwh, int64_t charge_nah) {
    if (!lg || dev_id == 0u) { return; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st || st->rec_state != MLOG_REC_RECORDING) { return; }
    st->energy_nwh = energy_nwh;
    st->charge_nah = charge_nah;
    char safe_ser[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, safe_ser) == 0 &&
            strcmp(lg->sessions[i].session_id, st->session_id) == 0) {
            lg->sessions[i].energy_nwh = energy_nwh;
            lg->sessions[i].charge_nah = charge_nah;
            lg->sessions[i].has_energy = 1u;
            break;
        }
    }
}

void meter_log_finalize_all(meter_logger_t *lg) {
    if (!lg) { return; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use) {
            mrol_finalize_stream(lg, &lg->streams[i]);
        }
    }
}

meter_log_stream_t *meter_log_stream_open(meter_logger_t *lg, uint32_t dev_id,
                                          const meter_desc_t *desc) {
    if (!lg || !desc || dev_id == 0u) { return NULL; }
    meter_log_stream_t *slot = NULL;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!lg->streams[i].in_use) { slot = &lg->streams[i]; break; }
    }
    if (!slot) { return NULL; }
    memset(slot, 0, sizeof(*slot));
    slot->in_use = 1u;
    slot->rec_state = (lg->cfg.auto_log && !lg->cfg.ram_only) ? MLOG_REC_RECORDING : MLOG_REC_STOPPED;
    slot->dev_id = dev_id;
    slot->desc = *desc;
    if (slot->desc.n_channels == 0u) { slot->desc.n_channels = 2u; }
    if (slot->desc.n_channels > METER_MAX_CHANNELS) {
        slot->desc.n_channels = METER_MAX_CHANNELS;
    }
    slot->tiers_mask = MLOG_TIER_BIT_RAW;
    make_session_id(lg, NULL, slot->session_id);
    build_session_paths(lg, slot->desc.serial, slot->session_id,
                        slot->dir_path, sizeof(slot->dir_path),
                        slot->mlog_path, sizeof(slot->mlog_path),
                        slot->mpd_path, sizeof(slot->mpd_path));
    slot->last_flush_ms = lg_now_ms(lg);
    slot->pd_last_flush_ms = slot->last_flush_ms;

    if (slot->rec_state == MLOG_REC_RECORDING && sd_hw_ready(lg)) {
        alloc_sd_pair(lg, slot);
        alloc_mrol_state(lg, slot);
        if (desc->caps & METER_CAP_PD) {
            alloc_pd_pair(lg, slot);
        }
    }
    alloc_ram_ring(lg, slot);
    if (desc->caps & METER_CAP_PD) {
        alloc_pd_ring(lg, slot);
    }

    if (slot->rec_state == MLOG_REC_RECORDING) {
        char safe_ser[32];
        meter_log_sanitize_id(slot->desc.serial, safe_ser, sizeof(safe_ser));
        meter_log_session_t *se = session_upsert_ex(lg, safe_ser, slot->session_id, 1);
        if (se) {
            str_copy(se->model, sizeof(se->model), slot->desc.model);
            str_copy(se->path, sizeof(se->path), slot->mlog_path);
            se->active = 1u;
            se->on_sd = (slot->sd_buf != NULL) ? 1u : 0u;
            se->n_channels = slot->desc.n_channels;
            se->tiers_mask = slot->tiers_mask;
        }
    }
    return slot;
}

void meter_log_stream_close(meter_logger_t *lg, uint32_t dev_id) {
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return; }

    /* Finalize open rollup accumulators so the final partial bucket persists cleanly */
    mrol_finalize_stream(lg, st);

    char safe_ser[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, safe_ser) == 0 &&
            strcmp(lg->sessions[i].session_id, st->session_id) == 0) {
            lg->sessions[i].active = 0u;
            lg->sessions[i].sample_count = (uint32_t)st->total_samples;
            lg->sessions[i].pd_count = st->total_pd;
            lg->sessions[i].t_start_us = st->first_ts_us;
            lg->sessions[i].t_end_us = st->last_ts_us;
            lg->sessions[i].energy_nwh = st->energy_nwh;
            lg->sessions[i].charge_nah = st->charge_nah;
            lg->sessions[i].has_energy = 1u;
            lg->sessions[i].rollup_bytes = meter_log_stream_rollup_bytes(st);
            lg->sessions[i].tiers_mask |= st->tiers_mask;
            break;
        }
    }
    if (st->rec_state != MLOG_REC_STOPPED &&
        (st->sd_bytes_written > 0u || st->sd_fill > 0u || st->sd_tx_len > 0u || st->total_samples > 0u)) {
        st->meta_dirty = 1u;
    }

    /* If we have buffered SD bytes pending, mark closing so poll() flushes & frees */
    int slot_idx = (int)(st - lg->streams);
    if (sd_hw_ready(lg) &&
        ((st->sd_buf && st->sd_fill > 0u) || st->sd_tx_len > 0u ||
         (st->pd_buf && st->pd_fill > 0u) || st->pd_tx_len > 0u ||
         stream_mrol_has_pending_bytes(st) || st->meta_dirty ||
         (lg->io_slot == slot_idx && lg->mrol_tx_len > 0u))) {
        st->sd_closing = 1u;
        st->sd_dirty = st->sd_fill > 0u ? 1u : st->sd_dirty;
        st->pd_dirty = st->pd_fill > 0u ? 1u : st->pd_dirty;
        meter_log_poll(lg);
        /* If synchronous FS drained everything immediately, release now */
        if (st->sd_fill == 0u && st->sd_tx_len == 0u &&
            st->pd_fill == 0u && st->pd_tx_len == 0u &&
            !stream_mrol_has_pending_bytes(st) && !st->meta_dirty &&
            lg->io_slot != slot_idx) {
            release_stream(lg, st);
        }
        return;
    }

    release_stream(lg, st);
}

meter_log_stream_t *meter_log_stream_find(meter_logger_t *lg, uint32_t dev_id) {
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use && !lg->streams[i].sd_closing &&
            lg->streams[i].dev_id == dev_id) {
            return &lg->streams[i];
        }
    }
    return NULL;
}

meter_log_stream_t *meter_log_stream_find_serial(meter_logger_t *lg, const char *serial) {
    if (!serial || !serial[0]) { return NULL; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use && !lg->streams[i].sd_closing &&
            strcmp(lg->streams[i].desc.serial, serial) == 0) {
            return &lg->streams[i];
        }
    }
    return NULL;
}

/* ---- Ingest samples & PD events ------------------------------------------ */
static void stage_sd_flush(meter_log_stream_t *st) {
    if (!st->sd_buf || !st->sd_tx || st->sd_tx_len > 0u || st->sd_fill == 0u) {
        return;
    }
    uint32_t n = ring_pop(st->sd_buf, st->sd_cap, &st->sd_rd, &st->sd_fill,
                          st->sd_tx, st->sd_tx_cap);
    st->sd_tx_len = n;
    st->sd_tx_off = 0u;
    if (st->sd_fill == 0u) {
        st->sd_dirty = 0u;
    }
}

static void stage_pd_flush(meter_log_stream_t *st) {
    if (!st->pd_buf || !st->pd_tx || st->pd_tx_len > 0u || st->pd_fill == 0u) {
        return;
    }
    uint32_t n = ring_pop(st->pd_buf, st->pd_buf_cap, &st->pd_rd, &st->pd_fill,
                          st->pd_tx, st->pd_tx_cap);
    st->pd_tx_len = n;
    st->pd_tx_off = 0u;
    if (st->pd_fill == 0u) {
        st->pd_dirty = 0u;
    }
}

int meter_log_push_samples(meter_logger_t *lg, uint32_t dev_id,
                           const meter_sample_t *samples, size_t count) {
    if (!lg || !samples || count == 0u) { return 0; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return -1; }

    size_t rec_sz = meter_log_record_size(st->desc.n_channels);
    int pushed = 0;
    for (size_t i = 0; i < count; i++) {
        const meter_sample_t *s = &samples[i];

        /* 1. RAM ring (always captures live samples even while SD recording is paused/stopped) */
        if (st->ram_ring && st->ram_cap > 0u) {
            st->ram_ring[st->ram_head] = *s;
            st->ram_head = (st->ram_head + 1u) % st->ram_cap;
            if (st->ram_count < st->ram_cap) { st->ram_count++; }
        }

        if (st->rec_state == MLOG_REC_RECORDING) {
            if (st->total_samples == 0u) { st->first_ts_us = s->ts_us; }
            st->last_ts_us = s->ts_us;
            st->total_samples++;
        }

        /* 2. SD staging buffer (only when actively recording; lazy-allocate if SD became ready) */
        if (st->rec_state == MLOG_REC_RECORDING && !st->sd_buf && sd_hw_ready(lg)) {
            alloc_sd_pair(lg, st);
            alloc_mrol_state(lg, st);
            if (st->sd_buf) {
                char safe_ser[32];
                meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
                for (uint32_t k = 0; k < lg->n_sessions; k++) {
                    if (strcmp(lg->sessions[k].serial, safe_ser) == 0 &&
                        strcmp(lg->sessions[k].session_id, st->session_id) == 0) {
                        lg->sessions[k].on_sd = 1u;
                        lg->sessions[k].tiers_mask |= st->tiers_mask;
                        break;
                    }
                }
            }
        }
        if (st->rec_state == MLOG_REC_RECORDING && st->sd_buf && sd_hw_ready(lg)) {
            if (!st->sd_hdr_queued) {
                queue_mlog_header(lg, st, s->ts_us);
            }
            if (st->sd_fill + rec_sz > st->sd_cap) {
                if (st->sd_tx_len == 0u) {
                    stage_sd_flush(st);
                }
                /* If sd_tx is still busy on slow SD, drop overflow to avoid blocking */
                if (st->sd_fill + rec_sz > st->sd_cap) {
                    lg->sd_drops++;
                    continue;
                }
            }
            uint8_t packed[12u + 4u * METER_MAX_CHANNELS];
            size_t wr = meter_log_pack_sample(packed, s, st->desc.n_channels);
            (void)ring_push(st->sd_buf, st->sd_cap, st->sd_rd, &st->sd_fill, packed, (uint32_t)wr);
            st->sd_dirty = 1u;
            if ((st->sd_fill >= st->sd_tx_cap || st->sd_fill + rec_sz > st->sd_cap) &&
                st->sd_tx_len == 0u) {
                stage_sd_flush(st);
            }
            if (st->mrol) {
                mrol_push_sample(lg, st, s);
            }
        }
        pushed++;
    }
    return pushed;
}

int meter_log_push_pd(meter_logger_t *lg, uint32_t dev_id, const meter_pd_event_t *ev) {
    if (!lg || !ev) { return -1; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return -1; }

    /* Lazily allocate PD ring/buffers if meter emitted PD without setting cap */
    if (!st->pd_ring) {
        alloc_pd_ring(lg, st);
    }
    if (st->rec_state == MLOG_REC_RECORDING && !st->pd_buf && sd_hw_ready(lg)) {
        alloc_pd_pair(lg, st);
    }

    if (st->rec_state == MLOG_REC_RECORDING) {
        st->total_pd++;
    }
    if (st->pd_ring && st->pd_cap > 0u) {
        st->pd_ring[st->pd_head] = *ev;
        st->pd_head = (st->pd_head + 1u) % st->pd_cap;
        if (st->pd_count < st->pd_cap) { st->pd_count++; }
    }

    if (st->rec_state == MLOG_REC_RECORDING && st->pd_buf && lg->cfg.pd_enabled && sd_hw_ready(lg)) {
        if (!st->pd_hdr_queued) {
            queue_mpd_header(lg, st);
        }
        size_t rsz = sizeof(*ev);
        if (st->pd_fill + rsz > st->pd_buf_cap) {
            if (st->pd_tx_len == 0u) { stage_pd_flush(st); }
        }
        if (st->pd_fill + rsz <= st->pd_buf_cap) {
            (void)ring_push(st->pd_buf, st->pd_buf_cap, st->pd_rd, &st->pd_fill, ev, (uint32_t)rsz);
            st->pd_dirty = 1u;
            if ((st->pd_fill >= st->pd_tx_cap || st->pd_fill + rsz > st->pd_buf_cap) &&
                st->pd_tx_len == 0u) {
                stage_pd_flush(st);
            }
        } else {
            lg->sd_drops++;
        }
    }
    return 0;
}

static int stream_has_pending_io(const meter_logger_t *lg, const meter_log_stream_t *st) {
    if (!lg || !st || !st->in_use) { return 0; }
    int slot_idx = (int)(st - lg->streams);
    if (st->sd_fill > 0u || st->sd_tx_len > 0u) { return 1; }
    if (st->pd_fill > 0u || st->pd_tx_len > 0u) { return 1; }
    if (stream_mrol_has_pending_bytes(st)) { return 1; }
    if (st->meta_dirty && sd_hw_ready(lg)) { return 1; }
    if (lg->io_slot == slot_idx &&
        (lg->io_state != MLOG_IO_IDLE || lg->mrol_tx_len > 0u)) {
        return 1;
    }
    return 0;
}

int meter_log_stream_is_flushing(const meter_logger_t *lg, uint32_t dev_id) {
    if (!lg || dev_id == 0u) { return 0; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use && lg->streams[i].dev_id == dev_id) {
            return stream_has_pending_io(lg, &lg->streams[i]);
        }
    }
    return 0;
}

int meter_log_take_restart_completed(meter_logger_t *lg, uint32_t dev_id) {
    if (!lg || dev_id == 0u) { return 0; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st || !st->restart_completed) { return 0; }
    st->restart_completed = 0u;
    return 1;
}

static void stop_current_session(meter_logger_t *lg, meter_log_stream_t *st) {
    char safe_ser[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
    if (st->rec_state != MLOG_REC_STOPPED) {
        st->rec_state = MLOG_REC_STOPPED;
        mrol_finalize_stream(lg, st);
        if (st->sd_fill > 0u && st->sd_tx_len == 0u) { stage_sd_flush(st); }
        if (st->pd_fill > 0u && st->pd_tx_len == 0u) { stage_pd_flush(st); }
        for (uint32_t i = 0; i < lg->n_sessions; i++) {
            if (strcmp(lg->sessions[i].serial, safe_ser) == 0 &&
                strcmp(lg->sessions[i].session_id, st->session_id) == 0) {
                lg->sessions[i].active = 0u;
                lg->sessions[i].sample_count = (uint32_t)st->total_samples;
                lg->sessions[i].pd_count = st->total_pd;
                lg->sessions[i].t_start_us = st->first_ts_us;
                lg->sessions[i].t_end_us = st->last_ts_us;
                lg->sessions[i].energy_nwh = st->energy_nwh;
                lg->sessions[i].charge_nah = st->charge_nah;
                lg->sessions[i].has_energy = 1u;
                lg->sessions[i].rollup_bytes = meter_log_stream_rollup_bytes(st);
                lg->sessions[i].tiers_mask |= st->tiers_mask;
                break;
            }
        }
        if (st->sd_bytes_written > 0u || st->sd_fill > 0u || st->sd_tx_len > 0u || st->total_samples > 0u) {
            st->meta_dirty = 1u;
        }
    }
}

static void start_fresh_session(meter_logger_t *lg, meter_log_stream_t *st) {
    char safe_ser[32];
    char prev_sid[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
    str_copy(prev_sid, sizeof(prev_sid), st->session_id);

    lg_refresh_media(lg);
    make_session_id(lg, prev_sid, st->session_id);
    build_session_paths(lg, st->desc.serial, st->session_id,
                        st->dir_path, sizeof(st->dir_path),
                        st->mlog_path, sizeof(st->mlog_path),
                        st->mpd_path, sizeof(st->mpd_path));
    st->total_samples = 0u;
    st->first_ts_us = 0u;
    st->last_ts_us = 0u;
    st->total_pd = 0u;
    st->energy_nwh = 0;
    st->charge_nah = 0;
    st->meta_dirty = 0u;
    st->ram_head = 0u;
    st->ram_count = 0u;
    st->pd_head = 0u;
    st->pd_count = 0u;
    st->sd_rd = 0u;
    st->sd_fill = 0u;
    st->sd_tx_len = 0u;
    st->sd_tx_off = 0u;
    st->sd_bytes_written = 0u;
    st->sd_hdr_queued = 0u;
    st->sd_dirs_ready = 0u;
    st->sd_dirty = 0u;
    st->pd_rd = 0u;
    st->pd_fill = 0u;
    st->pd_tx_len = 0u;
    st->pd_tx_off = 0u;
    st->pd_bytes_written = 0u;
    st->pd_hdr_queued = 0u;
    st->pd_dirty = 0u;
    st->pending_restart = 0u;
    st->restart_completed = 1u;
    st->last_flush_ms = lg_now_ms(lg);
    st->pd_last_flush_ms = st->last_flush_ms;

    if (sd_hw_ready(lg)) {
        if (!st->sd_buf) { alloc_sd_pair(lg, st); }
        if (!st->mrol) { alloc_mrol_state(lg, st); }
        else { reset_mrol_state(lg, st); }
        if ((st->desc.caps & METER_CAP_PD) && !st->pd_buf) {
            alloc_pd_pair(lg, st);
        }
    } else {
        st->tiers_mask = MLOG_TIER_BIT_RAW;
    }
    st->rec_state = MLOG_REC_RECORDING;
    meter_log_session_t *se = session_upsert_ex(lg, safe_ser, st->session_id, 1);
    if (se) {
        str_copy(se->model, sizeof(se->model), st->desc.model);
        str_copy(se->path, sizeof(se->path), st->mlog_path);
        se->active = 1u;
        se->on_sd = (st->sd_buf != NULL) ? 1u : 0u;
        se->n_channels = st->desc.n_channels;
        se->mlog_bytes = 0u;
        se->mpd_bytes = 0u;
        se->rollup_bytes = 0u;
        se->sample_count = 0u;
        se->pd_count = 0u;
        se->t_start_us = 0u;
        se->t_end_us = 0u;
        se->energy_nwh = 0;
        se->charge_nah = 0;
        se->has_energy = 1u;
        se->has_meta = 0u;
        se->tiers_mask = st->tiers_mask;
    }
}

int meter_log_rec_control(meter_logger_t *lg, uint32_t dev_id, uint8_t action) {
    if (!lg || dev_id == 0u) { return -1; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return -2; }

    if (action == MLOG_ACT_PAUSE) {
        st->pending_restart = 0u;
        if (st->rec_state == MLOG_REC_RECORDING) {
            st->rec_state = MLOG_REC_PAUSED;
            if (st->sd_fill > 0u && st->sd_tx_len == 0u) { stage_sd_flush(st); }
            if (st->pd_fill > 0u && st->pd_tx_len == 0u) { stage_pd_flush(st); }
            if (st->mrol) {
                for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
                    if (st->mrol->tiers[ti].active && st->mrol->tiers[ti].fill > 0u) {
                        st->mrol->tiers[ti].force_flush = 1u;
                    }
                }
            }
        }
        return 0;
    }

    if (action == MLOG_ACT_RESUME) {
        if (st->rec_state == MLOG_REC_PAUSED) {
            st->pending_restart = 0u;
            st->rec_state = MLOG_REC_RECORDING;
            return 0;
        }
        if (st->rec_state == MLOG_REC_RECORDING) { return 0; }
        /* If stopped, fall through to start a fresh session */
        action = MLOG_ACT_START;
    }

    if (action == MLOG_ACT_STOP) {
        st->pending_restart = 0u;
        st->restart_completed = 0u;
        stop_current_session(lg, st);
        return 0;
    }

    if (action == MLOG_ACT_RESTART) {
        stop_current_session(lg, st);
        if (stream_has_pending_io(lg, st)) {
            st->pending_restart = 1u;
            return 0;
        }
        start_fresh_session(lg, st);
        return 0;
    }

    if (action == MLOG_ACT_START) {
        if (st->rec_state == MLOG_REC_RECORDING) { return 0; }
        if (st->rec_state == MLOG_REC_PAUSED) {
            st->pending_restart = 0u;
            st->rec_state = MLOG_REC_RECORDING;
            return 0;
        }
        /* Starting fresh session from STOPPED: if previous session flush is still
         * draining asynchronously, arm pending_restart so it rotates cleanly as soon
         * as the stopped file closes — never dropping tail bytes or failing busy. */
        if (stream_has_pending_io(lg, st)) {
            st->pending_restart = 1u;
            return 0;
        }
        start_fresh_session(lg, st);
        return 0;
    }

    return -1;
}

void meter_log_flush_all(meter_logger_t *lg) {
    if (!lg) { return; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        meter_log_stream_t *st = &lg->streams[i];
        if (!st->in_use) { continue; }
        if (st->sd_fill > 0u && st->sd_tx_len == 0u) { stage_sd_flush(st); }
        if (st->pd_fill > 0u && st->pd_tx_len == 0u) { stage_pd_flush(st); }
        if (st->mrol) {
            for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
                if (st->mrol->tiers[ti].active && st->mrol->tiers[ti].fill > 0u) {
                    st->mrol->tiers[ti].force_flush = 1u;
                }
            }
        }
    }
    meter_log_poll(lg);
}

/* ---- Async / Sync SD I/O State Machine ----------------------------------- */
static void io_cb(void *arg, int rc);
static void io_kick(meter_logger_t *lg);

static void io_dispatch(meter_logger_t *lg, int rc) {
    if (rc == METER_LOG_EPENDING) { return; }
    io_cb(lg, rc);
}

static int is_attached_serial_dir(const meter_logger_t *lg, const char *dir_name) {
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!lg->streams[i].in_use) { continue; }
        char safe[32];
        meter_log_sanitize_id(lg->streams[i].desc.serial, safe, sizeof(safe));
        if (strcmp(safe, dir_name) == 0) { return 1; }
    }
    return 0;
}

static void list_root_cb(void *arg, const meter_fs_entry_t *e) {
    meter_logger_t *lg = (meter_logger_t *)arg;
    if (!e) {
        lg->io_state = MLOG_IO_IDLE;
        lg->scan_dir_idx = 0u;
        if (lg->scan_n_dirs == 0u) {
            lg->scan_active = 0u;
        } else {
            /* Scan currently attached meters' directories first so their sessions
             * are never crowded out by old detached meters. */
            uint32_t front = 0u;
            for (uint32_t i = 0u; i < lg->scan_n_dirs; i++) {
                if (is_attached_serial_dir(lg, lg->scan_dirs[i])) {
                    if (i != front) {
                        char tmp[32];
                        memcpy(tmp, lg->scan_dirs[front], sizeof(tmp));
                        memcpy(lg->scan_dirs[front], lg->scan_dirs[i], sizeof(tmp));
                        memcpy(lg->scan_dirs[i], tmp, sizeof(tmp));
                    }
                    front++;
                }
            }
        }
        return;
    }
    if (e->is_dir && e->name[0] != '.' && lg->scan_n_dirs < 16u) {
        str_copy(lg->scan_dirs[lg->scan_n_dirs++], 32u, e->name);
    }
}

#define MLOG_NUM_EXTS 7u
static const char *const k_del_exts[MLOG_NUM_EXTS] = {
    ".mlog", ".mpd", ".m100ms", ".m1s", ".m10s", ".m1m", ".meta"
};

static void list_ser_cb(void *arg, const meter_fs_entry_t *e) {
    meter_logger_t *lg = (meter_logger_t *)arg;
    if (!e) {
        lg->io_state = MLOG_IO_IDLE;
        lg->scan_dir_idx++;
        if (lg->scan_dir_idx >= lg->scan_n_dirs) {
            lg->scan_active = 0u;
            lg->meta_scan_active = 1u;
            lg->meta_scan_idx = 0u;
            meter_log_enforce_quota(lg);
        }
        return;
    }
    if (e->is_dir || lg->scan_dir_idx >= lg->scan_n_dirs) { return; }
    const char *ser = lg->scan_dirs[lg->scan_dir_idx];
    size_t elen = strlen(e->name);
    if (ends_with(e->name, ".mlog")) {
        char sid[32];
        size_t nl = elen - 5u;
        if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
        memcpy(sid, e->name, nl);
        sid[nl] = '\0';
        meter_log_session_t *se = session_upsert(lg, ser, sid);
        if (se) {
            se->mlog_bytes = e->size;
            se->on_sd = 1u;
            se->tiers_mask |= MLOG_TIER_BIT_RAW;
            build_session_paths(lg, ser, sid, NULL, 0, se->path, sizeof(se->path), NULL, 0);
        }
        lg->total_sd_bytes += e->size;
    } else if (ends_with(e->name, ".mpd")) {
        char sid[32];
        size_t nl = elen - 4u;
        if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
        memcpy(sid, e->name, nl);
        sid[nl] = '\0';
        meter_log_session_t *se = session_upsert(lg, ser, sid);
        if (se) {
            se->mpd_bytes = e->size;
            se->has_pd = 1u;
        }
        lg->total_sd_bytes += e->size;
    } else if (ends_with(e->name, ".meta")) {
        char sid[32];
        size_t nl = elen - 5u;
        if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
        memcpy(sid, e->name, nl);
        sid[nl] = '\0';
        meter_log_session_t *se = session_upsert(lg, ser, sid);
        if (se) {
            se->has_meta = 1u;
        }
        lg->total_sd_bytes += e->size;
    } else {
        uint8_t tier_id = 0u;
        size_t ext_len = 0u;
        if (ends_with(e->name, ".m100ms"))    { tier_id = MLOG_TIER_100MS; ext_len = 7u; }
        else if (ends_with(e->name, ".m1s"))  { tier_id = MLOG_TIER_1S;    ext_len = 4u; }
        else if (ends_with(e->name, ".m10s")) { tier_id = MLOG_TIER_10S;   ext_len = 5u; }
        else if (ends_with(e->name, ".m1m"))  { tier_id = MLOG_TIER_1M;    ext_len = 4u; }
        if (tier_id != 0u && elen > ext_len) {
            char sid[32];
            size_t nl = elen - ext_len;
            if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
            memcpy(sid, e->name, nl);
            sid[nl] = '\0';
            meter_log_session_t *se = session_upsert(lg, ser, sid);
            if (se) {
                se->rollup_bytes += e->size;
                se->tiers_mask |= (uint8_t)(1u << tier_id);
            }
            lg->total_sd_bytes += e->size;
        }
    }
}

/* Match SDJ_BUF (2048 B on Fruit Jam) for 4x fewer async SD write ops;
 * smaller platforms clamp safely inside pex_fs_write() and advance by rc. */
#define MLOG_IO_WRITE_CHUNK 2048u

static void io_finish_slot(meter_logger_t *lg, meter_log_stream_t *st, int failed) {
    if (lg->io_fd >= 0 && lg->fs.close) {
        lg->fs.close(lg->io_fd);
        lg->io_fd = -1;
    }
    if (failed) {
        lg->write_errors++;
        if (st) {
            if (st->sd_tx_len > 0u && st->sd_bytes_written == 0u) {
                st->sd_hdr_queued = 0u;
                st->sd_rd = 0u;
                st->sd_fill = 0u;
                st->sd_dirty = 0u;
            }
            if (st->pd_tx_len > 0u && st->pd_bytes_written == 0u) {
                st->pd_hdr_queued = 0u;
                st->pd_rd = 0u;
                st->pd_fill = 0u;
                st->pd_dirty = 0u;
            }
            st->sd_tx_len = 0u;
            st->sd_tx_off = 0u;
            st->pd_tx_len = 0u;
            st->pd_tx_off = 0u;
            if (lg->mrol_tx_len > 0u && st->mrol && lg->io_tier < MLOG_NUM_ROLLUPS &&
                st->mrol->tiers[lg->io_tier].bytes_written == 0u) {
                mrol_tier_t *mt = &st->mrol->tiers[lg->io_tier];
                mt->hdr_queued = 0u;
                mt->rd = 0u;
                mt->fill = 0u;
                mt->dirty = 0u;
                mt->force_flush = 0u;
            }
        }
        lg->mrol_tx_len = 0u;
        lg->mrol_tx_off = 0u;
        if (st && (lg->io_state == MLOG_IO_OPEN_META || lg->io_state == MLOG_IO_WRITE_META)) {
            st->meta_dirty = 0u;
            lg->meta_len = 0u;
            lg->meta_off = 0u;
        }
    }
    if (st && st->sd_closing && st->sd_fill == 0u && st->sd_tx_len == 0u &&
        st->pd_fill == 0u && st->pd_tx_len == 0u &&
        !stream_mrol_has_pending_bytes(st) && !st->meta_dirty && lg->mrol_tx_len == 0u) {
        release_stream(lg, st);
        st = NULL;
    }
    lg->io_state = MLOG_IO_IDLE;
    lg->io_slot = -1;
    if (st && !st->sd_closing && st->pending_restart && !stream_has_pending_io(lg, st)) {
        start_fresh_session(lg, st);
    }
    /* Chain immediately on sustained high-rate SD backlogs instead of idling until next 20 ms tick */
    if (!failed && !lg->io_in_kick && st && st->sd_fill >= st->sd_tx_cap) {
        io_kick(lg);
    }
}

static void io_cb(void *arg, int rc) {
    meter_logger_t *lg = (meter_logger_t *)arg;
    meter_log_stream_t *st = (lg->io_slot >= 0 && lg->io_slot < (int)METER_MAX_DEVICES)
                                 ? &lg->streams[lg->io_slot]
                                 : NULL;

    switch (lg->io_state) {
    case MLOG_IO_MKDIR_ROOT:
        /* PEX_EEXIST (-17) or 0 are both fine */
        if (st && lg->fs.mkdir) {
            lg->io_state = MLOG_IO_MKDIR_SER;
            io_dispatch(lg, lg->fs.mkdir(st->dir_path, io_cb, lg));
            return;
        }
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_MKDIR_SER:
        if (!st) { io_finish_slot(lg, NULL, 1); return; }
        st->sd_dirs_ready = 1u;
        if (st->sd_tx_len > 0u) {
            lg->io_state = MLOG_IO_OPEN_MLOG;
            int mode = (st->sd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
            io_dispatch(lg, lg->fs.open(st->mlog_path, mode, io_cb, lg));
            return;
        }
        if (st->pd_tx_len > 0u) {
            lg->io_state = MLOG_IO_OPEN_MPD;
            int mode = (st->pd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
            io_dispatch(lg, lg->fs.open(st->mpd_path, mode, io_cb, lg));
            return;
        }
        if (lg->mrol_tx_len > 0u && st->mrol && lg->io_tier < MLOG_NUM_ROLLUPS) {
            char mrol_path[128];
            meter_log_build_tier_path(lg, st->desc.serial, st->session_id,
                                      (uint8_t)(lg->io_tier + 1u), mrol_path, sizeof(mrol_path));
            lg->io_state = MLOG_IO_OPEN_MROL;
            int mode = (st->mrol->tiers[lg->io_tier].bytes_written == 0u)
                           ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
            io_dispatch(lg, lg->fs.open(mrol_path, mode, io_cb, lg));
            return;
        }
        if (st->meta_dirty) {
            char meta_path[128];
            build_meta_path(lg, st->desc.serial, st->session_id, meta_path, sizeof(meta_path));
            lg->meta_len = format_meta_json(st, lg->meta_buf, sizeof(lg->meta_buf));
            lg->meta_off = 0u;
            lg->io_state = MLOG_IO_OPEN_META;
            io_dispatch(lg, lg->fs.open(meta_path, METER_LOG_FS_WRITE, io_cb, lg));
            return;
        }
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_MLOG:
        if (rc < 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->io_fd = rc;
        lg->io_open_written = 0u;
        lg->io_state = MLOG_IO_WRITE_MLOG;
        {
            uint32_t rem = st->sd_tx_len - st->sd_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->sd_tx + st->sd_tx_off,
                                         chunk, io_cb, lg));
        }
        return;

    case MLOG_IO_WRITE_MLOG:
        if (rc <= 0 || !st) { io_finish_slot(lg, st, 1); return; }
        st->sd_tx_off += (uint32_t)rc;
        st->sd_bytes_written += (uint32_t)rc;
        lg->total_sd_bytes += (uint32_t)rc;
        lg->io_open_written += (uint32_t)rc;
        if (st->sd_tx_off < st->sd_tx_len) {
            uint32_t rem = st->sd_tx_len - st->sd_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->sd_tx + st->sd_tx_off,
                                         chunk, io_cb, lg));
            return;
        }
        /* Update cached session size */
        {
            char safe_ser[32];
            meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
            meter_log_session_t *se = session_upsert_ex(lg, safe_ser, st->session_id,
                                                        st->rec_state == MLOG_REC_RECORDING);
            if (se) {
                se->mlog_bytes = st->sd_bytes_written;
                se->sample_count = (uint32_t)st->total_samples;
                se->t_start_us = st->first_ts_us;
                se->t_end_us = st->last_ts_us;
                se->on_sd = 1u;
                se->tiers_mask |= MLOG_TIER_BIT_RAW;
            }
        }
        st->sd_tx_len = 0u;
        st->sd_tx_off = 0u;
        st->last_flush_ms = lg_now_ms(lg);
        /* Keep the open .mlog handle across consecutive full chunks (up to 128 KiB)
         * to amortize FAT32 f_open/f_close overhead under sustained 1000 SPS bursts,
         * while closing promptly when stopped/closing so data is committed immediately. */
        if (st->sd_in_psram && !st->sd_closing && st->rec_state == MLOG_REC_RECORDING &&
            st->sd_fill >= st->sd_tx_cap &&
            st->pd_fill == 0u && lg->io_open_written < (128u * 1024u)) {
            stage_sd_flush(st);
            if (st->sd_tx_len > 0u) {
                uint32_t chunk = st->sd_tx_len > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : st->sd_tx_len;
                io_dispatch(lg, lg->fs.write(lg->io_fd, st->sd_tx, chunk, io_cb, lg));
                return;
            }
        }
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_MPD:
        if (rc < 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->io_fd = rc;
        lg->io_state = MLOG_IO_WRITE_MPD;
        {
            uint32_t rem = st->pd_tx_len - st->pd_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->pd_tx + st->pd_tx_off,
                                         chunk, io_cb, lg));
        }
        return;

    case MLOG_IO_WRITE_MPD:
        if (rc <= 0 || !st) { io_finish_slot(lg, st, 1); return; }
        st->pd_tx_off += (uint32_t)rc;
        st->pd_bytes_written += (uint32_t)rc;
        lg->total_sd_bytes += (uint32_t)rc;
        if (st->pd_tx_off < st->pd_tx_len) {
            uint32_t rem = st->pd_tx_len - st->pd_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->pd_tx + st->pd_tx_off,
                                         chunk, io_cb, lg));
            return;
        }
        {
            char safe_ser[32];
            meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
            meter_log_session_t *se = session_upsert(lg, safe_ser, st->session_id);
            if (se) {
                se->mpd_bytes = st->pd_bytes_written;
                se->pd_count = st->total_pd;
                se->has_pd = 1u;
            }
        }
        st->pd_tx_len = 0u;
        st->pd_tx_off = 0u;
        st->pd_last_flush_ms = lg_now_ms(lg);
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_MROL:
        if (rc < 0 || !st || !st->mrol || lg->io_tier >= MLOG_NUM_ROLLUPS) {
            io_finish_slot(lg, st, 1);
            return;
        }
        lg->io_fd = rc;
        lg->io_state = MLOG_IO_WRITE_MROL;
        {
            uint32_t rem = lg->mrol_tx_len - lg->mrol_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, lg->mrol_tx + lg->mrol_tx_off,
                                         chunk, io_cb, lg));
        }
        return;

    case MLOG_IO_WRITE_MROL:
        if (rc <= 0 || !st || !st->mrol || lg->io_tier >= MLOG_NUM_ROLLUPS) {
            io_finish_slot(lg, st, 1);
            return;
        }
        lg->mrol_tx_off += (uint32_t)rc;
        st->mrol->tiers[lg->io_tier].bytes_written += (uint32_t)rc;
        lg->total_sd_bytes += (uint32_t)rc;
        if (lg->mrol_tx_off < lg->mrol_tx_len) {
            uint32_t rem = lg->mrol_tx_len - lg->mrol_tx_off;
            uint32_t chunk = rem > MLOG_IO_WRITE_CHUNK ? MLOG_IO_WRITE_CHUNK : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, lg->mrol_tx + lg->mrol_tx_off,
                                         chunk, io_cb, lg));
            return;
        }
        {
            char safe_ser[32];
            meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
            meter_log_session_t *se = session_upsert(lg, safe_ser, st->session_id);
            if (se) {
                se->rollup_bytes = meter_log_stream_rollup_bytes(st);
                se->tiers_mask |= (uint8_t)(1u << (lg->io_tier + 1u));
            }
        }
        st->mrol->tiers[lg->io_tier].last_flush_ms = lg_now_ms(lg);
        if (st->mrol->tiers[lg->io_tier].fill == 0u) {
            st->mrol->tiers[lg->io_tier].dirty = 0u;
            st->mrol->tiers[lg->io_tier].force_flush = 0u;
        }
        lg->mrol_tx_len = 0u;
        lg->mrol_tx_off = 0u;
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_META:
        if (rc < 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->io_fd = rc;
        lg->io_state = MLOG_IO_WRITE_META;
        io_dispatch(lg, lg->fs.write(lg->io_fd, lg->meta_buf + lg->meta_off,
                                     (size_t)(lg->meta_len - lg->meta_off), io_cb, lg));
        return;

    case MLOG_IO_WRITE_META:
        if (rc <= 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->meta_off = (uint16_t)(lg->meta_off + (uint16_t)rc);
        if (lg->meta_off < lg->meta_len) {
            io_dispatch(lg, lg->fs.write(lg->io_fd, lg->meta_buf + lg->meta_off,
                                         (size_t)(lg->meta_len - lg->meta_off), io_cb, lg));
            return;
        }
        {
            char safe_ser[32];
            meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
            meter_log_session_t *se = session_upsert(lg, safe_ser, st->session_id);
            if (se) {
                se->has_meta = 1u;
                se->energy_nwh = st->energy_nwh;
                se->charge_nah = st->charge_nah;
                se->has_energy = 1u;
            }
        }
        st->meta_dirty = 0u;
        lg->meta_len = 0u;
        lg->meta_off = 0u;
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_DEL_FILE:
        /* Ignore ENOENT or success on individual extensions; remove all 7 files */
        lg->del_file_idx++;
        if (lg->del_file_idx < MLOG_NUM_EXTS && lg->del_base_path[0] && lg->fs.remove) {
            char p[128];
            str_copy(p, sizeof(p), lg->del_base_path);
            str_append(p, sizeof(p), k_del_exts[lg->del_file_idx]);
            io_dispatch(lg, lg->fs.remove(p, io_cb, lg));
            return;
        }
        if (lg->del_pending_bytes >= lg->del_cur_bytes) {
            lg->del_pending_bytes -= lg->del_cur_bytes;
        } else {
            lg->del_pending_bytes = 0u;
        }
        lg->del_cur_bytes = 0u;
        lg->del_pending = 0u;
        lg->del_base_path[0] = '\0';
        lg->del_file_idx = 0u;
        lg->io_state = MLOG_IO_IDLE;
        return;

    case MLOG_IO_REN_FILE:
        /* Rename all 7 session extensions, ignoring ENOENT on absent optional files */
        lg->ren_file_idx++;
        if (lg->ren_file_idx < MLOG_NUM_EXTS && lg->ren_old_base[0] &&
            lg->ren_new_base[0] && lg->fs.rename) {
            char src[128], dst[128];
            str_copy(src, sizeof(src), lg->ren_old_base);
            str_append(src, sizeof(src), k_del_exts[lg->ren_file_idx]);
            str_copy(dst, sizeof(dst), lg->ren_new_base);
            str_append(dst, sizeof(dst), k_del_exts[lg->ren_file_idx]);
            io_dispatch(lg, lg->fs.rename(src, dst, io_cb, lg));
            return;
        }
        lg->ren_pending = 0u;
        lg->ren_old_base[0] = '\0';
        lg->ren_new_base[0] = '\0';
        lg->ren_file_idx = 0u;
        lg->io_state = MLOG_IO_IDLE;
        return;

    case MLOG_IO_READ_META_OPEN:
        if (rc < 0 || !lg->fs.read) {
            if (lg->meta_scan_idx < lg->n_sessions) {
                lg->sessions[lg->meta_scan_idx].meta_checked = 1u;
            }
            lg->io_state = MLOG_IO_IDLE;
            lg->meta_scan_idx++;
            return;
        }
        lg->io_fd = rc;
        lg->meta_len = 0u;
        lg->io_state = MLOG_IO_READ_META_DATA;
        io_dispatch(lg, lg->fs.read(lg->io_fd, lg->meta_buf, sizeof(lg->meta_buf) - 1u, io_cb, lg));
        return;

    case MLOG_IO_READ_META_DATA:
        if (rc > 0 && lg->meta_scan_idx < lg->n_sessions) {
            size_t got = (size_t)rc;
            if (got >= sizeof(lg->meta_buf)) { got = sizeof(lg->meta_buf) - 1u; }
            lg->meta_buf[got] = '\0';
            apply_meta_json(&lg->sessions[lg->meta_scan_idx], lg->meta_buf);
            lg->sessions[lg->meta_scan_idx].meta_checked = 1u;
        } else if (lg->meta_scan_idx < lg->n_sessions) {
            lg->sessions[lg->meta_scan_idx].meta_checked = 1u;
        }
        if (lg->io_fd >= 0 && lg->fs.close) {
            lg->fs.close(lg->io_fd);
            lg->io_fd = -1;
        }
        lg->io_state = MLOG_IO_IDLE;
        lg->meta_scan_idx++;
        return;

    case MLOG_IO_SCAN_MROL_OPEN:
        if (rc < 0 || !lg->fs.read) {
            if (lg->meta_scan_idx < lg->n_sessions) {
                lg->sessions[lg->meta_scan_idx].meta_checked = 1u;
            }
            lg->io_state = MLOG_IO_IDLE;
            lg->meta_scan_idx++;
            return;
        }
        lg->io_fd = rc;
        lg->meta_len = 0u;
        lg->scan_mrol_first_idx = 0u;
        lg->scan_mrol_last_idx = 0u;
        lg->scan_mrol_recs = 0u;
        lg->scan_mrol_samples = 0u;
        lg->scan_mrol_energy_nwh = 0;
        lg->scan_mrol_charge_nah = 0;
        lg->scan_mrol_carry = 0u;
        lg->io_state = MLOG_IO_SCAN_MROL_HDR;
        io_dispatch(lg, lg->fs.read(lg->io_fd, &lg->scan_mrol_hdr, sizeof(mrol_file_hdr_t), io_cb, lg));
        return;

    case MLOG_IO_SCAN_MROL_HDR:
        if (rc != (int)sizeof(mrol_file_hdr_t) ||
            lg->scan_mrol_hdr.magic != MROL_MAGIC ||
            lg->scan_mrol_hdr.version != MROL_VERSION ||
            lg->scan_mrol_hdr.n_channels == 0u ||
            lg->scan_mrol_hdr.n_channels > METER_MAX_CHANNELS ||
            lg->scan_mrol_hdr.minmax_ch > MROL_MINMAX_CH ||
            lg->scan_mrol_hdr.bucket_us == 0u ||
            lg->scan_mrol_hdr.rec_size != meter_log_mrol_rec_size(lg->scan_mrol_hdr.n_channels,
                                                                  lg->scan_mrol_hdr.minmax_ch) ||
            lg->scan_mrol_hdr.rec_size > sizeof(lg->meta_buf)) {
            if (lg->io_fd >= 0 && lg->fs.close) { lg->fs.close(lg->io_fd); lg->io_fd = -1; }
            if (lg->meta_scan_idx < lg->n_sessions) {
                lg->sessions[lg->meta_scan_idx].meta_checked = 1u;
            }
            lg->io_state = MLOG_IO_IDLE;
            lg->meta_scan_idx++;
            return;
        }
        lg->io_state = MLOG_IO_SCAN_MROL_DATA;
        {
            uint32_t rsz = lg->scan_mrol_hdr.rec_size;
            uint32_t chunk = (uint32_t)(sizeof(lg->meta_buf) / rsz) * rsz;
            if (chunk == 0u) { chunk = rsz; }
            io_dispatch(lg, lg->fs.read(lg->io_fd, lg->meta_buf, chunk, io_cb, lg));
        }
        return;

    case MLOG_IO_SCAN_MROL_DATA:
        if (rc > 0) {
            uint32_t rsz = lg->scan_mrol_hdr.rec_size;
            uint32_t avail = (uint32_t)lg->scan_mrol_carry + (uint32_t)rc;
            uint32_t pos = 0u;
            while (pos + rsz <= avail) {
                mrol_record_t mr;
                meter_log_unpack_mrol((const uint8_t *)lg->meta_buf + pos,
                                      lg->scan_mrol_hdr.n_channels,
                                      lg->scan_mrol_hdr.minmax_ch, &mr);
                if (lg->scan_mrol_recs == 0u) {
                    lg->scan_mrol_first_idx = mr.bucket_idx;
                }
                lg->scan_mrol_last_idx = mr.bucket_idx;
                lg->scan_mrol_recs++;
                lg->scan_mrol_samples += (uint32_t)mr.count;
                if (lg->scan_mrol_hdr.n_channels >= 2u) {
                    int64_t p_uw = ((int64_t)mr.mean[0] * (int64_t)mr.mean[1]) / 1000000LL;
                    lg->scan_mrol_energy_nwh += (p_uw * (int64_t)lg->scan_mrol_hdr.bucket_us) / 3600000LL;
                    lg->scan_mrol_charge_nah += ((int64_t)mr.mean[1] * (int64_t)lg->scan_mrol_hdr.bucket_us) / 3600000LL;
                }
                pos += rsz;
            }
            uint32_t rem = avail - pos;
            if (rem > 0u && pos > 0u) {
                for (uint32_t k = 0u; k < rem; k++) {
                    lg->meta_buf[k] = lg->meta_buf[pos + k];
                }
            }
            lg->scan_mrol_carry = (uint16_t)rem;
            uint32_t space = (uint32_t)sizeof(lg->meta_buf) - rem;
            uint32_t want = (space / rsz) * rsz;
            if (want == 0u) { want = space; }
            io_dispatch(lg, lg->fs.read(lg->io_fd, lg->meta_buf + rem, want, io_cb, lg));
            return;
        }
        /* EOF or read error: finalize hydrated duration, samples, and Wh total */
        if (lg->io_fd >= 0 && lg->fs.close) {
            lg->fs.close(lg->io_fd);
            lg->io_fd = -1;
        }
        if (lg->meta_scan_idx < lg->n_sessions) {
            meter_log_session_t *se = &lg->sessions[lg->meta_scan_idx];
            if (lg->scan_mrol_recs > 0u) {
                uint64_t bus = (uint64_t)lg->scan_mrol_hdr.bucket_us;
                se->t_start_us = lg->scan_mrol_hdr.t0_us + (uint64_t)lg->scan_mrol_first_idx * bus;
                se->t_end_us   = lg->scan_mrol_hdr.t0_us + (uint64_t)(lg->scan_mrol_last_idx + 1u) * bus;
                if (se->sample_count == 0u) {
                    se->sample_count = lg->scan_mrol_samples;
                }
                if (lg->scan_mrol_hdr.n_channels >= 2u) {
                    se->energy_nwh = lg->scan_mrol_energy_nwh;
                    se->charge_nah = lg->scan_mrol_charge_nah;
                    se->has_energy = 1u;
                }
            }
            se->meta_checked = 1u;
        }
        lg->io_state = MLOG_IO_IDLE;
        lg->meta_scan_idx++;
        return;

    default:
        lg->io_state = MLOG_IO_IDLE;
        return;
    }
}

static int mrol_tier_due(const meter_log_stream_t *st, const mrol_tier_t *t,
                         uint8_t ti, uint32_t now) {
    if (!t || !t->active || t->fill == 0u) { return 0; }
    if (t->fill >= mrol_flush_thresh(t)) { return 1; }
    if (t->force_flush || st->sd_closing || st->rec_state != MLOG_REC_RECORDING) { return 1; }
    if ((now - t->last_flush_ms) >= mrol_tier_flush_ms(ti)) { return 1; }
    return 0;
}

static void io_kick(meter_logger_t *lg) {
    if (lg->io_in_kick) { return; }
    lg->io_in_kick = 1u;
    /* Loop while sync FS completes operations inline, break as soon as async
     * (io_state != MLOG_IO_IDLE) or nothing left to do. */
    for (int iter = 0; iter < 64; iter++) {
        if (lg->io_state != MLOG_IO_IDLE) { break; }

        /* 1. Pending SD writes (mlog / mpd / rollups / meta) across streams take
         * priority over background session pruning so 1000 SPS live logging never drops. */
        int found_tx = -1;
        int tx_kind = 0; /* 0 = mlog, 1 = mpd, 2 = mrol, 3 = meta */
        uint8_t tx_tier = 0u;
        uint32_t now = lg_now_ms(lg);
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            meter_log_stream_t *st = &lg->streams[i];
            if (!st->in_use) { continue; }
            if (st->sd_tx_len == 0u && st->sd_fill > 0u &&
                (st->sd_fill >= st->sd_tx_cap || st->sd_closing ||
                 st->rec_state != MLOG_REC_RECORDING ||
                 (now - st->last_flush_ms) >= lg->cfg.flush_ms)) {
                stage_sd_flush(st);
            }
            if (st->pd_tx_len == 0u && st->pd_fill > 0u &&
                (st->pd_fill >= st->pd_tx_cap || st->sd_closing ||
                 st->rec_state != MLOG_REC_RECORDING ||
                 (now - st->pd_last_flush_ms) >= lg->cfg.flush_ms)) {
                stage_pd_flush(st);
            }
            if (st->sd_tx_len > 0u) { found_tx = (int)i; tx_kind = 0; break; }
            if (st->pd_tx_len > 0u) { found_tx = (int)i; tx_kind = 1; break; }
            if (st->mrol && lg->mrol_tx && lg->mrol_tx_len == 0u) {
                for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
                    mrol_tier_t *t = &st->mrol->tiers[ti];
                    if (mrol_tier_due(st, t, ti, now)) {
                        uint32_t n = ring_pop(t->buf, t->cap, &t->rd, &t->fill,
                                              lg->mrol_tx, lg->mrol_tx_cap);
                        if (n > 0u) {
                            lg->mrol_tx_len = n;
                            lg->mrol_tx_off = 0u;
                            found_tx = (int)i;
                            tx_kind = 2;
                            tx_tier = ti;
                            break;
                        }
                    }
                }
                if (found_tx >= 0) { break; }
            }
            if (st->meta_dirty && sd_hw_ready(lg)) {
                found_tx = (int)i;
                tx_kind = 3;
                break;
            }
            if (st->sd_closing && st->sd_fill == 0u && st->pd_fill == 0u &&
                !stream_mrol_has_pending_bytes(st) && !st->meta_dirty) {
                release_stream(lg, st);
            } else if (!st->sd_closing && st->pending_restart && !stream_has_pending_io(lg, st)) {
                start_fresh_session(lg, st);
            }
        }
        if (found_tx >= 0 && sd_hw_ready(lg)) {
            meter_log_stream_t *st = &lg->streams[found_tx];
            lg->io_slot = found_tx;
            lg->io_tier = tx_tier;
            if (!st->sd_dirs_ready && lg->fs.mkdir) {
                lg->io_state = MLOG_IO_MKDIR_ROOT;
                io_dispatch(lg, lg->fs.mkdir(lg->cfg.root_dir, io_cb, lg));
                continue;
            }
            st->sd_dirs_ready = 1u;
            if (tx_kind == 0) {
                lg->io_state = MLOG_IO_OPEN_MLOG;
                int mode = (st->sd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
                io_dispatch(lg, lg->fs.open(st->mlog_path, mode, io_cb, lg));
            } else if (tx_kind == 1) {
                lg->io_state = MLOG_IO_OPEN_MPD;
                int mode = (st->pd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
                io_dispatch(lg, lg->fs.open(st->mpd_path, mode, io_cb, lg));
            } else if (tx_kind == 2) {
                char mrol_path[128];
                meter_log_build_tier_path(lg, st->desc.serial, st->session_id,
                                          (uint8_t)(tx_tier + 1u), mrol_path, sizeof(mrol_path));
                lg->io_state = MLOG_IO_OPEN_MROL;
                int mode = (st->mrol->tiers[tx_tier].bytes_written == 0u)
                               ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
                io_dispatch(lg, lg->fs.open(mrol_path, mode, io_cb, lg));
            } else {
                char meta_path[128];
                build_meta_path(lg, st->desc.serial, st->session_id, meta_path, sizeof(meta_path));
                lg->meta_len = format_meta_json(st, lg->meta_buf, sizeof(lg->meta_buf));
                lg->meta_off = 0u;
                lg->io_state = MLOG_IO_OPEN_META;
                io_dispatch(lg, lg->fs.open(meta_path, METER_LOG_FS_WRITE, io_cb, lg));
            }
            continue;
        }

        /* 1b. Pending non-blocking async session rename (all 7 extensions) */
        if (lg->ren_pending && lg->fs.rename) {
            char src[128], dst[128];
            str_copy(src, sizeof(src), lg->ren_old_base);
            str_append(src, sizeof(src), k_del_exts[lg->ren_file_idx]);
            str_copy(dst, sizeof(dst), lg->ren_new_base);
            str_append(dst, sizeof(dst), k_del_exts[lg->ren_file_idx]);
            lg->io_state = MLOG_IO_REN_FILE;
            io_dispatch(lg, lg->fs.rename(src, dst, io_cb, lg));
            continue;
        }

        /* 2. Pending non-blocking async deletion queue (all 6 extensions per session) */
        if (!lg->del_pending && lg->del_q_cnt > 0u) {
            meter_log_del_req_t req = lg->del_q[lg->del_q_head];
            lg->del_q_head = (uint8_t)((lg->del_q_head + 1u) % METER_LOG_DEL_Q_CAP);
            lg->del_q_cnt--;
            char safe_ser[32];
            meter_log_sanitize_id(req.serial, safe_ser, sizeof(safe_ser));
            str_copy(lg->del_base_path, sizeof(lg->del_base_path), lg->cfg.root_dir);
            str_append(lg->del_base_path, sizeof(lg->del_base_path), "/");
            str_append(lg->del_base_path, sizeof(lg->del_base_path), safe_ser);
            str_append(lg->del_base_path, sizeof(lg->del_base_path), "/");
            str_append(lg->del_base_path, sizeof(lg->del_base_path), req.session_id);
            lg->del_file_idx = 0u;
            lg->del_cur_bytes = req.freed_bytes;
            lg->del_pending = 1u;
        }
        if (lg->del_pending && lg->fs.remove) {
            char p[128];
            str_copy(p, sizeof(p), lg->del_base_path);
            str_append(p, sizeof(p), k_del_exts[lg->del_file_idx]);
            lg->io_state = MLOG_IO_DEL_FILE;
            io_dispatch(lg, lg->fs.remove(p, io_cb, lg));
            continue;
        }

        /* 3. SD directory scan */
        if (lg->scan_requested && lg->sd_present && lg->fs.list) {
            lg->scan_requested = 0u;
            lg->scan_active = 1u;
            lg->scan_n_dirs = 0u;
            lg->scan_dir_idx = 0u;
            /* Preserve active in-memory sessions, clear stale SD-only ones */
            uint32_t keep = 0;
            for (uint32_t i = 0; i < lg->n_sessions; i++) {
                if (lg->sessions[i].active) {
                    if (keep != i) { lg->sessions[keep] = lg->sessions[i]; }
                    lg->sessions[keep].rollup_bytes = 0u;
                    keep++;
                }
            }
            lg->n_sessions = keep;
            lg->total_sd_bytes = 0u;
            lg->io_state = MLOG_IO_LIST_ROOT;
            int rc = lg->fs.list(lg->cfg.root_dir, list_root_cb, lg);
            if (rc != METER_LOG_EPENDING && lg->io_state == MLOG_IO_LIST_ROOT) {
                /* Root doesn't exist yet */
                lg->io_state = MLOG_IO_IDLE;
                lg->scan_active = 0u;
            }
            continue;
        }
        if (lg->scan_active && lg->scan_dir_idx < lg->scan_n_dirs && lg->fs.list) {
            char dir[96];
            str_copy(dir, sizeof(dir), lg->cfg.root_dir);
            str_append(dir, sizeof(dir), "/");
            str_append(dir, sizeof(dir), lg->scan_dirs[lg->scan_dir_idx]);
            lg->io_state = MLOG_IO_LIST_SER;
            int rc = lg->fs.list(dir, list_ser_cb, lg);
            if (rc != METER_LOG_EPENDING && lg->io_state == MLOG_IO_LIST_SER) {
                lg->io_state = MLOG_IO_IDLE;
                lg->scan_dir_idx++;
                if (lg->scan_dir_idx >= lg->scan_n_dirs) {
                    lg->scan_active = 0u;
                    lg->meta_scan_active = 1u;
                    lg->meta_scan_idx = 0u;
                }
            }
            continue;
        }

        /* 4. Non-blocking .meta sidecar & legacy MROL hydration pass after SD dir scan */
        if (lg->meta_scan_active && lg->sd_present && lg->fs.open && lg->fs.read) {
            while (lg->meta_scan_idx < lg->n_sessions) {
                meter_log_session_t *se = &lg->sessions[lg->meta_scan_idx];
                if (!se->active && !se->has_energy && !se->meta_checked) {
                    if (se->has_meta) {
                        char meta_path[128];
                        build_meta_path(lg, se->serial, se->session_id, meta_path, sizeof(meta_path));
                        lg->io_state = MLOG_IO_READ_META_OPEN;
                        io_dispatch(lg, lg->fs.open(meta_path, METER_LOG_FS_READ, io_cb, lg));
                        break;
                    }
                    /* Legacy session without .meta: hydrate length & Wh from an appropriately
                     * sized MROL tier (use .m1s for short captures so a 2s clip isn't rounded
                     * up to a 60s .m1m bucket, .m10s for medium, and .m1m for multi-hour logs). */
                    uint8_t tier = 0u;
                    if (se->mlog_bytes <= 100000u) {
                        if (se->tiers_mask & MLOG_TIER_BIT_1S)         { tier = MLOG_TIER_1S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_10S)   { tier = MLOG_TIER_10S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_1M)    { tier = MLOG_TIER_1M; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_100MS) { tier = MLOG_TIER_100MS; }
                    } else if (se->mlog_bytes <= 1000000u) {
                        if (se->tiers_mask & MLOG_TIER_BIT_10S)        { tier = MLOG_TIER_10S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_1M)    { tier = MLOG_TIER_1M; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_1S)    { tier = MLOG_TIER_1S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_100MS) { tier = MLOG_TIER_100MS; }
                    } else {
                        if (se->tiers_mask & MLOG_TIER_BIT_1M)         { tier = MLOG_TIER_1M; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_10S)   { tier = MLOG_TIER_10S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_1S)    { tier = MLOG_TIER_1S; }
                        else if (se->tiers_mask & MLOG_TIER_BIT_100MS) { tier = MLOG_TIER_100MS; }
                    }
                    if (tier != 0u) {
                        char mrol_path[128];
                        meter_log_build_tier_path(lg, se->serial, se->session_id, tier,
                                                  mrol_path, sizeof(mrol_path));
                        lg->io_state = MLOG_IO_SCAN_MROL_OPEN;
                        io_dispatch(lg, lg->fs.open(mrol_path, METER_LOG_FS_READ, io_cb, lg));
                        break;
                    }
                    se->meta_checked = 1u;
                }
                lg->meta_scan_idx++;
            }
            if (lg->meta_scan_idx >= lg->n_sessions) {
                lg->meta_scan_active = 0u;
            }
            if (lg->io_state != MLOG_IO_IDLE || lg->meta_scan_active) {
                continue;
            }
        }

        break;
    }
    lg->io_in_kick = 0u;
}

int meter_log_has_urgent_write(const meter_logger_t *lg) {
    if (!lg || !sd_hw_ready(lg)) { return 0; }
    if (lg->io_state == MLOG_IO_MKDIR_ROOT || lg->io_state == MLOG_IO_MKDIR_SER ||
        lg->io_state == MLOG_IO_OPEN_MLOG  || lg->io_state == MLOG_IO_WRITE_MLOG ||
        lg->io_state == MLOG_IO_OPEN_MPD   || lg->io_state == MLOG_IO_WRITE_MPD ||
        lg->io_state == MLOG_IO_OPEN_MROL  || lg->io_state == MLOG_IO_WRITE_MROL ||
        lg->io_state == MLOG_IO_OPEN_META  || lg->io_state == MLOG_IO_WRITE_META ||
        lg->io_state == MLOG_IO_REN_FILE) {
        return 1;
    }
    if (lg->mrol_tx_len > 0u || lg->ren_pending) { return 1; }
    uint32_t now = lg_now_ms(lg);
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        const meter_log_stream_t *st = &lg->streams[i];
        if (!st->in_use) { continue; }
        if (st->sd_tx_len > 0u || st->pd_tx_len > 0u || st->meta_dirty) { return 1; }
        if (st->sd_fill > 0u &&
            (st->sd_fill >= st->sd_tx_cap || st->sd_closing ||
             st->rec_state != MLOG_REC_RECORDING ||
             (now - st->last_flush_ms) >= lg->cfg.flush_ms)) {
            return 1;
        }
        if (st->pd_fill > 0u &&
            (st->pd_fill >= st->pd_tx_cap || st->sd_closing ||
             st->rec_state != MLOG_REC_RECORDING ||
             (now - st->pd_last_flush_ms) >= lg->cfg.flush_ms)) {
            return 1;
        }
        if (st->mrol) {
            for (uint8_t ti = 0; ti < MLOG_NUM_ROLLUPS; ti++) {
                if (mrol_tier_due(st, &st->mrol->tiers[ti], ti, now)) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

void meter_log_poll(meter_logger_t *lg) {
    if (!lg) { return; }
    uint32_t now = lg_now_ms(lg);
    if (now - lg->last_media_ms >= 2000u || lg->last_media_ms == 0u) {
        uint8_t prev = lg->sd_present;
        lg_refresh_media(lg);
        lg->last_media_ms = now ? now : 1u;
        if (!prev && lg->sd_present) {
            lg->sd_full = 0u;
            lg->scan_requested = 1u;
        }
        if (lg->sd_present && !lg->scan_active) {
            meter_log_enforce_quota(lg);
        }
    }
    io_kick(lg);
}

void meter_log_request_scan(meter_logger_t *lg) {
    if (!lg) { return; }
    lg_refresh_media(lg);
    if (lg->sd_present) {
        lg->scan_requested = 1u;
        io_kick(lg);
    }
}

static int enqueue_delete_session(meter_logger_t *lg, const char *serial,
                                  const char *session_id, int kick_now) {
    if (!lg || !serial || !session_id || !serial[0] || !session_id[0]) { return -1; }
    if (lg->del_q_cnt >= METER_LOG_DEL_Q_CAP) { return -10; /* busy */ }

    char safe_ser[32];
    meter_log_sanitize_id(serial, safe_ser, sizeof(safe_ser));

    /* Refuse to delete a currently active session */
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (lg->streams[i].in_use &&
            strcmp(lg->streams[i].session_id, session_id) == 0) {
            return -10;
        }
    }

    /* Deduplicate against already queued deletions */
    for (uint8_t i = 0; i < lg->del_q_cnt; i++) {
        uint8_t idx = (uint8_t)((lg->del_q_head + i) % METER_LOG_DEL_Q_CAP);
        if (strcmp(lg->del_q[idx].serial, safe_ser) == 0 &&
            strcmp(lg->del_q[idx].session_id, session_id) == 0) {
            return 0;
        }
    }

    /* Remove from cached session list */
    uint64_t freed = 0u;
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, safe_ser) == 0 &&
            strcmp(lg->sessions[i].session_id, session_id) == 0) {
            freed = (uint64_t)lg->sessions[i].mlog_bytes +
                    (uint64_t)lg->sessions[i].mpd_bytes +
                    (uint64_t)lg->sessions[i].rollup_bytes;
            if (lg->total_sd_bytes >= freed) { lg->total_sd_bytes -= freed; }
            else { lg->total_sd_bytes = 0u; }
            for (uint32_t j = i + 1u; j < lg->n_sessions; j++) {
                lg->sessions[j - 1u] = lg->sessions[j];
            }
            lg->n_sessions--;
            break;
        }
    }

    uint8_t tail = (uint8_t)((lg->del_q_head + lg->del_q_cnt) % METER_LOG_DEL_Q_CAP);
    str_copy(lg->del_q[tail].serial, sizeof(lg->del_q[tail].serial), safe_ser);
    str_copy(lg->del_q[tail].session_id, sizeof(lg->del_q[tail].session_id), session_id);
    lg->del_q[tail].freed_bytes = freed;
    lg->del_q_cnt++;
    lg->del_pending_bytes += freed;

    if (kick_now) {
        io_kick(lg);
    }
    return 0;
}

int meter_log_rename_session(meter_logger_t *lg, const char *serial,
                             const char *old_id, const char *new_id,
                             char *sanitized_out, size_t sanitized_cap) {
    if (!lg || !serial || !old_id || !new_id || !serial[0] || !old_id[0]) { return -1; }
    if (!lg->fs.rename) { return -16; }
    if (lg->ren_pending) { return -10; /* busy */ }

    /* Trim leading/trailing ASCII whitespace before sanitizing */
    while (*new_id == ' ' || *new_id == '\t' || *new_id == '\r' || *new_id == '\n') { new_id++; }
    char trimmed[32];
    str_copy(trimmed, sizeof(trimmed), new_id);
    size_t tlen = strlen(trimmed);
    while (tlen > 0u && (trimmed[tlen - 1u] == ' ' || trimmed[tlen - 1u] == '\t' ||
                         trimmed[tlen - 1u] == '\r' || trimmed[tlen - 1u] == '\n')) {
        trimmed[--tlen] = '\0';
    }
    if (tlen == 0u) { return -1; }

    char clean_new[32];
    meter_log_sanitize_id(trimmed, clean_new, sizeof(clean_new));
    if (!clean_new[0]) { return -1; }
    if (sanitized_out && sanitized_cap > 0u) {
        str_copy(sanitized_out, sanitized_cap, clean_new);
    }

    char safe_ser[32];
    meter_log_sanitize_id(serial, safe_ser, sizeof(safe_ser));

    /* Refuse to rename a currently recording/paused/flushing stream */
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        const meter_log_stream_t *st = &lg->streams[i];
        if (!st->in_use) { continue; }
        char st_ser[32];
        meter_log_sanitize_id(st->desc.serial, st_ser, sizeof(st_ser));
        if (strcmp(st_ser, safe_ser) == 0 && strcmp(st->session_id, old_id) == 0) {
            if (st->rec_state != MLOG_REC_STOPPED || stream_has_pending_io(lg, st) || st->sd_closing) {
                return -10;
            }
        }
    }

    if (strcmp(old_id, clean_new) == 0) {
        return 0;
    }

    /* Check target doesn't already exist in session table */
    int found_idx = -1;
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, safe_ser) != 0) { continue; }
        if (strcmp(lg->sessions[i].session_id, clean_new) == 0) { return -17; /* exists */ }
        if (strcmp(lg->sessions[i].session_id, old_id) == 0) { found_idx = (int)i; }
    }
    if (found_idx >= 0 && lg->sessions[found_idx].active) {
        return -10;
    }

    /* Update in-memory session record & any stopped stream pointing to old_id */
    if (found_idx >= 0) {
        str_copy(lg->sessions[found_idx].session_id, sizeof(lg->sessions[found_idx].session_id), clean_new);
        build_session_paths(lg, safe_ser, clean_new, NULL, 0,
                            lg->sessions[found_idx].path, sizeof(lg->sessions[found_idx].path), NULL, 0);
    }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        meter_log_stream_t *st = &lg->streams[i];
        if (!st->in_use || st->rec_state != MLOG_REC_STOPPED) { continue; }
        char st_ser[32];
        meter_log_sanitize_id(st->desc.serial, st_ser, sizeof(st_ser));
        if (strcmp(st_ser, safe_ser) == 0 && strcmp(st->session_id, old_id) == 0) {
            str_copy(st->session_id, sizeof(st->session_id), clean_new);
            build_session_paths(lg, st->desc.serial, clean_new,
                                st->dir_path, sizeof(st->dir_path),
                                st->mlog_path, sizeof(st->mlog_path),
                                st->mpd_path, sizeof(st->mpd_path));
        }
    }

    /* Queue async 7-extension rename on SD */
    str_copy(lg->ren_old_base, sizeof(lg->ren_old_base), lg->cfg.root_dir);
    str_append(lg->ren_old_base, sizeof(lg->ren_old_base), "/");
    str_append(lg->ren_old_base, sizeof(lg->ren_old_base), safe_ser);
    str_append(lg->ren_old_base, sizeof(lg->ren_old_base), "/");
    str_append(lg->ren_old_base, sizeof(lg->ren_old_base), old_id);

    str_copy(lg->ren_new_base, sizeof(lg->ren_new_base), lg->cfg.root_dir);
    str_append(lg->ren_new_base, sizeof(lg->ren_new_base), "/");
    str_append(lg->ren_new_base, sizeof(lg->ren_new_base), safe_ser);
    str_append(lg->ren_new_base, sizeof(lg->ren_new_base), "/");
    str_append(lg->ren_new_base, sizeof(lg->ren_new_base), clean_new);

    lg->ren_file_idx = 0u;
    lg->ren_pending = 1u;
    io_kick(lg);
    return 0;
}

int meter_log_delete_session(meter_logger_t *lg, const char *serial, const char *session_id) {
    return enqueue_delete_session(lg, serial, session_id, 1);
}

static int needs_space_prune(const meter_logger_t *lg) {
    if (!lg->sd_present) { return 0; }
    if (lg->cfg.quota_mb > 0u) {
        uint64_t limit = (uint64_t)lg->cfg.quota_mb * 1024ull * 1024ull;
        if (lg->total_sd_bytes > limit) { return 1; }
    }
    if (lg->cfg.min_free_pct > 0u && lg->sd_total_bytes > 0u) {
        uint64_t need = (lg->sd_total_bytes / 100ull) * (uint64_t)lg->cfg.min_free_pct;
        if (lg->sd_free_bytes + lg->del_pending_bytes < need) { return 1; }
    }
    return 0;
}

void meter_log_enforce_quota(meter_logger_t *lg) {
    if (!lg || !lg->sd_present) { return; }

    /* Cooperative bounded pruning: enqueue up to METER_LOG_DEL_Q_CAP oldest
     * inactive SD sessions per check so pruning never stalls live 1000 SPS USB polling. */
    int queued = 0;
    while (needs_space_prune(lg) && lg->del_q_cnt < METER_LOG_DEL_Q_CAP && queued < (int)METER_LOG_DEL_Q_CAP) {
        int oldest = -1;
        for (uint32_t i = 0; i < lg->n_sessions; i++) {
            if (lg->sessions[i].active || !lg->sessions[i].on_sd) { continue; }
            if (oldest < 0 || strcmp(lg->sessions[i].session_id, lg->sessions[oldest].session_id) < 0) {
                oldest = (int)i;
            }
        }
        if (oldest < 0) { break; }
        char ser[32], sid[32];
        str_copy(ser, sizeof(ser), lg->sessions[oldest].serial);
        str_copy(sid, sizeof(sid), lg->sessions[oldest].session_id);
        if (enqueue_delete_session(lg, ser, sid, 0) != 0) { break; }
        lg->quota_drops++;
        queued++;
    }

    if (queued > 0) {
        io_kick(lg);
    }

    /* Update sd_full hysteresis matching reference policy:
     * - stop writing below 0.5% free when nothing remains to prune
     * - clear sd_full once free exceeds min_free_pct + 2% headroom */
    if (lg->sd_total_bytes > 0u) {
        uint64_t need = (lg->sd_total_bytes / 100ull) * (uint64_t)lg->cfg.min_free_pct;
        uint64_t floor_05pct = lg->sd_total_bytes / 200ull;
        if (!needs_space_prune(lg)) {
            if (lg->sd_full && lg->sd_free_bytes >= need + lg->sd_total_bytes / 50ull) {
                lg->sd_full = 0u;
            }
        } else if (queued == 0 && !lg->del_pending && lg->del_q_cnt == 0u &&
                   lg->sd_free_bytes < floor_05pct) {
            lg->sd_full = 1u;
        }
    }
}

/* ---- Query helpers (RAM ring & synchronous .mlog / .mpd files) ----------- */
/* Packed wire record matches .mlog on-disk record & frontend protocol.js:
 *   [0..7]   uint64_t ts_us (LE)
 *   [8..11]  uint32_t seq   (LE)
 *   [12..]   int32_t  values[n_ch] (LE)  -> stride = 12 + 4 * n_ch bytes */
static void pack_query_point(meter_log_query_res_t *out, uint64_t ts_us,
                             uint32_t seq, const int32_t *vals, uint8_t n_ch) {
    if (out->n_points == 0u) {
        out->t0_us = ts_us;
    }
    uint8_t *p = out->raw + out->raw_len;
    wr_u64(p, ts_us);
    wr_u32(p + 8, seq);
    p += 12;
    for (uint8_t c = 0; c < n_ch; c++) {
        wr_u32(p, (uint32_t)vals[c]);
        p += 4;
    }
    out->raw_len = (uint16_t)(out->raw_len + 12u + 4u * (uint16_t)n_ch);
    out->n_points++;
}

int meter_log_query_ram(const meter_log_stream_t *st,
                        uint64_t t_start_us, uint64_t t_end_us,
                        uint32_t max_points, uint32_t cursor,
                        meter_log_query_res_t *out) {
    if (!st || !out) { return -1; }
    memset(out, 0, sizeof(*out));
    uint8_t n_ch = st->desc.n_channels;
    if (n_ch == 0u || n_ch > METER_MAX_CHANNELS) { n_ch = 2u; }
    out->n_channels = n_ch;

    if (!st->ram_ring || st->ram_count == 0u) {
        out->done = 1u;
        return 0;
    }

    uint32_t oldest = (st->ram_count < st->ram_cap) ? 0u : st->ram_head;
    uint32_t first_idx = st->ram_count, last_idx = 0u;
    uint32_t match_count = 0u;
    for (uint32_t i = 0; i < st->ram_count; i++) {
        const meter_sample_t *s = &st->ram_ring[(oldest + i) % st->ram_cap];
        if (t_start_us && s->ts_us < t_start_us) { continue; }
        if (t_end_us && s->ts_us > t_end_us) { break; }
        if (match_count == 0u) {
            first_idx = i;
            out->t_start_us = s->ts_us;
        }
        last_idx = i;
        out->t_end_us = s->ts_us;
        match_count++;
    }
    (void)last_idx;
    out->total_records = match_count;
    if (match_count == 0u) {
        out->done = 1u;
        return 0;
    }

    if (max_points == 0u) { max_points = 128u; }
    uint32_t stride = (match_count > max_points)
                          ? ((match_count + max_points - 1u) / max_points)
                          : 1u;
    out->stride_records = stride;

    uint32_t pt_bytes = 12u + 4u * (uint32_t)n_ch;
    uint32_t max_per_page = (uint32_t)(sizeof(out->raw) / pt_bytes);
    if (max_per_page > max_points) { max_per_page = max_points; }
    if (max_per_page == 0u) { max_per_page = 1u; }

    uint32_t pos = cursor;
    while (pos < match_count && out->n_points < max_per_page) {
        uint32_t end = pos + stride;
        if (end > match_count) { end = match_count; }
        uint32_t cnt = end - pos;
        int64_t sum[METER_MAX_CHANNELS];
        memset(sum, 0, sizeof(sum));
        uint64_t ts_mid = 0u;
        uint32_t seq_mid = 0u;
        for (uint32_t k = 0; k < cnt; k++) {
            const meter_sample_t *s = &st->ram_ring[(oldest + first_idx + pos + k) % st->ram_cap];
            if (k == cnt / 2u) { ts_mid = s->ts_us; seq_mid = s->seq; }
            for (uint8_t c = 0; c < n_ch; c++) { sum[c] += s->values[c]; }
        }
        int32_t avg[METER_MAX_CHANNELS];
        for (uint8_t c = 0; c < n_ch; c++) {
            avg[c] = (int32_t)(sum[c] / (int64_t)cnt);
        }
        pack_query_point(out, ts_mid, seq_mid, avg, n_ch);
        pos = end;
    }

    if (pos >= match_count) {
        out->done = 1u;
        out->cursor_next = 0u;
    } else {
        out->done = 0u;
        out->cursor_next = pos;
    }
    return 0;
}

static int read_exact_sync(const meter_log_fs_t *fs, int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        int r = fs->read(fd, p + got, n - got, NULL, NULL);
        if (r == METER_LOG_EPENDING) { return METER_LOG_EPENDING; }
        if (r <= 0) { return -1; }
        got += (size_t)r;
    }
    return (int)got;
}

static int read_rec_at_sync(const meter_log_fs_t *fs, int fd, const mlog_file_hdr_t *hdr,
                            uint32_t idx, meter_sample_t *out) {
    uint32_t off = (uint32_t)hdr->hdr_size + idx * (uint32_t)hdr->rec_size;
    int sr = fs->seek(fd, off, NULL, NULL);
    if (sr < 0) { return sr; }
    uint8_t raw[12u + 4u * METER_MAX_CHANNELS];
    int rr = read_exact_sync(fs, fd, raw, hdr->rec_size);
    if (rr < 0) { return rr; }
    meter_log_unpack_sample(raw, (uint8_t)hdr->n_channels, out);
    return 0;
}

int meter_log_query_file_sync(const meter_log_fs_t *fs, const char *mlog_path,
                              uint64_t t_start_us, uint64_t t_end_us,
                              uint32_t max_points, uint32_t cursor,
                              meter_log_query_res_t *out, mlog_file_hdr_t *hdr_out) {
    if (!fs || !fs->open || !fs->read || !fs->seek || !fs->size || !fs->close ||
        !mlog_path || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    int fd = fs->open(mlog_path, METER_LOG_FS_READ, NULL, NULL);
    if (fd < 0) { return fd; }

    int32_t fsz = fs->size(fd);
    if (fsz < (int32_t)sizeof(mlog_file_hdr_t)) {
        fs->close(fd);
        return -3;
    }

    mlog_file_hdr_t hdr;
    int r = read_exact_sync(fs, fd, &hdr, sizeof(hdr));
    if (r < 0 || hdr.magic != MLOG_MAGIC || hdr.version != MLOG_VERSION ||
        hdr.n_channels == 0u || hdr.n_channels > METER_MAX_CHANNELS ||
        hdr.rec_size != meter_log_record_size((uint8_t)hdr.n_channels)) {
        fs->close(fd);
        return r == METER_LOG_EPENDING ? METER_LOG_EPENDING : -3;
    }
    if (hdr_out) { *hdr_out = hdr; }
    out->n_channels = (uint8_t)hdr.n_channels;

    uint32_t total = ((uint32_t)fsz - (uint32_t)hdr.hdr_size) / (uint32_t)hdr.rec_size;
    if (total == 0u) {
        out->done = 1u;
        fs->close(fd);
        return 0;
    }

    /* Binary search O(log N) for idx_lo (first record with ts >= t_start_us) */
    uint32_t idx_lo = 0u;
    if (t_start_us > 0u) {
        uint32_t lo = 0u, hi = total;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            meter_sample_t s;
            if (read_rec_at_sync(fs, fd, &hdr, mid, &s) < 0) { fs->close(fd); return -12; }
            if (s.ts_us < t_start_us) { lo = mid + 1u; }
            else { hi = mid; }
        }
        idx_lo = lo;
    }

    /* Binary search O(log N) for idx_hi (one past last record with ts <= t_end_us) */
    uint32_t idx_hi = total;
    if (t_end_us > 0u) {
        uint32_t lo = idx_lo, hi = total;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            meter_sample_t s;
            if (read_rec_at_sync(fs, fd, &hdr, mid, &s) < 0) { fs->close(fd); return -12; }
            if (s.ts_us <= t_end_us) { lo = mid + 1u; }
            else { hi = mid; }
        }
        idx_hi = lo;
    }

    if (idx_lo >= idx_hi) {
        out->done = 1u;
        fs->close(fd);
        return 0;
    }

    uint32_t match_count = idx_hi - idx_lo;
    out->total_records = match_count;
    {
        meter_sample_t s0, s1;
        if (read_rec_at_sync(fs, fd, &hdr, idx_lo, &s0) == 0) { out->t_start_us = s0.ts_us; }
        if (read_rec_at_sync(fs, fd, &hdr, idx_hi - 1u, &s1) == 0) { out->t_end_us = s1.ts_us; }
    }

    if (max_points == 0u) { max_points = 128u; }
    uint32_t stride = (match_count > max_points)
                          ? ((match_count + max_points - 1u) / max_points)
                          : 1u;
    out->stride_records = stride;

    uint32_t pt_bytes = 12u + 4u * (uint32_t)hdr.n_channels;
    uint32_t max_per_page = (uint32_t)(sizeof(out->raw) / pt_bytes);
    if (max_per_page > max_points) { max_per_page = max_points; }
    if (max_per_page == 0u) { max_per_page = 1u; }

    /* Sequential buffered read from cursor */
    uint32_t pos = cursor;
    if (pos < match_count) {
        uint32_t start_off = (uint32_t)hdr.hdr_size + (idx_lo + pos) * (uint32_t)hdr.rec_size;
        if (fs->seek(fd, start_off, NULL, NULL) < 0) {
            fs->close(fd);
            return -12;
        }
    }

    uint8_t io_buf[512];
    uint32_t recs_per_io = (uint32_t)(sizeof(io_buf) / hdr.rec_size);
    if (recs_per_io == 0u) { recs_per_io = 1u; }
    uint32_t buf_idx = 0u, buf_cnt = 0u;

    while (pos < match_count && out->n_points < max_per_page) {
        uint32_t end = pos + stride;
        if (end > match_count) { end = match_count; }
        uint32_t cnt = end - pos;

        int64_t sum[METER_MAX_CHANNELS];
        memset(sum, 0, sizeof(sum));
        uint64_t ts_mid = 0u;
        uint32_t seq_mid = 0u;

        for (uint32_t k = 0; k < cnt; k++) {
            if (buf_idx >= buf_cnt) {
                uint32_t rem_recs = match_count - (pos + k);
                uint32_t want = rem_recs < recs_per_io ? rem_recs : recs_per_io;
                if (read_exact_sync(fs, fd, io_buf, (size_t)want * hdr.rec_size) < 0) {
                    fs->close(fd);
                    return -12;
                }
                buf_idx = 0u;
                buf_cnt = want;
            }
            meter_sample_t s;
            meter_log_unpack_sample(io_buf + (size_t)buf_idx * hdr.rec_size,
                                    (uint8_t)hdr.n_channels, &s);
            buf_idx++;
            if (k == cnt / 2u) { ts_mid = s.ts_us; seq_mid = s.seq; }
            for (uint8_t c = 0; c < hdr.n_channels; c++) { sum[c] += s.values[c]; }
        }

        int32_t avg[METER_MAX_CHANNELS];
        for (uint8_t c = 0; c < hdr.n_channels; c++) {
            avg[c] = (int32_t)(sum[c] / (int64_t)cnt);
        }
        pack_query_point(out, ts_mid, seq_mid, avg, (uint8_t)hdr.n_channels);
        pos = end;
    }

    fs->close(fd);
    if (pos >= match_count) {
        out->done = 1u;
        out->cursor_next = 0u;
    } else {
        out->done = 0u;
        out->cursor_next = pos;
    }
    return 0;
}

int meter_log_pd_query_ram(const meter_log_stream_t *st,
                           uint64_t t_start_us, uint64_t t_end_us,
                           uint32_t max_events, uint32_t cursor,
                           meter_pd_query_res_t *out) {
    if (!st || !out) { return -1; }
    memset(out, 0, sizeof(*out));
    if (!st->pd_ring || st->pd_count == 0u) {
        out->done = 1u;
        return 0;
    }
    if (max_events == 0u || max_events > 16u) { max_events = 16u; }

    uint32_t oldest = (st->pd_count < st->pd_cap) ? 0u : st->pd_head;
    uint32_t matched = 0u;
    for (uint32_t i = 0; i < st->pd_count; i++) {
        const meter_pd_event_t *ev = &st->pd_ring[(oldest + i) % st->pd_cap];
        if (t_start_us && ev->ts_us < t_start_us) { continue; }
        if (t_end_us && ev->ts_us > t_end_us) { break; }
        if (matched >= cursor && out->n_events < max_events) {
            out->events[out->n_events++] = *ev;
        }
        matched++;
    }
    out->total_events = matched;
    if (cursor + out->n_events >= matched) {
        out->done = 1u;
        out->cursor_next = 0u;
    } else {
        out->done = 0u;
        out->cursor_next = cursor + out->n_events;
    }
    return 0;
}

int meter_log_pd_query_file_sync(const meter_log_fs_t *fs, const char *mpd_path,
                                 uint64_t t_start_us, uint64_t t_end_us,
                                 uint32_t max_events, uint32_t cursor,
                                 meter_pd_query_res_t *out) {
    if (!fs || !fs->open || !fs->read || !fs->seek || !fs->size || !fs->close ||
        !mpd_path || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    int fd = fs->open(mpd_path, METER_LOG_FS_READ, NULL, NULL);
    if (fd < 0) { return fd; }

    int32_t fsz = fs->size(fd);
    if (fsz < (int32_t)sizeof(mpd_file_hdr_t)) {
        fs->close(fd);
        return -3;
    }
    mpd_file_hdr_t hdr;
    if (read_exact_sync(fs, fd, &hdr, sizeof(hdr)) < 0 ||
        hdr.magic != MPD_MAGIC || hdr.version != MPD_VERSION ||
        hdr.rec_size != sizeof(meter_pd_event_t)) {
        fs->close(fd);
        return -3;
    }
    if (max_events == 0u || max_events > 16u) { max_events = 16u; }

    uint32_t total = ((uint32_t)fsz - (uint32_t)hdr.hdr_size) / (uint32_t)hdr.rec_size;
    uint32_t matched = 0u;

    /* Fast path when no time filter: direct O(1) seek to cursor */
    if (t_start_us == 0u && t_end_us == 0u) {
        out->total_events = total;
        if (cursor < total) {
            uint32_t off = (uint32_t)hdr.hdr_size + cursor * (uint32_t)hdr.rec_size;
            if (fs->seek(fd, off, NULL, NULL) < 0) { fs->close(fd); return -12; }
            while (cursor + out->n_events < total && out->n_events < max_events) {
                meter_pd_event_t ev;
                if (read_exact_sync(fs, fd, &ev, sizeof(ev)) < 0) { break; }
                out->events[out->n_events++] = ev;
            }
        }
        fs->close(fd);
        if (cursor + out->n_events >= total) {
            out->done = 1u;
            out->cursor_next = 0u;
        } else {
            out->done = 0u;
            out->cursor_next = cursor + out->n_events;
        }
        return 0;
    }

    /* Filtered path */
    for (uint32_t i = 0; i < total; i++) {
        meter_pd_event_t ev;
        if (read_exact_sync(fs, fd, &ev, sizeof(ev)) < 0) { break; }
        if (t_start_us && ev.ts_us < t_start_us) { continue; }
        if (t_end_us && ev.ts_us > t_end_us) { break; }
        if (matched >= cursor && out->n_events < max_events) {
            out->events[out->n_events++] = ev;
        }
        matched++;
    }
    fs->close(fd);
    out->total_events = matched;
    if (cursor + out->n_events >= matched) {
        out->done = 1u;
        out->cursor_next = 0u;
    } else {
        out->done = 0u;
        out->cursor_next = cursor + out->n_events;
    }
    return 0;
}

/* ---- Multi-rate LOD Rollup RAM Tail & Synchronous File Reader ------------ */
int meter_log_mrol_stream_info(const meter_log_stream_t *st, uint8_t tier_id,
                               uint64_t *t0_us_out, uint32_t *disk_recs_out) {
    if (!st || !st->mrol || tier_id < MLOG_TIER_100MS || tier_id > MLOG_TIER_1M) {
        return 0;
    }
    uint8_t ti = (uint8_t)(tier_id - 1u);
    const mrol_tier_t *t = &st->mrol->tiers[ti];
    if (!t->active) { return 0; }

    uint32_t b_us = meter_log_tier_bucket_us(tier_id);
    uint64_t t0 = 0u;
    if (t->hdr_queued || t->has_open) {
        t0 = t->t0_us;
    } else if (st->total_samples > 0u && b_us > 0u) {
        t0 = st->first_ts_us - (st->first_ts_us % (uint64_t)b_us);
    } else {
        return 0;
    }
    if (t0_us_out) { *t0_us_out = t0; }
    if (disk_recs_out) {
        uint8_t mm = mrol_minmax_ch(st->desc.n_channels);
        size_t rsz = meter_log_mrol_rec_size(st->desc.n_channels, mm);
        if (t->bytes_written >= sizeof(mrol_file_hdr_t) && rsz > 0u) {
            *disk_recs_out = (uint32_t)((t->bytes_written - (uint32_t)sizeof(mrol_file_hdr_t)) / rsz);
        } else {
            *disk_recs_out = 0u;
        }
    }
    return 1;
}

typedef struct {
    uint32_t bidx;
    uint32_t cnt;
    int64_t  sum[METER_MAX_CHANNELS];
    int32_t  min[MROL_MINMAX_CH];
    int32_t  max[MROL_MINMAX_CH];
} mrol_open_acc_t;

uint32_t meter_log_mrol_ram_tail(const meter_log_stream_t *st, uint8_t tier_id,
                                 uint32_t min_bucket_idx, uint32_t max_bucket_idx,
                                 mrol_rec_cb_t cb, void *ctx) {
    if (!st || !st->mrol || !cb || tier_id < MLOG_TIER_100MS || tier_id > MLOG_TIER_1M) {
        return 0u;
    }
    uint8_t ti = (uint8_t)(tier_id - 1u);
    const mrol_tier_t *t = &st->mrol->tiers[ti];
    if (!t->active) { return 0u; }

    uint64_t t0_us = 0u;
    if (!meter_log_mrol_stream_info(st, tier_id, &t0_us, NULL)) { return 0u; }

    uint8_t n_ch = st->desc.n_channels;
    uint8_t mm = mrol_minmax_ch(n_ch);
    size_t rec_sz = meter_log_mrol_rec_size(n_ch, mm);
    uint32_t b_us = meter_log_tier_bucket_us(tier_id);
    uint32_t emitted = 0u;
    uint32_t last_bidx = 0u;
    int have_last = 0;

    /* 1. Walk completed records sitting in this tier's circular RAM staging ring */
    if (t->buf && t->cap > 0u && t->fill > 0u) {
        uint32_t skip = (t->bytes_written == 0u && t->hdr_queued &&
                         t->fill >= (uint32_t)sizeof(mrol_file_hdr_t))
                            ? (uint32_t)sizeof(mrol_file_hdr_t)
                            : 0u;
        uint8_t raw[8u + 4u * METER_MAX_CHANNELS + 8u * MROL_MINMAX_CH];
        for (uint32_t off = skip; off + (uint32_t)rec_sz <= t->fill; off += (uint32_t)rec_sz) {
            uint32_t pos = (t->rd + off) % t->cap;
            uint32_t first = t->cap - pos;
            if (first >= (uint32_t)rec_sz) {
                memcpy(raw, t->buf + pos, rec_sz);
            } else {
                memcpy(raw, t->buf + pos, first);
                memcpy(raw + first, t->buf, rec_sz - first);
            }
            mrol_record_t r;
            meter_log_unpack_mrol(raw, n_ch, mm, &r);
            if (r.bucket_idx < min_bucket_idx) { continue; }
            if (max_bucket_idx != 0xFFFFFFFFu && r.bucket_idx > max_bucket_idx) {
                return emitted;
            }
            cb(ctx, &r);
            emitted++;
            last_bidx = r.bucket_idx;
            have_last = 1;
        }
    }

    /* 2. Synthesize live open bucket(s) from this tier + any finer active tiers' open accumulators */
    mrol_open_acc_t acc[MLOG_NUM_ROLLUPS];
    uint8_t n_acc = 0u;
    for (int tj = (int)ti; tj >= 0; tj--) {
        const mrol_tier_t *src = &st->mrol->tiers[tj];
        if (!src->active || !src->has_open || src->count == 0u) { continue; }
        uint32_t bidx;
        if (tj == (int)ti) {
            bidx = src->bucket_idx;
        } else {
            uint32_t src_bus = meter_log_tier_bucket_us((uint8_t)(tj + 1));
            uint64_t src_ts = src->t0_us + (uint64_t)src->bucket_idx * (uint64_t)src_bus;
            if (src_ts < t0_us) { continue; }
            uint64_t b64 = (src_ts - t0_us) / (uint64_t)b_us;
            bidx = (b64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)b64;
        }
        int found = -1;
        for (uint8_t k = 0; k < n_acc; k++) {
            if (acc[k].bidx == bidx) { found = (int)k; break; }
        }
        if (found < 0 && n_acc < MLOG_NUM_ROLLUPS) {
            found = (int)n_acc++;
            memset(&acc[found], 0, sizeof(acc[found]));
            acc[found].bidx = bidx;
            acc[found].cnt = src->count;
            for (uint8_t c = 0; c < n_ch; c++) { acc[found].sum[c] = src->sum[c]; }
            for (uint8_t c = 0; c < mm; c++) {
                acc[found].min[c] = src->min[c];
                acc[found].max[c] = src->max[c];
            }
        } else if (found >= 0) {
            acc[found].cnt += src->count;
            for (uint8_t c = 0; c < n_ch; c++) { acc[found].sum[c] += src->sum[c]; }
            for (uint8_t c = 0; c < mm; c++) {
                if (src->min[c] < acc[found].min[c]) { acc[found].min[c] = src->min[c]; }
                if (src->max[c] > acc[found].max[c]) { acc[found].max[c] = src->max[c]; }
            }
        }
    }

    /* Insertion sort <= 4 entries by ascending bucket_idx */
    for (uint8_t i = 1u; i < n_acc; i++) {
        mrol_open_acc_t key = acc[i];
        int j = (int)i - 1;
        while (j >= 0 && acc[j].bidx > key.bidx) {
            acc[j + 1] = acc[j];
            j--;
        }
        acc[j + 1] = key;
    }

    for (uint8_t k = 0; k < n_acc; k++) {
        if (acc[k].bidx < min_bucket_idx) { continue; }
        if (have_last && acc[k].bidx <= last_bidx) { continue; }
        if (max_bucket_idx != 0xFFFFFFFFu && acc[k].bidx > max_bucket_idx) { break; }
        mrol_record_t r;
        memset(&r, 0, sizeof(r));
        r.bucket_idx = acc[k].bidx;
        r.count = (acc[k].cnt > 65535u) ? 65535u : (uint16_t)acc[k].cnt;
        for (uint8_t c = 0; c < n_ch; c++) {
            r.mean[c] = (int32_t)(acc[k].sum[c] / (int64_t)acc[k].cnt);
        }
        for (uint8_t c = 0; c < mm; c++) {
            r.min[c] = acc[k].min[c];
            r.max[c] = acc[k].max[c];
        }
        cb(ctx, &r);
        emitted++;
        last_bidx = r.bucket_idx;
        have_last = 1;
    }
    return emitted;
}

int meter_log_mrol_read_file_sync(const meter_log_fs_t *fs, const char *mrol_path,
                                  uint32_t start_bucket_idx, uint32_t end_bucket_idx,
                                  mrol_file_hdr_t *hdr_out,
                                  mrol_rec_cb_t cb, void *ctx) {
    if (!fs || !fs->open || !fs->read || !fs->seek || !fs->size || !fs->close || !mrol_path) {
        return -1;
    }
    int fd = fs->open(mrol_path, METER_LOG_FS_READ, NULL, NULL);
    if (fd < 0) { return fd; }
    int32_t fsz = fs->size(fd);
    if (fsz < (int32_t)sizeof(mrol_file_hdr_t)) {
        fs->close(fd);
        return -3;
    }
    mrol_file_hdr_t hdr;
    int r = read_exact_sync(fs, fd, &hdr, sizeof(hdr));
    if (r < 0 || hdr.magic != MROL_MAGIC || hdr.version != MROL_VERSION ||
        hdr.hdr_size != sizeof(mrol_file_hdr_t) ||
        hdr.n_channels == 0u || hdr.n_channels > METER_MAX_CHANNELS ||
        hdr.minmax_ch > MROL_MINMAX_CH || hdr.bucket_us == 0u ||
        hdr.rec_size != meter_log_mrol_rec_size(hdr.n_channels, hdr.minmax_ch)) {
        fs->close(fd);
        return r == METER_LOG_EPENDING ? METER_LOG_EPENDING : -3;
    }
    if (hdr_out) { *hdr_out = hdr; }

    uint32_t total = ((uint32_t)fsz - (uint32_t)hdr.hdr_size) / (uint32_t)hdr.rec_size;
    if (total == 0u || !cb) {
        fs->close(fd);
        return 0;
    }

    /* O(1) direct probe at est = min(start_bucket_idx, total - 1), with bounded
     * binary search fallback only if pause gaps shifted bucket indices. */
    uint32_t start_pos = 0u;
    uint8_t raw[8u + 4u * METER_MAX_CHANNELS + 8u * MROL_MINMAX_CH];
    if (start_bucket_idx > 0u) {
        uint32_t est = (start_bucket_idx < total) ? start_bucket_idx : (total - 1u);
        if (fs->seek(fd, (uint32_t)hdr.hdr_size + est * (uint32_t)hdr.rec_size, NULL, NULL) < 0 ||
            read_exact_sync(fs, fd, raw, hdr.rec_size) < 0) {
            fs->close(fd);
            return -12;
        }
        mrol_record_t pr;
        meter_log_unpack_mrol(raw, hdr.n_channels, hdr.minmax_ch, &pr);
        if (pr.bucket_idx == start_bucket_idx) {
            start_pos = est;
        } else if (pr.bucket_idx < start_bucket_idx) {
            if (est + 1u >= total) {
                fs->close(fd);
                return 0;
            }
            uint32_t lo = est + 1u, hi = total;
            while (lo < hi) {
                uint32_t mid = lo + ((hi - lo) >> 1);
                if (fs->seek(fd, (uint32_t)hdr.hdr_size + mid * (uint32_t)hdr.rec_size, NULL, NULL) < 0 ||
                    read_exact_sync(fs, fd, raw, hdr.rec_size) < 0) {
                    fs->close(fd);
                    return -12;
                }
                meter_log_unpack_mrol(raw, hdr.n_channels, hdr.minmax_ch, &pr);
                if (pr.bucket_idx < start_bucket_idx) { lo = mid + 1u; }
                else { hi = mid; }
            }
            start_pos = lo;
        } else {
            /* Pause gap shifted index: binary search [0, est] */
            uint32_t lo = 0u, hi = est;
            while (lo < hi) {
                uint32_t mid = lo + ((hi - lo) >> 1);
                if (fs->seek(fd, (uint32_t)hdr.hdr_size + mid * (uint32_t)hdr.rec_size, NULL, NULL) < 0 ||
                    read_exact_sync(fs, fd, raw, hdr.rec_size) < 0) {
                    fs->close(fd);
                    return -12;
                }
                meter_log_unpack_mrol(raw, hdr.n_channels, hdr.minmax_ch, &pr);
                if (pr.bucket_idx < start_bucket_idx) { lo = mid + 1u; }
                else { hi = mid; }
            }
            start_pos = lo;
        }
    }

    if (start_pos >= total) {
        fs->close(fd);
        return 0;
    }
    if (fs->seek(fd, (uint32_t)hdr.hdr_size + start_pos * (uint32_t)hdr.rec_size, NULL, NULL) < 0) {
        fs->close(fd);
        return -12;
    }

    uint8_t io_buf[512];
    uint32_t recs_per_io = (uint32_t)(sizeof(io_buf) / hdr.rec_size);
    if (recs_per_io == 0u) { recs_per_io = 1u; }
    uint32_t pos = start_pos;
    int emitted = 0;
    while (pos < total) {
        uint32_t rem = total - pos;
        uint32_t want = rem < recs_per_io ? rem : recs_per_io;
        if (read_exact_sync(fs, fd, io_buf, (size_t)want * hdr.rec_size) < 0) {
            fs->close(fd);
            return -12;
        }
        for (uint32_t i = 0; i < want; i++) {
            mrol_record_t rec;
            meter_log_unpack_mrol(io_buf + (size_t)i * hdr.rec_size,
                                  hdr.n_channels, hdr.minmax_ch, &rec);
            pos++;
            if (rec.bucket_idx < start_bucket_idx) { continue; }
            if (end_bucket_idx != 0xFFFFFFFFu && rec.bucket_idx > end_bucket_idx) {
                fs->close(fd);
                return emitted;
            }
            cb(ctx, &rec);
            emitted++;
        }
    }
    fs->close(fd);
    return emitted;
}
