/*
 * Multi-Product Anker SOLIX / Prime Simulator & Active MITM PEX Module.
 *
 * Optional standalone PEX app built for RP2350 (m33), ESP32-C5 (c5), and
 * ESP32-C6 (c6). Not required by base firmware or the regular `anker` driver.
 *
 * Supports SOLIX C1000 (A1761/B105), SOLIX F3800 Plus (A1790P/B112), F3800
 * (A1790/B106), C1000 Gen 2 (A1763/B118), F3000, F2600, C800, C300, Solarbank,
 * Everfrost 2, Prime 160W (A2687/B405 GCM), and arbitrary custom/future Anker
 * products via the GENERIC profile + runtime product_type override.
 *
 * Bus Ops:
 *   anker_sim.profiles  - List all built-in product profiles
 *   anker_sim.status    - Current state, profile, links, ciphers, counters, config
 *   anker_sim.config    - Configure profile, mode, target_addr, custom product_type, etc.
 *   anker_sim.start     - Start GATT server + advertising (+ central link in mitm/passthrough)
 *   anker_sim.stop      - Stop advertising, disconnect links, close SD log
 *   anker_sim.scan      - List nearby Anker BLE devices (parsed via anker_adv_identify)
 *   anker_sim.set_state - Update simulated device telemetry & optionally push report
 *   anker_sim.inject    - Inject arbitrary FF09 frame toward phone or real device
 *   anker_sim.frames    - Query captured frame ring (since_seq, limit, unknown_only)
 *   anker_sim.catalog   - Deduplicated opcode & tag discovery catalog
 *   anker_sim.mark      - Emit & log a timestamped UI/ADB action marker
 *   anker_sim.clear     - Clear frame ring & discovery catalog
 *
 * Bus Events:
 *   anker_sim.frame     - Live decrypted frame + TLVs + unknown flags
 *   anker_sim.state     - Link / mode / profile / cipher state transitions
 *   anker_sim.mark      - Annotation marker
 */
#include "pex.h"
#include "anker_adv.h"
#include "anker_sim_proto.h"
#include <string.h>

PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);
PEX_WEAK_IMPORT(pex_board_uid);

/* Weak-import host codec group (id 13) so this module also loads cleanly on
 * firmwares built without CONFIG_PROTO_ANKER (e.g. Fruit Jam), falling back
 * to ANKER_SIM_LOCAL_CRYPTO when PEX_GROUP_CODEC is absent. */
PEX_WEAK_IMPORT(pex_codec_frame_parse);
PEX_WEAK_IMPORT(pex_codec_frame_build);
PEX_WEAK_IMPORT(pex_codec_reasm_reset);
PEX_WEAK_IMPORT(pex_codec_reasm_push);
PEX_WEAK_IMPORT(pex_codec_tlv_next);
PEX_WEAK_IMPORT(pex_codec_tlv_neg);
PEX_WEAK_IMPORT(pex_codec_tlv_build);
PEX_WEAK_IMPORT(pex_codec_pubkey);
PEX_WEAK_IMPORT(pex_codec_ecdh);
PEX_WEAK_IMPORT(pex_codec_kdf);
PEX_WEAK_IMPORT(pex_codec_account_key);
PEX_WEAK_IMPORT(pex_codec_cbc);
PEX_WEAK_IMPORT(pex_codec_gcm_encrypt);
PEX_WEAK_IMPORT(pex_codec_gcm_decrypt);
PEX_WEAK_IMPORT(pex_codec_ghash);

extern const anker_sim_crypto_t ANKER_SIM_LOCAL_CRYPTO;

#if defined(PEX_TARGET_c5)
#define ANKER_SIM_ARCH "c5"
#elif defined(PEX_TARGET_c6)
#define ANKER_SIM_ARCH "c6"
#elif defined(PEX_TARGET_m33)
#define ANKER_SIM_ARCH "m33"
#elif defined(PEX_TARGET_m0p)
#define ANKER_SIM_ARCH "m0p"
#else
#define ANKER_SIM_ARCH "unknown"
#endif

/* Standard BLE ATT characteristic property bits */
#define ATT_PROP_READ   0x02
#define ATT_PROP_WNR    0x04
#define ATT_PROP_WRITE  0x08
#define ATT_PROP_NOTIFY 0x10

/* TX packet queue (stores pre-fragmented <=252B ATT packets) */
#if defined(PEX_TARGET_c6)
#define TXQ_SLOTS    8
#define SCAN_DEV_MAX 20
#define EMIT_BUF_SZ  4096
#else
#define TXQ_SLOTS    24
#define SCAN_DEV_MAX 48
#define EMIT_BUF_SZ  5120
#endif
#define TXQ_MAX   252

typedef struct {
    uint16_t len;
    uint8_t  data[TXQ_MAX];
} txq_pkt_t;

typedef struct {
    txq_pkt_t slots[TXQ_SLOTS];
    uint8_t   head;
    uint8_t   tail;
    uint8_t   count;
    uint32_t  busy_since;
} txq_t;

/* Compact captured record stored in PSRAM (or adaptive SRAM pool fallback) */
#define CAP_PT_MAX   360
#define CAP_MARK_MAX 48

typedef struct {
    uint32_t seq;
    uint32_t ts_ms;
    uint8_t  is_mark;
    uint8_t  dir;
    uint8_t  ft;
    uint8_t  encrypted;
    uint8_t  is_response;
    uint8_t  cipher;
    uint8_t  decrypt_ok;
    uint8_t  known_op;
    uint8_t  has_status;
    uint8_t  status;
    uint8_t  unknown_tags;
    uint8_t  tlv_count;
    uint16_t opcode;
    uint16_t pt_len;
    uint8_t  pt[CAP_PT_MAX];
    char     mark[CAP_MARK_MAX];
} cap_rec_t;

#define CAP_PSRAM_SLOTS     256
#define CAP_SRAM_SLOTS_MED  20
#define CAP_SRAM_SLOTS_LOW  8

/* Lazy-allocated async SD JSONL log line queue (0 bytes when SD logging disabled) */
#define SDQ_SLOTS 4
#define SDQ_LINE  1280

typedef struct {
    int      fd;
    int      opening;
    int      writing;
    uint8_t  head;
    uint8_t  tail;
    uint8_t  count;
    uint32_t written_lines;
    uint32_t dropped_lines;
    uint16_t lens[SDQ_SLOTS];
    char     lines[SDQ_SLOTS][SDQ_LINE];
} sd_logger_t;

/* Dynamic workspace allocated in PSRAM / PEX pool so static .bss stays tiny */
typedef struct {
    anker_sim_ctx_t     ctx;
    txq_t               phone_tx;
    txq_t               dev_tx;
    uint8_t             scratch_frame[ANKER_SIM_MAX_FRAME];
    anker_sim_decoded_t scratch_dec_in;
    anker_sim_decoded_t scratch_dec_out;
    pex_bt_dev_t        scan_devs[SCAN_DEV_MAX];
    char                inj_hex[640];
    uint8_t             inj_body[320];
    char                emit_buf[EMIT_BUF_SZ];
} sim_dyn_t;

/* Small static module control block (< 512 bytes in .bss) */
static struct {
    int        mod_running;
    int        active;
    int        bt_listen_id;
    int        tick_id;
    int        use_host_codec;

    sim_dyn_t   *dyn;
    int          dyn_in_psram;
    sd_logger_t *sd;
    int          sd_in_psram;

    cap_rec_t *ring;
    uint16_t   ring_cap;
    uint16_t   ring_head;
    uint16_t   ring_count;
    int        ring_in_psram;
    uint32_t   next_seq;

    /* Configuration */
    anker_sim_mode_t cfg_mode;
    char       adv_name[28];
    uint8_t    adv_mac[6];
    int        have_adv_mac;
    int        adv_addr_public;
    int        adv_addr_public_applied;
    uint8_t    target_addr[6];
    int        have_target;
    int        hold_target;     /* In SIM mode, hold Central link to target silently (no forwarding) */
    int        sim_polled;      /* Wait for first 0x0040/0x0200 poll before pushing periodic telemetry */
    int        clone_adv;
    int        preserve_mfg_mac;
    int        auto_profile;
    uint32_t   push_tel_ms;
    char       sd_log_path[64];
    char       cur_mark[CAP_MARK_MAX];
    char       key_source[16];
    int        have_priv_phone;
    int        have_priv_dev;
    uint8_t    priv_phone[32];
    uint8_t    priv_dev[32];

    /* Local peripheral GATT state */
    int        gatt_ready;
    int        cmd_chr;
    int        tel_chr;
    int        phone_conn;
    int        phone_sub;
    uint8_t    phone_addr[6];
    int        phone_mtu;

    /* Central connection to real Anker device (mitm / passthrough) */
    int        dev_conn;
    int        dev_connecting;
    int        dev_ready;
    uint8_t    dev_addr[6];
    int        dev_cmd_chr;
    int        dev_tel_chr;
    int        dev_mtu;
    uint32_t   dev_retry_ms;
    uint32_t   last_tel_ms;
    uint8_t    cloned_mfg[31];
    uint8_t    cloned_mfg_len;

    /* Counters */
    uint32_t   rx_phone_pkts;
    uint32_t   rx_dev_pkts;
    uint32_t   frames_total;
    uint32_t   frames_unknown;
    uint32_t   tx_drops;
    uint32_t   sd_written_total;
    uint32_t   sd_dropped_total;
} S;

/* ---- Codec vtable bridging anker_sim_proto -> pex_codec_* ---- */

static int cb_frame_parse(const uint8_t *buf, size_t len, anker_sim_frame_t *out) {
    pex_codec_frame_t f;
    int r = pex_codec_frame_parse(buf, len, &f);
    if (r != 1) { return r; }
    out->version = f.version;
    out->slave_id = f.slave_id;
    out->function_type = f.function_type;
    out->encrypted = f.encrypted;
    out->fragmented = f.fragmented;
    out->is_response = f.is_response;
    out->frag_index = f.frag_index;
    out->frag_count = f.frag_count;
    out->checksum_ok = f.checksum_ok;
    out->length_ok = f.length_ok;
    out->opcode = f.opcode;
    out->payload_len = f.payload_len;
    out->payload = f.payload;
    return 1;
}

static int cb_frame_build(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                          const uint8_t *payload, size_t n, uint8_t *out, size_t cap) {
    return pex_codec_frame_build(ft, op, enc, slave_id, payload, n, out, cap);
}

static void cb_reasm_reset(void *st) {
    pex_codec_reasm_reset(st);
}

static int cb_reasm_push(void *st, const anker_sim_frame_t *f,
                         const uint8_t **out, size_t *outlen) {
    pex_codec_frame_t pf;
    memset(&pf, 0, sizeof pf);
    pf.version = f->version;
    pf.slave_id = f->slave_id;
    pf.function_type = f->function_type;
    pf.encrypted = f->encrypted;
    pf.fragmented = f->fragmented;
    pf.is_response = f->is_response;
    pf.frag_index = f->frag_index;
    pf.frag_count = f->frag_count;
    pf.checksum_ok = f->checksum_ok;
    pf.length_ok = f->length_ok;
    pf.opcode = f->opcode;
    pf.payload_len = f->payload_len;
    pf.payload = f->payload;
    return pex_codec_reasm_push(st, &pf, out, outlen);
}

static int cb_tlv_next(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
    pex_codec_tlv_t t;
    int r = pex_codec_tlv_next(body, len, &t);
    if (r != 1) { return r; }
    out->tag = t.tag;
    out->type = t.type;
    out->type_byte = t.type_byte;
    out->raw_len = t.raw_len;
    out->val_len = t.val_len;
    out->ival = t.ival;
    out->raw = t.raw;
    out->val = t.val;
    return 1;
}

static int cb_tlv_neg(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
    pex_codec_tlv_t t;
    int r = pex_codec_tlv_neg(body, len, &t);
    if (r != 1) { return r; }
    out->tag = t.tag;
    out->type = t.type;
    out->type_byte = t.type_byte;
    out->raw_len = t.raw_len;
    out->val_len = t.val_len;
    out->ival = t.ival;
    out->raw = t.raw;
    out->val = t.val;
    return 1;
}

static int cb_tlv_build(const anker_sim_spec_t *specs, size_t n, uint8_t *out, size_t cap) {
    size_t pos = 0;
    for (size_t i = 0; i < n; i++) {
        pex_codec_spec_t ps;
        ps.tag = specs[i].tag;
        ps.enc = specs[i].enc;
        ps.type_byte = specs[i].type_byte;
        ps.ival = specs[i].ival;
        ps.data = specs[i].data;
        ps.data_len = specs[i].data_len;
        int w = pex_codec_tlv_build(&ps, 1, out + pos, cap - pos);
        if (w < 0) { return -1; }
        pos += (size_t)w;
    }
    return (int)pos;
}

static int cb_pubkey(const uint8_t d[32], uint8_t xy[64]) {
    return pex_codec_pubkey(d, xy);
}

static int cb_ecdh(const uint8_t d[32], const uint8_t *peer, size_t peer_len, uint8_t Z[32]) {
    return pex_codec_ecdh(d, peer, peer_len, Z);
}

static int cb_kdf(const uint8_t Z[32], uint8_t *out, size_t outlen) {
    return pex_codec_kdf(Z, out, outlen);
}

static int cb_account_key(const char *id, uint8_t key[32], uint8_t iv[16]) {
    return pex_codec_account_key(id, key, iv);
}

static int cb_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t iv[16],
                  const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen) {
    return pex_codec_cbc(encrypt, key, keylen, iv, in, n, out, cap, outlen);
}

static int cb_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                          const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                          uint8_t *out, size_t cap) {
    return pex_codec_gcm_encrypt(key, keylen, iv12, aad, aad_len, pt, n, out, cap);
}

static int cb_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                          const uint8_t *body, size_t n, uint8_t *out, size_t cap) {
    return pex_codec_gcm_decrypt(key, keylen, iv12, body, n, out, cap);
}

static void cb_ghash(const uint8_t H[16], const uint8_t *aad, size_t aad_len,
                     const uint8_t *ct, size_t ct_len, uint8_t out[16]) {
    pex_codec_ghash(H, aad, aad_len, ct, ct_len, out);
}

static const anker_sim_crypto_t PEX_CRYPTO = {
    .frame_parse = cb_frame_parse,
    .frame_build = cb_frame_build,
    .reasm_reset = cb_reasm_reset,
    .reasm_push  = cb_reasm_push,
    .tlv_next    = cb_tlv_next,
    .tlv_neg     = cb_tlv_neg,
    .tlv_build   = cb_tlv_build,
    .pubkey      = cb_pubkey,
    .ecdh        = cb_ecdh,
    .kdf         = cb_kdf,
    .account_key = cb_account_key,
    .cbc         = cb_cbc,
    .gcm_encrypt = cb_gcm_encrypt,
    .gcm_decrypt = cb_gcm_decrypt,
    .ghash       = cb_ghash,
};

/* ---- Utility helpers ---- */

static void set_str(char *dst, size_t cap, const char *src) {
    if (!dst || !cap) { return; }
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) { n = cap - 1; }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

static int hex_decode(const char *s, uint8_t *out, size_t cap) {
    if (!s || !out) { return -1; }
    size_t n = 0;
    while (*s) {
        while (*s == ' ' || *s == ':' || *s == '-') { s++; }
        if (!*s) { break; }
        int hi = hex_nibble(s[0]);
        int lo = s[1] ? hex_nibble(s[1]) : -1;
        if (hi < 0 || lo < 0 || n >= cap) { return -1; }
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return (int)n;
}

static uint32_t cur_epoch(void) {
    int64_t t = pex_sys_time();
    if (t > 1700000000LL) { return (uint32_t)t; }
    return 1700000000u + (pex_ms() / 1000u);
}

static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    return rc;
}

static int psram_available(size_t need) {
    if (pex_has(PEX_GROUP_PSRAM) >= 0x00010000u &&
        pex_avail(pex_psram_info) && pex_avail(pex_psram_alloc)) {
        pex_psram_info_t pi;
        if (pex_psram_info(&pi) == PEX_OK && pi.present && pi.largest_free >= need) {
            return 1;
        }
    }
    return 0;
}

static void derive_ephemeral_scalar(uint8_t out[32], uint8_t salt) {
    uint8_t uid[16];
    memset(uid, 0, sizeof uid);
    int ulen = 0;
    if (pex_has(PEX_GROUP_BOARD) >= 0x00010000u && pex_avail(pex_board_uid)) {
        ulen = pex_board_uid(uid, sizeof uid);
        if (ulen < 0) { ulen = 0; }
    }
    uint64_t t = pex_us();
    uint32_t st = 0x811c9dc5u ^ (uint32_t)salt ^ (uint32_t)t ^ (uint32_t)(t >> 32);
    for (int i = 0; i < ulen; i++) {
        st ^= uid[i];
        st *= 0x01000193u;
    }
    for (int i = 0; i < 32; i++) {
        st ^= (uint32_t)(i * 37u + salt * 131u);
        st = (st << 7) | (st >> 25);
        st *= 0x01000193u;
        out[i] = (uint8_t)(st & 0xffu);
    }
    out[0] &= 0x3Fu;
    out[31] |= 0x01u;
}

static void derive_default_mac(uint8_t mac[6]) {
    uint8_t uid[16];
    memset(uid, 0, sizeof uid);
    int ulen = 0;
    if (pex_has(PEX_GROUP_BOARD) >= 0x00010000u && pex_avail(pex_board_uid)) {
        ulen = pex_board_uid(uid, sizeof uid);
    }
    if (ulen >= 6) {
        memcpy(mac, uid, 6);
    } else {
        uint64_t t = pex_us();
        mac[0] = 0xDA; mac[1] = 0x17; mac[2] = 0x61;
        mac[3] = (uint8_t)(t & 0xffu);
        mac[4] = (uint8_t)((t >> 8) & 0xffu);
        mac[5] = (uint8_t)((t >> 16) & 0xffu);
    }
    /* Static random BLE address: top 2 bits of MSB set; ensure lower 46 bits are
     * neither all-0 nor all-1 (required by BLE spec & ESP32 NimBLE). */
    mac[0] = (uint8_t)((mac[0] & 0x3Fu) | 0xC0u);
    mac[5] = (uint8_t)((mac[5] & 0xFCu) | 0x02u);
}

static void load_keys_from_secret_or_ephemeral(void) {
    if (!S.dyn) { return; }
    if (!S.have_priv_phone) {
        char hex[96];
        int n = pex_sys_secret("anker", "priv_key", hex, sizeof hex);
        if (n >= 64 && hex_decode(hex, S.priv_phone, 32) == 32) {
            S.have_priv_phone = 1;
            set_str(S.key_source, sizeof S.key_source, "secret");
        } else {
            derive_ephemeral_scalar(S.priv_phone, 0x11);
            S.have_priv_phone = 1;
            set_str(S.key_source, sizeof S.key_source, "ephemeral");
        }
    }
    if (!S.have_priv_dev) {
        derive_ephemeral_scalar(S.priv_dev, 0x29);
        S.have_priv_dev = 1;
    }
    anker_sim_set_keys(&S.dyn->ctx, S.priv_phone, S.priv_dev);

    if (!S.dyn->ctx.user_id[0]) {
        char uid[64];
        if (pex_sys_secret("anker", "user_id", uid, sizeof uid) > 0) {
            anker_sim_set_user_id(&S.dyn->ctx, uid);
        }
    }
}

/* ---- TX Queue Helpers ---- */

static void txq_clear(txq_t *q) {
    if (!q) { return; }
    q->head = q->tail = q->count = 0;
    q->busy_since = 0;
}

static int txq_push_cb(void *arg, const uint8_t *frag, size_t len) {
    txq_t *q = (txq_t *)arg;
    if (!q || !frag || !len || len > TXQ_MAX) { return -1; }
    if (q->count >= TXQ_SLOTS) {
        S.tx_drops++;
        return -1;
    }
    txq_pkt_t *slot = &q->slots[q->tail];
    memcpy(slot->data, frag, len);
    slot->len = (uint16_t)len;
    q->tail = (uint8_t)((q->tail + 1) % TXQ_SLOTS);
    q->count++;
    return 0;
}

static int queue_frame_for_phone(const uint8_t *frame, size_t len) {
    if (!S.dyn || !S.phone_conn || !len) { return 0; }
    size_t max_pkt = (S.phone_mtu > 23 ? (size_t)(S.phone_mtu - 3) : 20u);
    /* Cap peripheral notify packets at 180B so iOS CoreBluetooth (185B ATT MTU)
     * never drops oversized notifications even when BTstack reports local MTU 255. */
    if (max_pkt > 180) { max_pkt = 180; }
    if (S.dyn->ctx.mode == ANKER_SIM_MODE_PASSTHROUGH && len <= max_pkt) {
        return txq_push_cb(&S.dyn->phone_tx, frame, len);
    }
    return anker_sim_fragment_frame(frame, len, max_pkt, txq_push_cb, &S.dyn->phone_tx);
}

static int queue_frame_for_dev(const uint8_t *frame, size_t len) {
    if (!S.dyn || !S.dev_ready || !len) { return 0; }
    size_t max_pkt = (S.dev_mtu > 23 ? (size_t)(S.dev_mtu - 3) : 20u);
    if (max_pkt > 244) { max_pkt = 244; }
    if (S.dyn->ctx.mode == ANKER_SIM_MODE_PASSTHROUGH && len <= max_pkt) {
        return txq_push_cb(&S.dyn->dev_tx, frame, len);
    }
    return anker_sim_fragment_frame(frame, len, max_pkt, txq_push_cb, &S.dyn->dev_tx);
}

static void pump_tx_queues(void) {
    if (!S.dyn) { return; }
    uint32_t now = pex_ms();

    txq_t *pq = &S.dyn->phone_tx;
    while (pq->count > 0 && S.phone_conn && S.tel_chr >= 0) {
        if (!S.phone_sub) {
            if (!pq->busy_since) { pq->busy_since = now; }
            if (now - pq->busy_since > 4000u) { txq_clear(pq); }
            break;
        }
        txq_pkt_t *p = &pq->slots[pq->head];
        int rc = pex_gatt_notify(S.phone_addr, S.tel_chr, p->data, p->len);
        if (rc == PEX_EAGAIN || rc == PEX_EBUSY) {
            if (!pq->busy_since) { pq->busy_since = now; }
            if (now - pq->busy_since > 2000u) {
                S.tx_drops++;
                pq->head = (uint8_t)((pq->head + 1) % TXQ_SLOTS);
                pq->count--;
                pq->busy_since = 0;
            }
            break;
        }
        if (rc < 0) {
            S.tx_drops++;
            pex_log(PEX_LOG_WARN, "anker_sim: phone notify err=%d len=%u", rc, (unsigned)p->len);
        }
        pq->busy_since = 0;
        pq->head = (uint8_t)((pq->head + 1) % TXQ_SLOTS);
        pq->count--;
    }

    txq_t *dq = &S.dyn->dev_tx;
    while (dq->count > 0 && S.dev_ready && S.dev_cmd_chr >= 0) {
        txq_pkt_t *p = &dq->slots[dq->head];
        int rc = pex_bt_write(S.dev_addr, S.dev_cmd_chr, p->data, p->len, 1, 0);
        if (rc == PEX_EBUSY || rc == PEX_EAGAIN) {
            if (!dq->busy_since) { dq->busy_since = now; }
            if (now - dq->busy_since > 2000u) {
                S.tx_drops++;
                dq->head = (uint8_t)((dq->head + 1) % TXQ_SLOTS);
                dq->count--;
                dq->busy_since = 0;
            }
            break;
        }
        dq->busy_since = 0;
        dq->head = (uint8_t)((dq->head + 1) % TXQ_SLOTS);
        dq->count--;
    }
}

/* ---- Lazy Async SD JSONL Logger ---- */

static void sd_pump(void);

static int sd_ensure_alloc(void) {
    if (S.sd) { return 0; }
    if (psram_available(sizeof(sd_logger_t))) {
        S.sd = (sd_logger_t *)pex_psram_alloc(sizeof *S.sd);
        if (S.sd) { S.sd_in_psram = 1; }
    }
    if (!S.sd) {
        S.sd = (sd_logger_t *)pex_alloc_long(sizeof *S.sd);
        S.sd_in_psram = 0;
    }
    if (!S.sd) { return -1; }
    memset(S.sd, 0, sizeof *S.sd);
    S.sd->fd = -1;
    return 0;
}

static void sd_free(void) {
    if (!S.sd) { return; }
    if (S.sd->fd >= 0) { pex_fs_close(S.sd->fd); S.sd->fd = -1; }
    if (S.sd_in_psram && pex_avail(pex_psram_free)) { pex_psram_free(S.sd); }
    else { pex_free(S.sd); }
    S.sd = NULL;
    S.sd_in_psram = 0;
}

static void sd_on_write(void *arg, int rc) {
    (void)arg;
    if (!S.sd) { return; }
    S.sd->writing = 0;
    if (rc >= 0) {
        S.sd->written_lines++;
        S.sd_written_total++;
        if (S.sd->count > 0) {
            S.sd->head = (uint8_t)((S.sd->head + 1) % SDQ_SLOTS);
            S.sd->count--;
        }
        sd_pump();
    } else {
        if (S.sd->fd >= 0) { pex_fs_close(S.sd->fd); S.sd->fd = -1; }
    }
}

static void sd_on_open(void *arg, int rc) {
    (void)arg;
    if (!S.sd) { return; }
    S.sd->opening = 0;
    if (rc >= 0) {
        S.sd->fd = rc;
        sd_pump();
    } else {
        S.sd->fd = -1;
    }
}

static void sd_pump(void) {
    if (!S.sd || !S.sd_log_path[0]) { return; }
    if (S.sd->count == 0 || S.sd->writing || S.sd->opening) { return; }
    if (S.sd->fd < 0) {
        S.sd->opening = 1;
        int rc = pex_fs_open(S.sd_log_path, PEX_FS_APPEND, sd_on_open, NULL);
        if (rc >= 0) {
            S.sd->opening = 0;
            S.sd->fd = rc;
        } else if (rc != PEX_EPENDING && rc != PEX_EAGAIN) {
            S.sd->opening = 0;
            return;
        } else {
            return;
        }
    }
    S.sd->writing = 1;
    int rc = pex_fs_write(S.sd->fd, S.sd->lines[S.sd->head], S.sd->lens[S.sd->head], sd_on_write, NULL);
    if (rc >= 0) {
        S.sd->writing = 0;
        S.sd->written_lines++;
        S.sd_written_total++;
        S.sd->head = (uint8_t)((S.sd->head + 1) % SDQ_SLOTS);
        S.sd->count--;
    } else if (rc != PEX_EPENDING && rc != PEX_EAGAIN) {
        S.sd->writing = 0;
        pex_fs_close(S.sd->fd);
        S.sd->fd = -1;
    }
}

static void sd_queue_line(const char *json, size_t len) {
    if (!S.sd_log_path[0] || !json || !len) { return; }
    if (sd_ensure_alloc() != 0) {
        S.sd_dropped_total++;
        return;
    }
    if (S.sd->count >= SDQ_SLOTS || len + 1 >= SDQ_LINE) {
        S.sd->dropped_lines++;
        S.sd_dropped_total++;
        return;
    }
    memcpy(S.sd->lines[S.sd->tail], json, len);
    S.sd->lines[S.sd->tail][len] = '\n';
    S.sd->lens[S.sd->tail] = (uint16_t)(len + 1);
    S.sd->tail = (uint8_t)((S.sd->tail + 1) % SDQ_SLOTS);
    S.sd->count++;
    sd_pump();
}

static void sd_close(void) {
    if (!S.sd) { return; }
    if (S.sd->fd >= 0) { pex_fs_close(S.sd->fd); S.sd->fd = -1; }
    S.sd->opening = 0;
    S.sd->writing = 0;
    S.sd->head = S.sd->tail = S.sd->count = 0;
}

/* ---- JSON Serialization & Capture Ring ---- */

static void write_decoded_json(pex_jw_t *w, uint32_t seq, uint32_t ts_ms,
                               const anker_sim_decoded_t *d, const char *mark) {
    char op_hex[8];
    pex_snprintf(op_hex, sizeof op_hex, "0x%04x", (unsigned)d->opcode);
    pex_jw_obj(w, NULL);
    pex_jw_int(w, "seq", (int64_t)seq);
    pex_jw_int(w, "ts_ms", (int64_t)ts_ms);
    if (S.dyn && S.dyn->ctx.profile) {
        pex_jw_str(w, "profile", S.dyn->ctx.profile->code);
        pex_jw_str(w, "product_type", S.dyn->ctx.product_type);
    }
    pex_jw_str(w, "dir", anker_sim_dir_name((anker_sim_dir_t)d->dir));
    pex_jw_int(w, "ft", (int64_t)d->ft);
    pex_jw_int(w, "op", (int64_t)d->opcode);
    pex_jw_str(w, "op_hex", op_hex);
    pex_jw_str(w, "op_name", d->op_name ? d->op_name : "unknown");
    pex_jw_bool(w, "known", d->known_op);
    pex_jw_bool(w, "enc", d->encrypted);
    pex_jw_bool(w, "rsp", d->is_response);
    pex_jw_bool(w, "dec_ok", d->decrypt_ok);
    pex_jw_str(w, "cipher", anker_sim_cipher_name((anker_sim_cipher_t)d->cipher));
    if (d->has_status) { pex_jw_int(w, "status", (int64_t)d->status); }
    pex_jw_int(w, "unknown_tags", (int64_t)d->unknown_tag_count);
    if (mark && mark[0]) { pex_jw_str(w, "mark", mark); }
    pex_jw_hex(w, "pt_hex", d->pt, d->pt_len);
    pex_jw_arr(w, "tlvs");
    if (d->pt_len <= 512) {
        for (uint8_t i = 0; i < d->tlv_count; i++) {
            const anker_sim_tlv_t *t = &d->tlvs[i];
            char th[8];
            pex_snprintf(th, sizeof th, "0x%02x", (unsigned)t->tag);
            pex_jw_obj(w, NULL);
            pex_jw_str(w, "tag", th);
            pex_jw_int(w, "tag_n", (int64_t)t->tag);
            if (t->tag_name) { pex_jw_str(w, "name", t->tag_name); }
            pex_jw_bool(w, "known", t->known_tag);
            pex_jw_str(w, "type", anker_sim_tlv_type_name(t->type));
            if (t->type == 1 || t->type == 2 || t->type == 3) {
                pex_jw_int(w, "val", t->ival);
            } else if (t->type == 0 && t->val && t->val_len > 0) {
                pex_jw_strn(w, "str", (const char *)t->val, t->val_len);
            }
            if (t->val && t->val_len > 0) {
                size_t hl = t->val_len > 64 ? 64 : t->val_len;
                pex_jw_hex(w, "hex", t->val, hl);
            }
            pex_jw_end(w);
        }
    }
    pex_jw_end(w);
    pex_jw_end(w);
}

static void record_and_emit_frame(const anker_sim_decoded_t *d, uint32_t now_ms) {
    if (!S.dyn || !d) { return; }
    uint32_t seq = ++S.next_seq;
    S.frames_total++;
    if (!d->known_op || d->unknown_tag_count > 0) { S.frames_unknown++; }

    if (S.ring && S.ring_cap > 0) {
        cap_rec_t *r = &S.ring[S.ring_head];
        memset(r, 0, sizeof *r);
        r->seq = seq;
        r->ts_ms = now_ms;
        r->is_mark = 0;
        r->dir = d->dir;
        r->ft = d->ft;
        r->encrypted = d->encrypted;
        r->is_response = d->is_response;
        r->cipher = d->cipher;
        r->decrypt_ok = d->decrypt_ok;
        r->known_op = d->known_op;
        r->has_status = d->has_status;
        r->status = d->status;
        r->unknown_tags = d->unknown_tag_count;
        r->tlv_count = d->tlv_count;
        r->opcode = d->opcode;
        r->pt_len = d->pt_len > CAP_PT_MAX ? CAP_PT_MAX : d->pt_len;
        if (r->pt_len) { memcpy(r->pt, d->pt, r->pt_len); }
        memcpy(r->mark, S.cur_mark, sizeof r->mark);
        S.ring_head = (uint16_t)((S.ring_head + 1) % S.ring_cap);
        if (S.ring_count < S.ring_cap) { S.ring_count++; }
    }

    pex_jw_t w;
    pex_jw_init(&w, S.dyn->emit_buf, sizeof S.dyn->emit_buf);
    write_decoded_json(&w, seq, now_ms, d, S.cur_mark);
    int n = pex_jw_finish(&w);
    if (n > 0) {
        pex_bus_emit("anker_sim.frame", S.dyn->emit_buf);
        sd_queue_line(S.dyn->emit_buf, (size_t)n);
    }
}

static void write_status_json(pex_jw_t *w) {
    char mac_s[20], ph_s[20], dev_s[20], tgt_s[20];
    pex_bt_addr_str(S.adv_mac, mac_s);
    pex_bt_addr_str(S.phone_addr, ph_s);
    pex_bt_addr_str(S.dev_addr, dev_s);
    pex_bt_addr_str(S.target_addr, tgt_s);

    pex_jw_obj(w, NULL);
    pex_jw_str(w, "arch", ANKER_SIM_ARCH);
    pex_jw_str(w, "crypto_source", S.use_host_codec ? "host" : "builtin");
    pex_jw_bool(w, "active", S.active);
    pex_jw_str(w, "mode", anker_sim_mode_name(S.cfg_mode));
    if (S.dyn && S.dyn->ctx.profile) {
        const anker_sim_profile_t *pr = S.dyn->ctx.profile;
        pex_jw_str(w, "profile", pr->code);
        pex_jw_str(w, "profile_name", pr->name);
        pex_jw_str(w, "product_type", S.dyn->ctx.product_type);
        pex_jw_int(w, "capability", (int64_t)S.dyn->ctx.capability);
        pex_jw_bool(w, "fam_gcm", S.dyn->ctx.fam_gcm);
        pex_jw_int(w, "max_ac_charge_w", (int64_t)pr->max_ac_charge_w);
        pex_jw_int(w, "max_ac_out_w", (int64_t)pr->max_ac_out_w);
        pex_jw_int(w, "max_solar_w", (int64_t)pr->max_solar_w);
    }
    pex_jw_str(w, "adv_name", S.adv_name);
    pex_jw_str(w, "adv_mac", mac_s);
    pex_jw_bool(w, "adv_addr_public", S.adv_addr_public);
    pex_jw_str(w, "target_addr", S.have_target ? tgt_s : "");
    pex_jw_bool(w, "clone_adv", S.clone_adv);
    pex_jw_bool(w, "preserve_mfg_mac", S.preserve_mfg_mac);
    pex_jw_bool(w, "hold_target", S.hold_target);
    pex_jw_bool(w, "auto_profile", S.auto_profile);
    pex_jw_str(w, "key_source", S.key_source[0] ? S.key_source : "none");
    pex_jw_str(w, "sd_log_path", S.sd_log_path);
    pex_jw_str(w, "mark", S.cur_mark);
    pex_jw_int(w, "push_telemetry_ms", (int64_t)S.push_tel_ms);

    pex_jw_bool(w, "gatt_ready", S.gatt_ready);
    pex_jw_bool(w, "phone_connected", S.phone_conn);
    pex_jw_bool(w, "phone_subscribed", S.phone_sub);
    pex_jw_str(w, "phone_addr", S.phone_conn ? ph_s : "");
    pex_jw_int(w, "phone_mtu", (int64_t)S.phone_mtu);
    pex_jw_str(w, "phone_cipher", S.dyn ? anker_sim_cipher_name((anker_sim_cipher_t)S.dyn->ctx.phone.cipher) : "none");

    pex_jw_bool(w, "dev_connected", S.dev_conn);
    pex_jw_bool(w, "dev_ready", S.dev_ready);
    pex_jw_str(w, "dev_addr", (S.dev_conn || S.dev_connecting) ? dev_s : "");
    pex_jw_int(w, "dev_mtu", (int64_t)S.dev_mtu);
    pex_jw_str(w, "dev_cipher", S.dyn ? anker_sim_cipher_name((anker_sim_cipher_t)S.dyn->ctx.dev.cipher) : "none");

    pex_jw_int(w, "ring_cap", (int64_t)S.ring_cap);
    pex_jw_int(w, "ring_count", (int64_t)S.ring_count);
    pex_jw_bool(w, "ring_psram", S.ring_in_psram);
    pex_jw_int(w, "frames_total", (int64_t)S.frames_total);
    pex_jw_int(w, "frames_unknown", (int64_t)S.frames_unknown);
    pex_jw_int(w, "catalog_count", S.dyn ? (int64_t)S.dyn->ctx.catalog.count : 0);
    pex_jw_int(w, "catalog_unknown", S.dyn ? (int64_t)S.dyn->ctx.catalog.unknown_op_count : 0);
    pex_jw_int(w, "rx_phone_pkts", (int64_t)S.rx_phone_pkts);
    pex_jw_int(w, "rx_dev_pkts", (int64_t)S.rx_dev_pkts);
    pex_jw_int(w, "tx_drops", (int64_t)S.tx_drops);
    pex_jw_int(w, "sd_written", (int64_t)S.sd_written_total);
    pex_jw_int(w, "sd_dropped", (int64_t)S.sd_dropped_total);

    if (S.dyn) {
        if (S.dyn->ctx.captured_user_id[0]) {
            pex_jw_str(w, "captured_user_id", S.dyn->ctx.captured_user_id);
        }
        const anker_sim_state_t *st = &S.dyn->ctx.st;
        pex_jw_obj(w, "sim_state");
        pex_jw_str(w, "serial", st->serial);
        pex_jw_str(w, "fw_ver", st->fw_ver);
        pex_jw_str(w, "sku", st->sku);
        pex_jw_int(w, "bound", (int64_t)st->bound);
        pex_jw_bool(w, "auto_ack", st->auto_ack);
        pex_jw_int(w, "battery_pct", (int64_t)st->battery_pct);
        pex_jw_int(w, "ac_input_w", (int64_t)st->ac_input_power_w);
        pex_jw_int(w, "ac_output_w", (int64_t)st->ac_output_power_w);
        pex_jw_int(w, "solar_input_w", (int64_t)st->solar_input_power_w);
        pex_jw_int(w, "pd1_w", (int64_t)st->pd1_output_power_w);
        pex_jw_int(w, "pd2_w", (int64_t)st->pd2_output_power_w);
        pex_jw_int(w, "ac_charge_power_w", (int64_t)st->ac_charge_power_w);
        pex_jw_bool(w, "ac_output_enabled", st->ac_output_enabled);
        pex_jw_bool(w, "car_output_enabled", st->car_output_enabled);
        pex_jw_int(w, "ambient_light", (int64_t)st->ambient_light);
        pex_jw_bool(w, "screen_enabled", st->screen_enabled);
        pex_jw_int(w, "bms_temp_c", (int64_t)st->bms_temp_major_c);
        pex_jw_end(w);
    }
    pex_jw_end(w);
}

static void emit_state(void) {
    if (!S.dyn) { return; }
    pex_jw_t w;
    pex_jw_init(&w, S.dyn->emit_buf, sizeof S.dyn->emit_buf);
    write_status_json(&w);
    if (pex_jw_finish(&w) > 0) {
        pex_bus_emit("anker_sim.state", S.dyn->emit_buf);
    }
}

/* ---- Peripheral GATT & Advertising Setup ---- */

static int start_advertising(void) {
    if (!S.dyn) { return PEX_ESTATE; }
    if (!S.have_adv_mac) {
        derive_default_mac(S.adv_mac);
        S.have_adv_mac = 1;
    }
    uint8_t use_mac[6];
    memcpy(use_mac, S.adv_mac, 6);
    /* Stop advertising before changing the BLE address so the controller
     * never rejects address updates with Command Disallowed (0x0C). */
    (void)pex_adv_stop();
    if (S.adv_addr_public) {
        int arc = pex_bt_set_addr(use_mac, 0);
        if (arc == PEX_OK) {
            S.adv_addr_public_applied = 1;
        } else {
            pex_log(PEX_LOG_WARN, "anker_sim: public BD_ADDR unsupported (rc=%d), falling back to static random", arc);
            use_mac[0] = (uint8_t)((use_mac[0] & 0x3Fu) | 0xC0u);
            S.adv_addr_public_applied = 0;
            (void)pex_bt_set_addr(use_mac, 1);
        }
    } else {
        use_mac[0] = (uint8_t)((use_mac[0] & 0x3Fu) | 0xC0u);
        if (S.adv_addr_public_applied) {
            static const uint8_t zeros[6] = { 0 };
            (void)pex_bt_set_addr(zeros, 0);
            S.adv_addr_public_applied = 0;
        }
        (void)pex_bt_set_addr(use_mac, 1);
    }
    (void)pex_gatt_name(S.adv_name);

    uint8_t adv[31], scan[31];
    uint16_t adv_len = 0, scan_len = 0;
    int rc;
    if (S.clone_adv && S.cloned_mfg_len >= 12) {
        const uint8_t *mfg_mac = S.preserve_mfg_mac ? (S.cloned_mfg + 3) : use_mac;
        memcpy(S.dyn->ctx.sim_mac, mfg_mac, 6);
        rc = anker_sim_clone_adv(S.cloned_mfg, S.cloned_mfg_len, mfg_mac, S.adv_name,
                                 adv, &adv_len, scan, &scan_len);
    } else {
        memcpy(S.dyn->ctx.sim_mac, use_mac, 6);
        rc = anker_sim_build_adv_for_ctx(&S.dyn->ctx, use_mac, S.adv_name,
                                         adv, &adv_len, scan, &scan_len);
    }
    if (rc != 0) { return PEX_EINVAL; }

    rc = pex_adv_data(adv, adv_len, scan, scan_len);
    if (rc < 0) { return rc; }
    (void)pex_adv_config(PEX_ADV_CONNECTABLE | PEX_ADV_AUTO_RESTART);
    return pex_adv_start(0x0060u, 0x00A0u);
}

static int setup_local_gatt(void) {
    int rc = pex_gatt_begin();
    if (rc < 0) { return rc; }
    rc = pex_gatt_service(ANKER_SIM_SVC_UUID);
    if (rc < 0) { return rc; }

    (void)pex_gatt_set(NULL, 0);
    S.cmd_chr = pex_gatt_characteristic(ANKER_SIM_CMD_UUID, ATT_PROP_WNR | ATT_PROP_WRITE);
    if (S.cmd_chr < 0) { return S.cmd_chr; }

    (void)pex_gatt_set(NULL, 0);
    S.tel_chr = pex_gatt_characteristic(ANKER_SIM_TEL_UUID, ATT_PROP_NOTIFY | ATT_PROP_READ);
    if (S.tel_chr < 0) { return S.tel_chr; }

    rc = pex_gatt_commit();
    if (rc < 0) { return rc; }
    S.gatt_ready = 1;
    return PEX_OK;
}

static void start_dev_connect(void) {
    if (!S.active || (S.cfg_mode == ANKER_SIM_MODE_SIM && !S.hold_target) || !S.have_target) { return; }
    if (S.dev_conn || S.dev_connecting) { return; }
    memcpy(S.dev_addr, S.target_addr, 6);
    S.dev_cmd_chr = S.dev_tel_chr = -1;
    S.dev_ready = 0;
    int rc = pex_bt_connect(S.dev_addr);
    if (rc == PEX_OK) {
        S.dev_conn = 1;
        S.dev_connecting = 0;
    } else if (rc == PEX_EPENDING) {
        S.dev_connecting = 1;
    } else {
        S.dev_retry_ms = pex_ms() + 3000u;
    }
}

static void apply_auto_profile_from_adv(const anker_adv_t *info, const char *dev_name) {
    if (!S.dyn || !S.auto_profile || !info) { return; }
    const anker_sim_profile_t *pr = anker_sim_profile_by_pt(info->product_type);
    if (pr) {
        anker_sim_set_profile(&S.dyn->ctx, pr);
        /* Keep known profile's fam_gcm (e.g. C1000 B105 sets cap=0x04 but speaks CBC256) */
        (void)anker_sim_set_custom_product(&S.dyn->ctx, info->product_type,
                                           info->capability, pr->fam_gcm);
    } else {
        const anker_sim_profile_t *gen = anker_sim_profile_by_code("GENERIC");
        if (gen) { anker_sim_set_profile(&S.dyn->ctx, gen); }
        (void)anker_sim_set_custom_product(&S.dyn->ctx, info->product_type,
                                           info->capability, info->gcm_hint ? 1 : 0);
    }
    if (dev_name && dev_name[0]) {
        set_str(S.adv_name, sizeof S.adv_name, dev_name);
    } else if (pr) {
        set_str(S.adv_name, sizeof S.adv_name, pr->default_adv_name);
    }
}

static void check_scan_for_target(void) {
    if ((S.cfg_mode == ANKER_SIM_MODE_SIM && !S.hold_target) || !S.dyn) { return; }
    pex_bt_dev_t *devs = S.dyn->scan_devs;
    int n = pex_bt_devices(devs, SCAN_DEV_MAX, NULL, NULL);
    if (n <= 0) { return; }
    for (int i = 0; i < n; i++) {
        int has_ff09 = 0;
        for (int u = 0; u < devs[i].n_uuid16 && u < 4; u++) {
            if (devs[i].uuid16[u] == 0xFF09) { has_ff09 = 1; break; }
        }
        anker_adv_t info;
        int is_anker = anker_adv_identify(devs[i].mfg, devs[i].mfg_len, devs[i].addr,
                                          has_ff09, &info, NULL);

        if (S.have_target && memcmp(devs[i].addr, S.target_addr, 6) == 0) {
            if (is_anker && S.cloned_mfg_len == 0 && devs[i].mfg_len >= 12) {
                memcpy(S.cloned_mfg, devs[i].mfg, devs[i].mfg_len);
                S.cloned_mfg_len = devs[i].mfg_len;
                apply_auto_profile_from_adv(&info, devs[i].name);
                if (S.clone_adv && S.active && !S.phone_conn) {
                    (void)start_advertising();
                }
                emit_state();
            }
            return;
        }
        if (!S.have_target && is_anker) {
            /* Match configured profile's product_type, or accept any Anker when GENERIC */
            int want_any = (S.dyn->ctx.profile && strcmp(S.dyn->ctx.profile->code, "GENERIC") == 0);
            int pt_match = (strcmp(info.product_type, S.dyn->ctx.product_type) == 0);
            if (want_any || pt_match) {
                memcpy(S.target_addr, devs[i].addr, 6);
                S.have_target = 1;
                if (devs[i].mfg_len >= 12) {
                    memcpy(S.cloned_mfg, devs[i].mfg, devs[i].mfg_len);
                    S.cloned_mfg_len = devs[i].mfg_len;
                }
                apply_auto_profile_from_adv(&info, devs[i].name);
                pex_log(PEX_LOG_INFO, "anker_sim: auto-selected target %s (%s)",
                        devs[i].name, info.product_type);
                if (S.clone_adv && S.active && !S.phone_conn) {
                    (void)start_advertising();
                }
                start_dev_connect();
                emit_state();
                return;
            }
        }
    }
}

/* ---- BLE Event Handler ---- */

static void on_bt_event(void *arg, const pex_bt_event_t *ev) {
    (void)arg;
    if (!ev || !S.dyn || !S.active) { return; }
    uint32_t now = pex_ms();

    if (ev->kind == PEX_BT_LOCAL_SUB && ev->chr == S.tel_chr) {
        memcpy(S.phone_addr, ev->addr, 6);
        S.phone_conn = 1;
        S.phone_sub = (ev->status != 0);
        int mtu = pex_bt_mtu(ev->addr);
        /* BTstack le_mtu() only tracks central links and returns 0 for peripheral links;
         * iOS/Android negotiate >= 185 B ATT MTU on connect. */
        if (mtu > S.phone_mtu) { S.phone_mtu = mtu; }
        if (S.phone_mtu < 185) { S.phone_mtu = 185; }
        pex_log(PEX_LOG_INFO, "anker_sim: phone %s TEL notify (mtu=%d)",
                S.phone_sub ? "subscribed" : "unsubscribed", S.phone_mtu);
        emit_state();
        return;
    }

    if (ev->kind == PEX_BT_LOCAL_WRITE && ev->chr == S.cmd_chr) {
        memcpy(S.phone_addr, ev->addr, 6);
        S.phone_conn = 1;
        int mtu = pex_bt_mtu(ev->addr);
        if (mtu > S.phone_mtu) { S.phone_mtu = mtu; }
        if ((int)ev->len + 3 > S.phone_mtu) { S.phone_mtu = (int)ev->len + 3; }
        if (S.phone_mtu < 185) { S.phone_mtu = 185; }
        S.rx_phone_pkts++;

        size_t out_len = 0;
        int out_to_dev = 0;
        int push_tel = 0;
        memset(&S.dyn->scratch_dec_in, 0, sizeof S.dyn->scratch_dec_in);
        memset(&S.dyn->scratch_dec_out, 0, sizeof S.dyn->scratch_dec_out);

        int r = anker_sim_on_phone_rx(&S.dyn->ctx, ev->data, ev->len, now, cur_epoch(),
                                      &S.dyn->scratch_dec_in,
                                      S.dyn->scratch_frame, sizeof S.dyn->scratch_frame, &out_len,
                                      &out_to_dev, &S.dyn->scratch_dec_out, &push_tel);
        if (r == 1) {
            if (S.dyn->scratch_dec_in.ft == ANKER_SIM_FT_CH &&
                (S.dyn->scratch_dec_in.opcode == 0x0040 || S.dyn->scratch_dec_in.opcode == 0x0200)) {
                S.sim_polled = 1;
                S.last_tel_ms = now;
            }
            record_and_emit_frame(&S.dyn->scratch_dec_in, now);
            if (out_len > 0) {
                if (out_to_dev) {
                    (void)queue_frame_for_dev(S.dyn->scratch_frame, out_len);
                } else {
                    (void)queue_frame_for_phone(S.dyn->scratch_frame, out_len);
                    if (S.dyn->scratch_dec_out.pt_len > 0 || S.dyn->scratch_dec_out.opcode) {
                        record_and_emit_frame(&S.dyn->scratch_dec_out, now);
                    }
                }
            }
            if (push_tel && S.cfg_mode == ANKER_SIM_MODE_SIM) {
                int fl = anker_sim_build_telemetry_frame(&S.dyn->ctx, cur_epoch(),
                                                         S.dyn->scratch_frame,
                                                         sizeof S.dyn->scratch_frame,
                                                         &S.dyn->scratch_dec_out);
                if (fl > 0) {
                    (void)queue_frame_for_phone(S.dyn->scratch_frame, (size_t)fl);
                    record_and_emit_frame(&S.dyn->scratch_dec_out, now);
                }
            }
            pump_tx_queues();
        }
        return;
    }

    if (ev->kind == PEX_BT_LINK_UP) {
        int role = pex_bt_role(ev->addr);
        if (role == PEX_BT_ROLE_PERIPHERAL) {
            memcpy(S.phone_addr, ev->addr, 6);
            S.phone_conn = 1;
            S.phone_sub = pex_gatt_subs(ev->addr, S.tel_chr) > 0;
            S.sim_polled = 0;
            int mtu = pex_bt_mtu(ev->addr);
            S.phone_mtu = mtu > 23 ? mtu : 185;
            anker_sim_reset_sessions(&S.dyn->ctx);
            txq_clear(&S.dyn->phone_tx);
            pex_log(PEX_LOG_INFO, "anker_sim: phone connected (mtu=%d)", S.phone_mtu);
            emit_state();
        } else if (S.have_target && memcmp(ev->addr, S.dev_addr, 6) == 0) {
            S.dev_conn = 1;
            S.dev_connecting = 0;
            int mtu = pex_bt_mtu(ev->addr);
            S.dev_mtu = mtu > 0 ? mtu : 23;
            pex_log(PEX_LOG_INFO, "anker_sim: target Anker device connected (mtu=%d)", S.dev_mtu);
            emit_state();
        }
        return;
    }

    if (ev->kind == PEX_BT_READY && S.have_target && memcmp(ev->addr, S.dev_addr, 6) == 0) {
        if (S.cfg_mode == ANKER_SIM_MODE_SIM) {
            /* Holding target link silently to suppress real hardware advertising; do not subscribe/forward */
            S.dev_ready = 1;
            if (!S.phone_conn) {
                (void)start_advertising();
            }
            pex_log(PEX_LOG_INFO, "anker_sim: holding real device link silently (SIM mode)");
            emit_state();
            return;
        }
        S.dev_cmd_chr = pex_bt_find(ev->addr, ANKER_SIM_SVC_UUID, ANKER_SIM_CMD_UUID, 0);
        S.dev_tel_chr = pex_bt_find(ev->addr, ANKER_SIM_SVC_UUID, ANKER_SIM_TEL_UUID, 0);
        int mtu = pex_bt_mtu(ev->addr);
        S.dev_mtu = mtu > 0 ? mtu : 23;
        if (S.dev_cmd_chr >= 0 && S.dev_tel_chr >= 0) {
            (void)pex_bt_subscribe(ev->addr, S.dev_tel_chr, 1);
            S.dev_ready = 1;
            pex_log(PEX_LOG_INFO, "anker_sim: target GATT ready (cmd=%d tel=%d mtu=%d)",
                    S.dev_cmd_chr, S.dev_tel_chr, S.dev_mtu);
        } else {
            pex_log(PEX_LOG_WARN, "anker_sim: target missing Anker 8c850001 service");
        }
        if (!S.phone_conn) {
            (void)start_advertising();
        }
        emit_state();
        return;
    }

    if (ev->kind == PEX_BT_NOTIFY && S.dev_ready &&
        memcmp(ev->addr, S.dev_addr, 6) == 0 && ev->chr == S.dev_tel_chr) {
        S.rx_dev_pkts++;
        size_t out_len = 0;
        memset(&S.dyn->scratch_dec_in, 0, sizeof S.dyn->scratch_dec_in);
        int r = anker_sim_on_dev_rx(&S.dyn->ctx, ev->data, ev->len, now,
                                    &S.dyn->scratch_dec_in,
                                    S.dyn->scratch_frame, sizeof S.dyn->scratch_frame, &out_len);
        if (r == 1) {
            if (S.dyn->scratch_dec_in.ft == ANKER_SIM_FT_CH &&
                (S.dyn->scratch_dec_in.opcode == 0x0040 || S.dyn->scratch_dec_in.opcode == 0x0200)) {
                S.sim_polled = 1;
                S.last_tel_ms = now;
            }
            record_and_emit_frame(&S.dyn->scratch_dec_in, now);
            if (out_len > 0 && S.phone_conn) {
                (void)queue_frame_for_phone(S.dyn->scratch_frame, out_len);
                pump_tx_queues();
            }
        }
        return;
    }

    if (ev->kind == PEX_BT_LINK_DOWN || ev->kind == PEX_BT_FAILED) {
        if (S.phone_conn && memcmp(ev->addr, S.phone_addr, 6) == 0) {
            S.phone_conn = 0;
            S.phone_sub = 0;
            txq_clear(&S.dyn->phone_tx);
            anker_sim_reset_sessions(&S.dyn->ctx);
            pex_log(PEX_LOG_INFO, "anker_sim: phone disconnected");
            emit_state();
        }
        if ((S.dev_conn || S.dev_connecting) && memcmp(ev->addr, S.dev_addr, 6) == 0) {
            S.dev_conn = 0;
            S.dev_connecting = 0;
            S.dev_ready = 0;
            txq_clear(&S.dyn->dev_tx);
            S.dev_retry_ms = now + 3000u;
            pex_log(PEX_LOG_INFO, "anker_sim: target Anker device disconnected");
            emit_state();
        }
    }
}

/* ---- Periodic Tick (20 ms) ---- */

static int on_tick(void *arg) {
    (void)arg;
    if (!S.mod_running) { return PEX_TASK_DONE; }
    if (!S.active || !S.dyn) { return PEX_TASK_AGAIN; }

    pump_tx_queues();
    sd_pump();

    uint32_t now = pex_ms();

    if (S.phone_conn) {
        int m = pex_bt_mtu(S.phone_addr);
        if (m > 0) { S.phone_mtu = m; }
    }
    if (S.dev_conn) {
        int m = pex_bt_mtu(S.dev_addr);
        if (m > 0) { S.dev_mtu = m; }
    }

    if (S.cfg_mode == ANKER_SIM_MODE_SIM && S.push_tel_ms > 0 && S.sim_polled &&
        S.phone_conn && S.phone_sub && S.dyn->ctx.phone.cipher != ANKER_CIP_NONE) {
        if (now - S.last_tel_ms >= S.push_tel_ms) {
            S.last_tel_ms = now;
            int fl = anker_sim_build_telemetry_frame(&S.dyn->ctx, cur_epoch(),
                                                     S.dyn->scratch_frame,
                                                     sizeof S.dyn->scratch_frame,
                                                     &S.dyn->scratch_dec_out);
            if (fl > 0) {
                (void)queue_frame_for_phone(S.dyn->scratch_frame, (size_t)fl);
                record_and_emit_frame(&S.dyn->scratch_dec_out, now);
                pump_tx_queues();
            }
        }
    }

    if ((S.cfg_mode != ANKER_SIM_MODE_SIM || S.hold_target) && !S.dev_conn && !S.dev_connecting) {
        if (!S.have_target) {
            if (now - S.dev_retry_ms >= 2000u) {
                S.dev_retry_ms = now;
                check_scan_for_target();
            }
        } else if ((int32_t)(now - S.dev_retry_ms) >= 0) {
            check_scan_for_target();
            start_dev_connect();
        }
    }

    return PEX_TASK_AGAIN;
}

/* ---- Start / Stop ---- */

static int sim_stop_active(void) {
    S.active = 0;
    (void)pex_adv_stop();
    if (S.adv_addr_public_applied) {
        static const uint8_t zeros[6] = { 0 };
        (void)pex_bt_set_addr(zeros, 0);
        S.adv_addr_public_applied = 0;
    }
    (void)pex_gatt_reset();
    S.gatt_ready = 0;
    S.cmd_chr = S.tel_chr = -1;
    if (S.phone_conn) {
        (void)pex_bt_disconnect(S.phone_addr);
        S.phone_conn = 0;
        S.phone_sub = 0;
    }
    if (S.dev_conn || S.dev_connecting) {
        (void)pex_bt_disconnect(S.dev_addr);
        S.dev_conn = 0;
        S.dev_connecting = 0;
        S.dev_ready = 0;
    }
    if (S.dyn) {
        txq_clear(&S.dyn->phone_tx);
        txq_clear(&S.dyn->dev_tx);
        anker_sim_reset_sessions(&S.dyn->ctx);
    }
    sd_close();
    emit_state();
    return PEX_OK;
}

static int sim_start_active(char *err_buf, size_t err_cap) {
    if (!S.dyn) { return reply_err(err_buf, err_cap, PEX_ENOMEM, "not initialized"); }
    if (S.active) { sim_stop_active(); }

    S.dyn->ctx.mode = S.cfg_mode;
    load_keys_from_secret_or_ephemeral();
    anker_sim_reset_sessions(&S.dyn->ctx);

    int rc = setup_local_gatt();
    if (rc < 0) {
        char reason[96];
        reason[0] = 0;
        (void)pex_gatt_last_error(reason, sizeof reason);
        pex_snprintf(err_buf, err_cap, "local GATT failed (%d): %s", rc,
                     reason[0] ? reason : "check Settings -> BLE peripheral mode");
        return rc;
    }

    if (S.cfg_mode != ANKER_SIM_MODE_SIM || S.hold_target) {
        (void)pex_bt_scan(15000u, 1);
        check_scan_for_target();
    }

    rc = start_advertising();
    if (rc < 0) {
        char reason[96];
        reason[0] = 0;
        (void)pex_gatt_last_error(reason, sizeof reason);
        (void)pex_gatt_reset();
        S.gatt_ready = 0;
        pex_snprintf(err_buf, err_cap, "advertising failed (%d): %s", rc,
                     reason[0] ? reason : "peripheral policy may be disabled");
        return rc;
    }

    S.active = 1;
    S.sim_polled = 0;
    S.last_tel_ms = pex_ms();
    S.dev_retry_ms = pex_ms();
    if ((S.cfg_mode != ANKER_SIM_MODE_SIM || S.hold_target) && S.have_target) {
        start_dev_connect();
    }
    pex_log(PEX_LOG_INFO, "anker_sim[%s]: started mode=%s profile=%s(%s) adv=%s key=%s",
            ANKER_SIM_ARCH, anker_sim_mode_name(S.cfg_mode),
            S.dyn->ctx.profile ? S.dyn->ctx.profile->code : "?",
            S.dyn->ctx.product_type, S.adv_name, S.key_source);
    emit_state();
    return PEX_OK;
}

/* ---- Bus Operations ---- */

static int op_profiles(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_arr(&w, "profiles");
    size_t n = anker_sim_profile_count();
    for (size_t i = 0; i < n; i++) {
        const anker_sim_profile_t *pr = anker_sim_profile_at(i);
        if (!pr) { continue; }
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "code", pr->code);
        pex_jw_str(&w, "product_type", pr->product_type);
        pex_jw_str(&w, "name", pr->name);
        pex_jw_str(&w, "default_adv_name", pr->default_adv_name);
        pex_jw_str(&w, "default_sku", pr->default_sku);
        pex_jw_bool(&w, "fam_gcm", pr->fam_gcm);
        pex_jw_int(&w, "max_ac_charge_w", (int64_t)pr->max_ac_charge_w);
        pex_jw_int(&w, "max_ac_out_w", (int64_t)pr->max_ac_out_w);
        pex_jw_int(&w, "max_solar_w", (int64_t)pr->max_solar_w);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    write_status_json(&w);
    return pex_jw_finish(&w);
}

static int apply_config_params(const char *params, char *err, size_t err_cap) {
    if (!S.dyn) { return reply_err(err, err_cap, PEX_ESTATE, "not initialized"); }
    if (params && params[0]) {
        char s[96];
        int64_t iv = 0;
        int bv = 0;

        /* Apply profile first so subsequent fields (adv_name, product_type, sku, serial) override it */
        if (pex_json_str(params, "profile", s, sizeof s) && s[0]) {
            const anker_sim_profile_t *pr = anker_sim_profile_by_code(s);
            if (!pr) {
                return reply_err(err, err_cap, PEX_EINVAL, "unknown profile code (call anker_sim.profiles)");
            }
            anker_sim_set_profile(&S.dyn->ctx, pr);
            set_str(S.adv_name, sizeof S.adv_name, pr->default_adv_name);
        }
        if (pex_json_str(params, "product_type", s, sizeof s) && s[0]) {
            if (anker_sim_set_custom_product(&S.dyn->ctx, s, -1, -1) != 0) {
                return reply_err(err, err_cap, PEX_EINVAL, "product_type must be 4 hex chars (e.g. B112)");
            }
        }
        if (pex_json_int(params, "capability", &iv)) {
            (void)anker_sim_set_custom_product(&S.dyn->ctx, NULL, (int)iv, -1);
        }
        if (pex_json_bool(params, "fam_gcm", &bv)) {
            (void)anker_sim_set_custom_product(&S.dyn->ctx, NULL, -1, bv ? 1 : 0);
        }
        if (pex_json_int(params, "adv_version", &iv)) {
            S.dyn->ctx.adv_version = (uint8_t)(iv == 1 ? 1 : 2);
        }
        if (pex_json_str(params, "mode", s, sizeof s)) {
            if (strcmp(s, "sim") == 0) { S.cfg_mode = ANKER_SIM_MODE_SIM; }
            else if (strcmp(s, "mitm") == 0) { S.cfg_mode = ANKER_SIM_MODE_MITM; }
            else if (strcmp(s, "passthrough") == 0) { S.cfg_mode = ANKER_SIM_MODE_PASSTHROUGH; }
            else { return reply_err(err, err_cap, PEX_EINVAL, "mode must be sim|mitm|passthrough"); }
            S.dyn->ctx.mode = S.cfg_mode;
        }
        if (pex_json_str(params, "target_addr", s, sizeof s)) {
            if (!s[0]) {
                S.have_target = 0;
                S.cloned_mfg_len = 0;
            } else if (pex_bt_addr(s, S.target_addr) == PEX_OK) {
                S.have_target = 1;
                S.cloned_mfg_len = 0;
            } else {
                return reply_err(err, err_cap, PEX_EINVAL, "invalid target_addr");
            }
        }
        if (pex_json_str(params, "adv_name", s, sizeof s) && s[0]) {
            set_str(S.adv_name, sizeof S.adv_name, s);
        }
        if (pex_json_str(params, "adv_mac", s, sizeof s)) {
            if (!s[0]) { S.have_adv_mac = 0; }
            else if (pex_bt_addr(s, S.adv_mac) == PEX_OK) {
                S.have_adv_mac = 1;
            } else {
                return reply_err(err, err_cap, PEX_EINVAL, "invalid adv_mac");
            }
        }
        if (pex_json_bool(params, "adv_addr_public", &bv)) {
            S.adv_addr_public = bv ? 1 : 0;
        }
        if (pex_json_str(params, "serial", s, sizeof s) && s[0]) {
            set_str(S.dyn->ctx.st.serial, sizeof S.dyn->ctx.st.serial, s);
        }
        if (pex_json_str(params, "fw_ver", s, sizeof s) && s[0]) {
            set_str(S.dyn->ctx.st.fw_ver, sizeof S.dyn->ctx.st.fw_ver, s);
        }
        if (pex_json_str(params, "sku", s, sizeof s) && s[0]) {
            set_str(S.dyn->ctx.st.sku, sizeof S.dyn->ctx.st.sku, s);
        }
        if (pex_json_int(params, "bound", &iv)) {
            S.dyn->ctx.st.bound = (uint8_t)(iv < 0 ? 0 : (iv > 2 ? 2 : iv));
        }
        if (pex_json_bool(params, "auto_ack", &bv)) {
            S.dyn->ctx.st.auto_ack = (uint8_t)(bv ? 1 : 0);
        }
        if (pex_json_bool(params, "clone_adv", &bv)) {
            S.clone_adv = bv ? 1 : 0;
        }
        if (pex_json_bool(params, "preserve_mfg_mac", &bv)) {
            S.preserve_mfg_mac = bv ? 1 : 0;
        }
        if (pex_json_bool(params, "hold_target", &bv)) {
            S.hold_target = bv ? 1 : 0;
        }
        if (pex_json_str(params, "clone_mfg_hex", s, sizeof s)) {
            if (!s[0]) {
                S.cloned_mfg_len = 0;
            } else {
                int ml = hex_decode(s, S.cloned_mfg, sizeof S.cloned_mfg);
                if (ml < 12) {
                    return reply_err(err, err_cap, PEX_EINVAL, "clone_mfg_hex must be >= 24 hex chars");
                }
                S.cloned_mfg_len = (uint8_t)ml;
            }
        }
        if (pex_json_bool(params, "auto_profile", &bv)) {
            S.auto_profile = bv ? 1 : 0;
        }
        if (pex_json_int(params, "push_telemetry_ms", &iv)) {
            S.push_tel_ms = iv < 0 ? 0u : (uint32_t)iv;
        }
        if (pex_json_str(params, "sd_log_path", s, sizeof s)) {
            sd_close();
            set_str(S.sd_log_path, sizeof S.sd_log_path, s);
            if (!S.sd_log_path[0]) { sd_free(); }
        }
        if (pex_json_str(params, "priv_key", s, sizeof s) && s[0]) {
            if (hex_decode(s, S.priv_phone, 32) != 32) {
                return reply_err(err, err_cap, PEX_EINVAL, "priv_key must be 64 hex chars");
            }
            S.have_priv_phone = 1;
            set_str(S.key_source, sizeof S.key_source, "config");
            if (!S.have_priv_dev) { derive_ephemeral_scalar(S.priv_dev, 0x29); S.have_priv_dev = 1; }
            anker_sim_set_keys(&S.dyn->ctx, S.priv_phone, S.priv_dev);
        }
        if (pex_json_str(params, "priv_key_dev", s, sizeof s) && s[0]) {
            if (hex_decode(s, S.priv_dev, 32) != 32) {
                return reply_err(err, err_cap, PEX_EINVAL, "priv_key_dev must be 64 hex chars");
            }
            S.have_priv_dev = 1;
            if (S.have_priv_phone) { anker_sim_set_keys(&S.dyn->ctx, S.priv_phone, S.priv_dev); }
        }
        if (pex_json_str(params, "user_id", s, sizeof s)) {
            anker_sim_set_user_id(&S.dyn->ctx, s);
        }
    }
    return PEX_OK;
}

static int op_config(void *arg, const char *params, char *reply, size_t cap) {
    int rc = apply_config_params(params, reply, cap);
    if (rc < 0) { return rc; }
    emit_state();
    return op_status(arg, NULL, reply, cap);
}

static int op_start(void *arg, const char *params, char *reply, size_t cap) {
    if (params && params[0]) {
        int rc = apply_config_params(params, reply, cap);
        if (rc < 0) { return rc; }
    }
    int rc = sim_start_active(reply, cap);
    if (rc < 0) { return rc; }
    return op_status(arg, NULL, reply, cap);
}

static int op_stop(void *arg, const char *params, char *reply, size_t cap) {
    (void)params;
    sim_stop_active();
    return op_status(arg, NULL, reply, cap);
}

static int op_scan(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!S.dyn) { return reply_err(reply, cap, PEX_ESTATE, "not initialized"); }
    int64_t dur = 0;
    if (params && pex_json_int(params, "duration_ms", &dur) && dur > 0) {
        (void)pex_bt_scan((uint32_t)dur, 1);
    }
    pex_bt_dev_t *devs = S.dyn->scan_devs;
    int n = pex_bt_devices(devs, SCAN_DEV_MAX, NULL, NULL);
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "scanning", pex_bt_scanning());
    pex_jw_arr(&w, "devices");
    for (int i = 0; i < n; i++) {
        int has_ff09 = 0;
        for (int u = 0; u < devs[i].n_uuid16 && u < 4; u++) {
            if (devs[i].uuid16[u] == 0xFF09) { has_ff09 = 1; break; }
        }
        anker_adv_t info;
        if (!anker_adv_identify(devs[i].mfg, devs[i].mfg_len, devs[i].addr, has_ff09, &info, NULL)) {
            continue;
        }
        const anker_sim_profile_t *pr = anker_sim_profile_by_pt(info.product_type);
        char addr_s[20];
        pex_bt_addr_str(devs[i].addr, addr_s);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "addr", addr_s);
        pex_jw_str(&w, "name", devs[i].name);
        pex_jw_int(&w, "rssi", (int64_t)devs[i].rssi);
        pex_jw_str(&w, "product_type", info.product_type);
        pex_jw_str(&w, "profile", pr ? pr->code : "GENERIC");
        pex_jw_str(&w, "model_name", pr ? pr->name : "Unknown Anker Product");
        pex_jw_str(&w, "sku", info.sku);
        pex_jw_bool(&w, "bound", info.bound);
        pex_jw_bool(&w, "gcm_hint", info.gcm_hint);
        pex_jw_hex(&w, "mfg_hex", devs[i].mfg, devs[i].mfg_len);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_set_state(void *arg, const char *params, char *reply, size_t cap) {
    if (!S.dyn) { return reply_err(reply, cap, PEX_ESTATE, "not initialized"); }
    anker_sim_state_t *st = &S.dyn->ctx.st;
    int64_t iv = 0;
    int bv = 0;
    int push = 1;
    if (params && params[0]) {
        char s[40];
        if (pex_json_str(params, "serial", s, sizeof s) && s[0]) {
            set_str(st->serial, sizeof st->serial, s);
        }
        if (pex_json_str(params, "fw_ver", s, sizeof s) && s[0]) {
            set_str(st->fw_ver, sizeof st->fw_ver, s);
        }
        if (pex_json_str(params, "sku", s, sizeof s) && s[0]) {
            set_str(st->sku, sizeof st->sku, s);
        }
        if (pex_json_int(params, "bound", &iv)) {
            st->bound = (uint8_t)(iv < 0 ? 0 : (iv > 2 ? 2 : iv));
        }
        if (pex_json_int(params, "battery_pct", &iv)) { st->battery_pct = (uint8_t)iv; }
        if (pex_json_int(params, "ac_input_w", &iv)) { st->ac_input_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "ac_output_w", &iv)) { st->ac_output_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "solar_input_w", &iv)) { st->solar_input_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "pd1_w", &iv)) { st->pd1_output_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "pd2_w", &iv)) { st->pd2_output_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "usb1_w", &iv)) { st->usb1_output_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "car1_w", &iv)) { st->car1_output_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "ac_charge_power_w", &iv)) { st->ac_charge_power_w = (uint16_t)iv; }
        if (pex_json_int(params, "bms_temp_c", &iv)) { st->bms_temp_major_c = (uint8_t)iv; }
        if (pex_json_int(params, "bms_state_major", &iv)) { st->bms_state_major = (uint8_t)iv; }
        if (pex_json_int(params, "charge_source_state", &iv)) { st->charge_source_state = (uint8_t)iv; }
        if (pex_json_int(params, "remaining_time_tenths_h", &iv)) { st->remaining_time_tenths_h = (uint16_t)iv; }
        if (pex_json_bool(params, "ac_cable_plugged", &bv)) { st->ac_cable_plugged = (uint8_t)(bv ? 1 : 0); }
        else if (pex_json_int(params, "ac_cable_plugged", &iv)) { st->ac_cable_plugged = (uint8_t)iv; }
        if (pex_json_bool(params, "ultra_fast_charging", &bv)) { st->ultra_fast_charging = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_int(params, "ambient_light", &iv)) { st->ambient_light = (uint8_t)iv; }
        if (pex_json_bool(params, "ac_output_enabled", &bv)) { st->ac_output_enabled = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_bool(params, "car_output_enabled", &bv)) { st->car_output_enabled = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_bool(params, "screen_enabled", &bv)) { st->screen_enabled = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_int(params, "backlight_pct", &iv)) { st->backlight_pct = (uint8_t)iv; }
        if (pex_json_int(params, "ability_info", &iv)) { st->ability_info = (uint32_t)iv; }
        if (pex_json_bool(params, "screensaver_enabled", &bv)) { st->screensaver_enabled = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_bool(params, "auto_ack", &bv)) { st->auto_ack = (uint8_t)(bv ? 1 : 0); }
        if (pex_json_bool(params, "push", &bv)) { push = bv; }
    }
    if (push && S.active && S.cfg_mode == ANKER_SIM_MODE_SIM && S.phone_conn && S.phone_sub) {
        int fl = anker_sim_build_telemetry_frame(&S.dyn->ctx, cur_epoch(),
                                                 S.dyn->scratch_frame,
                                                 sizeof S.dyn->scratch_frame,
                                                 &S.dyn->scratch_dec_out);
        if (fl > 0) {
            (void)queue_frame_for_phone(S.dyn->scratch_frame, (size_t)fl);
            record_and_emit_frame(&S.dyn->scratch_dec_out, pex_ms());
            pump_tx_queues();
        }
    }
    emit_state();
    return op_status(arg, NULL, reply, cap);
}

static int op_inject(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!S.dyn || !S.active) { return reply_err(reply, cap, PEX_ESTATE, "anker_sim not active"); }
    if (!params) { return reply_err(reply, cap, PEX_EINVAL, "missing params"); }

    char target[16] = "dev";
    (void)pex_json_str(params, "target", target, sizeof target);
    int to_dev = (strcmp(target, "dev") == 0);

    int64_t ft = ANKER_SIM_FT_CH, op = 0;
    int encrypt = 1;
    (void)pex_json_int(params, "ft", &ft);
    if (!pex_json_int(params, "op", &op) || op < 0 || op > 0x0FFF) {
        return reply_err(reply, cap, PEX_EINVAL, "need op (0..0x0fff)");
    }
    (void)pex_json_bool(params, "encrypt", &encrypt);

    int blen = 0;
    if (pex_json_str(params, "body_hex", S.dyn->inj_hex, sizeof S.dyn->inj_hex) && S.dyn->inj_hex[0]) {
        blen = hex_decode(S.dyn->inj_hex, S.dyn->inj_body, sizeof S.dyn->inj_body);
        if (blen < 0) { return reply_err(reply, cap, PEX_EINVAL, "bad body_hex"); }
    }

    int fl = anker_sim_build_inject(&S.dyn->ctx, to_dev, (uint8_t)ft, (uint16_t)op, encrypt,
                                    S.dyn->inj_body, (size_t)blen,
                                    S.dyn->scratch_frame, sizeof S.dyn->scratch_frame,
                                    &S.dyn->scratch_dec_out);
    if (fl < 0) { return reply_err(reply, cap, PEX_EINVAL, "frame build/encrypt failed"); }

    int qrc = to_dev ? queue_frame_for_dev(S.dyn->scratch_frame, (size_t)fl)
                     : queue_frame_for_phone(S.dyn->scratch_frame, (size_t)fl);
    if (qrc < 0) { return reply_err(reply, cap, PEX_EAGAIN, "tx queue full or peer not ready"); }

    record_and_emit_frame(&S.dyn->scratch_dec_out, pex_ms());
    pump_tx_queues();

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "queued", 1);
    pex_jw_int(&w, "wire_len", (int64_t)fl);
    pex_jw_str(&w, "target", to_dev ? "dev" : "phone");
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_frames(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    int64_t since = 0, limit = 40;
    int unk_only = 0;
    if (params) {
        (void)pex_json_int(params, "since_seq", &since);
        (void)pex_json_int(params, "limit", &limit);
        (void)pex_json_bool(params, "unknown_only", &unk_only);
    }
    if (limit <= 0) { limit = 40; }
    if (limit > 100) { limit = 100; }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "latest_seq", (int64_t)S.next_seq);
    pex_jw_arr(&w, "frames");

    if (S.ring && S.ring_count > 0 && S.dyn) {
        uint16_t start = (uint16_t)((S.ring_head + S.ring_cap - S.ring_count) % S.ring_cap);
        int64_t emitted = 0;
        for (uint16_t i = 0; i < S.ring_count && emitted < limit; i++) {
            const cap_rec_t *r = &S.ring[(start + i) % S.ring_cap];
            if ((int64_t)r->seq <= since) { continue; }
            if (unk_only && !r->is_mark && r->known_op && r->unknown_tags == 0) { continue; }
            if (w.len + 256 + (size_t)r->pt_len * 2 > cap) { break; }
            if (r->is_mark) {
                pex_jw_obj(&w, NULL);
                pex_jw_int(&w, "seq", (int64_t)r->seq);
                pex_jw_int(&w, "ts_ms", (int64_t)r->ts_ms);
                pex_jw_bool(&w, "is_mark", 1);
                pex_jw_str(&w, "mark", r->mark);
                pex_jw_end(&w);
            } else {
                int known = 0;
                const char *opn = anker_sim_opcode_name(&S.dyn->ctx, r->ft, r->opcode, &known);
                char op_hex[8];
                pex_snprintf(op_hex, sizeof op_hex, "0x%04x", (unsigned)r->opcode);
                pex_jw_obj(&w, NULL);
                pex_jw_int(&w, "seq", (int64_t)r->seq);
                pex_jw_int(&w, "ts_ms", (int64_t)r->ts_ms);
                pex_jw_str(&w, "dir", anker_sim_dir_name((anker_sim_dir_t)r->dir));
                pex_jw_int(&w, "ft", (int64_t)r->ft);
                pex_jw_int(&w, "op", (int64_t)r->opcode);
                pex_jw_str(&w, "op_hex", op_hex);
                pex_jw_str(&w, "op_name", opn);
                pex_jw_bool(&w, "known", r->known_op);
                pex_jw_bool(&w, "enc", r->encrypted);
                pex_jw_bool(&w, "rsp", r->is_response);
                pex_jw_bool(&w, "dec_ok", r->decrypt_ok);
                pex_jw_str(&w, "cipher", anker_sim_cipher_name((anker_sim_cipher_t)r->cipher));
                if (r->has_status) { pex_jw_int(&w, "status", (int64_t)r->status); }
                pex_jw_int(&w, "unknown_tags", (int64_t)r->unknown_tags);
                if (r->mark[0]) { pex_jw_str(&w, "mark", r->mark); }
                pex_jw_hex(&w, "pt_hex", r->pt, r->pt_len);
                pex_jw_end(&w);
            }
            emitted++;
        }
    }

    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_catalog(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    if (!S.dyn) { return reply_err(reply, cap, PEX_ESTATE, "not initialized"); }
    const anker_sim_catalog_t *cat = &S.dyn->ctx.catalog;

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "profile", S.dyn->ctx.profile ? S.dyn->ctx.profile->code : "?");
    pex_jw_str(&w, "product_type", S.dyn->ctx.product_type);
    pex_jw_int(&w, "count", (int64_t)cat->count);
    pex_jw_int(&w, "unknown_ops", (int64_t)cat->unknown_op_count);
    pex_jw_arr(&w, "entries");
    for (uint16_t i = 0; i < cat->count; i++) {
        const anker_sim_cat_entry_t *e = &cat->entries[i];
        if (!e->used) { continue; }
        if (w.len + 768 > cap) { break; }
        int known = 0;
        const char *opn = anker_sim_opcode_name(&S.dyn->ctx, e->ft, e->opcode, &known);
        char op_hex[8];
        pex_snprintf(op_hex, sizeof op_hex, "0x%04x", (unsigned)e->opcode);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "dir", anker_sim_dir_name((anker_sim_dir_t)e->dir));
        pex_jw_int(&w, "ft", (int64_t)e->ft);
        pex_jw_int(&w, "op", (int64_t)e->opcode);
        pex_jw_str(&w, "op_hex", op_hex);
        pex_jw_str(&w, "op_name", opn);
        pex_jw_bool(&w, "known", e->known_op);
        pex_jw_bool(&w, "enc", e->encrypted_seen);
        pex_jw_int(&w, "count", (int64_t)e->count);
        pex_jw_int(&w, "first_ms", (int64_t)e->first_ms);
        pex_jw_int(&w, "last_ms", (int64_t)e->last_ms);
        pex_jw_int(&w, "last_status", (int64_t)e->last_status);
        pex_jw_arr(&w, "tags");
        for (int t = 0; t < 256; t++) {
            if (e->tags_bitmap[t >> 3] & (1u << (t & 7))) {
                char th[8];
                pex_snprintf(th, sizeof th, "0x%02x", t);
                pex_jw_str(&w, NULL, th);
            }
        }
        pex_jw_end(&w);
        pex_jw_arr(&w, "unknown_tags");
        for (int t = 0; t < 256; t++) {
            if (e->unk_bitmap[t >> 3] & (1u << (t & 7))) {
                char th[8];
                pex_snprintf(th, sizeof th, "0x%02x", t);
                pex_jw_str(&w, NULL, th);
            }
        }
        pex_jw_end(&w);
        if (e->sample_len > 0) {
            pex_jw_hex(&w, "sample_hex", e->sample_pt, e->sample_len);
        }
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_mark(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!S.dyn) { return reply_err(reply, cap, PEX_ESTATE, "not initialized"); }
    char label[CAP_MARK_MAX];
    label[0] = 0;
    if (params) { (void)pex_json_str(params, "label", label, sizeof label); }
    memcpy(S.cur_mark, label, sizeof S.cur_mark);

    uint32_t seq = ++S.next_seq;
    uint32_t now = pex_ms();
    if (S.ring && S.ring_cap > 0) {
        cap_rec_t *r = &S.ring[S.ring_head];
        memset(r, 0, sizeof *r);
        r->seq = seq;
        r->ts_ms = now;
        r->is_mark = 1;
        memcpy(r->mark, label, sizeof r->mark);
        S.ring_head = (uint16_t)((S.ring_head + 1) % S.ring_cap);
        if (S.ring_count < S.ring_cap) { S.ring_count++; }
    }

    pex_jw_t w;
    pex_jw_init(&w, S.dyn->emit_buf, sizeof S.dyn->emit_buf);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "seq", (int64_t)seq);
    pex_jw_int(&w, "ts_ms", (int64_t)now);
    pex_jw_bool(&w, "is_mark", 1);
    pex_jw_str(&w, "label", label);
    if (S.dyn->ctx.profile) {
        pex_jw_str(&w, "profile", S.dyn->ctx.profile->code);
        pex_jw_str(&w, "product_type", S.dyn->ctx.product_type);
    }
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    if (n > 0) {
        pex_bus_emit("anker_sim.mark", S.dyn->emit_buf);
        sd_queue_line(S.dyn->emit_buf, (size_t)n);
    }

    pex_snprintf(reply, cap, "{\"seq\":%u,\"ts_ms\":%u}", (unsigned)seq, (unsigned)now);
    return (int)strlen(reply);
}

static int op_clear(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    S.ring_head = 0;
    S.ring_count = 0;
    S.frames_total = 0;
    S.frames_unknown = 0;
    S.cur_mark[0] = 0;
    if (S.dyn) { anker_sim_catalog_clear(&S.dyn->ctx.catalog); }
    emit_state();
    pex_snprintf(reply, cap, "{\"cleared\":true}");
    return (int)strlen(reply);
}

/* ---- Module Lifecycle ---- */

static void free_allocs(void) {
    sd_free();
    if (S.ring) {
        if (S.ring_in_psram && pex_avail(pex_psram_free)) { pex_psram_free(S.ring); }
        else { pex_free(S.ring); }
        S.ring = NULL;
        S.ring_cap = 0;
        S.ring_in_psram = 0;
    }
    if (S.dyn) {
        if (S.dyn_in_psram && pex_avail(pex_psram_free)) { pex_psram_free(S.dyn); }
        else { pex_free(S.dyn); }
        S.dyn = NULL;
        S.dyn_in_psram = 0;
    }
}

static int alloc_buffers(void) {
    if (psram_available(sizeof(sim_dyn_t))) {
        S.dyn = (sim_dyn_t *)pex_psram_alloc(sizeof *S.dyn);
        if (S.dyn) { S.dyn_in_psram = 1; }
    }
    if (!S.dyn) {
        S.dyn = (sim_dyn_t *)pex_alloc_long(sizeof *S.dyn);
        S.dyn_in_psram = 0;
    }
    if (!S.dyn) { return PEX_ENOMEM; }
    memset(S.dyn, 0, sizeof *S.dyn);
    S.use_host_codec = (pex_has(PEX_GROUP_CODEC) >= 0x00010000u &&
                        pex_avail(pex_codec_ecdh) && pex_avail(pex_codec_kdf)) ? 1 : 0;
    anker_sim_init(&S.dyn->ctx, S.use_host_codec ? &PEX_CRYPTO : &ANKER_SIM_LOCAL_CRYPTO);

    /* Adaptive capture ring sizing: large in PSRAM, lean on non-PSRAM ESP32-C6 / Pico */
    if (psram_available(sizeof(cap_rec_t) * CAP_PSRAM_SLOTS)) {
        S.ring = (cap_rec_t *)pex_psram_alloc(sizeof(cap_rec_t) * CAP_PSRAM_SLOTS);
        if (S.ring) {
            S.ring_cap = CAP_PSRAM_SLOTS;
            S.ring_in_psram = 1;
        }
    }
    if (!S.ring) {
        pex_mem_stats_t ms;
        memset(&ms, 0, sizeof ms);
        (void)pex_mem_stats(&ms);
        uint16_t want = 0;
        if (ms.pool_largest >= 32768u) { want = CAP_SRAM_SLOTS_MED; }
        else if (ms.pool_largest >= 12288u) { want = CAP_SRAM_SLOTS_LOW; }
        if (want > 0) {
            S.ring = (cap_rec_t *)pex_alloc_long(sizeof(cap_rec_t) * want);
            if (S.ring) {
                S.ring_cap = want;
                S.ring_in_psram = 0;
            }
        }
    }
    return PEX_OK;
}

static void stop_module(void) {
    S.mod_running = 0;
    sim_stop_active();
    if (S.tick_id > 0) { pex_sched_cancel(S.tick_id); S.tick_id = 0; }
    if (S.bt_listen_id > 0) { pex_bt_unlisten(S.bt_listen_id); S.bt_listen_id = 0; }

    pex_bus_op_remove("anker_sim.profiles");
    pex_bus_op_remove("anker_sim.status");
    pex_bus_op_remove("anker_sim.config");
    pex_bus_op_remove("anker_sim.start");
    pex_bus_op_remove("anker_sim.stop");
    pex_bus_op_remove("anker_sim.scan");
    pex_bus_op_remove("anker_sim.set_state");
    pex_bus_op_remove("anker_sim.inject");
    pex_bus_op_remove("anker_sim.frames");
    pex_bus_op_remove("anker_sim.catalog");
    pex_bus_op_remove("anker_sim.mark");
    pex_bus_op_remove("anker_sim.clear");

    if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
        (void)pex_ui_unregister("anker_sim");
    }
    free_allocs();
}

int pex_main(const pex_host_t *host, uint32_t event, void *arg) {
    (void)host; (void)arg;
    if (event == PEX_INIT) {
        memset(&S, 0, sizeof S);
        S.cmd_chr = S.tel_chr = -1;
        S.dev_cmd_chr = S.dev_tel_chr = -1;
        S.cfg_mode = ANKER_SIM_MODE_SIM;
        set_str(S.adv_name, sizeof S.adv_name, "SOLIX C1000");
        S.clone_adv = 1;
        S.auto_profile = 1;
        S.push_tel_ms = 5000u;
        return PEX_OK;
    }
    if (event == PEX_APP_RUN) {
        if (S.mod_running) { return PEX_OK; }
        int rc = alloc_buffers();
        if (rc < 0) { return rc; }

        S.mod_running = 1;
        S.bt_listen_id = pex_bt_listen(NULL, on_bt_event, NULL);
        if (S.bt_listen_id < 0) { stop_module(); return S.bt_listen_id; }
        S.tick_id = pex_sched_every(20u, on_tick, NULL);
        if (S.tick_id < 0) { stop_module(); return S.tick_id; }

        if ((rc = pex_bus_op("anker_sim.profiles", op_profiles, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.status", op_status, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.config", op_config, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.start", op_start, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.stop", op_stop, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.scan", op_scan, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.set_state", op_set_state, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.inject", op_inject, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.frames", op_frames, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.catalog", op_catalog, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.mark", op_mark, NULL)) < 0 ||
            (rc = pex_bus_op("anker_sim.clear", op_clear, NULL)) < 0) {
            stop_module();
            return rc;
        }

        if (pex_avail(pex_bus_declare_events)) {
            static const pex_ev_desc_t k_evs[] = {
                { "anker_sim.frame", PEX_EV_BURST, 0u },
                { "anker_sim.state", PEX_EV_STATE, 0u },
                { "anker_sim.mark",  PEX_EV_STATE, 0u },
            };
            (void)pex_bus_declare_events(k_evs, 3u);
        }

        if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_register)) {
            (void)pex_ui_register("anker_sim", "Anker Sim / MITM", "js/pexui/anker_sim/index.js");
        }
        pex_log(PEX_LOG_INFO, "anker_sim[%s]: ready (crypto=%s ring=%u slots in %s)",
                ANKER_SIM_ARCH, S.use_host_codec ? "host" : "builtin",
                (unsigned)S.ring_cap, S.ring_in_psram ? "PSRAM" : "SRAM");
        return PEX_OK;
    }
    if (event == PEX_APP_STOP || event == PEX_DEINIT) {
        stop_module();
        return PEX_OK;
    }
    return PEX_OK;
}
