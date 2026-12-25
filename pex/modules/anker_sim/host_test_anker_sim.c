/*
 * Host C unit tests for multi-product pex/modules/anker_sim (profiles + proto).
 * Links real src/codec/anker_frame.c, src/codec/anker_tlv.c,
 * src/crypto/anker_crypto.c, src/crypto/ghash.c, src/crypto/sha256.c,
 * third_party/tiny-AES-c/aes.c, micro-ecc/uECC.c, and pex/modules/drivers/anker_adv.c.
 */
#include "anker_sim_proto.h"
#include "anker_adv.h"
#include "codec/anker_frame.h"
#include "codec/anker_tlv.h"
#include "crypto/anker_crypto.h"
#include "crypto/ghash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

/* ---- Host codec/crypto vtable adapter ---- */

static int h_frame_parse(const uint8_t *buf, size_t len, anker_sim_frame_t *out) {
    anker_frame_t f;
    if (!anker_frame_parse(buf, len, &f)) { return 0; }
    out->version = f.version;
    out->slave_id = f.slave_id;
    out->function_type = f.function_type;
    out->encrypted = f.encrypted ? 1 : 0;
    out->fragmented = f.fragmented ? 1 : 0;
    out->is_response = f.is_response ? 1 : 0;
    out->frag_index = f.frag_index;
    out->frag_count = f.frag_count;
    out->checksum_ok = f.checksum_ok ? 1 : 0;
    out->length_ok = f.length_ok ? 1 : 0;
    out->opcode = f.opcode;
    out->payload_len = f.payload_len;
    out->payload = f.payload;
    return 1;
}

static int h_frame_build(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                         const uint8_t *payload, size_t n, uint8_t *out, size_t cap) {
    return anker_frame_build(ft, op, enc != 0, slave_id, payload, n, out, cap);
}

static void h_reasm_reset(void *st) {
    anker_reasm_reset((anker_reasm_t *)st);
}

static int h_reasm_push(void *st, const anker_sim_frame_t *f,
                        const uint8_t **out, size_t *outlen) {
    anker_frame_t af;
    memset(&af, 0, sizeof af);
    af.version = f->version;
    af.slave_id = f->slave_id;
    af.function_type = f->function_type;
    af.encrypted = f->encrypted != 0;
    af.fragmented = f->fragmented != 0;
    af.is_response = f->is_response != 0;
    af.frag_index = f->frag_index;
    af.frag_count = f->frag_count;
    af.checksum_ok = f->checksum_ok != 0;
    af.length_ok = f->length_ok != 0;
    af.opcode = f->opcode;
    af.payload_len = f->payload_len;
    af.payload = f->payload;
    int r = anker_reasm_push((anker_reasm_t *)st, &af, out);
    if (outlen) { *outlen = r > 0 ? (size_t)r : 0; }
    return r;
}

static int h_tlv_next(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
    if (!body || !*body || !len || *len == 0) { return 0; }
    anker_tlv_item_t it;
    int next = anker_tlv_next(*body, *len, 0, &it);
    if (next < 0) { return 0; }
    out->tag = it.tag;
    out->type = (uint8_t)it.type;
    out->type_byte = it.type_byte;
    out->raw = *body + it.off + 2;
    out->raw_len = it.len;
    out->val = *body + it.val_off;
    out->val_len = it.val_len;
    out->ival = it.ival;
    *body += next;
    *len -= (size_t)next;
    return 1;
}

static int h_tlv_neg(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
    if (!body || !*body || !len || *len < 2) { return 0; }
    const uint8_t *b = *body;
    size_t step = (size_t)b[1] + 2;
    if (step > *len) { return 0; }
    anker_tlv_item_t items[1];
    size_t n = 0;
    int cons = anker_tlv_parse_negotiation(b, step, items, 1, &n);
    if (cons <= 0 || n == 0) { return 0; }
    anker_tlv_item_t *it = &items[0];
    out->tag = it->tag;
    out->type = (uint8_t)it->type;
    out->type_byte = -1;
    out->raw = b + it->val_off;
    out->raw_len = it->val_len;
    out->val = b + it->val_off;
    out->val_len = it->val_len;
    out->ival = it->ival;
    *body += step;
    *len -= step;
    return 1;
}

static int h_tlv_build(const anker_sim_spec_t *specs, size_t n, uint8_t *out, size_t cap) {
    size_t pos = 0;
    for (size_t i = 0; i < n; i++) {
        anker_tlv_spec_t hs;
        memset(&hs, 0, sizeof hs);
        hs.tag = specs[i].tag;
        hs.enc = (anker_enc_t)specs[i].enc;
        hs.type_byte = specs[i].type_byte;
        hs.ival = specs[i].ival;
        hs.data = specs[i].data;
        hs.data_len = specs[i].data_len;
        int w = anker_tlv_build_item(&hs, out + pos, cap - pos);
        if (w < 0) { return -1; }
        pos += (size_t)w;
    }
    return (int)pos;
}

static int h_pubkey(const uint8_t d[32], uint8_t xy[64]) {
    return anker_pubkey_xy(d, xy) == 0 ? 64 : -1;
}

static int h_ecdh(const uint8_t d[32], const uint8_t *peer, size_t peer_len, uint8_t Z[32]) {
    return anker_ecdh_z(d, peer, peer_len, Z) == 0 ? 32 : -1;
}

static int h_kdf(const uint8_t Z[32], uint8_t *out, size_t outlen) {
    return anker_kdf(Z, out, outlen) == 0 ? (int)outlen : -1;
}

static int h_account_key(const char *id, uint8_t key[32], uint8_t iv[16]) {
    return anker_derive_account_key(id, key, iv) == 0 ? 32 : -1;
}

static int h_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t iv[16],
                 const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen) {
    int r = anker_aes_cbc(encrypt != 0, key, keylen, iv, in, n, out, cap, outlen);
    return r == 0 ? (int)(*outlen) : -1;
}

static int h_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                         const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                         uint8_t *out, size_t cap) {
    return anker_aes_gcm_encrypt(key, keylen, iv12, aad, aad_len, pt, n, out, cap);
}

static int h_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                         const uint8_t *body, size_t n, uint8_t *out, size_t cap) {
    return anker_aes_gcm_decrypt(key, keylen, iv12, body, n, out, cap);
}

static void h_ghash(const uint8_t H[16], const uint8_t *aad, size_t aad_len,
                    const uint8_t *ct, size_t ct_len, uint8_t out[16]) {
    ghash_aad_ct(H, aad, aad_len, ct, ct_len, out);
}

static const anker_sim_crypto_t HOST_CRYPTO = {
    .frame_parse = h_frame_parse,
    .frame_build = h_frame_build,
    .reasm_reset = h_reasm_reset,
    .reasm_push  = h_reasm_push,
    .tlv_next    = h_tlv_next,
    .tlv_neg     = h_tlv_neg,
    .tlv_build   = h_tlv_build,
    .pubkey      = h_pubkey,
    .ecdh        = h_ecdh,
    .kdf         = h_kdf,
    .account_key = h_account_key,
    .cbc         = h_cbc,
    .gcm_encrypt = h_gcm_encrypt,
    .gcm_decrypt = h_gcm_decrypt,
    .ghash       = h_ghash,
};

/* ---- Test 1: Multi-product profiles & advertisements (C1000, F3800+, A2687, Custom) ---- */
static void test_profiles_and_adv(void) {
    CHECK(anker_sim_profile_count() >= 10, "at least 10 built-in Anker profiles");

    const anker_sim_profile_t *c1000 = anker_sim_profile_by_code("C1000");
    const anker_sim_profile_t *f3800p = anker_sim_profile_by_code("F3800+");
    const anker_sim_profile_t *prime = anker_sim_profile_by_code("A2687");
    const anker_sim_profile_t *gen = anker_sim_profile_by_code("GENERIC");
    CHECK(c1000 && strcmp(c1000->product_type, "B105") == 0, "C1000 alias -> A1761/B105");
    CHECK(f3800p && strcmp(f3800p->code, "A1790P") == 0 && strcmp(f3800p->product_type, "B112") == 0,
          "F3800+ alias -> A1790P/B112");
    CHECK(anker_sim_profile_by_pt("B112") == f3800p, "pt lookup B112 -> A1790P");
    CHECK(prime && prime->fam_gcm == 1 && (prime->capability & 0x04), "A2687 is GCM family");
    CHECK(gen != NULL, "GENERIC profile present");

    const uint8_t mac[6] = { 0xDA, 0x17, 0x90, 0xAA, 0xBB, 0xCC };
    uint8_t adv[31], scan[31];
    uint16_t adv_len = 0, scan_len = 0;

    /* F3800 Plus adv round-trip through anker_adv_identify */
    anker_sim_ctx_t ctx;
    anker_sim_init(&ctx, &HOST_CRYPTO);
    CHECK(anker_sim_set_profile(&ctx, f3800p) == 0, "set_profile F3800+");
    CHECK(anker_sim_build_adv_for_ctx(&ctx, mac, NULL, adv, &adv_len, scan, &scan_len) == 0,
          "build F3800+ adv");
    anker_adv_t id;
    const char *why = NULL;
    CHECK(anker_adv_identify(adv + 9, (size_t)(adv[7] - 1), mac, 1, &id, &why) == 1,
          "anker_adv_identify accepts F3800+ adv");
    CHECK(strcmp(id.product_type, "B112") == 0, "F3800+ product_type == B112");
    CHECK(id.gcm_hint == 0, "F3800+ is CBC family (gcm_hint == 0)");

    /* A2687 Prime GCM adv round-trip */
    CHECK(anker_sim_set_profile(&ctx, prime) == 0, "set_profile A2687");
    CHECK(anker_sim_build_adv_for_ctx(&ctx, mac, NULL, adv, &adv_len, scan, &scan_len) == 0,
          "build A2687 adv");
    CHECK(anker_adv_identify(adv + 9, (size_t)(adv[7] - 1), mac, 1, &id, &why) == 1,
          "anker_adv_identify accepts A2687 adv");
    CHECK(strcmp(id.product_type, "B405") == 0 && id.gcm_hint == 1,
          "A2687 product_type == B405 with gcm_hint == 1");

    /* Custom future Anker product (e.g. SOLIX E10 = B312) via GENERIC */
    CHECK(anker_sim_set_profile(&ctx, gen) == 0, "set_profile GENERIC");
    CHECK(anker_sim_set_custom_product(&ctx, "b312", 0x00, 0) == 0, "custom product_type B312");
    CHECK(anker_sim_build_adv_for_ctx(&ctx, mac, "SOLIX E10", adv, &adv_len, scan, &scan_len) == 0,
          "build custom B312 adv");
    CHECK(anker_adv_identify(adv + 9, (size_t)(adv[7] - 1), mac, 1, &id, &why) == 1,
          "anker_adv_identify accepts custom B312 adv");
    CHECK(strcmp(id.product_type, "B312") == 0, "custom product_type == B312");

    /* Clone adv with rewritten MAC */
    const uint8_t new_mac[6] = { 0xC1, 0x22, 0x33, 0x44, 0x55, 0x66 };
    uint8_t adv2[31], scan2[31];
    uint16_t adv2_len = 0, scan2_len = 0;
    CHECK(anker_sim_clone_adv(adv + 9, (size_t)(adv[7] - 1), new_mac, "SOLIX E10 MITM",
                              adv2, &adv2_len, scan2, &scan2_len) == 0,
          "clone_adv succeeds");
    anker_adv_t id2;
    CHECK(anker_adv_identify(adv2 + 9, (size_t)(adv2[7] - 1), new_mac, 1, &id2, &why) == 1 &&
          strcmp(id2.product_type, "B312") == 0, "cloned B312 adv validates with rewritten MAC");
}

/* ---- Helper: simulated phone client (supports CBC256 and GCM128) ---- */
typedef struct {
    uint8_t priv[32];
    uint8_t pub[64];
    uint8_t Z[32];
    uint8_t key[32];
    uint8_t iv[16];
    int     enc_ready;
    int     use_gcm;
    anker_reasm_t reasm;
} phone_client_t;

static void phone_init(phone_client_t *p, uint8_t seed, int use_gcm) {
    memset(p, 0, sizeof *p);
    p->use_gcm = use_gcm;
    for (int i = 0; i < 32; i++) { p->priv[i] = (uint8_t)(seed + i * 7 + 3); }
    p->priv[0] &= 0x3F;
    p->priv[31] |= 1;
    CHECK(anker_pubkey_xy(p->priv, p->pub) == 0, "phone pubkey generated");
    anker_reasm_reset(&p->reasm);
}

static const uint8_t TEST_AAD[16] = {
    0x33, 0x22, 0x11, 0x00, 0x77, 0x66, 0x55, 0x44, 0xbb, 0xaa, 0x99, 0x88, 0xff, 0xee, 0xdd, 0xcc
};

static int phone_build_req(phone_client_t *p, uint8_t ft, uint16_t op, int enc,
                           const uint8_t *pt, size_t pt_len,
                           uint8_t *frame, size_t cap) {
    uint8_t ct[ANKER_SIM_MAX_BODY];
    const uint8_t *pay = pt;
    size_t plen = pt_len;
    if (enc) {
        if (p->use_gcm) {
            int cl = anker_aes_gcm_encrypt(p->key, 16, p->iv, TEST_AAD, 16, pt, pt_len, ct, sizeof ct);
            if (cl < 0) { return -1; }
            pay = ct;
            plen = (size_t)cl;
        } else {
            size_t cl = 0;
            if (anker_aes_cbc(true, p->key, 32, p->iv, pt, pt_len, ct, sizeof ct, &cl) != 0) {
                return -1;
            }
            pay = ct;
            plen = cl;
        }
    }
    return anker_frame_build(ft, op, enc != 0, 0, pay, plen, frame, cap);
}

static int phone_decrypt_rsp(phone_client_t *p, const uint8_t *frame, size_t flen,
                             uint16_t *op_out, uint8_t *pt_out, size_t pt_cap, size_t *pt_len) {
    anker_frame_t f;
    if (!anker_frame_parse(frame, flen, &f)) { return -1; }
    if (!f.checksum_ok || !f.length_ok) { return -1; }
    const uint8_t *raw = NULL;
    int rlen = anker_reasm_push(&p->reasm, &f, &raw);
    if (rlen <= 0) { return 0; }
    if (op_out) { *op_out = f.opcode; }
    if (f.encrypted) {
        if (!p->enc_ready) { return -1; }
        if (p->use_gcm) {
            int pl = anker_aes_gcm_decrypt(p->key, 16, p->iv, raw, (size_t)rlen, pt_out, pt_cap);
            if (pl < 0) { return -1; }
            *pt_len = (size_t)pl;
        } else {
            if (anker_aes_cbc(false, p->key, 32, p->iv, raw, (size_t)rlen, pt_out, pt_cap, pt_len) != 0) {
                return -1;
            }
        }
    } else {
        if ((size_t)rlen > pt_cap) { return -1; }
        memcpy(pt_out, raw, (size_t)rlen);
        *pt_len = (size_t)rlen;
    }
    return 1;
}

static void make_scalar(uint8_t out[32], uint8_t seed) {
    for (int i = 0; i < 32; i++) { out[i] = (uint8_t)(seed * 13 + i * 11 + 5); }
    out[0] &= 0x3F;
    out[31] |= 1;
}

/* ---- Test 2: Standalone C1000 & F3800+ Simulator + Unknown Discovery ---- */
static void test_standalone_simulators(void) {
    /* Part A: SOLIX C1000 (A1761) */
    anker_sim_ctx_t sim;
    anker_sim_init(&sim, &HOST_CRYPTO);
    sim.mode = ANKER_SIM_MODE_SIM;

    uint8_t sim_priv[32];
    make_scalar(sim_priv, 0x42);
    CHECK(anker_sim_set_keys(&sim, sim_priv, sim_priv) == 0, "sim keys set");

    phone_client_t phone;
    phone_init(&phone, 0x19, 0);

    uint8_t req[ANKER_SIM_MAX_FRAME], rsp[ANKER_SIM_MAX_FRAME], pt[ANKER_SIM_MAX_BODY];
    size_t rsp_len = 0, pt_len = 0;
    int to_dev = 0, push_tel = 0;
    uint16_t rsp_op = 0;
    anker_sim_decoded_t dec_in, dec_out;

    uint8_t ep4[4] = { 0x10, 0x20, 0x30, 0x65 };
    anker_tlv_spec_t s1[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = ep4, .data_len = 4 }};
    int bl = anker_tlv_build_payload(s1, 1, pt, sizeof pt);
    int fl = phone_build_req(&phone, 0x01, 0x0029, 0, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 200, 1700000101u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "C1000 sim handles 0x0029");
    CHECK(dec_out.opcode == 0x0829 && dec_out.tlv_count == 3, "C1000 replies 0x0829 with 3 TLVs");

    /* ECDH 0x0021 */
    anker_tlv_spec_t s21[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = phone.pub, .data_len = 64 }};
    bl = anker_tlv_build_payload(s21, 1, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x01, 0x0021, 0, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 300, 1700000102u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "C1000 sim handles 0x0021");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0821 && pt_len >= 67, "phone receives 0x0821");
    CHECK(anker_ecdh_z(phone.priv, pt + 3, 64, phone.Z) == 0, "phone ECDH ok");
    uint8_t kdf[64];
    CHECK(anker_kdf(phone.Z, kdf, 64) == 0, "phone KDF ok");
    memcpy(phone.key, kdf, 32);
    memcpy(phone.iv, kdf + 32, 16);
    phone.enc_ready = 1;

    /* C1000 0x0040 poll + setter 0x004A */
    uint8_t sel[1] = { 0x21 };
    anker_tlv_spec_t s40[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 }};
    bl = anker_tlv_build_payload(s40, 1, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x0040, 1, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 400, 1700000103u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "C1000 sim handles 0x0040");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0840, "phone decrypts 0x0840");
    anker_tlv_item_t batt;
    CHECK(anker_tlv_find_tag(pt + 1, pt_len - 1, 0xc1, &batt) && batt.ival == 78, "battery_pct == 78");

    /* C1000 UltraFast Charging setter 0x005E (ON -> e5=1, OFF -> e5=0) */
    anker_tlv_spec_t s5e_on[2] = {
        { .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 },
        { .tag = 0xa2, .enc = ANKER_ENC_U8, .type_byte = -1, .ival = 1 },
    };
    bl = anker_tlv_build_payload(s5e_on, 2, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x005E, 1, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 410, 1700000104u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1 &&
          dec_in.known_op == 1 && sim.st.ultra_fast_charging == 1 && push_tel == 1,
          "C1000 sim handles 0x005E ON (ultra_fast_charging=1)");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x085E && pt[0] == 0x00, "phone decrypts 0x085E ON ack");

    s5e_on[1].ival = 0;
    bl = anker_tlv_build_payload(s5e_on, 2, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x005E, 1, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 420, 1700000105u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1 &&
          sim.st.ultra_fast_charging == 0 && push_tel == 1,
          "C1000 sim handles 0x005E OFF (ultra_fast_charging=0)");

    /* Part B: Switch to SOLIX F3800 Plus (A1790P / B112) and test discovery highlighting */
    CHECK(anker_sim_set_profile(&sim, anker_sim_profile_by_code("F3800+")) == 0, "switch to F3800+");
    /* Hypothetical F3800+ 240V NEMA 14-50 opcode 0x0065 -> MUST be flagged NEW OP & auto-ACKed */
    anker_tlv_spec_t s65[2] = {
        { .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 },
        { .tag = 0xe9, .enc = ANKER_ENC_U8, .type_byte = -1, .ival = 1 },
    };
    bl = anker_tlv_build_payload(s65, 2, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x0065, 1, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 500, 1700000104u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "F3800+ sim handles unknown opcode 0x0065");
    CHECK(dec_in.known_op == 0 && dec_in.unknown_tag_count == 1,
          "F3800+ flags 0x0065 + tag 0xE9 as unknown");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0865 && pt[0] == 0x00, "F3800+ auto-ACKs 0x0065 -> 0x0865");
}

/* ---- Test 3: Active MITM on SOLIX F3800 Plus (A1790P) ---- */
static void test_active_mitm_f3800_plus(void) {
    anker_sim_ctx_t real_f3800p;
    anker_sim_init(&real_f3800p, &HOST_CRYPTO);
    anker_sim_set_profile(&real_f3800p, anker_sim_profile_by_code("A1790P"));
    real_f3800p.mode = ANKER_SIM_MODE_SIM;
    real_f3800p.st.battery_pct = 94;
    real_f3800p.st.ac_charge_power_w = 2400;
    uint8_t dev_priv[32];
    make_scalar(dev_priv, 0x77);
    CHECK(anker_sim_set_keys(&real_f3800p, dev_priv, dev_priv) == 0, "real F3800+ key set");

    anker_sim_ctx_t mitm;
    anker_sim_init(&mitm, &HOST_CRYPTO);
    anker_sim_set_profile(&mitm, anker_sim_profile_by_pt("B112"));
    mitm.mode = ANKER_SIM_MODE_MITM;
    uint8_t gw_priv_phone[32], gw_priv_dev[32];
    make_scalar(gw_priv_phone, 0x31);
    make_scalar(gw_priv_dev, 0x55);
    CHECK(anker_sim_set_keys(&mitm, gw_priv_phone, gw_priv_dev) == 0, "MITM keys set");

    phone_client_t phone;
    phone_init(&phone, 0x11, 0);

    uint8_t f_p2m[ANKER_SIM_MAX_FRAME], f_m2d[ANKER_SIM_MAX_FRAME];
    uint8_t f_d2m[ANKER_SIM_MAX_FRAME], f_m2p[ANKER_SIM_MAX_FRAME];
    uint8_t pt[ANKER_SIM_MAX_BODY];
    size_t len_m2d = 0, len_d2m = 0, len_m2p = 0, pt_len = 0;
    int to_dev = 0, push_tel = 0;
    uint16_t rsp_op = 0;
    anker_sim_decoded_t d_p2m, d_d2m, d_tmp;

    /* 0x0021 ECDH across MITM */
    anker_tlv_spec_t s21[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = phone.pub, .data_len = 64 }};
    int bl = anker_tlv_build_payload(s21, 1, pt, sizeof pt);
    int fl = phone_build_req(&phone, 0x01, 0x0021, 0, pt, (size_t)bl, f_p2m, sizeof f_p2m);

    CHECK(anker_sim_on_phone_rx(&mitm, f_p2m, (size_t)fl, 1000, 1700001000u,
                                &d_p2m, f_m2d, sizeof f_m2d, &len_m2d, &to_dev, NULL, NULL) == 1 &&
          to_dev == 1 && len_m2d > 0, "MITM forwards rewritten 0x0021 to F3800+");
    CHECK(anker_sim_on_phone_rx(&real_f3800p, f_m2d, len_m2d, 1010, 1700001000u,
                                &d_tmp, f_d2m, sizeof f_d2m, &len_d2m, &to_dev, NULL, &push_tel) == 1,
          "Real F3800+ replies 0x0821");
    CHECK(anker_sim_on_dev_rx(&mitm, f_d2m, len_d2m, 1020,
                              &d_d2m, f_m2p, sizeof f_m2p, &len_m2p) == 1,
          "MITM forwards rewritten 0x0821 to phone");
    CHECK(phone_decrypt_rsp(&phone, f_m2p, len_m2p, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0821, "Phone received MITM 0x0821");
    CHECK(anker_ecdh_z(phone.priv, pt + 3, 64, phone.Z) == 0, "Phone derived Z");
    uint8_t kdf[64];
    CHECK(anker_kdf(phone.Z, kdf, 64) == 0, "Phone KDF ok");
    memcpy(phone.key, kdf, 32);
    memcpy(phone.iv, kdf + 32, 16);
    phone.enc_ready = 1;

    CHECK(memcmp(phone.key, real_f3800p.phone.key, 32) != 0, "Phone AES-256 key != Real F3800+ key");

    /* Encrypted 0x0040 telemetry poll through MITM */
    uint8_t sel[1] = { 0x21 };
    anker_tlv_spec_t s40[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 }};
    bl = anker_tlv_build_payload(s40, 1, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x0040, 1, pt, (size_t)bl, f_p2m, sizeof f_p2m);
    CHECK(anker_sim_on_phone_rx(&mitm, f_p2m, (size_t)fl, 1100, 1700001001u,
                                &d_p2m, f_m2d, sizeof f_m2d, &len_m2d, &to_dev, NULL, NULL) == 1,
          "MITM decrypted/re-encrypted 0x0040");
    CHECK(anker_sim_on_phone_rx(&real_f3800p, f_m2d, len_m2d, 1110, 1700001001u,
                                &d_tmp, f_d2m, sizeof f_d2m, &len_d2m, &to_dev, NULL, &push_tel) == 1,
          "Real F3800+ generated 0x0840");
    CHECK(anker_sim_on_dev_rx(&mitm, f_d2m, len_d2m, 1120,
                              &d_d2m, f_m2p, sizeof f_m2p, &len_m2p) == 1,
          "MITM decrypted/re-encrypted F3800+ 0x0840");
    /* Because F3800+ leaves report_tags NULL for discovery, MITM flags unknown_tag_count > 10 */
    CHECK(d_d2m.decrypt_ok == 1 && d_d2m.unknown_tag_count > 10,
          "F3800+ MITM flags unverified telemetry tags for discovery");
    CHECK(phone_decrypt_rsp(&phone, f_m2p, len_m2p, &rsp_op, pt, sizeof pt, &pt_len) == 1,
          "Phone decrypted F3800+ 0x0840 via MITM");
    anker_tlv_item_t batt;
    CHECK(anker_tlv_find_tag(pt + 1, pt_len - 1, 0xc1, &batt) && batt.ival == 94,
          "Phone received F3800+ battery_pct == 94 via MITM");

    /* Encrypted F3800+ setter 0x0044 (3000W AC charge) */
    anker_tlv_spec_t s44[2] = {
        { .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 },
        { .tag = 0xa2, .enc = ANKER_ENC_U16, .type_byte = -1, .ival = 3000 },
    };
    bl = anker_tlv_build_payload(s44, 2, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x0044, 1, pt, (size_t)bl, f_p2m, sizeof f_p2m);
    CHECK(anker_sim_on_phone_rx(&mitm, f_p2m, (size_t)fl, 1200, 1700001002u,
                                &d_p2m, f_m2d, sizeof f_m2d, &len_m2d, &to_dev, NULL, NULL) == 1,
          "MITM relayed 0x0044 (3000W)");
    CHECK(anker_sim_on_phone_rx(&real_f3800p, f_m2d, len_m2d, 1210, 1700001002u,
                                &d_tmp, f_d2m, sizeof f_d2m, &len_d2m, &to_dev, NULL, &push_tel) == 1,
          "Real F3800+ accepted 0x0044");
    CHECK(real_f3800p.st.ac_charge_power_w == 3000, "Real F3800+ ac_charge_power_w == 3000");

    /* Inject frame toward real F3800+ */
    uint8_t inj[ANKER_SIM_MAX_FRAME];
    anker_sim_decoded_t inj_dec;
    anker_tlv_spec_t s4b[2] = {
        { .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 },
        { .tag = 0xa2, .enc = ANKER_ENC_U8, .type_byte = -1, .ival = 1 },
    };
    bl = anker_tlv_build_payload(s4b, 2, pt, sizeof pt);
    int il = anker_sim_build_inject(&mitm, 1, 0x0F, 0x004B, 1, pt, (size_t)bl, inj, sizeof inj, &inj_dec);
    CHECK(il > 0 && anker_sim_on_phone_rx(&real_f3800p, inj, (size_t)il, 1300, 1700001003u,
                                          &d_tmp, f_d2m, sizeof f_d2m, &len_d2m, &to_dev, NULL, &push_tel) == 1,
          "Real F3800+ accepted injected 0x004B");
    CHECK(real_f3800p.st.car_output_enabled == 1, "Real F3800+ car_output_enabled == 1");
}

/* ---- Test 4: Anker Prime A2687 (GCM128 family) simulator ---- */
static void test_prime_a2687_gcm_simulator(void) {
    anker_sim_ctx_t sim;
    anker_sim_init(&sim, &HOST_CRYPTO);
    CHECK(anker_sim_set_profile(&sim, anker_sim_profile_by_code("A2687")) == 0, "set_profile A2687");
    uint8_t sim_priv[32];
    make_scalar(sim_priv, 0x61);
    CHECK(anker_sim_set_keys(&sim, sim_priv, sim_priv) == 0, "A2687 sim keys set");

    phone_client_t phone;
    phone_init(&phone, 0x22, 1);

    uint8_t req[ANKER_SIM_MAX_FRAME], rsp[ANKER_SIM_MAX_FRAME], pt[ANKER_SIM_MAX_BODY];
    size_t rsp_len = 0, pt_len = 0;
    int to_dev = 0, push_tel = 0;
    uint16_t rsp_op = 0;
    anker_sim_decoded_t dec_in, dec_out;

    /* 0x0021 ECDH (profile fam_gcm=1 -> GCM128 session derived!) */
    anker_tlv_spec_t s21[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = phone.pub, .data_len = 64 }};
    int bl = anker_tlv_build_payload(s21, 1, pt, sizeof pt);
    int fl = phone_build_req(&phone, 0x01, 0x0021, 0, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 100, 1700003000u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "A2687 sim handles 0x0021");
    CHECK(sim.phone.cipher == ANKER_CIP_GCM128, "A2687 sim derived GCM128 session");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0821 && pt_len >= 67, "phone received A2687 0x0821");
    CHECK(anker_ecdh_z(phone.priv, pt + 3, 64, phone.Z) == 0, "phone ECDH ok");
    memcpy(phone.key, phone.Z, 16);
    memcpy(phone.iv, phone.Z + 16, 12);
    phone.enc_ready = 1;

    /* Encrypted GCM 0x0200 poll -> 0x0A00 Prime telemetry */
    uint8_t sel[1] = { 0x21 };
    anker_tlv_spec_t s200[1] = {{ .tag = 0xa1, .enc = ANKER_ENC_BYTES, .type_byte = -2, .data = sel, .data_len = 1 }};
    bl = anker_tlv_build_payload(s200, 1, pt, sizeof pt);
    fl = phone_build_req(&phone, 0x0F, 0x0200, 1, pt, (size_t)bl, req, sizeof req);
    CHECK(anker_sim_on_phone_rx(&sim, req, (size_t)fl, 200, 1700003001u,
                                &dec_in, rsp, sizeof rsp, &rsp_len, &to_dev, &dec_out, &push_tel) == 1,
          "A2687 sim handles GCM 0x0200");
    CHECK(dec_in.decrypt_ok == 1 && dec_in.cipher == ANKER_CIP_GCM128 && dec_in.known_op == 1,
          "A2687 decrypted GCM128 0x0200 as known op");
    CHECK(phone_decrypt_rsp(&phone, rsp, rsp_len, &rsp_op, pt, sizeof pt, &pt_len) == 1 &&
          rsp_op == 0x0A00 && pt[0] == 0x00, "phone decrypted GCM128 0x0A00 telemetry");
}

/* ---- Test 5: FF09 fragmentation & reassembly ---- */
typedef struct {
    anker_reasm_t reasm;
    int frag_count;
    size_t max_seen;
    uint8_t out_body[ANKER_SIM_MAX_BODY];
    size_t out_len;
    int completed;
} frag_sink_t;

static int on_frag(void *arg, const uint8_t *frag, size_t len) {
    frag_sink_t *s = (frag_sink_t *)arg;
    s->frag_count++;
    if (len > s->max_seen) { s->max_seen = len; }
    anker_frame_t f;
    if (!anker_frame_parse(frag, len, &f) || !f.checksum_ok || !f.length_ok) { return -1; }
    const uint8_t *out = NULL;
    int r = anker_reasm_push(&s->reasm, &f, &out);
    if (r > 0 && out) {
        memcpy(s->out_body, out, (size_t)r);
        s->out_len = (size_t)r;
        s->completed = 1;
    }
    return 0;
}

static void test_ff09_fragmentation(void) {
    anker_sim_ctx_t sim;
    anker_sim_init(&sim, &HOST_CRYPTO);
    uint8_t frame[ANKER_SIM_MAX_FRAME];
    int fl = anker_sim_build_telemetry_frame(&sim, 1700002000u, frame, sizeof frame, NULL);
    CHECK(fl > 180, "telemetry frame > 180 bytes");

    frag_sink_t sink;
    memset(&sink, 0, sizeof sink);
    anker_reasm_reset(&sink.reasm);
    int nfrags = anker_sim_fragment_frame(frame, (size_t)fl, 100, on_frag, &sink);
    CHECK(nfrags >= 3 && sink.frag_count == nfrags, "split into >=3 FF09 fragments at max_pkt=100");
    CHECK(sink.max_seen <= 100, "every fragment <= 100 bytes");
    CHECK(sink.completed == 1, "reassembled cleanly via anker_reasm_push");
    CHECK(sink.out_len == (size_t)(fl - 10) && memcmp(sink.out_body, frame + 9, sink.out_len) == 0,
          "reassembled payload matches original byte-for-byte");
}

int main(void) {
    test_profiles_and_adv();
    test_standalone_simulators();
    test_active_mitm_f3800_plus();
    test_prime_a2687_gcm_simulator();
    test_ff09_fragmentation();

    printf("anker_sim multi-product host tests: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
