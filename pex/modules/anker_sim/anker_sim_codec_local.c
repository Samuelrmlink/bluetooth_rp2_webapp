/*
 * Self-contained pure-C Anker codec & crypto fallback for anker_sim.
 *
 * Used automatically when running on a BTGW firmware built without
 * CONFIG_PROTO_ANKER (e.g. Fruit Jam default config). On firmwares that
 * provide PEX_GROUP_CODEC (Pico 2 W, Waveshare RP2350B, ESP32-C5, ESP32-C6),
 * anker_sim uses the host's pex_codec_* functions at runtime instead.
 */
#include "anker_sim_proto.h"
#include "codec/anker_frame.h"
#include "codec/anker_tlv.h"
#include "crypto/anker_crypto.h"
#include "crypto/ghash.h"
#include <string.h>

/* Freestanding PEX builds link with -nostdlib (no libm), while anker_tlv.c
 * calls round() for F32 telemetry promotion. Provide a tiny IEEE-754 helper. */
double round(double x) {
    if (x >= 0.0) { return (double)(int64_t)(x + 0.5); }
    return (double)(int64_t)(x - 0.5);
}

static int l_frame_parse(const uint8_t *buf, size_t len, anker_sim_frame_t *out) {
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

static int l_frame_build(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                         const uint8_t *payload, size_t n, uint8_t *out, size_t cap) {
    return anker_frame_build(ft, op, enc != 0, slave_id, payload, n, out, cap);
}

static void l_reasm_reset(void *st) {
    anker_reasm_reset((anker_reasm_t *)st);
}

static int l_reasm_push(void *st, const anker_sim_frame_t *f,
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

static int l_tlv_next(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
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

static int l_tlv_neg(const uint8_t **body, size_t *len, anker_sim_tlv_t *out) {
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

static int l_tlv_build(const anker_sim_spec_t *specs, size_t n, uint8_t *out, size_t cap) {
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

static int l_pubkey(const uint8_t d[32], uint8_t xy[64]) {
    return anker_pubkey_xy(d, xy) == 0 ? 64 : -1;
}

static int l_ecdh(const uint8_t d[32], const uint8_t *peer, size_t peer_len, uint8_t Z[32]) {
    return anker_ecdh_z(d, peer, peer_len, Z) == 0 ? 32 : -1;
}

static int l_kdf(const uint8_t Z[32], uint8_t *out, size_t outlen) {
    return anker_kdf(Z, out, outlen) == 0 ? (int)outlen : -1;
}

static int l_account_key(const char *id, uint8_t key[32], uint8_t iv[16]) {
    return anker_derive_account_key(id, key, iv) == 0 ? 32 : -1;
}

static int l_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t iv[16],
                 const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen) {
    int r = anker_aes_cbc(encrypt != 0, key, keylen, iv, in, n, out, cap, outlen);
    return r == 0 ? (int)(*outlen) : -1;
}

static int l_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                         const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                         uint8_t *out, size_t cap) {
    return anker_aes_gcm_encrypt(key, keylen, iv12, aad, aad_len, pt, n, out, cap);
}

static int l_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                         const uint8_t *body, size_t n, uint8_t *out, size_t cap) {
    return anker_aes_gcm_decrypt(key, keylen, iv12, body, n, out, cap);
}

static void l_ghash(const uint8_t H[16], const uint8_t *aad, size_t aad_len,
                    const uint8_t *ct, size_t ct_len, uint8_t out[16]) {
    ghash_aad_ct(H, aad, aad_len, ct, ct_len, out);
}

const anker_sim_crypto_t ANKER_SIM_LOCAL_CRYPTO = {
    .frame_parse = l_frame_parse,
    .frame_build = l_frame_build,
    .reasm_reset = l_reasm_reset,
    .reasm_push  = l_reasm_push,
    .tlv_next    = l_tlv_next,
    .tlv_neg     = l_tlv_neg,
    .tlv_build   = l_tlv_build,
    .pubkey      = l_pubkey,
    .ecdh        = l_ecdh,
    .kdf         = l_kdf,
    .account_key = l_account_key,
    .cbc         = l_cbc,
    .gcm_encrypt = l_gcm_encrypt,
    .gcm_decrypt = l_gcm_decrypt,
    .ghash       = l_ghash,
};
