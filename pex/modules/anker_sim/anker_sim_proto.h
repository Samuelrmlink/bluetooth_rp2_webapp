/*
 * Pure C Multi-Product Anker SOLIX / Prime Simulator & Active MITM Core.
 *
 * Zero pex.h / hardware dependencies: compiles identically inside RP2350 (m33),
 * ESP32-C5 (c5), and ESP32-C6 (c6) PEX modules (bound to pex_codec_*) and in
 * host GCC unit tests (bound to src/codec/anker_*.c + src/crypto/anker_crypto.c).
 */
#ifndef ANKER_SIM_PROTO_H
#define ANKER_SIM_PROTO_H

#include "anker_sim_profiles.h"
#include <stddef.h>
#include <stdint.h>

#define ANKER_SIM_SVC_UUID "8c850001-0302-41c5-b46e-cf057c562025"
#define ANKER_SIM_CMD_UUID "8c850002-0302-41c5-b46e-cf057c562025"
#define ANKER_SIM_TEL_UUID "8c850003-0302-41c5-b46e-cf057c562025"

#define ANKER_SIM_FT_ZX    0x01
#define ANKER_SIM_FT_CH    0x0F

#if defined(PEX_TARGET_c6)
#define ANKER_SIM_MAX_FRAME    640
#define ANKER_SIM_MAX_BODY     620
#define ANKER_SIM_REASM_SIZE   680
#else
#define ANKER_SIM_MAX_FRAME    2160
#define ANKER_SIM_MAX_BODY     2100
#define ANKER_SIM_REASM_SIZE   2200
#endif
#define ANKER_SIM_MAX_TLVS     72
#define ANKER_SIM_CATALOG_MAX  48

/* Operating modes */
typedef enum {
    ANKER_SIM_MODE_SIM = 0,         /* Standalone Anker device simulator */
    ANKER_SIM_MODE_MITM = 1,        /* Active session-terminating MITM proxy */
    ANKER_SIM_MODE_PASSTHROUGH = 2, /* Raw GATT passthrough (no re-encryption) */
} anker_sim_mode_t;

/* Frame direction */
typedef enum {
    ANKER_DIR_P2D = 0,   /* Phone -> Device (or Phone -> Sim) */
    ANKER_DIR_D2P = 1,   /* Device -> Phone (or Sim -> Phone) */
    ANKER_DIR_INJ_P = 2, /* Injected -> Phone */
    ANKER_DIR_INJ_D = 3, /* Injected -> Device */
} anker_sim_dir_t;

/* Active cipher on a BLE leg */
typedef enum {
    ANKER_CIP_NONE = 0,
    ANKER_CIP_ECDH_CBC256 = 1,  /* Standard SOLIX: AES-256-CBC via anker_kdf(Z, 64) */
    ANKER_CIP_LEGACY_CBC128 = 2,/* AES-128-CBC: key=Z[0..15], iv=Z[16..31] */
    ANKER_CIP_GCM128 = 3,       /* AES-128-GCM: key=Z[0..15], iv=Z[16..27] (Prime) */
    ANKER_CIP_ACCOUNT = 4,      /* AES-256-CBC: utf8(user_id[:32]), iv=0 */
    ANKER_CIP_NEG = 5,          /* Fixed negotiation keystream */
} anker_sim_cipher_t;

/* Decoded frame header (matches pex_codec_frame_t & anker_frame_t) */
typedef struct {
    uint8_t version, slave_id, function_type;
    uint8_t encrypted, fragmented, is_response;
    uint8_t frag_index, frag_count, checksum_ok, length_ok;
    uint16_t opcode, payload_len;
    const uint8_t *payload;
} anker_sim_frame_t;

/* Decoded TLV item (charging or negotiation dialect) */
typedef struct {
    uint8_t tag;
    uint8_t type;       /* 0=str, 1=u8, 2=u16, 3=u32, 4=f32, 5=bytes, 6=unknown */
    int16_t type_byte;  /* -1 if none */
    uint16_t raw_len;
    uint16_t val_len;
    int64_t ival;
    const uint8_t *raw;
    const uint8_t *val;
    uint8_t known_tag;  /* 1 if tag is known for active profile + opcode */
    const char *tag_name;
} anker_sim_tlv_t;

/* TLV build item (matches pex_codec_spec_t) */
typedef struct {
    uint8_t tag;
    uint8_t enc;        /* 0=str, 1=u8, 2=u16, 3=u32, 4=f32, 5=bytes */
    int16_t type_byte;  /* -2=omit, -1=default, >=0 explicit */
    int64_t ival;
    const uint8_t *data;
    uint16_t data_len;
} anker_sim_spec_t;

/* Pluggable codec + crypto vtable */
typedef struct {
    int  (*frame_parse)(const uint8_t *buf, size_t len, anker_sim_frame_t *out);
    int  (*frame_build)(uint8_t ft, uint16_t op, int enc, uint8_t slave_id,
                        const uint8_t *payload, size_t n, uint8_t *out, size_t cap);
    void (*reasm_reset)(void *st);
    int  (*reasm_push)(void *st, const anker_sim_frame_t *f,
                       const uint8_t **out, size_t *outlen);
    int  (*tlv_next)(const uint8_t **body, size_t *len, anker_sim_tlv_t *out);
    int  (*tlv_neg)(const uint8_t **body, size_t *len, anker_sim_tlv_t *out);
    int  (*tlv_build)(const anker_sim_spec_t *specs, size_t n, uint8_t *out, size_t cap);
    int  (*pubkey)(const uint8_t d[32], uint8_t xy[64]);
    int  (*ecdh)(const uint8_t d[32], const uint8_t *peer, size_t peer_len, uint8_t Z[32]);
    int  (*kdf)(const uint8_t Z[32], uint8_t *out, size_t outlen);
    int  (*account_key)(const char *id, uint8_t key[32], uint8_t iv[16]);
    int  (*cbc)(int encrypt, const uint8_t *key, size_t keylen, const uint8_t iv[16],
                const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen);
    int  (*gcm_encrypt)(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                        const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n,
                        uint8_t *out, size_t cap);
    int  (*gcm_decrypt)(const uint8_t *key, size_t keylen, const uint8_t iv12[12],
                        const uint8_t *body, size_t n, uint8_t *out, size_t cap);
    void (*ghash)(const uint8_t H[16], const uint8_t *aad, size_t aad_len,
                  const uint8_t *ct, size_t ct_len, uint8_t out[16]);
} anker_sim_crypto_t;

/* Per-leg crypto & reassembly state */
typedef struct {
    uint8_t reasm[ANKER_SIM_REASM_SIZE];
    uint8_t priv[32];        /* local P-256 scalar for this leg */
    uint8_t pub[64];         /* local P-256 X||Y */
    uint8_t have_pub;
    uint8_t peer_pub[65];    /* remote P-256 pubkey seen in 0x0021 or 0x0821 */
    uint8_t peer_pub_len;
    uint8_t Z[32];
    uint8_t have_z;
    uint8_t key[32];
    uint8_t iv[16];
    uint8_t keylen;
    uint8_t cipher;          /* anker_sim_cipher_t */
    uint8_t fam_gcm;         /* 1 if negotiation keystream / GCM family observed */
    uint8_t slave_id;
} anker_sim_leg_t;

/* Simulated Anker device state (supports C1000, F3800+, C800, Prime, etc.) */
typedef struct {
    char serial[24];
    char fw_ver[16];
    char chip[16];
    char sku[8];
    uint8_t bound;              /* 1 = unbound, 2 = bound */
    uint8_t auto_ack;           /* 1 = auto-ACK unknown opcodes with status=0 */
    uint8_t battery_pct;        /* 0..100 */
    uint8_t battery_pct_minor;  /* 0..100 */
    uint8_t sub_battery_present;
    uint8_t bms_temp_major_c;
    uint8_t bms_temp_minor_c;
    uint8_t bms_state_major;
    uint8_t bms_state_minor;
    uint8_t charge_source_state;
    uint8_t ac_cable_plugged;
    uint8_t ac_output_enabled;
    uint8_t car_output_enabled;
    uint8_t ambient_light;      /* 0=off, 1=low, 2=med, 3=high/SOS */
    uint8_t screen_enabled;
    uint8_t lcd_brightness;     /* 0..3 */
    uint8_t ac_frequency_hz;    /* 50 or 60 */
    uint8_t power_saving_mode;
    uint8_t temp_unit;          /* 0=C, 1=F */
    uint8_t ultra_fast_charging;
    uint8_t voltage_type;       /* 0=120V, 1=230V, 2=120/240V split-phase */
    uint16_t ac_charge_power_w;
    uint16_t ac_input_power_w;
    uint16_t ac_output_power_w;
    uint16_t solar_input_power_w;
    uint16_t pd1_output_power_w;
    uint16_t pd2_output_power_w;
    uint16_t usb1_output_power_w;
    uint16_t usb2_output_power_w;
    uint16_t usb3_output_power_w;
    uint16_t usb4_output_power_w;
    uint16_t car1_output_power_w;
    uint16_t remaining_time_tenths_h;
    uint16_t screen_timeout_s;
    uint16_t device_timeout_min;
    uint32_t ac_countdown_s;
    uint32_t car_countdown_s;
    uint32_t fw_num;
    uint32_t sub_pkg_ver;

    /* Anker Prime / Wall Charger (A2687 / B4xx) state */
    uint8_t  port_on[3];        /* C1..C3 switch state (1=on, 0=off) */
    uint32_t port_timer_s[3];   /* C1..C3 configured timer (s) */
    uint32_t port_timer_rem_s[3]; /* C1..C3 remaining timer (s) */
    uint8_t  port_cable[3];     /* 0=60W, 1=100W, 2=240W, 3=none */
    uint8_t  screen_off;        /* 0=30s, 1=1min, 2=5min, 3=30min, 4=12h */
    uint8_t  backlight_pct;     /* 25..100 */
    uint8_t  charging_protocol; /* 0=AI, 1=Standard, 2=Custom */
    uint8_t  fixed_allocation;  /* 0=C1 priority, 1=dual-laptop */
    uint8_t  custom_power[8];   /* [mode, auto_exit, c1W, c2W, c3W, c1P, c2P, c3P] */
    uint8_t  custom_mode_number;/* last custom mode (255=none) */
    uint8_t  direction;         /* 0=up, 1=left, 2=down, 3=right */
    uint8_t  language;          /* 0=en, 1=zh, 2=ja, 3=de */
    uint8_t  gyroscope;         /* 0/1 auto-rotate */
    uint32_t ability_info;      /* bit0..6: ss_local/text/net/custom/holiday, tomato_clock, custom_proto */
    uint8_t  screensaver_enabled; /* bit7 of E1 flags */
    uint8_t  screensaver_type;  /* E1 byte 1 */
    uint32_t screensaver_id;    /* E1 bytes 2..5 */
    uint32_t holiday_id;        /* E1 bytes 6..9 */
} anker_sim_state_t;

/* Metadata produced for every intercepted / simulated frame */
typedef struct {
    uint8_t  dir;           /* anker_sim_dir_t */
    uint8_t  ft;
    uint16_t opcode;
    uint8_t  encrypted;
    uint8_t  is_response;
    uint8_t  cipher;        /* anker_sim_cipher_t used to decrypt (or NONE) */
    uint8_t  decrypt_ok;    /* 1 if plaintext valid (or unencrypted) */
    uint8_t  known_op;      /* 1 if opcode is known for active product profile */
    uint8_t  has_status;    /* 1 if response carries leading status byte */
    uint8_t  status;
    uint8_t  unknown_tag_count;
    uint8_t  tlv_count;
    uint16_t pt_len;        /* decrypted body length (incl. status byte if response) */
    uint8_t  pt[ANKER_SIM_MAX_BODY];
    anker_sim_tlv_t tlvs[ANKER_SIM_MAX_TLVS];
    const char *op_name;
} anker_sim_decoded_t;

/* Deduplicated opcode discovery catalog entry */
typedef struct {
    uint8_t  used;
    uint8_t  dir;
    uint8_t  ft;
    uint16_t opcode;
    uint8_t  known_op;
    uint8_t  encrypted_seen;
    uint8_t  last_status;
    uint32_t count;
    uint32_t first_ms;
    uint32_t last_ms;
    uint8_t  tags_bitmap[32]; /* 256 bits: bit t set if tag t was seen */
    uint8_t  unk_bitmap[32];  /* 256 bits: bit t set if unknown tag t was seen */
    uint16_t sample_len;
    uint8_t  sample_pt[48];
} anker_sim_cat_entry_t;

typedef struct {
    anker_sim_cat_entry_t entries[ANKER_SIM_CATALOG_MAX];
    uint16_t count;
    uint16_t unknown_op_count;
} anker_sim_catalog_t;

/* Complete protocol engine (shared across Simulator & MITM on m33/c5/c6/host) */
typedef struct {
    const anker_sim_crypto_t  *c;
    const anker_sim_profile_t *profile;
    char     product_type[5];   /* Effective 4-hex product_type (from profile or override) */
    uint8_t  adv_version;       /* Effective adv version (1 or 2) */
    uint8_t  capability;        /* Effective capability byte (bit 2 = gcm_hint) */
    uint8_t  fam_gcm;           /* Effective default cipher family */
    anker_sim_mode_t mode;
    anker_sim_leg_t phone;      /* Phone <-> Gateway leg */
    anker_sim_leg_t dev;        /* Gateway <-> Real Anker Device leg */
    anker_sim_state_t st;       /* Simulated device state */
    char user_id[64];           /* Optional account_id for AesConferV1 fallback */
    char captured_user_id[64];  /* Captured from 0x0027 if observed */
    uint8_t account_key[32];
    uint8_t account_iv[16];
    uint8_t have_account_key;
    uint8_t sim_mac[6];         /* 6-byte MAC reported in 0x0829 tag 0xA5 */
    anker_sim_catalog_t catalog;
    /* Internal scratch buffers (kept in ctx/heap/PSRAM so PEX call stack stays < 1 KB) */
    uint8_t tmp_pt[ANKER_SIM_MAX_BODY];
    uint8_t tmp_ct[ANKER_SIM_MAX_BODY];
    uint8_t tmp_rsp[ANKER_SIM_MAX_BODY];
    anker_sim_spec_t tmp_specs[72];
    anker_sim_decoded_t tmp_dec;
} anker_sim_ctx_t;

/* ---- Helpers & Lookup Tables ---- */
const char *anker_sim_mode_name(anker_sim_mode_t m);
const char *anker_sim_dir_name(anker_sim_dir_t d);
const char *anker_sim_cipher_name(anker_sim_cipher_t c);
const char *anker_sim_tlv_type_name(uint8_t t);
const char *anker_sim_opcode_name(const anker_sim_ctx_t *ctx, uint8_t ft,
                                  uint16_t opcode, int *known_out);
const char *anker_sim_tag_name(const anker_sim_ctx_t *ctx, uint8_t ft,
                               uint16_t opcode, uint8_t tag, int *known_out);

/* ---- Context Lifecycle & Profiles ---- */
void anker_sim_state_defaults(anker_sim_state_t *st);
void anker_sim_init(anker_sim_ctx_t *ctx, const anker_sim_crypto_t *crypto);
void anker_sim_reset_sessions(anker_sim_ctx_t *ctx);
void anker_sim_catalog_clear(anker_sim_catalog_t *cat);

/* Apply a built-in product profile (e.g. A1761, A1790P, A2687, GENERIC).
 * Resets product_type, adv_version, capability, fam_gcm, sku, fw_ver, serial. */
int anker_sim_set_profile(anker_sim_ctx_t *ctx, const anker_sim_profile_t *prof);

/* Override product_type (4 hex chars like "B112") / capability / fam_gcm at runtime */
int anker_sim_set_custom_product(anker_sim_ctx_t *ctx, const char *product_type,
                                 int capability, int fam_gcm);

int anker_sim_set_keys(anker_sim_ctx_t *ctx, const uint8_t priv_phone[32],
                       const uint8_t priv_dev[32]);
int anker_sim_set_user_id(anker_sim_ctx_t *ctx, const char *user_id);

/* ---- Advertising Builders ---- */
/* Build valid Anker BLE AD (<=31B) and ScanRsp (<=31B) for any product_type
 * (e.g. "B105" C1000, "B112" F3800+, "B405" A2687). */
int anker_sim_build_adv(const uint8_t mac[6], const char *name,
                        const char *product_type, const char *sku,
                        uint8_t adv_version, uint8_t bound, uint8_t capability,
                        uint8_t adv_out[31], uint16_t *adv_len,
                        uint8_t scan_out[31], uint16_t *scan_len);

/* Convenience wrapper using ctx->product_type, ctx->st.sku, ctx->adv_version, etc. */
int anker_sim_build_adv_for_ctx(const anker_sim_ctx_t *ctx, const uint8_t mac[6],
                                const char *name,
                                uint8_t adv_out[31], uint16_t *adv_len,
                                uint8_t scan_out[31], uint16_t *scan_len);

/* Clone a scanned Anker device's manufacturer payload (starting with FF FF ...),
 * rewriting the embedded 6-byte MAC at offset +3 to `new_mac`. */
int anker_sim_clone_adv(const uint8_t *src_mfg, size_t src_mfg_len,
                        const uint8_t new_mac[6], const char *name,
                        uint8_t adv_out[31], uint16_t *adv_len,
                        uint8_t scan_out[31], uint16_t *scan_len);

/* ---- Low-level Crypto / Decode ---- */
int anker_sim_leg_derive_cbc256(const anker_sim_crypto_t *c, anker_sim_leg_t *leg);
int anker_sim_leg_encrypt(const anker_sim_ctx_t *ctx, const anker_sim_leg_t *leg,
                          const uint8_t *pt, size_t pt_len,
                          uint8_t *ct, size_t ct_cap, size_t *ct_len);
int anker_sim_leg_decrypt(const anker_sim_ctx_t *ctx, anker_sim_leg_t *leg,
                          uint8_t ft, uint16_t opcode,
                          const uint8_t *ct, size_t ct_len,
                          uint8_t *pt, size_t pt_cap, size_t *pt_len,
                          uint8_t *cipher_used);

void anker_sim_decode_body(const anker_sim_ctx_t *ctx, anker_sim_decoded_t *dec,
                           uint8_t dir, uint8_t ft, uint16_t opcode,
                           uint8_t encrypted, uint8_t is_response,
                           uint8_t cipher_used, uint8_t decrypt_ok,
                           const uint8_t *body, size_t body_len);

void anker_sim_catalog_record(anker_sim_catalog_t *cat,
                              const anker_sim_decoded_t *dec, uint32_t now_ms);

/* Build simulated telemetry body for active profile (SOLIX PPS / Prime GCM / Minimal) */
int anker_sim_build_telemetry(const anker_sim_ctx_t *ctx, uint32_t epoch,
                              uint8_t *out, size_t cap);

/* Build complete encrypted or plaintext telemetry push frame for the phone leg */
int anker_sim_build_telemetry_frame(const anker_sim_ctx_t *ctx, uint32_t epoch,
                                    uint8_t *frame_out, size_t frame_cap,
                                    anker_sim_decoded_t *dec_out);

/* ---- Simulator & MITM Frame Processors ---- */
int anker_sim_on_phone_rx(anker_sim_ctx_t *ctx, const uint8_t *pkt, size_t pkt_len,
                          uint32_t now_ms, uint32_t epoch,
                          anker_sim_decoded_t *dec_in,
                          uint8_t *out_frame, size_t out_cap, size_t *out_len,
                          int *out_to_dev,
                          anker_sim_decoded_t *dec_out,
                          int *push_tel);

int anker_sim_on_dev_rx(anker_sim_ctx_t *ctx, const uint8_t *pkt, size_t pkt_len,
                        uint32_t now_ms,
                        anker_sim_decoded_t *dec_in,
                        uint8_t *out_frame, size_t out_cap, size_t *out_len);

int anker_sim_build_inject(const anker_sim_ctx_t *ctx, int to_dev,
                           uint8_t ft, uint16_t opcode, int encrypt,
                           const uint8_t *pt_body, size_t pt_len,
                           uint8_t *frame_out, size_t frame_cap,
                           anker_sim_decoded_t *dec_out);

typedef int (*anker_sim_frag_cb)(void *arg, const uint8_t *frag, size_t len);
int anker_sim_fragment_frame(const uint8_t *frame, size_t frame_len,
                             size_t max_pkt, anker_sim_frag_cb emit, void *arg);

#endif /* ANKER_SIM_PROTO_H */
