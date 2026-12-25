/* KM003C packet codec, ADCQUEUE/PDPACKET/LOGMETADATA decoders, ZLP boundary
 * tracker, and streaming .mencrypt header parser.
 *
 * Pure freestanding C (no stdio/stdlib dependencies) so it compiles identically
 * for ARM Cortex-M33, RISC-V ESP32-C5/C6 PEX modules, and host unit tests. */
#include "km_packet.h"
#include "km_auth.h"

#include <string.h>

uint16_t km_u16le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int32_t km_i32le(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

uint32_t km_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t km_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void km_put_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}

void km_put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

void km_put_u64le(uint8_t *p, uint64_t v) {
    km_put_u32le(p, (uint32_t)(v & 0xffffffffu));
    km_put_u32le(p + 4, (uint32_t)(v >> 32));
}

int km_rate_from_sps(int sps, enum km_rate *out) {
    if (sps == 2)    { *out = KM_RATE_2;    return 0; }
    if (sps == 10)   { *out = KM_RATE_10;   return 0; }
    if (sps == 50)   { *out = KM_RATE_50;   return 0; }
    if (sps == 1000) { *out = KM_RATE_1000; return 0; }
    return -1;
}

int km_rate_sps(enum km_rate rate) {
    if (rate == KM_RATE_2)    { return 2; }
    if (rate == KM_RATE_10)   { return 10; }
    if (rate == KM_RATE_50)   { return 50; }
    if (rate == KM_RATE_1000) { return 1000; }
    return 0;
}

int km_aux_lsb_uv(enum km_rate rate) {
    return rate == KM_RATE_2 ? 100 : 1000;
}

uint16_t km_seq_step(enum km_rate rate) {
    if (rate == KM_RATE_2)  { return 500u; }
    if (rate == KM_RATE_10) { return 100u; }
    if (rate == KM_RATE_50) { return 20u; }
    return 1u;
}

void km_ctrl_pack(uint8_t out[4], uint8_t type, uint8_t id, uint16_t attr) {
    uint16_t field = (uint16_t)(attr << 1);
    out[0] = (uint8_t)(type & 0x7fu);
    out[1] = id;
    out[2] = (uint8_t)(field & 0xffu);
    out[3] = (uint8_t)(field >> 8);
}

void km_ctrl_unpack(const uint8_t in[4], uint8_t *type, uint8_t *id, uint16_t *attr, int *reserved) {
    *type = (uint8_t)(in[0] & 0x7fu);
    *reserved = (in[0] >> 7) & 1;
    *id = in[1];
    *attr = (uint16_t)(((uint16_t)in[2] | ((uint16_t)in[3] << 8)) >> 1);
}

static void data_hdr_unpack(const uint8_t in[4], uint8_t *type, uint8_t *id,
                            uint16_t *obj_count, int *reserved, bool *encrypted) {
    uint16_t field = (uint16_t)((uint16_t)in[2] | ((uint16_t)in[3] << 8));
    *type = (uint8_t)(in[0] & 0x7fu);
    *reserved = (in[0] >> 7) & 1;
    *id = in[1];
    *obj_count = (uint16_t)(field >> 6);
    *encrypted = (field & 1u) != 0;
}

static void ext_unpack(const uint8_t in[4], uint16_t *attr, int *next, uint8_t *chunk, uint16_t *size) {
    uint32_t v = km_u32le(in);
    *attr = (uint16_t)(v & 0x7fffu);
    *next = (int)((v >> 15) & 1u);
    *chunk = (uint8_t)((v >> 16) & 0x3fu);
    *size = (uint16_t)((v >> 22) & 0x3ffu);
}

enum km_parse_rc km_pkt_parse(const uint8_t *buf, size_t len, size_t *used, struct km_raw_pkt *out) {
    uint8_t type;
    memset(out, 0, sizeof(*out));
    if (used) {
        *used = 0;
    }
    if (len < 4u) {
        return KM_PARSE_NEED_MORE;
    }
    type = (uint8_t)(buf[0] & 0x7fu);
    out->type = type;
    if (type < 0x40u) {
        km_ctrl_unpack(buf, &out->type, &out->id, &out->attr, &out->reserved);
        out->payload = buf + 4;
        out->payload_len = len - 4u;
        if (used) {
            *used = len;
        }
        return KM_PARSE_OK;
    }

    data_hdr_unpack(buf, &out->type, &out->id, &out->attr, &out->reserved, &out->encrypted);
    out->payload = buf + 4;
    out->payload_len = len - 4u;

    if (type != KM_PKT_PUTDATA) {
        if (used) {
            *used = len;
        }
        return KM_PARSE_OK;
    }
    if (len == 4u) {
        if (used) {
            *used = 4u;
        }
        return KM_PARSE_OK;
    }
    if (len < 8u) {
        return KM_PARSE_NEED_MORE;
    }

    {
        size_t off = 4u;
        out->n_logical = 0;
        for (;;) {
            uint16_t attr, size;
            uint8_t chunk;
            int next;
            size_t payload_size;
            if (len - off < 4u) {
                return KM_PARSE_NEED_MORE;
            }
            ext_unpack(buf + off, &attr, &next, &chunk, &size);
            off += 4u;
            if (attr == KM_ATTR_ADCQUEUE) {
                payload_size = (size_t)size * (size_t)chunk;
            } else {
                payload_size = size;
            }
            /* ADCQUEUE and LOGMETADATA occupy the rest of the transfer when final. */
            if (!next && (attr == KM_ATTR_ADCQUEUE || attr == KM_ATTR_LOGMETADATA)) {
                payload_size = len - off;
            } else if (len - off < payload_size) {
                return KM_PARSE_NEED_MORE;
            }
            if (out->n_logical >= KM_MAX_LOGICAL) {
                return KM_PARSE_ERR;
            }
            out->logical[out->n_logical].attribute = attr;
            out->logical[out->n_logical].payload = buf + off;
            out->logical[out->n_logical].payload_len = payload_size;
            out->n_logical++;
            off += payload_size;
            if (!next) {
                break;
            }
        }
        out->payload = buf + 4;
        out->payload_len = off - 4u;
        if (used) {
            *used = off;
        }
    }
    return KM_PARSE_OK;
}

size_t km_build_set_data(uint8_t *out, size_t cap, uint16_t attr,
                         const uint8_t *data, size_t len, uint8_t tid) {
    if (len > 1023u || cap < len + 8u) {
        return 0;
    }
    uint32_t hdr = (uint32_t)KM_PKT_SET_DATA | ((uint32_t)tid << 8) |
                   ((uint32_t)((len / 4u) + 2u) << 22);
    uint32_t ext = (uint32_t)attr | ((uint32_t)len << 22);
    km_put_u32le(out, hdr);
    km_put_u32le(out + 4, ext);
    if (len && data) {
        memcpy(out + 8, data, len);
    }
    return len + 8u;
}

void km_build_head(uint8_t out[KM_DFU_HEAD_PKT_LEN], uint8_t tid) {
    memset(out, 0, KM_DFU_HEAD_PKT_LEN);
    out[0] = (uint8_t)KM_PKT_HEAD;
    out[1] = tid;
    out[2] = 0x00u;
    out[3] = 0x01u;
}

static void copy_fixed_ascii(uint8_t *dst, size_t max_chars, const char *src) {
    if (!src) {
        return;
    }
    size_t i = 0;
    while (src[i] && i < max_chars) {
        dst[i] = (uint8_t)src[i];
        i++;
    }
}

void km_build_dfu_start(uint8_t out[KM_DFU_START_PKT_LEN], uint8_t tid,
                        uint32_t start_addr, uint32_t size, uint32_t crc,
                        const char *model, const char *version, const char *date,
                        uint32_t rand32) {
    memset(out, 0, KM_DFU_START_PKT_LEN);
    /* Header: 42 tid 00 04 (plaintext 64-byte descriptor, bit 16 clear) */
    out[0] = (uint8_t)KM_PKT_DFU_START;
    out[1] = tid;
    out[2] = 0x00u;
    out[3] = 0x04u;

    uint8_t *d = out + 4;
    km_put_u32le(d + 0x00, start_addr);
    km_put_u32le(d + 0x04, start_addr + size);
    km_put_u32le(d + 0x08, size);
    km_put_u32le(d + 0x0c, crc);
    copy_fixed_ascii(d + 0x10, 11u, (model && model[0]) ? model : "KM003C");
    copy_fixed_ascii(d + 0x1c, 11u, version);
    copy_fixed_ascii(d + 0x28, 11u, date);
    km_put_u32le(d + 0x34, rand32);
}

int km_parse_record_entry(const uint8_t e[KM_RECORD_ENTRY], km_offline_entry_t *out, uint32_t *flash_off) {
    uint16_t points = km_u16le(e + 0x12);
    memset(out, 0, sizeof(*out));
    if (points == 0u) {
        return -1;
    }
    memcpy(out->name, e, 16u);
    out->name[16] = '\0';
    out->points = points;
    out->interval_ms = (uint32_t)e[0x11] * 1000u;
    out->duration_s = km_u32le(e + 0x18);
    out->charge_uah = km_i32le(e + 0x1c);
    out->energy_uwh = km_i32le(e + 0x20);
    out->native_bytes = (uint32_t)points * KM_RECORD_SAMPLE;
    out->flags = (uint8_t)(KM_OFF_VALID | KM_OFF_NATIVE_TOTALS);
    if (flash_off) {
        *flash_off = km_u32le(e + 0x24);
    }
    return 0;
}

void km_offline_sample_from_km003c(const uint8_t s[KM_RECORD_SAMPLE], km_offline_sample_t *out) {
    out->vbus_uv = km_i32le(s);
    out->ibus_ua = km_i32le(s + 4);
    out->charge_uah = km_i32le(s + 8);
    out->energy_uwh = km_i32le(s + 12);
}

int km_adcqueue_parse(const uint8_t *payload, size_t len, enum km_rate rate,
                      struct km_adc_sample *out, int cap, int *n_out) {
    int lsb = km_aux_lsb_uv(rate);
    if (len % KM_ADCQUEUE_SAMPLE != 0u) {
        return -1;
    }
    int n = (int)(len / KM_ADCQUEUE_SAMPLE);
    if (n > cap) {
        n = cap;
    }
    for (int i = 0; i < n; i++) {
        const uint8_t *s = payload + (size_t)i * KM_ADCQUEUE_SAMPLE;
        out[i].t_us = 0;
        out[i].seq = km_u16le(s + 0);
        out[i].marker = km_u16le(s + 2);
        out[i].vbus_uv = km_i32le(s + 4);
        out[i].i_ua = km_i32le(s + 8);
        out[i].cc1_uv = (int32_t)km_u16le(s + 12) * lsb;
        out[i].cc2_uv = (int32_t)km_u16le(s + 14) * lsb;
        out[i].dp_uv = (int32_t)km_u16le(s + 16) * lsb;
        out[i].dm_uv = (int32_t)km_u16le(s + 18) * lsb;
        out[i].energy_nwh = 0;
    }
    *n_out = n;
    return 0;
}

void km_stamp_adc_batch(struct km_adc_sample *samples, int n, uint64_t t_last_us) {
    if (n <= 0) {
        return;
    }
    uint16_t seq_last = samples[n - 1].seq;
    for (int i = 0; i < n; i++) {
        uint16_t dticks = (uint16_t)(seq_last - samples[i].seq);
        uint64_t delta = (uint64_t)dticks * 1000ull;
        samples[i].t_us = (t_last_us > delta) ? (t_last_us - delta) : t_last_us;
    }
}

void km_stamp_adc_batch_monotonic(km_ts_pll_t *pll, struct km_adc_sample *samples,
                                  int n, uint64_t rx_ts_us) {
    if (n <= 0) {
        return;
    }
    if (!pll) {
        km_stamp_adc_batch(samples, n, rx_ts_us);
        return;
    }
    uint16_t seq_first = samples[0].seq;
    uint16_t seq_last  = samples[n - 1].seq;
    uint64_t batch_span_us = (uint64_t)(uint16_t)(seq_last - seq_first) * 1000ull;

    uint64_t t_last;
    if (!pll->anchored) {
        t_last = rx_ts_us;
        pll->anchored = 1u;
    } else {
        uint16_t dticks = (uint16_t)(seq_last - pll->anchor_seq);
        uint64_t pred = pll->anchor_us + (uint64_t)dticks * 1000ull;
        int64_t err = (int64_t)rx_ts_us - (int64_t)pred;
        if (dticks == 0u || dticks >= 32768u || err > 500000ll || err < -500000ll) {
            /* Long pause, wraparound, or rate restart: re-anchor cleanly */
            t_last = rx_ts_us;
        } else {
            /* Gentle 1/16 drift-tracking PLL rejects 1-5 ms USB poll jitter */
            int64_t adj = (int64_t)pred + (err / 16ll);
            t_last = (adj > 0) ? (uint64_t)adj : rx_ts_us;
        }
        /* Strict monotonicity guarantee across consecutive batches */
        uint64_t min_last = pll->last_us + 1ull + batch_span_us;
        if (t_last < min_last) {
            t_last = min_last;
        }
    }
    km_stamp_adc_batch(samples, n, t_last);
    pll->anchor_seq = seq_last;
    pll->anchor_us  = samples[n - 1].t_us;
    pll->last_us    = samples[n - 1].t_us;
}

/* Unsigned 64x64 -> 128-bit multiply */
static void mul_u64_u64(uint64_t a, uint64_t b, uint64_t *hi_out, uint64_t *lo_out) {
    uint64_t a_lo = (uint32_t)a;
    uint64_t a_hi = a >> 32;
    uint64_t b_lo = (uint32_t)b;
    uint64_t b_hi = b >> 32;

    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;

    uint64_t mid = (p0 >> 32) + (uint32_t)p1 + (uint32_t)p2;
    *lo_out = (uint32_t)p0 | (mid << 32);
    *hi_out = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
}

int64_t km_energy_step(km_energy_accum_t *accum, int32_t vbus_uv, int32_t i_ua, uint64_t dt_us) {
    int64_t prod = (int64_t)vbus_uv * (int64_t)i_ua;
    int neg = (prod < 0);
    uint64_t ap = neg ? (uint64_t)(-prod) : (uint64_t)prod;
    uint64_t p_hi = 0, p_lo = 0;
    mul_u64_u64(ap, dt_us, &p_hi, &p_lo);

    if (!neg) {
        uint64_t nlo = accum->lo + p_lo;
        int64_t carry = (nlo < accum->lo) ? 1 : 0;
        accum->lo = nlo;
        accum->hi += (int64_t)p_hi + carry;
    } else {
        int64_t borrow = (accum->lo < p_lo) ? 1 : 0;
        accum->lo -= p_lo;
        accum->hi -= (int64_t)p_hi + borrow;
    }

    int aneg = (accum->hi < 0);
    uint64_t m_hi, m_lo;
    if (aneg) {
        m_lo = 0u - accum->lo;
        m_hi = (uint64_t)(~accum->hi) + (m_lo == 0u ? 1u : 0u);
    } else {
        m_hi = (uint64_t)accum->hi;
        m_lo = accum->lo;
    }

    const uint64_t D = 3600000000000ull; /* 3.6e12 (uV * uA * us -> nWh) */
    uint64_t q;
    if (m_hi == 0u) {
        q = m_lo / D;
    } else {
        uint64_t rem = m_hi % D;
        q = 0u;
        for (int bit = 63; bit >= 0; bit--) {
            rem = (rem << 1) | ((m_lo >> bit) & 1u);
            if (rem >= D) {
                rem -= D;
                q |= (1ull << bit);
            }
        }
    }
    return aneg ? -(int64_t)q : (int64_t)q;
}

int km_pd_parse_stream(const uint8_t *payload, size_t len, uint64_t t_transfer_us,
                       km_pd_cb_fn cb, void *ctx, int *n_out) {
    size_t off;
    int n = 0;
    uint32_t first_ms = 0;
    int have_first = 0;

    if (n_out) {
        *n_out = 0;
    }
    if (len < KM_PD_STATUS_SIZE) {
        return -1;
    }
    off = KM_PD_STATUS_SIZE;
    if (len == KM_PD_STATUS_SIZE) {
        return 0;
    }

    while (off < len) {
        km_pd_record_t rec;
        uint8_t size_flag;
        if (len - off < KM_PD_EVENT_HDR) {
            return -1;
        }
        memset(&rec, 0, sizeof(rec));
        size_flag = payload[off];
        if (!(size_flag & 0x80u)) {
            /* 6-byte sniffer event record */
            size_t rec_len = (size_t)(size_flag & 0x3fu) + 1u;
            uint8_t code;
            if (rec_len < KM_PD_EVENT_HDR || len - off < rec_len) {
                return -1;
            }
            rec.dev_ms = km_u32le(payload + off + 1);
            code = payload[off + 5];
            rec.sop = 0;
            rec.ev = code;
            rec.tx = (size_flag & 0x40u) ? 1u : 0u;
            rec.data_len = 0;
            rec.data = NULL;
            uint8_t what = (uint8_t)(code & 0x0fu);
            if (what == KM_PD_EV_ATTACH)          { rec.kind = KM_PD_CONNECT; }
            else if (what == KM_PD_EV_DETACH)     { rec.kind = KM_PD_DISCONNECT; }
            else if (what == KM_PD_EV_HARD_RESET) { rec.kind = KM_PD_HARD_RESET; }
            else if (what == KM_PD_EV_CABLE_RESET){ rec.kind = KM_PD_CABLE_RESET; }
            else if (what == KM_PD_EV_ERROR)      { rec.kind = KM_PD_ERROR; }
            else                                  { rec.kind = KM_PD_OTHER; }
            off += rec_len;
        } else {
            /* PD message record */
            uint8_t encoded = (uint8_t)(size_flag & 0x3fu);
            if (encoded < 5u) {
                return -1;
            }
            size_t wire_len = (size_t)(encoded - 5u);
            rec.dev_ms = km_u32le(payload + off + 1);
            rec.sop = payload[off + 5];
            off += KM_PD_EVENT_HDR;
            if (len - off < wire_len) {
                return -1;
            }
            rec.kind = KM_PD_MSG;
            rec.ev = 0;
            rec.tx = (size_flag & 0x40u) ? 1u : 0u;
            rec.data_len = (uint16_t)wire_len;
            rec.data = payload + off;
            off += wire_len;
        }
        if (!have_first) {
            first_ms = rec.dev_ms;
            have_first = 1;
        }
        {
            uint32_t dms = rec.dev_ms - first_ms;
            rec.t_us = t_transfer_us + (uint64_t)dms * 1000ull;
        }
        if (cb) {
            cb(ctx, &rec);
        }
        n++;
    }
    if (n_out) {
        *n_out = n;
    }
    return 0;
}

/* ---- Bulk IN ZLP boundary tracker --------------------------------------- */

void km_zlp_init(km_zlp_state_t *z, size_t expected, size_t mps) {
    memset(z, 0, sizeof(*z));
    z->expected = expected;
    z->mps = mps ? mps : KM_BULK_MPS;
    z->done = (expected == 0u);
}

size_t km_zlp_next_req_len(const km_zlp_state_t *z) {
    if (z->done) {
        return 0u;
    }
    return z->mps;
}

int km_zlp_on_chunk(km_zlp_state_t *z, uint8_t *dst, const uint8_t *chunk, size_t chunk_len) {
    if (z->done) {
        return 1;
    }
    if (z->got < z->expected) {
        if (z->got + chunk_len > z->expected) {
            return -1;
        }
        if (dst && chunk && chunk_len > 0u) {
            memcpy(dst + z->got, chunk, chunk_len);
        }
        z->got += chunk_len;
        if (z->got < z->expected) {
            if (chunk_len < z->mps) {
                return -1; /* premature short packet / ZLP */
            }
            return 0;
        }
        z->need_zlp = (chunk_len == z->mps) && ((z->got % z->mps) == 0u);
        if (!z->need_zlp) {
            z->done = true;
            return 1;
        }
        return 0;
    }
    /* Waiting solely for terminating ZLP */
    if (chunk_len != 0u) {
        return -1;
    }
    z->need_zlp = false;
    z->done = true;
    return 1;
}

/* ---- Streaming .mencrypt (Qt QDataStream) parser ------------------------ */

static void copy_err(char *dst, size_t cap, const char *msg) {
    if (!dst || cap == 0u) {
        return;
    }
    size_t i = 0;
    while (msg && msg[i] && i + 1u < cap) {
        dst[i] = msg[i];
        i++;
    }
    dst[i] = '\0';
}

static uint32_t parse_u32_dec(const char *s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

static uint32_t parse_u32_hex(const char *s) {
    uint32_t v = 0;
    if (!s) {
        return 0;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    while (*s) {
        uint32_t d;
        if (*s >= '0' && *s <= '9')      { d = (uint32_t)(*s - '0'); }
        else if (*s >= 'a' && *s <= 'f') { d = (uint32_t)(*s - 'a' + 10); }
        else if (*s >= 'A' && *s <= 'F') { d = (uint32_t)(*s - 'A' + 10); }
        else { break; }
        v = (v << 4) | d;
        s++;
    }
    return v;
}

static void mencrypt_store_field(km_mencrypt_parser_t *p) {
    char tmp[20];
    size_t k = 0;
    /* UTF-16BE ASCII string: take odd bytes (low byte of each 16-bit code unit) */
    for (size_t j = 1; j < p->caplen && k + 1u < sizeof(tmp); j += 2u) {
        tmp[k++] = (char)p->cap[j];
    }
    tmp[k] = '\0';

    if (p->sidx == 3u) {
        copy_err(p->model, sizeof(p->model), tmp);
    } else if (p->sidx == 4u) {
        copy_err(p->version, sizeof(p->version), tmp);
    } else if (p->sidx == 5u) {
        copy_err(p->date, sizeof(p->date), tmp);
    } else if (p->sidx == 6u) {
        p->crc = parse_u32_hex(tmp);
    } else if (p->sidx == 7u) {
        p->declared_size = parse_u32_dec(tmp);
    }
}

static void mencrypt_next_string(km_mencrypt_parser_t *p) {
    p->sidx++;
    p->state = (p->sidx >= p->scount) ? (uint8_t)KM_MQ_BLEN : (uint8_t)KM_MQ_SLEN;
}

void km_mencrypt_init(km_mencrypt_parser_t *p) {
    memset(p, 0, sizeof(*p));
    p->state = KM_MQ_COUNT;
}

size_t km_mencrypt_feed(km_mencrypt_parser_t *p, const uint8_t *data, size_t len) {
    size_t i = 0;
    while (i < len && p->state != KM_MQ_BODY && p->state != KM_MQ_ERR) {
        uint8_t b = data[i++];
        p->file_off++;
        if (p->state == KM_MQ_COUNT) {
            p->acc = (p->acc << 8) | b;
            if (++p->u32n == 4u) {
                p->scount = p->acc;
                p->acc = 0;
                p->u32n = 0;
                p->sidx = 0;
                if (p->scount == 0u || p->scount > 64u) {
                    p->state = KM_MQ_ERR;
                    copy_err(p->err, sizeof(p->err), "bad mencrypt header");
                } else {
                    p->state = KM_MQ_SLEN;
                }
            }
        } else if (p->state == KM_MQ_SLEN) {
            p->acc = (p->acc << 8) | b;
            if (++p->u32n == 4u) {
                p->slen = p->acc;
                p->acc = 0;
                p->u32n = 0;
                p->sgot = 0;
                p->caplen = 0;
                p->capture = (p->sidx >= 3u && p->sidx <= 7u) ? 1u : 0u;
                if (p->slen == 0xFFFFFFFFu) {
                    p->slen = 0u;
                }
                if (p->slen == 0u) {
                    if (p->capture) {
                        mencrypt_store_field(p);
                    }
                    mencrypt_next_string(p);
                } else {
                    p->state = KM_MQ_SBODY;
                }
            }
        } else if (p->state == KM_MQ_SBODY) {
            if (p->capture && p->caplen < sizeof(p->cap)) {
                p->cap[p->caplen++] = b;
            }
            if (++p->sgot >= p->slen) {
                if (p->capture) {
                    mencrypt_store_field(p);
                }
                mencrypt_next_string(p);
            }
        } else if (p->state == KM_MQ_BLEN) {
            p->acc = (p->acc << 8) | b;
            if (++p->u32n == 4u) {
                p->body_len = p->acc;
                p->acc = 0;
                p->u32n = 0;
                if (p->body_len == 0xFFFFFFFFu || p->body_len == 0u || p->body_len > KM_DFU_MAX_BODY) {
                    p->state = KM_MQ_ERR;
                    copy_err(p->err, sizeof(p->err), "bad mencrypt body length");
                } else {
                    uint32_t sz = p->declared_size ? p->declared_size : p->body_len;
                    uint32_t rounded = (sz + 15u) & ~15u;
                    p->declared_size = sz;
                    p->send_len = (rounded == 0u || rounded > p->body_len) ? p->body_len : rounded;
                    p->body_off = p->file_off;
                    p->state = KM_MQ_BODY;
                }
            }
        }
    }
    return i;
}

int km_dfu_check_compat(const char *dev_model, const char *dev_hw_ver,
                        const char *fw_model, const char *fw_ver, uint32_t fw_size,
                        char *err_out, size_t err_cap) {
    if (err_out && err_cap) {
        err_out[0] = '\0';
    }
    if (fw_size == 0u || fw_size > KM_DFU_MAX_BODY) {
        copy_err(err_out, err_cap, "invalid firmware size");
        return -1;
    }
    if (dev_model && dev_model[0] && fw_model && fw_model[0] && strcmp(dev_model, fw_model) != 0) {
        copy_err(err_out, err_cap, "firmware model mismatch");
        return -1;
    }
    int hw_gen = km_hw_gen(dev_hw_ver); /* 1 = legacy (<2.4), 2 = current (>=2.4), 0 = unknown */
    if (hw_gen == 1 && fw_size > KM_LEGACY_APP_CEILING) {
        copy_err(err_out, err_cap, "firmware exceeds HW 2.1 limit (0x6fffe)");
        return -1;
    }
    if (hw_gen == 2 && (!fw_ver || fw_ver[0] < '0' || fw_ver[0] > '9')) {
        copy_err(err_out, err_cap, "HW 2.4 requires numeric firmware version");
        return -1;
    }
    return 0;
}
