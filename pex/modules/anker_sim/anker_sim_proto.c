/*
 * Pure C Multi-Product Anker SOLIX / Prime Simulator & Active MITM Core.
 */
#include "anker_sim_proto.h"
#include <string.h>

/* ---- Negotiation keystream constants (same as anker_wire.c) ---- */
static const uint8_t NEG_KS[67] = {
    0xab, 0x86, 0x3f, 0xd2, 0xe6, 0x3a, 0x29, 0xb2, 0xfe, 0xb4, 0x08, 0xc9, 0x4b, 0x6f, 0x66, 0xd5,
    0x83, 0x79, 0x83, 0xd0, 0x3a, 0xe4, 0xc0, 0x82, 0xf6, 0xef, 0xe0, 0x56, 0x34, 0x51, 0xfb, 0x3e,
    0xd0, 0x9a, 0xcc, 0x47, 0x7e, 0x96, 0xb3, 0x3f, 0xb9, 0x6c, 0x16, 0x09, 0xab, 0xdd, 0xcb, 0x5c,
    0x53, 0x51, 0x2e, 0x51, 0x08, 0x94, 0x4f, 0x9e, 0xab, 0x52, 0x97, 0x5c, 0xed, 0x6d, 0x8c, 0x49,
    0x0c, 0x73, 0x6e
};
static const uint8_t NEG_H[16] = {
    0xc8, 0xad, 0xd2, 0xd2, 0xfc, 0x09, 0x9e, 0xe3, 0xff, 0x84, 0x8b, 0x0f, 0xc8, 0xcd, 0xc7, 0x38
};
static const uint8_t NEG_EJ0[16] = {
    0xbe, 0xfd, 0xec, 0xb8, 0xa8, 0x64, 0x65, 0x30, 0x40, 0xb7, 0x4b, 0xc0, 0x94, 0x1c, 0xac, 0xa2
};
static const uint8_t NEG_AAD[16] = {
    0x33, 0x22, 0x11, 0x00, 0x77, 0x66, 0x55, 0x44, 0xbb, 0xaa, 0x99, 0x88, 0xff, 0xee, 0xdd, 0xcc
};

static void put_le16(uint8_t *d, uint16_t v) {
    d[0] = (uint8_t)(v & 0xffu);
    d[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *d, uint32_t v) {
    d[0] = (uint8_t)(v & 0xffu);
    d[1] = (uint8_t)((v >> 8) & 0xffu);
    d[2] = (uint8_t)((v >> 16) & 0xffu);
    d[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || !cap) { return; }
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) { n = cap - 1; }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void copy_bytes_str(char *dst, size_t cap, const uint8_t *src, size_t len) {
    if (!dst || !cap) { return; }
    if (!src || !len) { dst[0] = 0; return; }
    size_t n = len >= cap ? cap - 1 : len;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ---- Lookup Helpers ---- */

const char *anker_sim_mode_name(anker_sim_mode_t m) {
    switch (m) {
    case ANKER_SIM_MODE_SIM: return "sim";
    case ANKER_SIM_MODE_MITM: return "mitm";
    case ANKER_SIM_MODE_PASSTHROUGH: return "passthrough";
    default: return "unknown";
    }
}

const char *anker_sim_dir_name(anker_sim_dir_t d) {
    switch (d) {
    case ANKER_DIR_P2D: return "p2d";
    case ANKER_DIR_D2P: return "d2p";
    case ANKER_DIR_INJ_P: return "inj_p";
    case ANKER_DIR_INJ_D: return "inj_d";
    default: return "?";
    }
}

const char *anker_sim_cipher_name(anker_sim_cipher_t c) {
    switch (c) {
    case ANKER_CIP_NONE: return "none";
    case ANKER_CIP_ECDH_CBC256: return "cbc256";
    case ANKER_CIP_LEGACY_CBC128: return "cbc128";
    case ANKER_CIP_GCM128: return "gcm128";
    case ANKER_CIP_ACCOUNT: return "account";
    case ANKER_CIP_NEG: return "neg";
    default: return "?";
    }
}

const char *anker_sim_tlv_type_name(uint8_t t) {
    switch (t) {
    case 0: return "string";
    case 1: return "u8";
    case 2: return "u16";
    case 3: return "u32";
    case 4: return "f32";
    case 5: return "bytes";
    default: return "unknown";
    }
}

const char *anker_sim_opcode_name(const anker_sim_ctx_t *ctx, uint8_t ft,
                                  uint16_t opcode, int *known_out) {
    return anker_sim_profile_op_name(ctx ? ctx->profile : NULL, ft, opcode, known_out);
}

const char *anker_sim_tag_name(const anker_sim_ctx_t *ctx, uint8_t ft,
                               uint16_t opcode, uint8_t tag, int *known_out) {
    return anker_sim_profile_tag_name(ctx ? ctx->profile : NULL, ft, opcode, tag, known_out);
}

/* ---- Context Lifecycle & Profiles ---- */

void anker_sim_state_defaults(anker_sim_state_t *st) {
    memset(st, 0, sizeof *st);
    copy_str(st->serial, sizeof st->serial, "A1761SIM00000001");
    copy_str(st->fw_ver, sizeof st->fw_ver, "v1.5.2");
    copy_str(st->chip, sizeof st->chip, "ESP32");
    copy_str(st->sku, sizeof st->sku, "5YX ");
    st->bound = 2;
    st->auto_ack = 1;
    st->battery_pct = 78;
    st->battery_pct_minor = 0;
    st->sub_battery_present = 0;
    st->bms_temp_major_c = 27;
    st->bms_temp_minor_c = 25;
    st->bms_state_major = 0;
    st->bms_state_minor = 0;
    st->charge_source_state = 1;
    st->ac_cable_plugged = 1;
    st->ac_output_enabled = 1;
    st->car_output_enabled = 0;
    st->ambient_light = 0;
    st->screen_enabled = 1;
    st->lcd_brightness = 2;
    st->ac_frequency_hz = 60;
    st->power_saving_mode = 0;
    st->temp_unit = 0;
    st->ultra_fast_charging = 0;
    st->voltage_type = 0;
    st->ac_charge_power_w = 600;
    st->ac_input_power_w = 0;
    st->ac_output_power_w = 120;
    st->solar_input_power_w = 85;
    st->pd1_output_power_w = 30;
    st->pd2_output_power_w = 0;
    st->usb1_output_power_w = 0;
    st->usb2_output_power_w = 0;
    st->usb3_output_power_w = 0;
    st->usb4_output_power_w = 0;
    st->car1_output_power_w = 0;
    st->remaining_time_tenths_h = 64;
    st->screen_timeout_s = 1800;
    st->device_timeout_min = 720;
    st->ac_countdown_s = 0;
    st->car_countdown_s = 0;
    st->fw_num = 1606;
    st->sub_pkg_ver = 100;
    st->port_on[0] = 1; st->port_on[1] = 1; st->port_on[2] = 1;
    st->port_cable[0] = 2; /* 240W */
    st->port_cable[1] = 1; /* 100W */
    st->port_cable[2] = 3; /* none */
    st->screen_off = 1;    /* 1min */
    st->backlight_pct = 80;
    st->charging_protocol = 0; /* AI */
    st->fixed_allocation = 0;  /* C1 priority */
    st->custom_power[0] = 0; st->custom_power[1] = 0;
    st->custom_power[2] = 100; st->custom_power[3] = 40; st->custom_power[4] = 20;
    st->custom_power[5] = 0; st->custom_power[6] = 0; st->custom_power[7] = 0;
    st->custom_mode_number = 0;
    st->direction = 0;     /* up */
    st->language = 0;      /* en */
    st->gyroscope = 1;
    st->ability_info = 0x7Fu; /* all 7 documented abilities enabled for exploration */
    st->screensaver_enabled = 1;
    st->screensaver_type = 0;
    st->screensaver_id = 1;
    st->holiday_id = 0;
}

int anker_sim_set_profile(anker_sim_ctx_t *ctx, const anker_sim_profile_t *prof) {
    if (!ctx || !prof) { return -1; }
    ctx->profile = prof;
    copy_str(ctx->product_type, sizeof ctx->product_type, prof->product_type);
    ctx->adv_version = prof->adv_version ? prof->adv_version : 2;
    ctx->capability = prof->capability;
    ctx->fam_gcm = prof->fam_gcm;

    copy_str(ctx->st.sku, sizeof ctx->st.sku, prof->default_sku);
    copy_str(ctx->st.fw_ver, sizeof ctx->st.fw_ver, prof->default_fw);
    /* Build deterministic default serial "<serial_prefix>0000001" */
    size_t pl = strlen(prof->serial_prefix);
    if (pl > 15) { pl = 15; }
    memcpy(ctx->st.serial, prof->serial_prefix, pl);
    copy_str(ctx->st.serial + pl, sizeof ctx->st.serial - pl, "0000001");

    if (prof->max_ac_charge_w > 0 && ctx->st.ac_charge_power_w > prof->max_ac_charge_w) {
        ctx->st.ac_charge_power_w = prof->max_ac_charge_w;
    }
    return 0;
}

int anker_sim_set_custom_product(anker_sim_ctx_t *ctx, const char *product_type,
                                 int capability, int fam_gcm) {
    if (!ctx) { return -1; }
    if (product_type && product_type[0]) {
        uint8_t ptb[2];
        if (anker_sim_parse_pt_hex(product_type, ptb) != 0) { return -1; }
        /* Uppercase normalize */
        for (int i = 0; i < 4; i++) {
            char ch = product_type[i];
            if (ch >= 'a' && ch <= 'z') { ch = (char)(ch - 32); }
            ctx->product_type[i] = ch;
        }
        ctx->product_type[4] = 0;
    }
    if (capability >= 0) {
        ctx->capability = (uint8_t)(capability & 0xFF);
        if (fam_gcm < 0) { ctx->fam_gcm = (ctx->capability & 0x04) ? 1 : 0; }
    }
    if (fam_gcm >= 0) {
        ctx->fam_gcm = fam_gcm ? 1 : 0;
        if (ctx->fam_gcm) { ctx->capability |= 0x04u; }
        else { ctx->capability &= (uint8_t)~0x04u; }
    }
    return 0;
}

void anker_sim_init(anker_sim_ctx_t *ctx, const anker_sim_crypto_t *crypto) {
    memset(ctx, 0, sizeof *ctx);
    ctx->c = crypto;
    ctx->mode = ANKER_SIM_MODE_SIM;
    anker_sim_state_defaults(&ctx->st);
    anker_sim_set_profile(ctx, anker_sim_profile_at(0)); /* Default A1761 C1000 */
    anker_sim_reset_sessions(ctx);
}

/* Self-contained FF09 fragment reassembler (supports up to 15 fragments & 2KB OTA blocks) */
typedef struct {
    uint16_t opcode;
    uint8_t  expect_count;
    uint16_t have_mask;
    uint16_t len;
    uint8_t  buf[ANKER_SIM_MAX_FRAME];
} sim_reasm_t;

static void sim_reasm_reset(void *st) {
    if (!st) { return; }
    memset(st, 0, sizeof(sim_reasm_t));
}

static int sim_reasm_push(void *st, const anker_sim_frame_t *f,
                          const uint8_t **out, size_t *outlen) {
    if (!st || !f || !out) { return -1; }
    if (!f->fragmented || f->frag_count <= 1) {
        *out = f->payload;
        if (outlen) { *outlen = f->payload_len; }
        return (int)f->payload_len;
    }
    sim_reasm_t *r = (sim_reasm_t *)st;
    if (f->frag_count > 15 || f->frag_index == 0 || f->frag_index > f->frag_count) {
        sim_reasm_reset(r);
        return -1;
    }
    if (f->frag_index == 1 || r->opcode != f->opcode || r->expect_count != f->frag_count) {
        sim_reasm_reset(r);
        r->opcode = f->opcode;
        r->expect_count = f->frag_count;
    }
    uint16_t bit = (uint16_t)(1u << (f->frag_index - 1u));
    if (r->have_mask & bit) { return 0; }
    if ((size_t)r->len + f->payload_len > sizeof r->buf) {
        sim_reasm_reset(r);
        return -1;
    }
    if (f->payload && f->payload_len) {
        memcpy(r->buf + r->len, f->payload, f->payload_len);
        r->len = (uint16_t)(r->len + f->payload_len);
    }
    r->have_mask |= bit;
    uint16_t want = (uint16_t)((1u << r->expect_count) - 1u);
    if (r->have_mask == want) {
        *out = r->buf;
        if (outlen) { *outlen = r->len; }
        int total = (int)r->len;
        r->have_mask = 0;
        r->expect_count = 0;
        r->len = 0;
        return total;
    }
    return 0;
}

static void reset_leg(const anker_sim_crypto_t *c, anker_sim_leg_t *leg) {
    (void)c;
    sim_reasm_reset(leg->reasm);
    memset(leg->peer_pub, 0, sizeof leg->peer_pub);
    leg->peer_pub_len = 0;
    memset(leg->Z, 0, sizeof leg->Z);
    leg->have_z = 0;
    memset(leg->key, 0, sizeof leg->key);
    memset(leg->iv, 0, sizeof leg->iv);
    leg->keylen = 0;
    leg->cipher = ANKER_CIP_NONE;
    leg->fam_gcm = 0;
    leg->slave_id = 0;
}

void anker_sim_reset_sessions(anker_sim_ctx_t *ctx) {
    if (!ctx) { return; }
    reset_leg(ctx->c, &ctx->phone);
    reset_leg(ctx->c, &ctx->dev);
}

void anker_sim_catalog_clear(anker_sim_catalog_t *cat) {
    if (!cat) { return; }
    memset(cat, 0, sizeof *cat);
}

int anker_sim_set_keys(anker_sim_ctx_t *ctx, const uint8_t priv_phone[32],
                       const uint8_t priv_dev[32]) {
    if (!ctx || !ctx->c || !ctx->c->pubkey || !priv_phone) { return -1; }
    memcpy(ctx->phone.priv, priv_phone, 32);
    if (ctx->c->pubkey(ctx->phone.priv, ctx->phone.pub) != 64) {
        ctx->phone.have_pub = 0;
        return -1;
    }
    ctx->phone.have_pub = 1;

    const uint8_t *pd = priv_dev ? priv_dev : priv_phone;
    memcpy(ctx->dev.priv, pd, 32);
    if (ctx->c->pubkey(ctx->dev.priv, ctx->dev.pub) != 64) {
        ctx->dev.have_pub = 0;
        return -1;
    }
    ctx->dev.have_pub = 1;
    return 0;
}

int anker_sim_set_user_id(anker_sim_ctx_t *ctx, const char *user_id) {
    if (!ctx) { return -1; }
    copy_str(ctx->user_id, sizeof ctx->user_id, user_id ? user_id : "");
    ctx->have_account_key = 0;
    if (ctx->user_id[0] && ctx->c && ctx->c->account_key) {
        if (ctx->c->account_key(ctx->user_id, ctx->account_key, ctx->account_iv) == 32) {
            ctx->have_account_key = 1;
        }
    }
    return 0;
}

/* ---- Advertising Builders ---- */

static void build_scan_rsp_name(const char *name, uint8_t scan_out[31], uint16_t *scan_len) {
    if (!scan_out || !scan_len) { return; }
    if (!name || !name[0]) { *scan_len = 0; return; }
    size_t n = strlen(name);
    if (n > 29) { n = 29; }
    scan_out[0] = (uint8_t)(n + 1);
    scan_out[1] = 0x09; /* Complete Local Name */
    memcpy(scan_out + 2, name, n);
    *scan_len = (uint16_t)(n + 2);
}

int anker_sim_build_adv(const uint8_t mac[6], const char *name,
                        const char *product_type, const char *sku,
                        uint8_t adv_version, uint8_t bound, uint8_t capability,
                        uint8_t adv_out[31], uint16_t *adv_len,
                        uint8_t scan_out[31], uint16_t *scan_len) {
    if (!mac || !adv_out || !adv_len) { return -1; }
    uint8_t pt[2] = { 0xB1, 0x05 };
    if (product_type && product_type[0]) {
        if (anker_sim_parse_pt_hex(product_type, pt) != 0) { return -1; }
    }
    uint8_t ver = (adv_version == 1) ? 1 : 2;
    size_t sku_len = (ver == 2) ? 4 : 3;

    size_t pos = 0;
    adv_out[pos++] = 0x02;
    adv_out[pos++] = 0x01;
    adv_out[pos++] = 0x06;

    adv_out[pos++] = 0x03;
    adv_out[pos++] = 0x03;
    adv_out[pos++] = 0x09;
    adv_out[pos++] = 0xFF;

    uint8_t mfg[18];
    size_t mp = 0;
    mfg[mp++] = 0xFF; /* company ID 0xFFFF */
    mfg[mp++] = 0xFF;
    mfg[mp++] = ver;
    memcpy(mfg + mp, mac, 6);
    mp += 6;
    mfg[mp++] = bound;
    mfg[mp++] = pt[0];
    mfg[mp++] = pt[1];
    memset(mfg + mp, ' ', sku_len);
    if (sku && sku[0]) {
        size_t sl = strlen(sku);
        if (sl > sku_len) { sl = sku_len; }
        memcpy(mfg + mp, sku, sl);
    } else {
        memcpy(mfg + mp, "5YX ", sku_len);
    }
    mp += sku_len;
    mfg[mp++] = capability;

    adv_out[pos++] = (uint8_t)(1 + mp);
    adv_out[pos++] = 0xFF;
    memcpy(adv_out + pos, mfg, mp);
    pos += mp;
    *adv_len = (uint16_t)pos;

    build_scan_rsp_name(name && name[0] ? name : "Anker SOLIX", scan_out, scan_len);
    return 0;
}

int anker_sim_build_adv_for_ctx(const anker_sim_ctx_t *ctx, const uint8_t mac[6],
                                const char *name,
                                uint8_t adv_out[31], uint16_t *adv_len,
                                uint8_t scan_out[31], uint16_t *scan_len) {
    if (!ctx) { return -1; }
    const char *use_name = (name && name[0])
                               ? name
                               : (ctx->profile ? ctx->profile->default_adv_name : "Anker SOLIX");
    return anker_sim_build_adv(mac, use_name, ctx->product_type, ctx->st.sku,
                               ctx->adv_version, ctx->st.bound, ctx->capability,
                               adv_out, adv_len, scan_out, scan_len);
}

int anker_sim_clone_adv(const uint8_t *src_mfg, size_t src_mfg_len,
                        const uint8_t new_mac[6], const char *name,
                        uint8_t adv_out[31], uint16_t *adv_len,
                        uint8_t scan_out[31], uint16_t *scan_len) {
    if (!src_mfg || !new_mac || !adv_out || !adv_len) { return -1; }
    if (src_mfg_len < 12 || src_mfg[0] != 0xFF || src_mfg[1] != 0xFF) { return -1; }
    size_t use_len = src_mfg_len > 22 ? 22 : src_mfg_len;
    size_t pos = 0;
    adv_out[pos++] = 0x02;
    adv_out[pos++] = 0x01;
    adv_out[pos++] = 0x06;

    adv_out[pos++] = 0x03;
    adv_out[pos++] = 0x03;
    adv_out[pos++] = 0x09;
    adv_out[pos++] = 0xFF;

    adv_out[pos++] = (uint8_t)(1 + use_len);
    adv_out[pos++] = 0xFF;
    memcpy(adv_out + pos, src_mfg, use_len);
    memcpy(adv_out + pos + 3, new_mac, 6);
    pos += use_len;
    *adv_len = (uint16_t)pos;

    build_scan_rsp_name(name && name[0] ? name : "Anker SOLIX", scan_out, scan_len);
    return 0;
}

/* ---- Crypto & Negotiation Helpers ---- */

int anker_sim_leg_derive_cbc256(const anker_sim_crypto_t *c, anker_sim_leg_t *leg) {
    if (!c || !c->kdf || !leg || !leg->have_z) { return -1; }
    uint8_t kdf[64];
    if (c->kdf(leg->Z, kdf, sizeof kdf) != (int)sizeof kdf) { return -1; }
    memcpy(leg->key, kdf, 32);
    memcpy(leg->iv, kdf + 32, 16);
    leg->keylen = 32;
    leg->cipher = ANKER_CIP_ECDH_CBC256;
    return 0;
}

static int neg_encrypt(const anker_sim_crypto_t *c, const uint8_t *pt, size_t n,
                       uint8_t *out, size_t cap) {
    if (!c || !c->ghash || !pt || !out || n > sizeof NEG_KS || cap < n + 16) { return -1; }
    for (size_t i = 0; i < n; i++) { out[i] = (uint8_t)(pt[i] ^ NEG_KS[i]); }
    uint8_t tag[16];
    c->ghash(NEG_H, NEG_AAD, 16, out, n, tag);
    for (size_t i = 0; i < 16; i++) { out[n + i] = (uint8_t)(tag[i] ^ NEG_EJ0[i]); }
    return (int)(n + 16);
}

static int neg_decrypt(const uint8_t *body, size_t n, uint8_t *out, size_t cap) {
    if (!body || !out) { return -1; }
    size_t keep = n >= 16 ? n - 16 : n;
    if (cap < keep) { return -1; }
    size_t m = keep < sizeof NEG_KS ? keep : sizeof NEG_KS;
    for (size_t i = 0; i < m; i++) { out[i] = (uint8_t)(body[i] ^ NEG_KS[i]); }
    if (keep > m) { memcpy(out + m, body + m, keep - m); }
    return (int)keep;
}

static int body_looks_like_tlv(const uint8_t *buf, size_t n, int is_response) {
    if (!buf || n == 0) { return 0; }
    size_t off = 0;
    if (is_response) {
        if (buf[0] > 0x10) { return 0; }
        off = 1;
        if (n == 1) { return 1; }
    }
    int items = 0;
    while (off < n) {
        if (off + 2 > n) { return 0; }
        uint8_t tag = buf[off];
        uint8_t len = buf[off + 1];
        if (tag < 0x80) { return 0; }
        if (off + 2u + len > n) { return 0; }
        off += 2u + len;
        items++;
    }
    return items > 0 && off == n;
}

int anker_sim_leg_encrypt(const anker_sim_ctx_t *ctx, const anker_sim_leg_t *leg,
                          const uint8_t *pt, size_t pt_len,
                          uint8_t *ct, size_t ct_cap, size_t *ct_len) {
    if (!ctx || !ctx->c || !leg || !pt || !ct || !ct_len) { return -1; }
    if (leg->cipher == ANKER_CIP_ECDH_CBC256 || leg->cipher == ANKER_CIP_LEGACY_CBC128) {
        size_t n = 0;
        if (ctx->c->cbc(1, leg->key, leg->keylen, leg->iv, pt, pt_len, ct, ct_cap, &n) < 0) {
            return -1;
        }
        *ct_len = n;
        return 0;
    }
    if (leg->cipher == ANKER_CIP_ACCOUNT && ctx->have_account_key) {
        size_t n = 0;
        if (ctx->c->cbc(1, ctx->account_key, 32, ctx->account_iv, pt, pt_len, ct, ct_cap, &n) < 0) {
            return -1;
        }
        *ct_len = n;
        return 0;
    }
    if (leg->cipher == ANKER_CIP_GCM128 && ctx->c->gcm_encrypt) {
        int r = ctx->c->gcm_encrypt(leg->key, leg->keylen, leg->iv, NEG_AAD, 16,
                                    pt, pt_len, ct, ct_cap);
        if (r < 0) { return -1; }
        *ct_len = (size_t)r;
        return 0;
    }
    if (leg->cipher == ANKER_CIP_NEG) {
        int r = neg_encrypt(ctx->c, pt, pt_len, ct, ct_cap);
        if (r < 0) { return -1; }
        *ct_len = (size_t)r;
        return 0;
    }
    return -1;
}

int anker_sim_leg_decrypt(const anker_sim_ctx_t *ctx, anker_sim_leg_t *leg,
                          uint8_t ft, uint16_t opcode,
                          const uint8_t *ct, size_t ct_len,
                          uint8_t *pt, size_t pt_cap, size_t *pt_len,
                          uint8_t *cipher_used) {
    (void)ft;
    if (!ctx || !ctx->c || !leg || !ct || !pt || !pt_len) { return -1; }
    int is_rsp = (opcode & 0x0800u) != 0;

    if (leg->cipher == ANKER_CIP_ECDH_CBC256 || leg->cipher == ANKER_CIP_LEGACY_CBC128) {
        size_t n = 0;
        if ((ct_len % 16) == 0 &&
            ctx->c->cbc(0, leg->key, leg->keylen, leg->iv, ct, ct_len, pt, pt_cap, &n) >= 0 &&
            body_looks_like_tlv(pt, n, is_rsp)) {
            *pt_len = n;
            if (cipher_used) { *cipher_used = leg->cipher; }
            return 0;
        }
    } else if (leg->cipher == ANKER_CIP_GCM128 && ctx->c->gcm_decrypt && ct_len >= 16) {
        int r = ctx->c->gcm_decrypt(leg->key, leg->keylen, leg->iv, ct, ct_len, pt, pt_cap);
        if (r >= 0 && body_looks_like_tlv(pt, (size_t)r, is_rsp)) {
            *pt_len = (size_t)r;
            if (cipher_used) { *cipher_used = ANKER_CIP_GCM128; }
            return 0;
        }
    }

    if (leg->have_z) {
        uint8_t kdf[64];
        size_t n = 0;
        if ((ct_len % 16) == 0 && ctx->c->kdf &&
            ctx->c->kdf(leg->Z, kdf, sizeof kdf) == (int)sizeof kdf) {
            if (ctx->c->cbc(0, kdf, 32, kdf + 32, ct, ct_len, pt, pt_cap, &n) >= 0 &&
                body_looks_like_tlv(pt, n, is_rsp)) {
                memcpy(leg->key, kdf, 32);
                memcpy(leg->iv, kdf + 32, 16);
                leg->keylen = 32;
                leg->cipher = ANKER_CIP_ECDH_CBC256;
                *pt_len = n;
                if (cipher_used) { *cipher_used = ANKER_CIP_ECDH_CBC256; }
                return 0;
            }
        }
        if ((ct_len % 16) == 0 &&
            ctx->c->cbc(0, leg->Z, 16, leg->Z + 16, ct, ct_len, pt, pt_cap, &n) >= 0 &&
            body_looks_like_tlv(pt, n, is_rsp)) {
            memcpy(leg->key, leg->Z, 16);
            memcpy(leg->iv, leg->Z + 16, 16);
            leg->keylen = 16;
            leg->cipher = ANKER_CIP_LEGACY_CBC128;
            *pt_len = n;
            if (cipher_used) { *cipher_used = ANKER_CIP_LEGACY_CBC128; }
            return 0;
        }
        if (ctx->c->gcm_decrypt && ct_len >= 16) {
            int r = ctx->c->gcm_decrypt(leg->Z, 16, leg->Z + 16, ct, ct_len, pt, pt_cap);
            if (r >= 0 && body_looks_like_tlv(pt, (size_t)r, is_rsp)) {
                memcpy(leg->key, leg->Z, 16);
                memset(leg->iv, 0, sizeof leg->iv);
                memcpy(leg->iv, leg->Z + 16, 12);
                leg->keylen = 16;
                leg->cipher = ANKER_CIP_GCM128;
                *pt_len = (size_t)r;
                if (cipher_used) { *cipher_used = ANKER_CIP_GCM128; }
                return 0;
            }
        }
    }

    if (ctx->have_account_key && (ct_len % 16) == 0) {
        size_t n = 0;
        if (ctx->c->cbc(0, ctx->account_key, 32, ctx->account_iv, ct, ct_len, pt, pt_cap, &n) >= 0 &&
            body_looks_like_tlv(pt, n, is_rsp)) {
            *pt_len = n;
            if (cipher_used) { *cipher_used = ANKER_CIP_ACCOUNT; }
            return 0;
        }
    }

    if (ct_len >= 16 && ct_len <= sizeof NEG_KS + 16) {
        int r = neg_decrypt(ct, ct_len, pt, pt_cap);
        if (r >= 0 && body_looks_like_tlv(pt, (size_t)r, is_rsp)) {
            leg->fam_gcm = 1;
            *pt_len = (size_t)r;
            if (cipher_used) { *cipher_used = ANKER_CIP_NEG; }
            return 0;
        }
    }

    if (leg->cipher == ANKER_CIP_ECDH_CBC256 || leg->cipher == ANKER_CIP_LEGACY_CBC128) {
        size_t n = 0;
        if ((ct_len % 16) == 0 &&
            ctx->c->cbc(0, leg->key, leg->keylen, leg->iv, ct, ct_len, pt, pt_cap, &n) >= 0) {
            *pt_len = n;
            if (cipher_used) { *cipher_used = leg->cipher; }
            return 0;
        }
    }

    size_t keep = ct_len > pt_cap ? pt_cap : ct_len;
    memcpy(pt, ct, keep);
    *pt_len = keep;
    if (cipher_used) { *cipher_used = ANKER_CIP_NONE; }
    return -1;
}

/* ---- TLV Decode & Catalog ---- */

void anker_sim_decode_body(const anker_sim_ctx_t *ctx, anker_sim_decoded_t *dec,
                           uint8_t dir, uint8_t ft, uint16_t opcode,
                           uint8_t encrypted, uint8_t is_response,
                           uint8_t cipher_used, uint8_t decrypt_ok,
                           const uint8_t *body, size_t body_len) {
    if (!dec) { return; }
    memset(dec, 0, sizeof *dec);
    dec->dir = dir;
    dec->ft = ft;
    dec->opcode = opcode;
    dec->encrypted = encrypted;
    dec->is_response = is_response;
    dec->cipher = cipher_used;
    dec->decrypt_ok = decrypt_ok;

    int known = 0;
    dec->op_name = anker_sim_opcode_name(ctx, ft, opcode, &known);
    dec->known_op = (uint8_t)(known ? 1 : 0);

    size_t copy_n = body_len > sizeof dec->pt ? sizeof dec->pt : body_len;
    if (body && copy_n) { memcpy(dec->pt, body, copy_n); }
    dec->pt_len = (uint16_t)copy_n;

    if (!decrypt_ok || !ctx || !ctx->c) { return; }

    const uint8_t *p = dec->pt;
    size_t rem = dec->pt_len;
    if (is_response && rem > 0) {
        dec->has_status = 1;
        dec->status = p[0];
        p++;
        rem--;
    }

    int use_neg = (ft == ANKER_SIM_FT_ZX);
    while (rem > 0 && dec->tlv_count < ANKER_SIM_MAX_TLVS) {
        anker_sim_tlv_t it;
        memset(&it, 0, sizeof it);
        int ok = use_neg ? ctx->c->tlv_neg(&p, &rem, &it)
                         : ctx->c->tlv_next(&p, &rem, &it);
        if (ok != 1) { break; }
        int tknown = 0;
        it.tag_name = anker_sim_tag_name(ctx, ft, opcode, it.tag, &tknown);
        it.known_tag = (uint8_t)(tknown ? 1 : 0);
        if (!tknown) { dec->unknown_tag_count++; }
        dec->tlvs[dec->tlv_count++] = it;
    }
}

void anker_sim_catalog_record(anker_sim_catalog_t *cat,
                              const anker_sim_decoded_t *dec, uint32_t now_ms) {
    if (!cat || !dec) { return; }
    anker_sim_cat_entry_t *e = NULL;
    for (uint16_t i = 0; i < cat->count; i++) {
        if (cat->entries[i].used &&
            cat->entries[i].dir == dec->dir &&
            cat->entries[i].ft == dec->ft &&
            cat->entries[i].opcode == dec->opcode) {
            e = &cat->entries[i];
            break;
        }
    }
    if (!e) {
        if (cat->count >= ANKER_SIM_CATALOG_MAX) { return; }
        e = &cat->entries[cat->count++];
        memset(e, 0, sizeof *e);
        e->used = 1;
        e->dir = dec->dir;
        e->ft = dec->ft;
        e->opcode = dec->opcode;
        e->known_op = dec->known_op;
        e->first_ms = now_ms;
        if (!dec->known_op) { cat->unknown_op_count++; }
    }
    e->count++;
    e->last_ms = now_ms;
    if (dec->encrypted) { e->encrypted_seen = 1; }
    if (dec->has_status) { e->last_status = dec->status; }
    for (uint8_t i = 0; i < dec->tlv_count; i++) {
        uint8_t tag = dec->tlvs[i].tag;
        e->tags_bitmap[tag >> 3] |= (uint8_t)(1u << (tag & 7));
        if (!dec->tlvs[i].known_tag) {
            e->unk_bitmap[tag >> 3] |= (uint8_t)(1u << (tag & 7));
        }
    }
    size_t sn = dec->pt_len > sizeof e->sample_pt ? sizeof e->sample_pt : dec->pt_len;
    if (sn > 0) {
        memcpy(e->sample_pt, dec->pt, sn);
        e->sample_len = (uint16_t)sn;
    }
}

/* ---- Telemetry Builders (Multi-Family) ---- */

static void add_u8(anker_sim_spec_t *sp, size_t *n, uint8_t tag, uint8_t v) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 1; s->type_byte = -1; s->ival = v;
}

static void add_u16(anker_sim_spec_t *sp, size_t *n, uint8_t tag, uint16_t v) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 2; s->type_byte = -1; s->ival = v;
}

static void add_u32(anker_sim_spec_t *sp, size_t *n, uint8_t tag, uint32_t v) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 3; s->type_byte = -1; s->ival = v;
}

static void add_str(anker_sim_spec_t *sp, size_t *n, uint8_t tag, const char *str) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 0; s->type_byte = -1;
    s->data = (const uint8_t *)str;
    s->data_len = (uint16_t)(str ? strlen(str) : 0);
}

static void add_bare(anker_sim_spec_t *sp, size_t *n, uint8_t tag, const uint8_t *d, uint16_t len) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 5; s->type_byte = -2;
    s->data = d; s->data_len = len;
}

static int build_solix_pps_telemetry(anker_sim_ctx_t *ctx, uint32_t epoch,
                                     uint8_t *out, size_t cap, int with_status) {
    const anker_sim_state_t *st = &ctx->st;
    uint16_t tot_in = (uint16_t)(st->ac_input_power_w + st->solar_input_power_w);
    uint16_t tot_out = (uint16_t)(st->ac_output_power_w + st->pd1_output_power_w +
                                  st->pd2_output_power_w + st->usb1_output_power_w +
                                  st->usb2_output_power_w + st->usb3_output_power_w +
                                  st->usb4_output_power_w + st->car1_output_power_w);

    anker_sim_spec_t *sp = ctx->tmp_specs;
    size_t n = 0;
    static const uint8_t sel[] = { 0x31 };
    static const uint8_t cap_blk[20] = {
        0x02, 0x01, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    add_bare(sp, &n, 0xa1, sel, 1);
    add_u32(sp, &n, 0xa2, st->ac_countdown_s);
    add_u32(sp, &n, 0xa3, st->car_countdown_s);
    add_u16(sp, &n, 0xa4, st->remaining_time_tenths_h);
    add_u16(sp, &n, 0xa5, st->ac_input_power_w);
    add_u16(sp, &n, 0xa6, st->ac_output_power_w);
    add_u16(sp, &n, 0xa7, st->pd1_output_power_w);
    add_u16(sp, &n, 0xa8, st->pd2_output_power_w);
    add_u16(sp, &n, 0xa9, st->usb1_output_power_w);
    add_u16(sp, &n, 0xaa, st->usb2_output_power_w);
    add_u16(sp, &n, 0xab, st->usb3_output_power_w);
    add_u16(sp, &n, 0xac, st->usb4_output_power_w);
    add_u16(sp, &n, 0xad, st->car1_output_power_w);
    add_u16(sp, &n, 0xae, st->solar_input_power_w);
    add_u16(sp, &n, 0xaf, tot_in);
    add_u16(sp, &n, 0xb0, tot_out);
    add_u16(sp, &n, 0xb1, 0);
    /* A1761: b2 == 1 means AC cable plugged (Dart Smi 2 in AOT disassembly). */
    add_u16(sp, &n, 0xb2, st->ac_cable_plugged);
    add_u16(sp, &n, 0xb3, 0x00a6);
    add_u16(sp, &n, 0xb4, 0);
    add_u16(sp, &n, 0xb5, 0);
    add_u16(sp, &n, 0xb6, 0x0073);
    add_u16(sp, &n, 0xb7, 0);
    add_u16(sp, &n, 0xb8, 0x009a);
    add_u16(sp, &n, 0xb9, 0);
    add_u16(sp, &n, 0xba, 0x00a6);
    add_u16(sp, &n, 0xbb, st->ac_output_enabled ? 1u : 0u);
    add_u8(sp, &n, 0xbc, st->charge_source_state);
    add_u8(sp, &n, 0xbd, st->bms_temp_major_c);
    add_u8(sp, &n, 0xbe, st->bms_temp_minor_c);
    add_u8(sp, &n, 0xbf, st->bms_state_major);
    add_u8(sp, &n, 0xc0, st->bms_state_minor);
    add_u8(sp, &n, 0xc1, st->battery_pct);
    add_u8(sp, &n, 0xc2, st->battery_pct_minor);
    add_u8(sp, &n, 0xc3, 98); /* battery SoH / health */
    add_u8(sp, &n, 0xc4, 0);
    add_u8(sp, &n, 0xc5, st->sub_battery_present);
    add_u8(sp, &n, 0xc6, st->pd1_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xc7, st->pd2_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xc8, st->usb1_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xc9, st->usb2_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xca, st->usb3_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xcb, st->usb4_output_power_w > 0 ? 1 : 0);
    add_u8(sp, &n, 0xcc, st->car_output_enabled ? 1 : 0);
    add_u8(sp, &n, 0xcd, 0);
    add_u8(sp, &n, 0xce, 0);
    add_u8(sp, &n, 0xcf, 0);
    add_str(sp, &n, 0xd0, st->serial);
    if (with_status) {
        add_u16(sp, &n, 0xd1, st->ac_charge_power_w);
        add_u16(sp, &n, 0xd2, st->device_timeout_min);
        add_u16(sp, &n, 0xd3, st->screen_timeout_s);
        add_u16(sp, &n, 0xd4, 60);
        add_u16(sp, &n, 0xd5, 0);
        add_u16(sp, &n, 0xd6, 0);
        add_u8(sp, &n, 0xd7, st->ac_output_enabled);
        add_u8(sp, &n, 0xd8, st->car_output_enabled);
        add_u8(sp, &n, 0xd9, st->lcd_brightness);
        add_u8(sp, &n, 0xda, st->ac_frequency_hz);
        add_u8(sp, &n, 0xdb, st->power_saving_mode);
        add_u8(sp, &n, 0xdc, st->ambient_light);
        add_u8(sp, &n, 0xdd, st->temp_unit);
        add_u8(sp, &n, 0xde, st->screen_enabled);
        add_u8(sp, &n, 0xe3, 0);
    }
    add_u8(sp, &n, 0xe5, st->ultra_fast_charging);
    add_u32(sp, &n, 0xf7, 1);
    {
        anker_sim_spec_t *cb = &sp[n++];
        memset(cb, 0, sizeof *cb);
        cb->tag = 0xf8; cb->enc = 5; cb->type_byte = 0x04;
        cb->data = cap_blk; cb->data_len = sizeof cap_blk;
    }
    add_u8(sp, &n, 0xf9, st->voltage_type ? st->voltage_type : 1);
    add_str(sp, &n, 0xfd, "A1761_30Ah");
    (void)epoch;

    size_t off = 0;
    if (with_status) { out[off++] = 0x00; }
    int built = ctx->c->tlv_build(sp, n, out + off, cap - off);
    return built < 0 ? -1 : (int)(off + (size_t)built);
}

static void add_bytes04(anker_sim_spec_t *sp, size_t *n, uint8_t tag, const uint8_t *d, uint16_t len) {
    anker_sim_spec_t *s = &sp[(*n)++];
    memset(s, 0, sizeof *s);
    s->tag = tag; s->enc = 5; s->type_byte = 0x04;
    s->data = d; s->data_len = len;
}

static void pack_prime_port(uint8_t out[7], uint8_t on, uint16_t w) {
    memset(out, 0, 7);
    if (!on || w == 0) { return; }
    uint16_t mv = (w >= 45) ? 20000u : ((w >= 25) ? 15000u : 9000u);
    uint16_t ma = (uint16_t)(((uint32_t)w * 1000000u) / mv);
    uint16_t cw = (uint16_t)(w * 100u);
    out[0] = 1;
    put_le16(out + 1, mv);
    put_le16(out + 3, ma);
    put_le16(out + 5, cw);
}

static int build_prime_gcm_telemetry(anker_sim_ctx_t *ctx, uint32_t epoch,
                                     uint8_t *out, size_t cap, int with_status) {
    const anker_sim_state_t *st = &ctx->st;
    anker_sim_spec_t *sp = ctx->tmp_specs;
    size_t n = 0;
    static const uint8_t sel[] = { 0x31 };

    uint8_t pwr[3][7];
    uint16_t pw[3] = { st->pd1_output_power_w, st->pd2_output_power_w, st->usb1_output_power_w };
    for (int i = 0; i < 3; i++) {
        pack_prime_port(pwr[i], st->port_on[i], pw[i]);
    }

    uint8_t ctl[3][12];
    for (int i = 0; i < 3; i++) {
        memset(ctl[i], 0, 12);
        ctl[i][0] = st->port_on[i] ? 1 : 0;
        ctl[i][1] = st->port_timer_rem_s[i] > 0 ? 1 : 0;
        put_le32(ctl[i] + 2, st->port_timer_s[i]);
        put_le32(ctl[i] + 6, st->port_timer_rem_s[i]);
        ctl[i][10] = st->port_cable[i];
        ctl[i][11] = (pw[i] > 0 && st->port_on[i]) ? 1 : 0;
    }

    uint8_t ident[12];
    uint8_t conn[12];
    for (int i = 0; i < 3; i++) {
        put_le16(ident + i * 4,     65530u);
        put_le16(ident + i * 4 + 2, 65530u);
        put_le16(conn  + i * 4,     65535u);
        put_le16(conn  + i * 4 + 2, 65535u);
    }

    uint8_t ss[10];
    memset(ss, 0, sizeof ss);
    ss[0] = (uint8_t)(st->screensaver_enabled ? 0x80u : 0x00u);
    ss[1] = st->screensaver_type;
    put_le32(ss + 2, st->screensaver_id);
    put_le32(ss + 6, st->holiday_id);

    add_bare(sp, &n, 0xa1, sel, 1);
    add_u16(sp, &n, 0xa2, (uint16_t)st->fw_num);
    add_u8(sp, &n, 0xa3, 0xFFu); /* support_function */
    add_u8(sp, &n, 0xa4, 0);     /* error_code */
    add_bytes04(sp, &n, 0xa5, pwr[0], 7);
    add_bytes04(sp, &n, 0xa6, pwr[1], 7);
    add_bytes04(sp, &n, 0xa7, pwr[2], 7);
    add_u8(sp, &n, 0xa8, st->screen_off);
    add_u8(sp, &n, 0xa9, st->backlight_pct);
    add_u8(sp, &n, 0xaa, st->charging_protocol);
    add_bytes04(sp, &n, 0xab, st->custom_power, 8);
    add_bytes04(sp, &n, 0xac, ctl[0], 12);
    add_bytes04(sp, &n, 0xad, ctl[1], 12);
    add_bytes04(sp, &n, 0xae, ctl[2], 12);
    add_u8(sp, &n, 0xaf, st->direction);
    add_u8(sp, &n, 0xb0, st->language);
    add_u8(sp, &n, 0xb1, st->fixed_allocation);
    add_u8(sp, &n, 0xb2, st->gyroscope);
    add_u8(sp, &n, 0xb3, st->custom_mode_number);
    add_bytes04(sp, &n, 0xb4, ident, 12);
    add_bytes04(sp, &n, 0xb5, conn, 12);
    add_u32(sp, &n, 0xe0, st->ability_info);
    add_bytes04(sp, &n, 0xe1, ss, 10);
    add_u32(sp, &n, 0xfe, epoch);

    size_t off = 0;
    if (with_status) { out[off++] = 0x00; }
    int built = ctx->c->tlv_build(sp, n, out + off, cap - off);
    return built < 0 ? -1 : (int)(off + (size_t)built);
}

static int build_minimal_telemetry(const anker_sim_ctx_t *ctx, uint32_t epoch,
                                   uint8_t *out, size_t cap) {
    const anker_sim_state_t *st = &ctx->st;
    anker_sim_spec_t sp[6];
    size_t n = 0;
    static const uint8_t sel[] = { 0x21 };
    add_bare(sp, &n, 0xa1, sel, 1);
    add_u8(sp, &n, 0xc1, st->battery_pct);
    add_str(sp, &n, 0xd0, st->serial);
    add_u32(sp, &n, 0xfe, epoch);

    out[0] = 0x00;
    int built = ctx->c->tlv_build(sp, n, out + 1, cap - 1);
    return built < 0 ? -1 : 1 + built;
}

int anker_sim_build_telemetry(const anker_sim_ctx_t *ctx, uint32_t epoch,
                              uint8_t *out, size_t cap) {
    if (!ctx || !ctx->c || !ctx->c->tlv_build || !out || cap < 64) { return -1; }
    uint8_t fam = ctx->profile ? ctx->profile->tel_family : ANKER_TEL_SOLIX_PPS;
    if (fam == ANKER_TEL_PRIME_GCM) {
        return build_prime_gcm_telemetry((anker_sim_ctx_t *)ctx, epoch, out, cap, 1);
    }
    if (fam == ANKER_TEL_MINIMAL) { return build_minimal_telemetry(ctx, epoch, out, cap); }
    return build_solix_pps_telemetry((anker_sim_ctx_t *)ctx, epoch, out, cap, 1);
}

static int build_leg_frame(anker_sim_ctx_t *ctx, const anker_sim_leg_t *leg,
                           uint8_t ft, uint16_t opcode, int encrypt,
                           const uint8_t *pt, size_t pt_len,
                           uint8_t *frame_out, size_t frame_cap) {
    const uint8_t *payload = pt;
    size_t plen = pt_len;
    int enc_flag = 0;
    if (encrypt && leg->cipher != ANKER_CIP_NONE) {
        size_t clen = 0;
        if (anker_sim_leg_encrypt(ctx, leg, pt, pt_len, ctx->tmp_ct, sizeof ctx->tmp_ct, &clen) != 0) {
            return -1;
        }
        payload = ctx->tmp_ct;
        plen = clen;
        enc_flag = 1;
    }
    return ctx->c->frame_build(ft, opcode, enc_flag, leg->slave_id, payload, plen,
                               frame_out, frame_cap);
}

int anker_sim_build_telemetry_frame(const anker_sim_ctx_t *ctx, uint32_t epoch,
                                    uint8_t *frame_out, size_t frame_cap,
                                    anker_sim_decoded_t *dec_out) {
    anker_sim_ctx_t *mc = (anker_sim_ctx_t *)ctx;
    uint8_t fam = ctx->profile ? ctx->profile->tel_family : ANKER_TEL_SOLIX_PPS;
    uint8_t ft = ctx->profile ? ctx->profile->poll_ft : ANKER_SIM_FT_CH;
    uint16_t rop = ctx->profile ? ctx->profile->report_op : 0x0840;
    int pt_len;
    uint8_t is_rsp = 1;
    if (fam == ANKER_TEL_SOLIX_PPS && ctx->phone.cipher == ANKER_CIP_GCM128) {
        /* GCM-family SOLIX C1000 pushes live telemetry unsolicited on 0x0402 (no status byte) */
        rop = 0x0402;
        is_rsp = 0;
        pt_len = build_solix_pps_telemetry(mc, epoch, mc->tmp_rsp, sizeof mc->tmp_rsp, 0);
    } else if (fam == ANKER_TEL_PRIME_GCM) {
        /* Anker Prime A2687 pushes ~1 Hz live telemetry on ft=0x11, op=0x0300 (no status byte) */
        ft = 0x11;
        rop = 0x0300;
        is_rsp = 0;
        pt_len = build_prime_gcm_telemetry(mc, epoch, mc->tmp_rsp, sizeof mc->tmp_rsp, 0);
    } else {
        pt_len = anker_sim_build_telemetry(mc, epoch, mc->tmp_rsp, sizeof mc->tmp_rsp);
    }
    if (pt_len < 0) { return -1; }
    int enc = ctx->phone.cipher != ANKER_CIP_NONE;
    int flen = build_leg_frame(mc, &ctx->phone, ft, rop, enc,
                               mc->tmp_rsp, (size_t)pt_len, frame_out, frame_cap);
    if (flen < 0) { return -1; }
    if (dec_out) {
        anker_sim_decode_body(ctx, dec_out, ANKER_DIR_D2P, ft, rop,
                              (uint8_t)enc, is_rsp,
                              enc ? ctx->phone.cipher : ANKER_CIP_NONE, 1,
                              mc->tmp_rsp, (size_t)pt_len);
    }
    return flen;
}

static int find_tlv_u32(const anker_sim_decoded_t *dec, uint8_t tag, uint32_t *val_out) {
    for (uint8_t i = 0; i < dec->tlv_count; i++) {
        if (dec->tlvs[i].tag != tag) { continue; }
        const anker_sim_tlv_t *t = &dec->tlvs[i];
        if (t->type == 1 || t->type == 2 || t->type == 3) {
            *val_out = (uint32_t)t->ival;
            return 1;
        }
        if (t->val && t->val_len == 1) { *val_out = t->val[0]; return 1; }
        if (t->val && t->val_len == 2) {
            *val_out = (uint32_t)t->val[0] | ((uint32_t)t->val[1] << 8);
            return 1;
        }
        if (t->val && t->val_len == 4) {
            *val_out = (uint32_t)t->val[0] | ((uint32_t)t->val[1] << 8) |
                       ((uint32_t)t->val[2] << 16) | ((uint32_t)t->val[3] << 24);
            return 1;
        }
    }
    return 0;
}

static const anker_sim_tlv_t *find_tlv(const anker_sim_decoded_t *dec, uint8_t tag) {
    for (uint8_t i = 0; i < dec->tlv_count; i++) {
        if (dec->tlvs[i].tag == tag) { return &dec->tlvs[i]; }
    }
    return NULL;
}

/* ---- Standalone Multi-Product Simulator Responder ---- */

static int sim_respond(anker_sim_ctx_t *ctx, const anker_sim_decoded_t *req,
                       uint32_t now_ms, uint32_t epoch,
                       uint8_t *out_frame, size_t out_cap, size_t *out_len,
                       anker_sim_decoded_t *dec_out, int *push_tel) {
    *out_len = 0;
    if (push_tel) { *push_tel = 0; }
    if (!req->decrypt_ok) { return 0; }

    uint8_t *rsp_pt = ctx->tmp_rsp;
    const size_t rsp_cap = sizeof ctx->tmp_rsp;
    size_t rsp_len = 0;
    uint16_t rsp_op = (uint16_t)(req->opcode | 0x0800u);
    int rsp_enc = req->encrypted ? 1 : 0;
    int use_neg_rsp = (req->cipher == ANKER_CIP_NEG);
    int send = 0;

    uint8_t ep4[4];
    put_le32(ep4, epoch);

    uint8_t rsp_ft = req->ft;
    if (req->ft == ANKER_SIM_FT_ZX) {
        if (req->opcode == 0x0001) {
            static const uint8_t step1[] = { 0x01 };
            anker_sim_spec_t sp[1];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, use_neg_rsp ? step1 : ep4, use_neg_rsp ? 1 : 4);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x0003) {
            static const uint8_t a1[] = { 0x02 }, a2[] = { 0xfc, 0x00 };
            static const uint8_t a3[] = { 0x44 }, a4[] = { 0x01 }, a5[] = { 0x02 };
            anker_sim_spec_t sp[5];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, a1, 1);
            add_bare(sp, &n, 0xa2, a2, 2);
            add_bare(sp, &n, 0xa3, a3, 1);
            add_bare(sp, &n, 0xa4, a4, 1);
            add_bare(sp, &n, 0xa5, a5, 1);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x0005) {
            rsp_pt[0] = 0x00;
            rsp_len = 1;
            send = 1;
        } else if (req->opcode == 0x0029) {
            static const uint8_t step3[] = { 0x03 };
            uint8_t fam = ctx->profile ? ctx->profile->tel_family : ANKER_TEL_SOLIX_PPS;
            anker_sim_spec_t sp[5];
            size_t n = 0;
            uint8_t a5_buf[24];
            if (use_neg_rsp) { add_bare(sp, &n, 0xa1, step3, 1); }
            if (fam == ANKER_TEL_PRIME_GCM) {
                static const char pchip[] = "Charging";
                static const char pble[] = "v0.0.5.1";
                add_bare(sp, &n, 0xa2, (const uint8_t *)pchip, (uint16_t)(sizeof pchip - 1));
                add_bare(sp, &n, 0xa3, (const uint8_t *)pble, (uint16_t)(sizeof pble - 1));
                add_bare(sp, &n, 0xa4, (const uint8_t *)ctx->st.serial, (uint16_t)strlen(ctx->st.serial));
                if (use_neg_rsp) {
                    memcpy(a5_buf, ctx->sim_mac, 6);
                    size_t slen = strlen(ctx->st.serial);
                    size_t tail = slen > 6 ? slen - 6 : 0;
                    if (tail > 16) { tail = 16; }
                    if (tail) { memcpy(a5_buf + 6, ctx->st.serial + 6, tail); }
                    add_bare(sp, &n, 0xa5, a5_buf, (uint16_t)(6 + tail));
                }
            } else {
                add_bare(sp, &n, 0xa2, (const uint8_t *)ctx->st.chip, (uint16_t)strlen(ctx->st.chip));
                add_bare(sp, &n, 0xa3, (const uint8_t *)ctx->st.fw_ver, (uint16_t)strlen(ctx->st.fw_ver));
                add_bare(sp, &n, 0xa4, (const uint8_t *)ctx->st.serial, (uint16_t)strlen(ctx->st.serial));
                if (use_neg_rsp) { add_bare(sp, &n, 0xa5, ctx->sim_mac, 6); }
            }
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x0021) {
            const anker_sim_tlv_t *pk = find_tlv(req, 0xa1);
            if (pk && pk->val && pk->val_len >= 64 && ctx->phone.have_pub && ctx->c->ecdh) {
                size_t m = pk->val_len > sizeof ctx->phone.peer_pub ? sizeof ctx->phone.peer_pub : pk->val_len;
                memcpy(ctx->phone.peer_pub, pk->val, m);
                ctx->phone.peer_pub_len = (uint8_t)m;
                if (ctx->c->ecdh(ctx->phone.priv, ctx->phone.peer_pub, ctx->phone.peer_pub_len,
                                 ctx->phone.Z) == 32) {
                    ctx->phone.have_z = 1;
                    if (req->cipher == ANKER_CIP_NEG || ctx->fam_gcm) {
                        memcpy(ctx->phone.key, ctx->phone.Z, 16);
                        memset(ctx->phone.iv, 0, sizeof ctx->phone.iv);
                        memcpy(ctx->phone.iv, ctx->phone.Z + 16, 12);
                        ctx->phone.keylen = 16;
                        ctx->phone.cipher = ANKER_CIP_GCM128;
                    } else {
                        anker_sim_leg_derive_cbc256(ctx->c, &ctx->phone);
                    }
                }
            }
            anker_sim_spec_t sp[1];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, ctx->phone.pub, 64);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) {
                rsp_len = (size_t)(1 + b);
                if (!use_neg_rsp) { rsp_enc = 0; }
                send = 1;
            }
        } else if (req->opcode == 0x0027 || req->opcode == 0x0022) {
            if (req->opcode == 0x0027) {
                const anker_sim_tlv_t *uid = find_tlv(req, 0xa2);
                if (uid && uid->val && uid->val_len > 0) {
                    copy_bytes_str(ctx->captured_user_id, sizeof ctx->captured_user_id,
                                   uid->val, uid->val_len);
                    if (!ctx->user_id[0]) { anker_sim_set_user_id(ctx, ctx->captured_user_id); }
                }
            }
            rsp_pt[0] = 0x00;
            rsp_len = 1;
            send = 1;
        } else if (ctx->st.auto_ack) {
            rsp_pt[0] = 0x00;
            rsp_len = 1;
            send = 1;
        }
    } else if (req->ft == ANKER_SIM_FT_CH) {
        uint16_t poll_op = ctx->profile ? ctx->profile->poll_op : 0x0040;
        if (req->opcode == poll_op || req->opcode == 0x0040 || req->opcode == 0x0200) {
            uint8_t fam = ctx->profile ? ctx->profile->tel_family : ANKER_TEL_SOLIX_PPS;
            if (fam == ANKER_TEL_PRIME_GCM) { rsp_ft = 0x11; }
            int tl = anker_sim_build_telemetry(ctx, epoch, rsp_pt, rsp_cap);
            if (tl >= 0) { rsp_len = (size_t)tl; send = 1; }
        } else if (req->opcode == 0x0030) {
            uint8_t fam = ctx->profile ? ctx->profile->tel_family : ANKER_TEL_SOLIX_PPS;
            if (fam == ANKER_TEL_PRIME_GCM) {
                static const char pble[] = "v0.0.5.1";
                const char *fw = ctx->st.fw_ver[0] ? ctx->st.fw_ver : "v1.6.0.6";
                char fw_v[20];
                if (fw[0] != 'v') {
                    fw_v[0] = 'v';
                    copy_str(fw_v + 1, sizeof fw_v - 1, fw);
                } else {
                    copy_str(fw_v, sizeof fw_v, fw);
                }
                static const char pmod[] = "A2687", pmcu[] = "A2687_mcu", pesp[] = "A2687_esp32";
                anker_sim_spec_t sp[5];
                size_t n = 0;
                add_bare(sp, &n, 0xa1, (const uint8_t *)pble, (uint16_t)(sizeof pble - 1));
                add_bare(sp, &n, 0xa2, (const uint8_t *)fw_v, (uint16_t)strlen(fw_v));
                add_bare(sp, &n, 0xa3, (const uint8_t *)pmod, (uint16_t)(sizeof pmod - 1));
                add_bare(sp, &n, 0xa4, (const uint8_t *)pmcu, (uint16_t)(sizeof pmcu - 1));
                add_bare(sp, &n, 0xa5, (const uint8_t *)pesp, (uint16_t)(sizeof pesp - 1));
                rsp_pt[0] = 0x00;
                int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
                if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
            } else {
                static const char v1[] = "v0.2.9.0", v2[] = "v1.6.6";
                static const char v3[] = "A1761_low", v4[] = "A1761_mcu_low", v5[] = "A1761_esp32_low";
                anker_sim_spec_t sp[5];
                size_t n = 0;
                add_bare(sp, &n, 0xa1, (const uint8_t *)v1, (uint16_t)(sizeof v1 - 1));
                add_bare(sp, &n, 0xa2, (const uint8_t *)v2, (uint16_t)(sizeof v2 - 1));
                add_bare(sp, &n, 0xa3, (const uint8_t *)v3, (uint16_t)(sizeof v3 - 1));
                add_bare(sp, &n, 0xa4, (const uint8_t *)v4, (uint16_t)(sizeof v4 - 1));
                add_bare(sp, &n, 0xa5, (const uint8_t *)v5, (uint16_t)(sizeof v5 - 1));
                rsp_pt[0] = 0x00;
                int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
                if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
            }
        } else if (req->opcode == 0x0041) {
            static const uint8_t sel31[] = { 0x31 };
            anker_sim_spec_t sp[3];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, sel31, 1);
            add_u32(sp, &n, 0xa2, ctx->st.ac_countdown_s);
            add_u32(sp, &n, 0xa3, ctx->st.car_countdown_s);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x020A) {
            static const uint8_t sel31[] = { 0x31 };
            anker_sim_spec_t sp[3];
            size_t n = 0;
            rsp_ft = 0x11;
            add_bare(sp, &n, 0xa1, sel31, 1);
            add_u8(sp, &n, 0xa2, 0);
            add_u32(sp, &n, 0xfe, 0);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x021D) {
            static const uint8_t sel31[] = { 0x31 };
            anker_sim_spec_t sp[1];
            size_t n = 0;
            rsp_ft = 0x11;
            add_bare(sp, &n, 0xa1, sel31, 1);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else if (req->opcode == 0x020C) {
            rsp_ft = 0x11;
            /* A2687 6-hour history dump: return 10 synthetic 5-min samples (last=1) */
            uint8_t *recs = ctx->tmp_pt;
            for (int i = 0; i < 10; i++) {
                uint8_t *r = recs + i * 12;
                put_le16(r + 0, 20000u); put_le16(r + 2, (uint16_t)(1500u + (uint16_t)(i * 150u)));
                put_le16(r + 4, 9000u);  put_le16(r + 6, (uint16_t)(1800u + (uint16_t)(i * 50u)));
                put_le16(r + 8, 0xFFFFu); put_le16(r + 10, 0xFFFFu);
            }
            static const uint8_t sel21[] = { 0x21 };
            anker_sim_spec_t sp[5];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, sel21, 1);
            add_u8(sp, &n, 0xa2, 1);       /* last packet */
            add_u8(sp, &n, 0xa3, 10);      /* 10 records */
            add_u16(sp, &n, 0xa4, 360);    /* 360 min span */
            add_bytes04(sp, &n, 0xa5, recs, 120);
            rsp_pt[0] = 0x00;
            int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
            if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
        } else {
            uint32_t v = 0;
            int have_v = find_tlv_u32(req, 0xa2, &v);
            int state_changed = 0;
            if (have_v) {
                switch (req->opcode) {
                case 0x0042: ctx->st.ac_countdown_s = v; state_changed = 1; break;
                case 0x0043: ctx->st.car_countdown_s = v; state_changed = 1; break;
                case 0x0044: ctx->st.ac_charge_power_w = (uint16_t)v; state_changed = 1; break;
                case 0x0045: ctx->st.device_timeout_min = (uint16_t)v; state_changed = 1; break;
                case 0x0046: ctx->st.screen_timeout_s = (uint16_t)v; state_changed = 1; break;
                case 0x004A: ctx->st.ac_output_enabled = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                case 0x004B: ctx->st.car_output_enabled = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                case 0x004C: ctx->st.lcd_brightness = (uint8_t)v; state_changed = 1; break;
                case 0x004F: ctx->st.ambient_light = (uint8_t)v; state_changed = 1; break;
                case 0x0050: ctx->st.temp_unit = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                case 0x0052: ctx->st.screen_enabled = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                case 0x005E: ctx->st.ultra_fast_charging = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                /* A2687 Prime wall charger setters */
                case 0x0202: ctx->st.language = (uint8_t)v; state_changed = 1; break;
                case 0x0203: ctx->st.screen_off = (uint8_t)v; state_changed = 1; break;
                case 0x0204: ctx->st.backlight_pct = (uint8_t)v; state_changed = 1; break;
                case 0x0205: ctx->st.fixed_allocation = (uint8_t)v; state_changed = 1; break;
                case 0x0206:
                    ctx->st.charging_protocol = (uint8_t)v;
                    if (v == 2) {
                        const anker_sim_tlv_t *a3 = find_tlv(req, 0xa3);
                        if (a3 && a3->val && a3->val_len >= 5) {
                            memcpy(ctx->st.custom_power, a3->val, a3->val_len > 8 ? 8 : a3->val_len);
                            ctx->st.custom_mode_number = a3->val[0];
                        }
                    } else {
                        ctx->st.custom_power[0] = 0;
                    }
                    state_changed = 1;
                    break;
                case 0x0207: {
                    uint32_t on = 0;
                    if (v < 3 && find_tlv_u32(req, 0xa3, &on)) {
                        ctx->st.port_on[v] = (uint8_t)(on ? 1 : 0);
                        state_changed = 1;
                    }
                    break;
                }
                case 0x0209: {
                    uint32_t secs = 0;
                    if (v < 3 && find_tlv_u32(req, 0xa3, &secs)) {
                        ctx->st.port_timer_s[v] = secs;
                        ctx->st.port_timer_rem_s[v] = secs;
                        state_changed = 1;
                    }
                    break;
                }
                case 0x020B: ctx->st.direction = (uint8_t)v; state_changed = 1; break;
                case 0x020D: ctx->st.gyroscope = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                case 0x021F: ctx->st.screensaver_enabled = (uint8_t)(v ? 1 : 0); state_changed = 1; break;
                default: break;
                }
            }
            if (state_changed || ctx->st.auto_ack) {
                static const uint8_t sel[] = { 0x21 };
                anker_sim_spec_t sp[2];
                size_t n = 0;
                add_bare(sp, &n, 0xa1, sel, 1);
                add_u32(sp, &n, 0xfe, epoch);
                rsp_pt[0] = 0x00;
                int b = ctx->c->tlv_build(sp, n, rsp_pt + 1, rsp_cap - 1);
                if (b >= 0) { rsp_len = (size_t)(1 + b); send = 1; }
                if (state_changed && push_tel) { *push_tel = 1; }
            }
        }
    } else if (ctx->st.auto_ack) {
        rsp_pt[0] = 0x00;
        rsp_len = 1;
        send = 1;
    }

    if (!send) { return 0; }

    if (use_neg_rsp) {
        int cl = neg_encrypt(ctx->c, rsp_pt, rsp_len, ctx->tmp_ct, sizeof ctx->tmp_ct);
        if (cl < 0) { return -1; }
        int fl = ctx->c->frame_build(req->ft, rsp_op, 1, ctx->phone.slave_id,
                                     ctx->tmp_ct, (size_t)cl, out_frame, out_cap);
        if (fl < 0) { return -1; }
        *out_len = (size_t)fl;
        if (dec_out) {
            anker_sim_decode_body(ctx, dec_out, ANKER_DIR_D2P, req->ft, rsp_op,
                                  1, 1, ANKER_CIP_NEG, 1, rsp_pt, rsp_len);
            anker_sim_catalog_record(&ctx->catalog, dec_out, now_ms);
        }
        return 0;
    }

    int fl = build_leg_frame(ctx, &ctx->phone, rsp_ft, rsp_op, rsp_enc,
                             rsp_pt, rsp_len, out_frame, out_cap);
    if (fl < 0) { return -1; }
    *out_len = (size_t)fl;
    if (dec_out) {
        uint8_t used_cip = (rsp_enc && ctx->phone.cipher != ANKER_CIP_NONE)
                               ? ctx->phone.cipher : ANKER_CIP_NONE;
        anker_sim_decode_body(ctx, dec_out, ANKER_DIR_D2P, rsp_ft, rsp_op,
                              (uint8_t)(used_cip != ANKER_CIP_NONE), 1,
                              used_cip, 1, rsp_pt, rsp_len);
        anker_sim_catalog_record(&ctx->catalog, dec_out, now_ms);
    }
    return 0;
}

/* ---- Phone -> Gateway Entrypoint ---- */

int anker_sim_on_phone_rx(anker_sim_ctx_t *ctx, const uint8_t *pkt, size_t pkt_len,
                          uint32_t now_ms, uint32_t epoch,
                          anker_sim_decoded_t *dec_in,
                          uint8_t *out_frame, size_t out_cap, size_t *out_len,
                          int *out_to_dev,
                          anker_sim_decoded_t *dec_out,
                          int *push_tel) {
    if (!ctx || !ctx->c || !pkt || !pkt_len || !out_len || !out_to_dev) { return -1; }
    *out_len = 0;
    *out_to_dev = 0;
    if (push_tel) { *push_tel = 0; }

    if (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) {
        if (pkt_len <= out_cap) {
            memcpy(out_frame, pkt, pkt_len);
            *out_len = pkt_len;
            *out_to_dev = 1;
        }
    }

    anker_sim_frame_t f;
    memset(&f, 0, sizeof f);
    if (ctx->c->frame_parse(pkt, pkt_len, &f) != 1) {
        return (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) ? 1 : -1;
    }
    ctx->phone.slave_id = f.slave_id;

    const uint8_t *raw_body = NULL;
    size_t raw_len = 0;
    int rr = sim_reasm_push(ctx->phone.reasm, &f, &raw_body, &raw_len);
    if (rr == 0) { return 0; }
    if (rr < 0 || !raw_body) { return -1; }

    uint8_t *pt = ctx->tmp_pt;
    const size_t pt_cap = sizeof ctx->tmp_pt;
    size_t pt_len = 0;
    uint8_t cipher_used = ANKER_CIP_NONE;
    uint8_t decrypt_ok = 1;

    if (f.encrypted) {
        if (anker_sim_leg_decrypt(ctx, &ctx->phone, f.function_type, f.opcode,
                                  raw_body, raw_len, pt, pt_cap, &pt_len, &cipher_used) != 0) {
            decrypt_ok = 0;
        }
    } else {
        pt_len = raw_len > pt_cap ? pt_cap : raw_len;
        memcpy(pt, raw_body, pt_len);
    }

    anker_sim_decoded_t *d = dec_in ? dec_in : &ctx->tmp_dec;
    anker_sim_decode_body(ctx, d, ANKER_DIR_P2D, f.function_type, f.opcode,
                          f.encrypted, f.is_response, cipher_used, decrypt_ok,
                          pt, pt_len);
    anker_sim_catalog_record(&ctx->catalog, d, now_ms);

    if (decrypt_ok && f.function_type == ANKER_SIM_FT_ZX && f.opcode == 0x0027) {
        const anker_sim_tlv_t *uid = find_tlv(d, 0xa2);
        if (uid && uid->val && uid->val_len > 0) {
            copy_bytes_str(ctx->captured_user_id, sizeof ctx->captured_user_id,
                           uid->val, uid->val_len);
            if (!ctx->user_id[0]) { anker_sim_set_user_id(ctx, ctx->captured_user_id); }
        }
    }

    if (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) {
        return 1;
    }

    if (ctx->mode == ANKER_SIM_MODE_SIM) {
        *out_to_dev = 0;
        sim_respond(ctx, d, now_ms, epoch, out_frame, out_cap, out_len, dec_out, push_tel);
        return 1;
    }

    /* Active MITM mode: Phone -> Gateway -> Real Anker Device */
    *out_to_dev = 1;
    ctx->dev.slave_id = f.slave_id;

    if (f.function_type == ANKER_SIM_FT_ZX && f.opcode == 0x0021 && decrypt_ok) {
        const anker_sim_tlv_t *pk = find_tlv(d, 0xa1);
        if (pk && pk->val && pk->val_len >= 64 && ctx->phone.have_pub && ctx->dev.have_pub &&
            ctx->c->ecdh) {
            size_t m = pk->val_len > sizeof ctx->phone.peer_pub ? sizeof ctx->phone.peer_pub : pk->val_len;
            memcpy(ctx->phone.peer_pub, pk->val, m);
            ctx->phone.peer_pub_len = (uint8_t)m;
            if (ctx->c->ecdh(ctx->phone.priv, ctx->phone.peer_pub, ctx->phone.peer_pub_len,
                             ctx->phone.Z) == 32) {
                ctx->phone.have_z = 1;
                if (cipher_used == ANKER_CIP_NEG) {
                    memcpy(ctx->phone.key, ctx->phone.Z, 16);
                    memset(ctx->phone.iv, 0, sizeof ctx->phone.iv);
                    memcpy(ctx->phone.iv, ctx->phone.Z + 16, 12);
                    ctx->phone.keylen = 16;
                    ctx->phone.cipher = ANKER_CIP_GCM128;
                } else {
                    anker_sim_leg_derive_cbc256(ctx->c, &ctx->phone);
                }
            }
            uint8_t sub_pk[65];
            uint16_t sub_len = 64;
            if (pk->val_len == 65 && pk->val[0] == 0x04) {
                sub_pk[0] = 0x04;
                memcpy(sub_pk + 1, ctx->dev.pub, 64);
                sub_len = 65;
            } else {
                memcpy(sub_pk, ctx->dev.pub, 64);
            }
            anker_sim_spec_t sp[1];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, sub_pk, sub_len);
            uint8_t new_pt[80];
            int b = ctx->c->tlv_build(sp, n, new_pt, sizeof new_pt);
            if (b >= 0) {
                if (cipher_used == ANKER_CIP_NEG) {
                    uint8_t ct[96];
                    int cl = neg_encrypt(ctx->c, new_pt, (size_t)b, ct, sizeof ct);
                    if (cl >= 0) {
                        int fl = ctx->c->frame_build(f.function_type, f.opcode, 1, f.slave_id,
                                                     ct, (size_t)cl, out_frame, out_cap);
                        if (fl >= 0) { *out_len = (size_t)fl; }
                    }
                } else {
                    int fl = ctx->c->frame_build(f.function_type, f.opcode, 0, f.slave_id,
                                                 new_pt, (size_t)b, out_frame, out_cap);
                    if (fl >= 0) { *out_len = (size_t)fl; }
                }
                return 1;
            }
        }
    }

    if (f.encrypted && decrypt_ok) {
        if (cipher_used == ANKER_CIP_NEG) {
            int cl = neg_encrypt(ctx->c, pt, pt_len, ctx->tmp_ct, sizeof ctx->tmp_ct);
            if (cl >= 0) {
                int fl = ctx->c->frame_build(f.function_type, f.opcode, 1, f.slave_id,
                                             ctx->tmp_ct, (size_t)cl, out_frame, out_cap);
                if (fl >= 0) { *out_len = (size_t)fl; }
            }
            return 1;
        }
        if (ctx->dev.have_z && ctx->dev.cipher == ANKER_CIP_NONE) {
            if (cipher_used == ANKER_CIP_LEGACY_CBC128) {
                memcpy(ctx->dev.key, ctx->dev.Z, 16);
                memcpy(ctx->dev.iv, ctx->dev.Z + 16, 16);
                ctx->dev.keylen = 16;
                ctx->dev.cipher = ANKER_CIP_LEGACY_CBC128;
            } else if (cipher_used == ANKER_CIP_GCM128) {
                memcpy(ctx->dev.key, ctx->dev.Z, 16);
                memset(ctx->dev.iv, 0, sizeof ctx->dev.iv);
                memcpy(ctx->dev.iv, ctx->dev.Z + 16, 12);
                ctx->dev.keylen = 16;
                ctx->dev.cipher = ANKER_CIP_GCM128;
            } else {
                anker_sim_leg_derive_cbc256(ctx->c, &ctx->dev);
            }
        }
        if (cipher_used == ANKER_CIP_ACCOUNT && ctx->have_account_key) {
            ctx->dev.cipher = ANKER_CIP_ACCOUNT;
        }
        int fl = build_leg_frame(ctx, &ctx->dev, f.function_type, f.opcode, 1,
                                 pt, pt_len, out_frame, out_cap);
        if (fl >= 0) { *out_len = (size_t)fl; }
        return 1;
    }

    int fl = ctx->c->frame_build(f.function_type, f.opcode, f.encrypted, f.slave_id,
                                 raw_body, raw_len, out_frame, out_cap);
    if (fl >= 0) { *out_len = (size_t)fl; }
    return 1;
}

/* ---- Real Anker Device -> Gateway Entrypoint (MITM / PASSTHROUGH) ---- */

int anker_sim_on_dev_rx(anker_sim_ctx_t *ctx, const uint8_t *pkt, size_t pkt_len,
                        uint32_t now_ms,
                        anker_sim_decoded_t *dec_in,
                        uint8_t *out_frame, size_t out_cap, size_t *out_len) {
    if (!ctx || !ctx->c || !pkt || !pkt_len || !out_len) { return -1; }
    *out_len = 0;

    if (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) {
        if (pkt_len <= out_cap) {
            memcpy(out_frame, pkt, pkt_len);
            *out_len = pkt_len;
        }
    }

    anker_sim_frame_t f;
    memset(&f, 0, sizeof f);
    if (ctx->c->frame_parse(pkt, pkt_len, &f) != 1) {
        return (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) ? 1 : -1;
    }
    ctx->dev.slave_id = f.slave_id;

    const uint8_t *raw_body = NULL;
    size_t raw_len = 0;
    int rr = sim_reasm_push(ctx->dev.reasm, &f, &raw_body, &raw_len);
    if (rr == 0) { return 0; }
    if (rr < 0 || !raw_body) { return -1; }

    uint8_t *pt = ctx->tmp_pt;
    const size_t pt_cap = sizeof ctx->tmp_pt;
    size_t pt_len = 0;
    uint8_t cipher_used = ANKER_CIP_NONE;
    uint8_t decrypt_ok = 1;

    if (f.encrypted) {
        if (anker_sim_leg_decrypt(ctx, &ctx->dev, f.function_type, f.opcode,
                                  raw_body, raw_len, pt, pt_cap, &pt_len, &cipher_used) != 0) {
            decrypt_ok = 0;
        }
    } else {
        pt_len = raw_len > pt_cap ? pt_cap : raw_len;
        memcpy(pt, raw_body, pt_len);
    }

    anker_sim_decoded_t *d = dec_in ? dec_in : &ctx->tmp_dec;
    anker_sim_decode_body(ctx, d, ANKER_DIR_D2P, f.function_type, f.opcode,
                          f.encrypted, f.is_response, cipher_used, decrypt_ok,
                          pt, pt_len);
    anker_sim_catalog_record(&ctx->catalog, d, now_ms);

    if (ctx->mode == ANKER_SIM_MODE_PASSTHROUGH) {
        return 1;
    }

    if (f.function_type == ANKER_SIM_FT_ZX && f.opcode == 0x0821 && decrypt_ok) {
        const anker_sim_tlv_t *pk = find_tlv(d, 0xa1);
        if (pk && pk->val && pk->val_len >= 64 && ctx->dev.have_pub && ctx->phone.have_pub &&
            ctx->c->ecdh) {
            size_t m = pk->val_len > sizeof ctx->dev.peer_pub ? sizeof ctx->dev.peer_pub : pk->val_len;
            memcpy(ctx->dev.peer_pub, pk->val, m);
            ctx->dev.peer_pub_len = (uint8_t)m;
            if (ctx->c->ecdh(ctx->dev.priv, ctx->dev.peer_pub, ctx->dev.peer_pub_len,
                             ctx->dev.Z) == 32) {
                ctx->dev.have_z = 1;
                if (cipher_used == ANKER_CIP_NEG) {
                    memcpy(ctx->dev.key, ctx->dev.Z, 16);
                    memset(ctx->dev.iv, 0, sizeof ctx->dev.iv);
                    memcpy(ctx->dev.iv, ctx->dev.Z + 16, 12);
                    ctx->dev.keylen = 16;
                    ctx->dev.cipher = ANKER_CIP_GCM128;
                } else {
                    anker_sim_leg_derive_cbc256(ctx->c, &ctx->dev);
                }
            }
            uint8_t sub_pk[65];
            uint16_t sub_len = 64;
            if (cipher_used != ANKER_CIP_NEG && pk->val_len == 65 && pk->val[0] == 0x04) {
                sub_pk[0] = 0x04;
                memcpy(sub_pk + 1, ctx->phone.pub, 64);
                sub_len = 65;
            } else {
                memcpy(sub_pk, ctx->phone.pub, 64);
            }
            anker_sim_spec_t sp[1];
            size_t n = 0;
            add_bare(sp, &n, 0xa1, sub_pk, sub_len);
            uint8_t new_pt[80];
            new_pt[0] = d->has_status ? d->status : 0x00;
            int b = ctx->c->tlv_build(sp, n, new_pt + 1, sizeof new_pt - 1);
            if (b >= 0) {
                if (cipher_used == ANKER_CIP_NEG) {
                    uint8_t ct[96];
                    int cl = neg_encrypt(ctx->c, new_pt, (size_t)(1 + b), ct, sizeof ct);
                    if (cl >= 0) {
                        int fl = ctx->c->frame_build(f.function_type, f.opcode, 1, f.slave_id,
                                                     ct, (size_t)cl, out_frame, out_cap);
                        if (fl >= 0) { *out_len = (size_t)fl; }
                    }
                } else {
                    int fl = ctx->c->frame_build(f.function_type, f.opcode, 0, f.slave_id,
                                                 new_pt, (size_t)(1 + b), out_frame, out_cap);
                    if (fl >= 0) { *out_len = (size_t)fl; }
                }
                return 1;
            }
        }
    }

    if (f.encrypted && decrypt_ok) {
        if (cipher_used == ANKER_CIP_NEG) {
            int cl = neg_encrypt(ctx->c, pt, pt_len, ctx->tmp_ct, sizeof ctx->tmp_ct);
            if (cl >= 0) {
                int fl = ctx->c->frame_build(f.function_type, f.opcode, 1, f.slave_id,
                                             ctx->tmp_ct, (size_t)cl, out_frame, out_cap);
                if (fl >= 0) { *out_len = (size_t)fl; }
            }
            return 1;
        }
        int fl = build_leg_frame(ctx, &ctx->phone, f.function_type, f.opcode, 1,
                                 pt, pt_len, out_frame, out_cap);
        if (fl >= 0) { *out_len = (size_t)fl; }
        return 1;
    }

    int fl = ctx->c->frame_build(f.function_type, f.opcode, f.encrypted, f.slave_id,
                                 raw_body, raw_len, out_frame, out_cap);
    if (fl >= 0) { *out_len = (size_t)fl; }
    return 1;
}

/* ---- Arbitrary Frame Injection ---- */

int anker_sim_build_inject(const anker_sim_ctx_t *ctx, int to_dev,
                           uint8_t ft, uint16_t opcode, int encrypt,
                           const uint8_t *pt_body, size_t pt_len,
                           uint8_t *frame_out, size_t frame_cap,
                           anker_sim_decoded_t *dec_out) {
    if (!ctx || !ctx->c || !frame_out || (pt_len && !pt_body)) { return -1; }
    const anker_sim_leg_t *leg = to_dev ? &ctx->dev : &ctx->phone;
    int fl = build_leg_frame((anker_sim_ctx_t *)ctx, leg, ft, opcode, encrypt, pt_body, pt_len,
                             frame_out, frame_cap);
    if (fl < 0) { return -1; }
    if (dec_out) {
        uint8_t used_cip = (encrypt && leg->cipher != ANKER_CIP_NONE)
                               ? leg->cipher : ANKER_CIP_NONE;
        anker_sim_decode_body(ctx, dec_out,
                              to_dev ? ANKER_DIR_INJ_D : ANKER_DIR_INJ_P,
                              ft, opcode, (uint8_t)(used_cip != ANKER_CIP_NONE),
                              (uint8_t)((opcode & 0x0800u) != 0),
                              used_cip, 1, pt_body, pt_len);
    }
    return fl;
}

static uint8_t frame_xor(const uint8_t *b, size_t n) {
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) { c ^= b[i]; }
    return c;
}

int anker_sim_fragment_frame(const uint8_t *frame, size_t frame_len,
                             size_t max_pkt, anker_sim_frag_cb emit, void *arg) {
    if (!frame || !emit || frame_len < 10 || frame[0] != 0xFF || frame[1] != 0x09) {
        return -1;
    }
    if (max_pkt < 20) { max_pkt = 20; }
    if (max_pkt > 252) { max_pkt = 252; }
    if (frame_len <= max_pkt) {
        return emit(arg, frame, frame_len) == 0 ? 1 : -1;
    }

    const uint8_t *payload = frame + 9;
    size_t pay_len = frame_len - 10;
    size_t max_chunk = max_pkt - 11;
    size_t count = (pay_len + max_chunk - 1) / max_chunk;
    if (count < 2 || count > 8) { return -1; }

    uint8_t frag[256];
    size_t off = 0;
    for (size_t i = 0; i < count; i++) {
        size_t chunk = pay_len - off;
        if (chunk > max_chunk) { chunk = max_chunk; }
        size_t total = chunk + 11;
        frag[0] = 0xFF;
        frag[1] = 0x09;
        put_le16(frag + 2, (uint16_t)total);
        frag[4] = frame[4];
        frag[5] = frame[5];
        frag[6] = frame[6];
        frag[7] = (uint8_t)(frame[7] | 0x80u);
        frag[8] = frame[8];
        frag[9] = (uint8_t)(((i + 1) << 4) | (count & 0x0Fu));
        memcpy(frag + 10, payload + off, chunk);
        frag[total - 1] = frame_xor(frag, total - 1);
        if (emit(arg, frag, total) != 0) { return -1; }
        off += chunk;
    }
    return (int)count;
}
