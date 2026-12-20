#include "km001_wire.h"

#include <string.h>

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int16_t rd_i16(const uint8_t *p) {
    return (int16_t)rd_u16(p);
}

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t rd_i32(const uint8_t *p) {
    return (int32_t)rd_u32(p);
}

static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static bool reply_is(const uint8_t *r, size_t n, size_t need,
                     uint8_t type, uint16_t id, uint8_t sub) {
    return r != NULL && n >= need && r[0] == KM001_SYNC_IN &&
           (r[2] & 0x3Fu) == type && rd_u16(&r[3]) == id && r[5] == sub;
}

uint16_t km001_crc16(const uint8_t *p, size_t n) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

size_t km001_build(uint8_t type, const uint8_t *body, size_t body_len,
                   uint8_t out[KM001_PKT_LEN]) {
    size_t len = 2u + body_len;
    if (!out || len + 4u > KM001_PKT_LEN) {
        return 0u;
    }
    memset(out, 0, KM001_PKT_LEN);
    out[0] = KM001_SYNC_OUT;
    out[1] = (uint8_t)len;
    out[2] = type;
    if (body && body_len > 0u) {
        memcpy(&out[3], body, body_len);
    }
    uint8_t sum = 0u;
    for (size_t i = 0; i <= len; i++) {
        sum = (uint8_t)(sum + out[i]);
    }
    out[len + 1u] = sum;
    uint16_t crc = km001_crc16(out, len + 1u);
    out[len + 2u] = (uint8_t)(crc & 0xFFu);
    out[len + 3u] = (uint8_t)(crc >> 8);
    return len + 4u;
}

bool km001_verify_checksum(const uint8_t *pkt, size_t n) {
    if (!pkt || n < 6u) { return false; }
    if (pkt[0] != KM001_SYNC_OUT && pkt[0] != KM001_SYNC_IN) { return false; }
    size_t len = pkt[1];
    if (len < 2u || len + 4u > n) { return false; }
    uint8_t sum = 0u;
    for (size_t i = 0; i <= len; i++) {
        sum = (uint8_t)(sum + pkt[i]);
    }
    if (pkt[len + 1u] != sum) { return false; }
    uint16_t crc = km001_crc16(pkt, len + 1u);
    return rd_u16(&pkt[len + 2u]) == crc;
}

size_t km001_build_handshake(uint8_t step, uint8_t out[KM001_PKT_LEN]) {
    return km001_build(KM001_TYPE_HANDSHAKE, &step, 1u, out);
}

size_t km001_build_read(uint16_t id, uint8_t arg, uint8_t out[KM001_PKT_LEN]) {
    uint8_t body[3] = { (uint8_t)(id & 0xFFu), (uint8_t)(id >> 8), arg };
    return km001_build(KM001_TYPE_READ, body, sizeof(body), out);
}

size_t km001_build_offline_req(uint8_t group, uint16_t chunk, uint8_t out[KM001_PKT_LEN]) {
    uint8_t body[10] = {
        (uint8_t)(KM001_ID_MEASURE & 0xFFu),
        (uint8_t)(KM001_ID_MEASURE >> 8),
        KM001_SUB_OFFLINE,
        group,
        (uint8_t)(chunk & 0xFFu),
        (uint8_t)(chunk >> 8),
        0u, 0u, 0u, 0u,
    };
    return km001_build(KM001_TYPE_READ, body, sizeof(body), out);
}

size_t km001_build_cmd(uint16_t id, uint8_t sub, uint8_t value, uint8_t out[KM001_PKT_LEN]) {
    uint8_t body[4] = { (uint8_t)(id & 0xFFu), (uint8_t)(id >> 8), sub, value };
    return km001_build(KM001_TYPE_CMD, body, sizeof(body), out);
}

size_t km001_build_cmd_u16(uint16_t id, uint8_t sub, uint16_t value, uint8_t out[KM001_PKT_LEN]) {
    uint8_t body[5] = {
        (uint8_t)(id & 0xFFu), (uint8_t)(id >> 8), sub,
        (uint8_t)(value & 0xFFu), (uint8_t)(value >> 8)
    };
    return km001_build(KM001_TYPE_CMD, body, sizeof(body), out);
}

size_t km001_build_qctest(uint8_t op, uint16_t value, uint8_t out[KM001_PKT_LEN],
                          uint16_t *out_cmd_id, uint8_t *out_sub) {
    uint16_t cid = 0u;
    uint8_t sub = 1u;
    size_t len = 0u;

    switch (op) {
    case KM001_QC_OP_SELECT:
        if (value < KM001_QC_PROTO_QC2 || value > KM001_QC_PROTO_SCP) { return 0u; }
        cid = KM001_CMD_QC_SELECT;
        sub = 1u;
        len = km001_build_cmd(cid, sub, (uint8_t)value, out);
        break;
    case KM001_QC_OP_POLLSEL:
        cid = KM001_CMD_QC_SELECT;
        sub = 3u;
        len = km001_build_cmd(cid, sub, 0u, out);
        break;
    case KM001_QC_OP_TRIGGER:
        cid = KM001_CMD_QC_TRIGGER;
        sub = 1u;
        len = km001_build_cmd(cid, sub, value ? (uint8_t)value : 1u, out);
        break;
    case KM001_QC_OP_POLL:
        cid = KM001_CMD_QC_TRIGGER;
        sub = 3u;
        len = km001_build_cmd(cid, sub, 0u, out);
        break;
    case KM001_QC_OP_VOLT:
        cid = KM001_CMD_QC_TRIGGER;
        sub = 1u;
        if (value > 0xFFu) {
            len = km001_build_cmd_u16(cid, sub, value, out);
        } else {
            len = km001_build_cmd(cid, sub, (uint8_t)value, out);
        }
        break;
    case KM001_QC_OP_AUTO:
        cid = KM001_CMD_QC_AUTO;
        sub = 1u;
        len = km001_build_cmd(cid, sub, 1u, out);
        break;
    case KM001_QC_OP_EXIT:
        cid = KM001_CMD_QC_EXIT;
        sub = 1u;
        len = km001_build_cmd(cid, sub, 1u, out);
        break;
    default:
        return 0u;
    }

    if (out_cmd_id) { *out_cmd_id = cid; }
    if (out_sub) { *out_sub = sub; }
    return len;
}

void km001_decode_serial(const uint8_t raw[8], char out[13]) {
    uint8_t buf[12];
    for (int w = 0; w < 2; w++) {
        uint32_t v = rd_u32(&raw[w * 4]);
        v = ((v ^ 0x3FBA7961u) + 0x9ABF2C65u) ^ 0x41CAB548u;
        buf[w * 4 + 0] = (uint8_t)(v & 0xFFu);
        buf[w * 4 + 1] = (uint8_t)((v >> 8) & 0xFFu);
        buf[w * 4 + 2] = (uint8_t)((v >> 16) & 0xFFu);
        buf[w * 4 + 3] = (uint8_t)((v >> 24) & 0xFFu);
    }
    buf[8] = 'X';
    buf[9] = 'X';
    buf[10] = 'X';
    buf[11] = 'X';
    for (int i = 0; i < 12; i++) {
        out[i] = (buf[i] < 0x30u || buf[i] > 0x5Au) ? 'X' : (char)buf[i];
    }
    out[12] = '\0';
}

void km001_clean_serial(const char decoded[13], char *out, size_t cap) {
    if (!out || cap == 0u) { return; }
    size_t w = 0u;
    if (decoded) {
        for (size_t i = 0; i < 12u && decoded[i]; i++) {
            if (decoded[i] != 'X' && w + 1u < cap) {
                out[w++] = decoded[i];
            }
        }
    }
    out[w] = '\0';
}

#define KM001_STAT_INVALID 100000u

static void parse_stat(const uint8_t *p, km001_group_stat_t *g) {
    g->mah_int      = rd_u32(p + 0);
    g->mwh_int      = rd_u32(p + 4);
    g->elapsed_0p1s = rd_u32(p + 8);
    g->count        = rd_u32(p + 12);
    g->ma_s_rem     = rd_u32(p + 16);
    g->mw_s_rem     = rd_u32(p + 20);
    g->valid        = g->mah_int < KM001_STAT_INVALID;
}

int km001_parse_live_counters(const uint8_t *r, size_t n, km001_group_stat_t *out,
                              bool *recording, uint8_t *rate_idx) {
    if (!reply_is(r, n, 0x3Eu, KM001_TYPE_READ, KM001_ID_MEASURE, KM001_SUB_LIVE)) {
        return -1;
    }
    if (out) { parse_stat(&r[6], out); }
    if (recording) { *recording = (r[0x3D] & 1u) != 0u; }
    if (rate_idx) { *rate_idx = r[0x3C]; }
    return 0;
}

int km001_parse_measure(const uint8_t *r, size_t n, km001_measure_t *out) {
    if (!r || !out || n < 6u || r[0] != KM001_SYNC_IN) { return -1; }
    if ((r[2] & 0x3Fu) != KM001_TYPE_READ || rd_u16(&r[3]) != KM001_ID_MEASURE) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->sub = r[5];
    if (r[5] == KM001_SUB_LIVE && n >= 0x3Eu) {
        out->vbus_uv   = rd_i32(&r[0x1E]);
        out->ibus_ua   = rd_i32(&r[0x22]);
        out->pwr_uw    = rd_i32(&r[0x26]);
        out->dp_mv     = rd_i32(&r[0x2A]);
        out->dm_mv     = rd_i32(&r[0x2E]);
        out->temp_0p1c = rd_i16(&r[0x3A]);
        out->status    = r[0x3C];
        out->rate_idx  = r[0x3C];
        out->recording = (r[0x3D] & 1u) != 0u;
        parse_stat(&r[6], &out->live_counters);
        out->has_counters = true;
        return 0;
    }
    if (r[5] == KM001_SUB_STREAM && n >= 0x26u) {
        out->vbus_uv   = rd_i32(&r[0x06]);
        out->ibus_ua   = rd_i32(&r[0x0A]);
        out->pwr_uw    = rd_i32(&r[0x0E]);
        out->dp_mv     = rd_i32(&r[0x12]);
        out->dm_mv     = rd_i32(&r[0x16]);
        out->temp_0p1c = rd_i16(&r[0x22]);
        out->status    = r[0x24];
        return 0;
    }
    return -1;
}

int km001_parse_config(const uint8_t *r, size_t n, km001_config_t *out) {
    if (!out || !reply_is(r, n, 0x28u, KM001_TYPE_READ, KM001_ID_CONFIG, KM001_CFG_PAGE_MAIN)) {
        return -1;
    }
    out->active_group   = r[0x0A];
    out->autorun_ma     = rd_u16(&r[0x0C]);
    out->autostop_ma    = rd_u16(&r[0x0E]);
    out->stoptime_10min = rd_u16(&r[0x10]);
    out->interval_0p1s  = rd_u16(&r[0x12]);
    out->flags          = r[0x15];
    out->speed          = r[0x22];
    return 0;
}

size_t km001_build_config_write(const uint8_t *r, size_t n, const km001_config_t *want,
                                uint8_t set_mask, uint8_t out[KM001_PKT_LEN]) {
    km001_config_t cur;
    if (!out || !want || km001_parse_config(r, n, &cur) != 0) {
        return 0u;
    }
    uint8_t src[0x28];
    memcpy(src, r, sizeof(src));
    if (set_mask & KM001_SET_GROUP)       { src[0x0A] = want->active_group; }
    if (set_mask & KM001_SET_AUTORUN_MA)  { wr_u16(&src[0x0C], want->autorun_ma); }
    if (set_mask & KM001_SET_AUTOSTOP_MA) { wr_u16(&src[0x0E], want->autostop_ma); }
    if (set_mask & KM001_SET_STOPTIME)    { wr_u16(&src[0x10], want->stoptime_10min); }
    if (set_mask & KM001_SET_INTERVAL)    { wr_u16(&src[0x12], want->interval_0p1s); }
    if (set_mask & KM001_SET_FLAGS)       { src[0x15] = want->flags; }
    if (set_mask & KM001_SET_SPEED)       { src[0x22] = want->speed; }

    memset(out, 0, KM001_PKT_LEN);
    out[0] = KM001_SYNC_OUT;
    out[1] = 0x3Fu; /* write length; sum/CRC fall outside 64B packet as in official app */
    out[2] = KM001_TYPE_WRITE;
    out[3] = (uint8_t)(KM001_ID_CONFIG & 0xFFu);
    out[4] = (uint8_t)(KM001_ID_CONFIG >> 8);
    out[5] = KM001_CFG_PAGE_MAIN;
    /* Echo all 3 calibration constants verbatim in the app's exact shifted layout */
    memcpy(&out[0x0A], &src[0x0A], 16u); /* group..flags + calA copy 1 */
    memcpy(&out[0x1A], &src[0x16], 8u);  /* calA copy 2 + calB */
    memcpy(&out[0x22], &src[0x1E], 4u);  /* calC */
    out[0x26] = src[0x22];               /* sample speed */
    out[0x27] = src[0x23];
    out[0x28] = src[0x24];
    out[0x29] = src[0x25];
    out[0x2A] = src[0x26];
    out[0x2B] = src[0x27];
    return KM001_PKT_LEN;
}

int km001_parse_group_stats(const uint8_t *r, size_t n, uint8_t page,
                            km001_group_stat_t out[2], uint8_t *first_group) {
    if (!out || !first_group || !reply_is(r, n, 0x1Eu, KM001_TYPE_READ, KM001_ID_CONFIG, page)) {
        return -1;
    }
    switch (page) {
    case KM001_CFG_PAGE_GROUPS01: *first_group = 0u; break;
    case KM001_CFG_PAGE_GROUPS23: *first_group = 2u; break;
    case KM001_CFG_PAGE_GROUP4:   *first_group = 4u; break;
    default: return -1;
    }
    parse_stat(&r[6], &out[0]);
    if (page == KM001_CFG_PAGE_GROUP4 || n < 0x36u) {
        return 1;
    }
    parse_stat(&r[0x1E], &out[1]);
    return 2;
}

uint16_t km001_stat_points(const km001_group_stat_t *g) {
    return g ? (uint16_t)(g->count & 0xFFFFu) : 0u;
}

int32_t km001_stat_charge_uah(const km001_group_stat_t *g) {
    if (!g) { return 0; }
    return (int32_t)((int64_t)g->mah_int * 1000 + (int64_t)g->ma_s_rem * 1000 / 3600);
}

int32_t km001_stat_energy_uwh(const km001_group_stat_t *g) {
    if (!g) { return 0; }
    return (int32_t)((int64_t)g->mwh_int * 1000 + (int64_t)g->mw_s_rem * 1000 / 3600);
}

uint16_t km001_offline_chunks(uint16_t points) {
    return (uint16_t)((points + KM001_OFFLINE_PER_CHUNK - 1u) / KM001_OFFLINE_PER_CHUNK);
}

uint8_t km001_offline_last_chunk(uint16_t points) {
    uint8_t rem = (uint8_t)(points % KM001_OFFLINE_PER_CHUNK);
    return rem ? rem : (uint8_t)KM001_OFFLINE_PER_CHUNK;
}

int km001_decode_offline_chunk(const uint8_t *r, size_t n, int n_samples,
                               uint32_t interval_ms, km001_integrator_t *acc,
                               km001_offline_sample_t *out) {
    if (!out || !acc || !reply_is(r, n, 0x3Au, KM001_TYPE_READ, KM001_ID_MEASURE, KM001_SUB_OFFLINE)) {
        return -1;
    }
    if (n_samples < 0) { return 0; }
    if (n_samples > (int)KM001_OFFLINE_PER_CHUNK) {
        n_samples = (int)KM001_OFFLINE_PER_CHUNK;
    }
    for (int i = 0; i < n_samples; i++) {
        const uint8_t *p = &r[6 + i * 4];
        int32_t mv = rd_i16(p);
        int32_t ma = rd_i16(p + 2);
        out[i].vbus_uv = mv * 1000;
        out[i].ibus_ua = ma * 1000;
        acc->charge_ua_ms += (int64_t)ma * 1000 * (int64_t)interval_ms;
        acc->energy_uw_ms += (int64_t)mv * ma * (int64_t)interval_ms;
        out[i].charge_uah = (int32_t)(acc->charge_ua_ms / 3600000);
        out[i].energy_uwh = (int32_t)(acc->energy_uw_ms / 3600000);
    }
    return n_samples;
}

uint8_t km001_regs_addr(int i) {
    if (i < 0 || i >= (int)KM001_REGS_COUNT) { return 0u; }
    if (i < 16) { return (uint8_t)(0x01 + i); }
    return (uint8_t)(0x3C + (i - 16));
}

int km001_parse_regs(const uint8_t *r, size_t n, uint8_t *out, size_t cap) {
    if (!out || !reply_is(r, n, 6u + KM001_REGS_COUNT, KM001_TYPE_READ,
                          KM001_ID_MEASURE, KM001_SUB_REGS)) {
        return -1;
    }
    size_t want = cap < KM001_REGS_COUNT ? cap : KM001_REGS_COUNT;
    memcpy(out, r + 6, want);
    return (int)want;
}
