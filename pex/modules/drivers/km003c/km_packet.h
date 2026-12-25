/* KM003C packet framing, chained extended header parser, ADCQUEUE & streaming
 * PDPACKET decoders, offline recording decoders, ZLP boundary tracker, and
 * streaming .mencrypt parser. */
#ifndef KM_PACKET_H
#define KM_PACKET_H

#include "km_wire.h"

/* Endian helpers */
uint16_t km_u16le(const uint8_t *p);
int32_t  km_i32le(const uint8_t *p);
uint32_t km_u32le(const uint8_t *p);
uint32_t km_u32be(const uint8_t *p);
void     km_put_u16le(uint8_t *p, uint16_t v);
void     km_put_u32le(uint8_t *p, uint32_t v);
void     km_put_u64le(uint8_t *p, uint64_t v);

/* Rate helpers */
int      km_rate_from_sps(int sps, enum km_rate *out);
int      km_rate_sps(enum km_rate rate);
int      km_aux_lsb_uv(enum km_rate rate);
uint16_t km_seq_step(enum km_rate rate);

/* Control / data framing & parsing */
void             km_ctrl_pack(uint8_t out[4], uint8_t type, uint8_t id, uint16_t attr);
void             km_ctrl_unpack(const uint8_t in[4], uint8_t *type, uint8_t *id, uint16_t *attr, int *reserved);
enum km_parse_rc km_pkt_parse(const uint8_t *buf, size_t len, size_t *used, struct km_raw_pkt *out);
size_t           km_build_set_data(uint8_t *out, size_t cap, uint16_t attr,
                                   const uint8_t *data, size_t len, uint8_t tid);

/* Bootloader DFU packet builders */
void km_build_head(uint8_t out[KM_DFU_HEAD_PKT_LEN], uint8_t tid);
void km_build_dfu_start(uint8_t out[KM_DFU_START_PKT_LEN], uint8_t tid,
                        uint32_t start_addr, uint32_t size, uint32_t crc,
                        const char *model, const char *version, const char *date,
                        uint32_t rand32);

/* Drift-tracking monotonic batch timestamp state (rejects USB poll jitter) */
typedef struct {
    uint8_t  anchored;
    uint16_t anchor_seq;
    uint64_t anchor_us;
    uint64_t last_us;
} km_ts_pll_t;

/* ADCQUEUE parsing, batch timestamping, and exact 128-bit integer energy integration */
int     km_adcqueue_parse(const uint8_t *payload, size_t len, enum km_rate rate,
                          struct km_adc_sample *out, int cap, int *n_out);
void    km_stamp_adc_batch(struct km_adc_sample *samples, int n, uint64_t t_last_us);
void    km_stamp_adc_batch_monotonic(km_ts_pll_t *pll, struct km_adc_sample *samples,
                                     int n, uint64_t rx_ts_us);
int64_t km_energy_step(km_energy_accum_t *accum, int32_t vbus_uv, int32_t i_ua, uint64_t dt_us);

/* Zero-allocation streaming PDPACKET parser (invokes cb per decoded record) */
int km_pd_parse_stream(const uint8_t *payload, size_t len, uint64_t t_transfer_us,
                       km_pd_cb_fn cb, void *ctx, int *n_out);

/* On-meter offline recording directory & stored sample decoders */
int  km_parse_record_entry(const uint8_t e[KM_RECORD_ENTRY], km_offline_entry_t *out, uint32_t *flash_off);
void km_offline_sample_from_km003c(const uint8_t s[KM_RECORD_SAMPLE], km_offline_sample_t *out);

/* Bulk IN ZLP boundary tracker (for MEMORY_READ 64-byte multiples) */
void   km_zlp_init(km_zlp_state_t *z, size_t expected, size_t mps);
size_t km_zlp_next_req_len(const km_zlp_state_t *z);
int    km_zlp_on_chunk(km_zlp_state_t *z, uint8_t *dst, const uint8_t *chunk, size_t chunk_len);

/* Streaming .mencrypt (Qt QDataStream) header parser & HW compatibility validation */
void km_mencrypt_init(km_mencrypt_parser_t *p);
/* Feeds file bytes until state becomes KM_MQ_BODY (header complete) or KM_MQ_ERR.
 * Returns number of bytes consumed before entering KM_MQ_BODY (or len if still parsing). */
size_t km_mencrypt_feed(km_mencrypt_parser_t *p, const uint8_t *data, size_t len);
/* Validates model + HW 2.1 (LEGACY_APP_CEILING = 0x6fffe) vs HW 2.4 bounds.
 * Returns 0 if compatible, negative with err_out populated if rejected. */
int km_dfu_check_compat(const char *dev_model, const char *dev_hw_ver,
                        const char *fw_model, const char *fw_ver, uint32_t fw_size,
                        char *err_out, size_t err_cap);

#endif /* KM_PACKET_H */
