/*
 * Runtime codec & crypto fallback implementation for the Anker PEX driver.
 * Mirrors src/pex/pex_gw_codec.c return semantics 1:1 when PEX_GROUP_CODEC is
 * absent on the host firmware (e.g. CONFIG_PROTO_ANKER not set).
 */
#define ANKER_CODEC_FALLBACK_IMPL
#include "anker_codec_fallback.h"
#include "codec/anker_frame.h"
#include "codec/anker_tlv.h"
#include "crypto/anker_crypto.h"
#include "crypto/ghash.h"
#include <string.h>

_Static_assert(sizeof(anker_reasm_t) <= PEX_CODEC_REASM_SIZE, "reasm state exceeds PEX_CODEC_REASM_SIZE");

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

/* Freestanding PEX builds link with -nostdlib (no libm), while anker_tlv.c
 * calls round() for F32 telemetry promotion. */
double round(double x) {
    if (x >= 0.0) { return (double)(int64_t)(x + 0.5); }
    return (double)(int64_t)(x - 0.5);
}

static uint8_t s_use_host;

int anker_fb_init(void) {
    s_use_host = (pex_has(PEX_GROUP_CODEC) >= 0x00010000u &&
                  pex_avail(pex_codec_frame_parse) &&
                  pex_avail(pex_codec_frame_build) &&
                  pex_avail(pex_codec_reasm_reset) &&
                  pex_avail(pex_codec_reasm_push) &&
                  pex_avail(pex_codec_tlv_next) &&
                  pex_avail(pex_codec_tlv_neg) &&
                  pex_avail(pex_codec_tlv_build) &&
                  pex_avail(pex_codec_pubkey) &&
                  pex_avail(pex_codec_ecdh) &&
                  pex_avail(pex_codec_kdf) &&
                  pex_avail(pex_codec_account_key) &&
                  pex_avail(pex_codec_cbc) &&
                  pex_avail(pex_codec_gcm_encrypt) &&
                  pex_avail(pex_codec_gcm_decrypt) &&
                  pex_avail(pex_codec_ghash)) ? 1u : 0u;
    return (int)s_use_host;
}

static void fill_tlv(pex_codec_tlv_t *o, const anker_tlv_item_t *it, const uint8_t *base, int neg) {
    memset(o, 0, sizeof *o);
    o->tag = it->tag;
    o->type = (uint8_t)it->type;
    o->type_byte = it->type_byte;
    o->ival = it->ival;
    if (neg) {
        o->raw = base + it->val_off;
        o->raw_len = it->val_len;
        o->val = o->raw;
        o->val_len = it->val_len;
    } else {
        o->raw = anker_tlv_raw(it, base);
        o->raw_len = anker_tlv_raw_len(it);
        o->val = base + it->val_off;
        o->val_len = it->val_len;
    }
}

int anker_fb_frame_parse(const uint8_t *buf, size_t len, pex_codec_frame_t *out) {
    if (s_use_host) { return pex_codec_frame_parse(buf, len, out); }
    if (!buf || !out) { return PEX_EINVAL; }
    anker_frame_t f;
    if (!anker_frame_parse(buf, len, &f)) { return 0; }
    memset(out, 0, sizeof *out);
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

int anker_fb_frame_build(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                         const uint8_t *payload, size_t n, uint8_t *out, size_t cap) {
    if (s_use_host) { return pex_codec_frame_build(ft, op, enc, slave_id, payload, n, out, cap); }
    int w = anker_frame_build(ft, op, enc != 0, slave_id, payload, n, out, cap);
    return w < 0 ? PEX_ENOSPC : w;
}

void anker_fb_reasm_reset(void *st) {
    if (s_use_host) { pex_codec_reasm_reset(st); return; }
    if (st) { anker_reasm_reset((anker_reasm_t *)st); }
}

int anker_fb_reasm_push(void *st, const pex_codec_frame_t *f,
                        const uint8_t **out, size_t *outlen) {
    if (s_use_host) { return pex_codec_reasm_push(st, f, out, outlen); }
    if (!st || !f) { return PEX_EINVAL; }
    anker_frame_t a;
    memset(&a, 0, sizeof a);
    a.opcode = f->opcode;
    a.fragmented = f->fragmented != 0;
    a.frag_index = f->frag_index;
    a.frag_count = f->frag_count;
    a.payload = f->payload;
    a.payload_len = f->payload_len;
    const uint8_t *p = NULL;
    int n = anker_reasm_push((anker_reasm_t *)st, &a, &p);
    if (out) { *out = n > 0 ? p : NULL; }
    if (outlen) { *outlen = n > 0 ? (size_t)n : 0; }
    return n;
}

int anker_fb_tlv_next(const uint8_t **body, size_t *len, pex_codec_tlv_t *out) {
    if (s_use_host) { return pex_codec_tlv_next(body, len, out); }
    if (!body || !*body || !len || !out) { return PEX_EINVAL; }
    anker_tlv_item_t it;
    int next = anker_tlv_next(*body, *len, 0, &it);
    if (next < 0) { return 0; }
    fill_tlv(out, &it, *body, 0);
    *body += next;
    *len -= (size_t)next;
    return 1;
}

int anker_fb_tlv_neg(const uint8_t **body, size_t *len, pex_codec_tlv_t *out) {
    if (s_use_host) { return pex_codec_tlv_neg(body, len, out); }
    if (!body || !*body || !len || !out) { return PEX_EINVAL; }
    const uint8_t *b = *body;
    size_t n = *len;
    if (n < 2) { return 0; }
    uint8_t nn = b[1];
    if ((size_t)nn + 2 > n) { return 0; }
    anker_tlv_item_t items[1];
    size_t count = 0;
    uint8_t one[2 + 255];
    memcpy(one, b, (size_t)nn + 2);
    if (anker_tlv_parse_negotiation(one, (size_t)nn + 2, items, 1, &count) < 0 || count != 1) {
        return 0;
    }
    fill_tlv(out, &items[0], one, 1);
    out->raw = b + 2;
    out->val = b + 2;
    *body += (size_t)nn + 2;
    *len -= (size_t)nn + 2;
    return 1;
}

int anker_fb_tlv_build(const pex_codec_spec_t *specs, size_t n, uint8_t *out, size_t cap) {
    if (s_use_host) { return pex_codec_tlv_build(specs, n, out, cap); }
    if (!specs || !out) { return PEX_EINVAL; }
    size_t used = 0;
    for (size_t i = 0; i < n; i++) {
        anker_tlv_spec_t s;
        memset(&s, 0, sizeof s);
        s.tag = specs[i].tag;
        s.enc = (anker_enc_t)specs[i].enc;
        s.type_byte = specs[i].type_byte;
        s.ival = specs[i].ival;
        s.data = specs[i].data;
        s.data_len = specs[i].data_len;
        int w = anker_tlv_build_item(&s, out + used, cap - used);
        if (w < 0) { return PEX_ENOSPC; }
        used += (size_t)w;
    }
    return (int)used;
}

int anker_fb_pubkey(const uint8_t *d, uint8_t *xy) {
    if (s_use_host) { return pex_codec_pubkey(d, xy); }
    if (!d || !xy) { return PEX_EINVAL; }
    return anker_pubkey_xy(d, xy) == 0 ? 64 : PEX_EIO;
}

int anker_fb_ecdh(const uint8_t *d, const uint8_t *peer, size_t peer_len, uint8_t *Z) {
    if (s_use_host) { return pex_codec_ecdh(d, peer, peer_len, Z); }
    if (!d || !peer || !Z) { return PEX_EINVAL; }
    return anker_ecdh_z(d, peer, peer_len, Z) == 0 ? 32 : PEX_EIO;
}

int anker_fb_kdf(const uint8_t *Z, uint8_t *out, size_t outlen) {
    if (s_use_host) { return pex_codec_kdf(Z, out, outlen); }
    if (!Z || !out) { return PEX_EINVAL; }
    return anker_kdf(Z, out, outlen) == 0 ? (int)outlen : PEX_EINVAL;
}

int anker_fb_account_key(const char *id, uint8_t *key, uint8_t *iv) {
    if (s_use_host) { return pex_codec_account_key(id, key, iv); }
    if (!id || !key || !iv) { return PEX_EINVAL; }
    return anker_derive_account_key(id, key, iv) == 0 ? 32 : PEX_EINVAL;
}

int anker_fb_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t *iv,
                 const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen) {
    if (s_use_host) { return pex_codec_cbc(encrypt, key, keylen, iv, in, n, out, cap, outlen); }
    size_t ol = 0;
    int rc = anker_aes_cbc(encrypt != 0, key, keylen, iv, in, n, out, cap, &ol);
    if (outlen) { *outlen = rc == 0 ? ol : 0; }
    return rc == 0 ? (int)ol : PEX_EINVAL;
}

int anker_fb_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12,
                         const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                         uint8_t *out, size_t cap) {
    if (s_use_host) { return pex_codec_gcm_encrypt(key, keylen, iv12, aad, aad_len, pt, n, out, cap); }
    int w = anker_aes_gcm_encrypt(key, keylen, iv12, aad, aad_len, pt, n, out, cap);
    return w < 0 ? PEX_EINVAL : w;
}

int anker_fb_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12,
                         const uint8_t *body, size_t n, uint8_t *out, size_t cap) {
    if (s_use_host) { return pex_codec_gcm_decrypt(key, keylen, iv12, body, n, out, cap); }
    int w = anker_aes_gcm_decrypt(key, keylen, iv12, body, n, out, cap);
    return w < 0 ? PEX_EINVAL : w;
}

void anker_fb_ghash(const uint8_t *H, const uint8_t *aad, size_t aad_len,
                    const uint8_t *ct, size_t ct_len, uint8_t *out) {
    if (s_use_host) { pex_codec_ghash(H, aad, aad_len, ct, ct_len, out); return; }
    if (!H || !out) { return; }
    ghash_aad_ct(H, aad, aad_len, ct, ct_len, out);
}
