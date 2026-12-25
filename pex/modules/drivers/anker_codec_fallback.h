/*
 * Runtime codec & crypto fallback for the Anker PEX driver.
 *
 * When compiled with -DANKER_BUILTIN_CODEC=1, all pex_codec_* host symbols
 * are weak-imported: on hosts built with CONFIG_PROTO_ANKER=y (PEX_GROUP_CODEC),
 * calls dispatch straight to the host firmware; on hosts built without
 * CONFIG_PROTO_ANKER (e.g. Fruit Jam), calls transparently use the built-in
 * pure-C codec and session crypto (anker_frame/tlv/crypto + tiny-AES + uECC).
 */
#ifndef ANKER_CODEC_FALLBACK_H
#define ANKER_CODEC_FALLBACK_H

#include "pex.h"

int anker_fb_init(void); /* returns 1 if using host PEX_GROUP_CODEC, 0 if builtin */

int  anker_fb_frame_parse(const uint8_t *buf, size_t len, pex_codec_frame_t *out);
int  anker_fb_frame_build(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                          const uint8_t *payload, size_t n, uint8_t *out, size_t cap);
void anker_fb_reasm_reset(void *st);
int  anker_fb_reasm_push(void *st, const pex_codec_frame_t *f,
                         const uint8_t **out, size_t *outlen);
int  anker_fb_tlv_next(const uint8_t **body, size_t *len, pex_codec_tlv_t *out);
int  anker_fb_tlv_neg(const uint8_t **body, size_t *len, pex_codec_tlv_t *out);
int  anker_fb_tlv_build(const pex_codec_spec_t *specs, size_t n, uint8_t *out, size_t cap);
int  anker_fb_pubkey(const uint8_t *d, uint8_t *xy);
int  anker_fb_ecdh(const uint8_t *d, const uint8_t *peer, size_t peer_len, uint8_t *Z);
int  anker_fb_kdf(const uint8_t *Z, uint8_t *out, size_t outlen);
int  anker_fb_account_key(const char *id, uint8_t *key, uint8_t *iv);
int  anker_fb_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t *iv,
                  const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen);
int  anker_fb_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12,
                          const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                          uint8_t *out, size_t cap);
int  anker_fb_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12,
                          const uint8_t *body, size_t n, uint8_t *out, size_t cap);
void anker_fb_ghash(const uint8_t *H, const uint8_t *aad, size_t aad_len,
                    const uint8_t *ct, size_t ct_len, uint8_t *out);

#ifndef ANKER_CODEC_FALLBACK_IMPL
#define pex_codec_frame_parse anker_fb_frame_parse
#define pex_codec_frame_build anker_fb_frame_build
#define pex_codec_reasm_reset anker_fb_reasm_reset
#define pex_codec_reasm_push  anker_fb_reasm_push
#define pex_codec_tlv_next    anker_fb_tlv_next
#define pex_codec_tlv_neg     anker_fb_tlv_neg
#define pex_codec_tlv_build   anker_fb_tlv_build
#define pex_codec_pubkey      anker_fb_pubkey
#define pex_codec_ecdh        anker_fb_ecdh
#define pex_codec_kdf         anker_fb_kdf
#define pex_codec_account_key anker_fb_account_key
#define pex_codec_cbc         anker_fb_cbc
#define pex_codec_gcm_encrypt anker_fb_gcm_encrypt
#define pex_codec_gcm_decrypt anker_fb_gcm_decrypt
#define pex_codec_ghash       anker_fb_ghash
#endif

#endif /* ANKER_CODEC_FALLBACK_H */
