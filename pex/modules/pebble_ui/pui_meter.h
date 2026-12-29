#ifndef BTGW_PUI_METER_H
#define BTGW_PUI_METER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Portable USB Meter Protocol & MROL Binary Rollup Parsers for Pebble UI
 *
 * Zero Pico/PEX-only dependencies: compiles cleanly on host (unit tests,
 * simulator) and on all PEX embedded targets (m33, h3, c5, c6).
 */

#define PUI_METER_MAX_CH     8u
#define PUI_METER_MAX_SESS   12u

/* Rollup tier bitmask (matches usb_meter/meter_log.h) */
#define PUI_TIER_BIT_RAW     (1u << 0)
#define PUI_TIER_BIT_100MS   (1u << 1)
#define PUI_TIER_BIT_1S      (1u << 2)
#define PUI_TIER_BIT_10S     (1u << 3)
#define PUI_TIER_BIT_1M      (1u << 4)

#define PUI_MROL_MAGIC       0x4C4F524Du /* 'M','R','O','L' LE */
#define PUI_MROL_VERSION     1u
#define PUI_MROL_HDR_SIZE    64u

typedef struct {
    int8_t  vbus_idx;   /* channel index in meter values[], or -1 if absent */
    int8_t  ibus_idx;
    int8_t  cc1_idx;
    int8_t  cc2_idx;
    int8_t  dp_idx;
    int8_t  dm_idx;
    uint8_t n_ch;
    int32_t scale_num[PUI_METER_MAX_CH];
    int32_t scale_den[PUI_METER_MAX_CH];
} pui_meter_chmap_t;

typedef struct {
    bool              attached;
    char              serial[32];
    char              model[24];
    char              log_session_id[32];
    char              log_dir[48];
    uint16_t          sps;
    bool              streaming;
    int64_t           energy_nwh;
    int64_t           charge_nah;
    uint64_t          log_t_start_us;
    uint64_t          log_t_end_us;
    uint8_t           tiers_mask;
    pui_meter_chmap_t chmap;
    bool              have_latest;
    uint64_t          latest_ts_us;
    int32_t           latest_raw[PUI_METER_MAX_CH];
    /* Pre-converted latest values in mV / mA / mW */
    uint32_t          vbus_mv;
    uint32_t          ibus_ma;
    uint32_t          cc1_mv;
    uint32_t          cc2_mv;
    uint32_t          pwr_mw;
} pui_meter_status_t;

typedef struct {
    char     serial[32];
    char     session_id[32];
    char     model[24];
    uint64_t t_start_us;
    uint64_t t_end_us;
    uint32_t samples;
    uint32_t mlog_bytes;
    uint32_t rollup_bytes;
    uint8_t  tiers_mask;
    bool     active;
    bool     on_sd;
} pui_meter_sess_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t hdr_size;
    uint16_t rec_size;
    uint8_t  tier_id;
    uint8_t  n_channels;
    uint8_t  minmax_ch;
    uint8_t  flags;
    uint32_t bucket_us;
    uint64_t t0_us;
    char     session_id[32];
} pui_mrol_hdr_t;

typedef void (*pui_meter_sec_cb)(uint32_t vbus_mv, uint32_t ibus_ma,
                                 uint32_t cc1_mv, uint32_t cc2_mv,
                                 uint32_t pwr_mw, void *ctx);

/* Populate default KM003C-compatible channel map (vbus=0, ibus=1, dp=2, dm=3, cc1=4, cc2=5). */
void pui_meter_chmap_default(pui_meter_chmap_t *cm, uint8_t n_ch);

/* Sanitize serial/id for SD directory path (matches meter_log_sanitize_id). */
void pui_meter_sanitize_id(const char *in, char *out, size_t cap);

/* Convert raw meter channel values[0..n_ch-1] into [VBUS mV, IBUS mA, CC1 mV, CC2 mV, PWR mW]. */
void pui_meter_raw_to_5ch(const int32_t *raw, uint8_t n_ch,
                          const pui_meter_chmap_t *chmap, uint32_t out_mv5[5]);

/* Parse all connected meters from usb_meter.status JSON (up to max_out). Returns count (0..max_out). */
uint8_t pui_meter_parse_status_all(const char *json, pui_meter_status_t *out, uint8_t max_out);

/* Parse first connected meter from usb_meter.status JSON. Returns true if attached. */
bool pui_meter_parse_status(const char *json, pui_meter_status_t *out);

/* Decode usb_meter.log_query (source:"ram", tier:"raw", fmt:1) base64 payload,
 * aggregate chronologically into 1-second averages across all 5 channels,
 * and invoke cb for each 1s bucket. Returns bucket count (>=0) or <0 on error. */
int pui_meter_parse_ram_raw(const char *json, const pui_meter_chmap_t *chmap,
                            pui_meter_sec_cb cb, void *ctx);

/* Parse sessions[] from usb_meter.log_sessions JSON. Returns session count (0..max_out). */
int pui_meter_parse_sessions(const char *json, pui_meter_sess_t *out, uint8_t max_out);

/* Decode & validate 64-byte MROL binary rollup file header. */
bool pui_meter_parse_mrol_hdr(const uint8_t buf[64], pui_mrol_hdr_t *out);

/* Compute exact capture duration in seconds from validated MROL header + file size. */
uint32_t pui_meter_calc_mrol_dur_s(const pui_mrol_hdr_t *hdr, uint32_t file_size);

/* Return exact duration in seconds from session timestamps, or 0 if timestamps are absent. */
uint32_t pui_meter_est_dur_s(const pui_meter_sess_t *s);

/* Decode one MROL record into bucket_idx and quantized 5-channel bytes [VBUS,IBUS,CC1,CC2,PWR]. */
bool pui_meter_unpack_mrol_rec(const uint8_t *rec, uint8_t n_ch,
                               const pui_meter_chmap_t *chmap,
                               uint32_t *bucket_idx_out, uint8_t q5_out[5]);

/* Decode one MROL record into bucket_idx and engineering units [VBUS mV,IBUS mA,CC1 mV,CC2 mV,PWR mW]. */
bool pui_meter_unpack_mrol_mv(const uint8_t *rec, uint8_t n_ch,
                              const pui_meter_chmap_t *chmap,
                              uint32_t *bucket_idx_out, uint32_t mv5_out[5]);

/* Pick best SD rollup extension (".m1m", ".m10s", ".m1s") and bucket size (seconds)
 * for requested stride_s and available tiers_mask. */
bool pui_meter_pick_tier(uint16_t stride_s, uint8_t tiers_mask,
                         const char **ext_out, uint32_t *bucket_s_out);

#endif
