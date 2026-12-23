#include "meter_log.h"

#include <string.h>

/* ---- Little-endian & string helpers (freestanding, no libc stdio) -------- */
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

    /* Check if adding this sample requires flushing the current batch first */
    if (b->pts > 0u) {
        uint8_t cur_fmt = (b->fmt == 2u) ? 2u : 1u;
        uint16_t cur_sz = meter_live_batch_stride(cur_fmt, n_ch);
        int need_flush = (b->n_ch != n_ch) || (b->len + cur_sz > METER_LIVE_RAW_CAP);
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
    if (b->len + pt_sz > METER_LIVE_RAW_CAP) {
        return; /* Impossible for n_ch <= 8, defensive guard */
    }

    uint8_t *p = b->raw + b->len;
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
static meter_log_session_t *session_upsert(meter_logger_t *lg, const char *serial,
                                           const char *session_id) {
    for (uint32_t i = 0; i < lg->n_sessions; i++) {
        if (strcmp(lg->sessions[i].serial, serial) == 0 &&
            strcmp(lg->sessions[i].session_id, session_id) == 0) {
            return &lg->sessions[i];
        }
    }
    if (lg->n_sessions >= METER_LOG_MAX_SESSIONS) {
        return NULL;
    }
    meter_log_session_t *s = &lg->sessions[lg->n_sessions++];
    memset(s, 0, sizeof(*s));
    str_copy(s->serial, sizeof(s->serial), serial);
    str_copy(s->session_id, sizeof(s->session_id), session_id);
    return s;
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

static void free_stream_buffers(meter_logger_t *lg, meter_log_stream_t *st) {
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
static void make_session_id(meter_logger_t *lg, char out[32]) {
    lg->session_seq++;
    int64_t ux = lg_unix_s(lg);
    char num[24];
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
        u64_to_dec(lg_now_ms(lg), num, sizeof(num));
        str_append(out, 32, num);
        str_append(out, 32, "_");
        u64_to_dec(lg->session_seq, num, sizeof(num));
        str_append(out, 32, num);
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
    make_session_id(lg, slot->session_id);
    build_session_paths(lg, slot->desc.serial, slot->session_id,
                        slot->dir_path, sizeof(slot->dir_path),
                        slot->mlog_path, sizeof(slot->mlog_path),
                        slot->mpd_path, sizeof(slot->mpd_path));
    slot->last_flush_ms = lg_now_ms(lg);
    slot->pd_last_flush_ms = slot->last_flush_ms;

    if (slot->rec_state == MLOG_REC_RECORDING && sd_hw_ready(lg)) {
        alloc_sd_pair(lg, slot);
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
        meter_log_session_t *se = session_upsert(lg, safe_ser, slot->session_id);
        if (se) {
            str_copy(se->model, sizeof(se->model), slot->desc.model);
            str_copy(se->path, sizeof(se->path), slot->mlog_path);
            se->active = 1u;
            se->on_sd = (slot->sd_buf != NULL) ? 1u : 0u;
            se->n_channels = slot->desc.n_channels;
        }
    }
    return slot;
}

void meter_log_stream_close(meter_logger_t *lg, uint32_t dev_id) {
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return; }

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
            break;
        }
    }

    /* If we have buffered SD bytes pending, mark closing so poll() flushes & frees */
    if (sd_hw_ready(lg) &&
        ((st->sd_buf && st->sd_fill > 0u) || st->sd_tx_len > 0u ||
         (st->pd_buf && st->pd_fill > 0u) || st->pd_tx_len > 0u)) {
        st->sd_closing = 1u;
        st->sd_dirty = st->sd_fill > 0u ? 1u : st->sd_dirty;
        st->pd_dirty = st->pd_fill > 0u ? 1u : st->pd_dirty;
        meter_log_poll(lg);
        /* If synchronous FS drained everything immediately, release now */
        if (st->sd_fill == 0u && st->sd_tx_len == 0u &&
            st->pd_fill == 0u && st->pd_tx_len == 0u &&
            lg->io_slot != (int)(st - lg->streams)) {
            free_stream_buffers(lg, st);
            memset(st, 0, sizeof(*st));
        }
        return;
    }

    free_stream_buffers(lg, st);
    memset(st, 0, sizeof(*st));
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
            if (st->sd_buf) {
                char safe_ser[32];
                meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
                for (uint32_t k = 0; k < lg->n_sessions; k++) {
                    if (strcmp(lg->sessions[k].serial, safe_ser) == 0 &&
                        strcmp(lg->sessions[k].session_id, st->session_id) == 0) {
                        lg->sessions[k].on_sd = 1u;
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

    st->total_pd++;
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

int meter_log_rec_control(meter_logger_t *lg, uint32_t dev_id, uint8_t action) {
    if (!lg || dev_id == 0u) { return -1; }
    meter_log_stream_t *st = meter_log_stream_find(lg, dev_id);
    if (!st) { return -2; }

    char safe_ser[32];
    meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));

    if (action == MLOG_ACT_PAUSE) {
        if (st->rec_state == MLOG_REC_RECORDING) {
            st->rec_state = MLOG_REC_PAUSED;
            if (st->sd_fill > 0u && st->sd_tx_len == 0u) { stage_sd_flush(st); }
            if (st->pd_fill > 0u && st->pd_tx_len == 0u) { stage_pd_flush(st); }
        }
        return 0;
    }

    if (action == MLOG_ACT_RESUME) {
        if (st->rec_state == MLOG_REC_PAUSED) {
            st->rec_state = MLOG_REC_RECORDING;
            return 0;
        }
        if (st->rec_state == MLOG_REC_RECORDING) { return 0; }
        /* If stopped, fall through to start a fresh session */
        action = MLOG_ACT_START;
    }

    if (action == MLOG_ACT_STOP) {
        if (st->rec_state != MLOG_REC_STOPPED) {
            st->rec_state = MLOG_REC_STOPPED;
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
                    break;
                }
            }
        }
        return 0;
    }

    if (action == MLOG_ACT_START) {
        if (st->rec_state == MLOG_REC_RECORDING) { return 0; }
        if (st->rec_state == MLOG_REC_PAUSED) {
            st->rec_state = MLOG_REC_RECORDING;
            return 0;
        }
        /* Starting fresh session from STOPPED: wait if previous session flush is still in flight */
        int slot_idx = (int)(st - lg->streams);
        if (st->sd_tx_len > 0u || st->pd_tx_len > 0u || lg->io_slot == slot_idx) {
            return -10; /* busy flushing previous session */
        }
        lg_refresh_media(lg);
        make_session_id(lg, st->session_id);
        build_session_paths(lg, st->desc.serial, st->session_id,
                            st->dir_path, sizeof(st->dir_path),
                            st->mlog_path, sizeof(st->mlog_path),
                            st->mpd_path, sizeof(st->mpd_path));
        st->total_samples = 0u;
        st->first_ts_us = 0u;
        st->last_ts_us = 0u;
        st->total_pd = 0u;
        st->sd_rd = 0u;
        st->sd_fill = 0u;
        st->sd_tx_len = 0u;
        st->sd_tx_off = 0u;
        st->sd_bytes_written = 0u;
        st->sd_hdr_queued = 0u;
        st->sd_dirty = 0u;
        st->pd_rd = 0u;
        st->pd_fill = 0u;
        st->pd_tx_len = 0u;
        st->pd_tx_off = 0u;
        st->pd_bytes_written = 0u;
        st->pd_hdr_queued = 0u;
        st->pd_dirty = 0u;
        st->last_flush_ms = lg_now_ms(lg);
        st->pd_last_flush_ms = st->last_flush_ms;

        if (sd_hw_ready(lg)) {
            if (!st->sd_buf) { alloc_sd_pair(lg, st); }
            if ((st->desc.caps & METER_CAP_PD) && !st->pd_buf) {
                alloc_pd_pair(lg, st);
            }
        }
        st->rec_state = MLOG_REC_RECORDING;
        meter_log_session_t *se = session_upsert(lg, safe_ser, st->session_id);
        if (se) {
            str_copy(se->model, sizeof(se->model), st->desc.model);
            str_copy(se->path, sizeof(se->path), st->mlog_path);
            se->active = 1u;
            se->on_sd = (st->sd_buf != NULL) ? 1u : 0u;
            se->n_channels = st->desc.n_channels;
            se->mlog_bytes = 0u;
            se->mpd_bytes = 0u;
            se->sample_count = 0u;
            se->pd_count = 0u;
            se->t_start_us = 0u;
            se->t_end_us = 0u;
        }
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

static void list_root_cb(void *arg, const meter_fs_entry_t *e) {
    meter_logger_t *lg = (meter_logger_t *)arg;
    if (!e) {
        lg->io_state = MLOG_IO_IDLE;
        lg->scan_dir_idx = 0u;
        if (lg->scan_n_dirs == 0u) {
            lg->scan_active = 0u;
        }
        return;
    }
    if (e->is_dir && e->name[0] != '.' && lg->scan_n_dirs < 16u) {
        str_copy(lg->scan_dirs[lg->scan_n_dirs++], 32u, e->name);
    }
}

static void list_ser_cb(void *arg, const meter_fs_entry_t *e) {
    meter_logger_t *lg = (meter_logger_t *)arg;
    if (!e) {
        lg->io_state = MLOG_IO_IDLE;
        lg->scan_dir_idx++;
        if (lg->scan_dir_idx >= lg->scan_n_dirs) {
            lg->scan_active = 0u;
            meter_log_enforce_quota(lg);
        }
        return;
    }
    if (e->is_dir || lg->scan_dir_idx >= lg->scan_n_dirs) { return; }
    const char *ser = lg->scan_dirs[lg->scan_dir_idx];
    if (ends_with(e->name, ".mlog")) {
        char sid[32];
        size_t nl = strlen(e->name) - 5u;
        if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
        memcpy(sid, e->name, nl);
        sid[nl] = '\0';
        meter_log_session_t *se = session_upsert(lg, ser, sid);
        if (se) {
            se->mlog_bytes = e->size;
            se->on_sd = 1u;
            build_session_paths(lg, ser, sid, NULL, 0, se->path, sizeof(se->path), NULL, 0);
        }
        lg->total_sd_bytes += e->size;
    } else if (ends_with(e->name, ".mpd")) {
        char sid[32];
        size_t nl = strlen(e->name) - 4u;
        if (nl >= sizeof(sid)) { nl = sizeof(sid) - 1u; }
        memcpy(sid, e->name, nl);
        sid[nl] = '\0';
        meter_log_session_t *se = session_upsert(lg, ser, sid);
        if (se) {
            se->mpd_bytes = e->size;
            se->has_pd = 1u;
        }
        lg->total_sd_bytes += e->size;
    }
}

static void io_finish_slot(meter_logger_t *lg, meter_log_stream_t *st, int failed) {
    if (lg->io_fd >= 0 && lg->fs.close) {
        lg->fs.close(lg->io_fd);
        lg->io_fd = -1;
    }
    if (failed) {
        lg->write_errors++;
        if (st) {
            if (st->sd_bytes_written == 0u) { st->sd_hdr_queued = 0u; }
            if (st->pd_bytes_written == 0u) { st->pd_hdr_queued = 0u; }
            st->sd_tx_len = 0u;
            st->sd_tx_off = 0u;
            st->pd_tx_len = 0u;
            st->pd_tx_off = 0u;
        }
    }
    if (st && st->sd_closing && st->sd_fill == 0u && st->sd_tx_len == 0u &&
        st->pd_fill == 0u && st->pd_tx_len == 0u) {
        free_stream_buffers(lg, st);
        memset(st, 0, sizeof(*st));
    }
    lg->io_state = MLOG_IO_IDLE;
    lg->io_slot = -1;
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
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_MLOG:
        if (rc < 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->io_fd = rc;
        lg->io_state = MLOG_IO_WRITE_MLOG;
        {
            uint32_t rem = st->sd_tx_len - st->sd_tx_off;
            uint32_t chunk = rem > 512u ? 512u : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->sd_tx + st->sd_tx_off,
                                         chunk, io_cb, lg));
        }
        return;

    case MLOG_IO_WRITE_MLOG:
        if (rc <= 0 || !st) { io_finish_slot(lg, st, 1); return; }
        st->sd_tx_off += (uint32_t)rc;
        st->sd_bytes_written += (uint32_t)rc;
        lg->total_sd_bytes += (uint32_t)rc;
        if (st->sd_tx_off < st->sd_tx_len) {
            uint32_t rem = st->sd_tx_len - st->sd_tx_off;
            uint32_t chunk = rem > 512u ? 512u : rem;
            io_dispatch(lg, lg->fs.write(lg->io_fd, st->sd_tx + st->sd_tx_off,
                                         chunk, io_cb, lg));
            return;
        }
        /* Update cached session size */
        {
            char safe_ser[32];
            meter_log_sanitize_id(st->desc.serial, safe_ser, sizeof(safe_ser));
            meter_log_session_t *se = session_upsert(lg, safe_ser, st->session_id);
            if (se) {
                se->mlog_bytes = st->sd_bytes_written;
                se->sample_count = (uint32_t)st->total_samples;
                se->t_start_us = st->first_ts_us;
                se->t_end_us = st->last_ts_us;
                se->on_sd = 1u;
            }
        }
        st->sd_tx_len = 0u;
        st->sd_tx_off = 0u;
        st->last_flush_ms = lg_now_ms(lg);
        io_finish_slot(lg, st, 0);
        return;

    case MLOG_IO_OPEN_MPD:
        if (rc < 0 || !st) { io_finish_slot(lg, st, 1); return; }
        lg->io_fd = rc;
        lg->io_state = MLOG_IO_WRITE_MPD;
        {
            uint32_t rem = st->pd_tx_len - st->pd_tx_off;
            uint32_t chunk = rem > 512u ? 512u : rem;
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
            uint32_t chunk = rem > 512u ? 512u : rem;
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

    case MLOG_IO_DEL_MLOG:
        if (lg->del_mpd_path[0] && lg->fs.remove) {
            lg->io_state = MLOG_IO_DEL_MPD;
            io_dispatch(lg, lg->fs.remove(lg->del_mpd_path, io_cb, lg));
            return;
        }
        if (lg->del_pending_bytes >= lg->del_cur_bytes) {
            lg->del_pending_bytes -= lg->del_cur_bytes;
        } else {
            lg->del_pending_bytes = 0u;
        }
        lg->del_cur_bytes = 0u;
        lg->del_pending = 0u;
        lg->del_mlog_path[0] = '\0';
        lg->del_mpd_path[0] = '\0';
        lg->io_state = MLOG_IO_IDLE;
        return;

    case MLOG_IO_DEL_MPD:
        if (lg->del_pending_bytes >= lg->del_cur_bytes) {
            lg->del_pending_bytes -= lg->del_cur_bytes;
        } else {
            lg->del_pending_bytes = 0u;
        }
        lg->del_cur_bytes = 0u;
        lg->del_pending = 0u;
        lg->del_mlog_path[0] = '\0';
        lg->del_mpd_path[0] = '\0';
        lg->io_state = MLOG_IO_IDLE;
        return;

    default:
        lg->io_state = MLOG_IO_IDLE;
        return;
    }
}

static void io_kick(meter_logger_t *lg) {
    /* Loop while sync FS completes operations inline, break as soon as async
     * (io_state != MLOG_IO_IDLE) or nothing left to do. */
    for (int iter = 0; iter < 32; iter++) {
        if (lg->io_state != MLOG_IO_IDLE) { return; }

        /* 1. Pending SD writes (mlog or mpd) across streams take priority over
         * background session pruning so 1000 SPS live logging is never starved. */
        int found_tx = -1;
        int is_pd = 0;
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
            if (st->sd_tx_len > 0u) { found_tx = (int)i; is_pd = 0; break; }
            if (st->pd_tx_len > 0u) { found_tx = (int)i; is_pd = 1; break; }
            if (st->sd_closing && st->sd_fill == 0u && st->pd_fill == 0u) {
                free_stream_buffers(lg, st);
                memset(st, 0, sizeof(*st));
            }
        }
        if (found_tx >= 0 && sd_hw_ready(lg)) {
            meter_log_stream_t *st = &lg->streams[found_tx];
            lg->io_slot = found_tx;
            if (!st->sd_dirs_ready && lg->fs.mkdir) {
                lg->io_state = MLOG_IO_MKDIR_ROOT;
                io_dispatch(lg, lg->fs.mkdir(lg->cfg.root_dir, io_cb, lg));
                continue;
            }
            st->sd_dirs_ready = 1u;
            if (!is_pd) {
                lg->io_state = MLOG_IO_OPEN_MLOG;
                int mode = (st->sd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
                io_dispatch(lg, lg->fs.open(st->mlog_path, mode, io_cb, lg));
            } else {
                lg->io_state = MLOG_IO_OPEN_MPD;
                int mode = (st->pd_bytes_written == 0u) ? METER_LOG_FS_WRITE : METER_LOG_FS_APPEND;
                io_dispatch(lg, lg->fs.open(st->mpd_path, mode, io_cb, lg));
            }
            continue;
        }

        /* 2. Pending non-blocking async deletion queue (one file remove at a time) */
        if (!lg->del_pending && lg->del_q_cnt > 0u) {
            meter_log_del_req_t req = lg->del_q[lg->del_q_head];
            lg->del_q_head = (uint8_t)((lg->del_q_head + 1u) % METER_LOG_DEL_Q_CAP);
            lg->del_q_cnt--;
            build_session_paths(lg, req.serial, req.session_id, NULL, 0,
                                lg->del_mlog_path, sizeof(lg->del_mlog_path),
                                lg->del_mpd_path, sizeof(lg->del_mpd_path));
            lg->del_cur_bytes = req.freed_bytes;
            lg->del_pending = 1u;
        }
        if (lg->del_pending && lg->fs.remove) {
            lg->io_state = MLOG_IO_DEL_MLOG;
            io_dispatch(lg, lg->fs.remove(lg->del_mlog_path, io_cb, lg));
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
                if (lg->scan_dir_idx >= lg->scan_n_dirs) { lg->scan_active = 0u; }
            }
            continue;
        }

        break;
    }
}

int meter_log_has_urgent_write(const meter_logger_t *lg) {
    if (!lg || !sd_hw_ready(lg)) { return 0; }
    if (lg->io_state == MLOG_IO_MKDIR_ROOT || lg->io_state == MLOG_IO_MKDIR_SER ||
        lg->io_state == MLOG_IO_OPEN_MLOG  || lg->io_state == MLOG_IO_WRITE_MLOG ||
        lg->io_state == MLOG_IO_OPEN_MPD   || lg->io_state == MLOG_IO_WRITE_MPD) {
        return 1;
    }
    uint32_t now = lg_now_ms(lg);
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        const meter_log_stream_t *st = &lg->streams[i];
        if (!st->in_use) { continue; }
        if (st->sd_tx_len > 0u || st->pd_tx_len > 0u) { return 1; }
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
            freed = (uint64_t)lg->sessions[i].mlog_bytes + lg->sessions[i].mpd_bytes;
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
