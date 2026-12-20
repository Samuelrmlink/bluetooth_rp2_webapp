#pragma once

/*
 * KM001 / KM001C / KM001-Pro HID wire protocol (freestanding, host-testable).
 *
 * Packet framing (64 bytes, zero-padded):
 *   OUT: [0]=0x55  [1]=len  [2]=type       [3..len]=body  [len+1]=sum8  [len+2..3]=crc16 LE
 *   IN:  [0]=0xAA  [1]=len  [2]=type|0x40  [3..4]=id LE   [5]=sub       [6..]=payload
 *
 * sum8 and CRC-16/MODBUS (init 0xFFFF, poly 0xA001) both cover bytes [0..len].
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KM001_PKT_LEN           64u
#define KM001_SYNC_OUT          0x55u
#define KM001_SYNC_IN           0xAAu

/* Packet types */
#define KM001_TYPE_HANDSHAKE    0x10u  /* body: [step] (2, 3, 4) */
#define KM001_TYPE_READ         0x22u  /* body: [id_lo, id_hi, arg] */
#define KM001_TYPE_WRITE        0x2Eu
#define KM001_TYPE_CMD          0x31u

/* Read/write object IDs */
#define KM001_ID_MEASURE        0x0B05u
#define KM001_ID_CONFIG         0xF180u

/* Sub-codes on 0x0B05 replies */
#define KM001_SUB_LIVE          0u     /* full measurement + active group counters */
#define KM001_SUB_STREAM        1u     /* 10 Hz live measurement frame */
#define KM001_SUB_OFFLINE       2u     /* 13 recorded 4-byte samples */
#define KM001_SUB_REGS          3u     /* 24-byte FUSB302B register dump */
#define KM001_SUB_PDSTAT        4u
#define KM001_SUB_PDCAP         5u

/* 0xF180 config / group counter pages */
#define KM001_CFG_PAGE_MAIN     0u
#define KM001_CFG_PAGE_GROUPS01 4u
#define KM001_CFG_PAGE_GROUPS23 5u
#define KM001_CFG_PAGE_GROUP4   6u

/* 0x31 command IDs (sub=1 set/exec, sub=3 query/poll) */
#define KM001_CMD_FACTORY_RESET 0xB116u
#define KM001_CMD_RATE          0xB11Au
#define KM001_CMD_SAVE          0xB11Du
#define KM001_CMD_PD_MODE       0xB130u
#define KM001_CMD_PD_DATA       0xB131u
#define KM001_CMD_PD_CTRL       0xB132u
#define KM001_CMD_REC_START     0xB140u
#define KM001_CMD_REC_CLEAR     0xB141u
#define KM001_CMD_REC_CLEAR_ALL 0xB142u
#define KM001_CMD_QC_TRIGGER    0xB150u
#define KM001_CMD_QC_AUTO       0xB151u
#define KM001_CMD_QC_EXIT       0xB152u
#define KM001_CMD_QC_SELECT     0xB153u

/* QCTEST protocol selection indices (for KM001_CMD_QC_SELECT) */
enum {
    KM001_QC_PROTO_QC2 = 1,
    KM001_QC_PROTO_QC3 = 2,
    KM001_QC_PROTO_FCP = 3,
    KM001_QC_PROTO_AFC = 4,
    KM001_QC_PROTO_SCP = 5,
};

/* QCTEST high-level operations */
enum {
    KM001_QC_OP_SELECT  = 1,  /* 0xB153 sub=1 val=proto (1..5) */
    KM001_QC_OP_POLLSEL = 2,  /* 0xB153 sub=3 val=0 */
    KM001_QC_OP_TRIGGER = 3,  /* 0xB150 sub=1 val=1 */
    KM001_QC_OP_POLL    = 4,  /* 0xB150 sub=3 val=0 */
    KM001_QC_OP_VOLT    = 5,  /* 0xB150 sub=1 val=voltage/step */
    KM001_QC_OP_AUTO    = 6,  /* 0xB151 sub=1 val=1 */
    KM001_QC_OP_EXIT    = 7,  /* 0xB152 sub=1 val=1 */
};

/* Recording store geometry */
#define KM001_GROUPS            5u
#define KM001_GROUP_POINTS      2560u
#define KM001_MERGED_POINTS     12800u
#define KM001_OFFLINE_PER_CHUNK 13u
#define KM001_REGS_COUNT        24u

/* Config flags (page 0 byte 0x15) */
#define KM001_CFG_AUTORUN       (1u << 0)
#define KM001_CFG_AUTOSTOP      (1u << 1)
#define KM001_CFG_STOPTIME      (1u << 2)
#define KM001_CFG_MERGE         (1u << 3)

/* Read-modify-write mask for km001_build_config_write() */
enum km001_cfg_field {
    KM001_SET_GROUP       = 1u << 0,
    KM001_SET_AUTORUN_MA  = 1u << 1,
    KM001_SET_AUTOSTOP_MA = 1u << 2,
    KM001_SET_STOPTIME    = 1u << 3,
    KM001_SET_INTERVAL    = 1u << 4,
    KM001_SET_FLAGS       = 1u << 5,
    KM001_SET_SPEED       = 1u << 6,
};

typedef struct {
    uint8_t  active_group;
    uint16_t autorun_ma;
    uint16_t autostop_ma;
    uint16_t stoptime_10min;
    uint16_t interval_0p1s;
    uint8_t  flags;
    uint8_t  speed;          /* 0=LOW, 1=MEDIUM, 2=HIGH, 3=EXTREME */
} km001_config_t;

typedef struct {
    uint32_t mah_int;
    uint32_t mwh_int;
    uint32_t elapsed_0p1s;
    uint32_t count;          /* low 16 bits = recorded sample count */
    uint32_t ma_s_rem;
    uint32_t mw_s_rem;
    bool     valid;
} km001_group_stat_t;

typedef struct {
    uint8_t  sub;            /* KM001_SUB_LIVE (0) or KM001_SUB_STREAM (1) */
    int32_t  vbus_uv;
    int32_t  ibus_ua;
    int32_t  pwr_uw;
    int32_t  dp_mv;
    int32_t  dm_mv;
    int16_t  temp_0p1c;
    uint8_t  status;
    bool     has_counters;
    bool     recording;
    uint8_t  rate_idx;
    km001_group_stat_t live_counters;
} km001_measure_t;

typedef struct {
    int32_t vbus_uv;
    int32_t ibus_ua;
    int32_t charge_uah;
    int32_t energy_uwh;
} km001_offline_sample_t;

typedef struct {
    int64_t charge_ua_ms;
    int64_t energy_uw_ms;
} km001_integrator_t;

/* CRC-16/MODBUS (init 0xFFFF, poly 0xA001). "123456789" -> 0x4B37. */
uint16_t km001_crc16(const uint8_t *p, size_t n);

/* Frame builder & verifier */
size_t km001_build(uint8_t type, const uint8_t *body, size_t body_len, uint8_t out[KM001_PKT_LEN]);
bool   km001_verify_checksum(const uint8_t *pkt, size_t n);

/* Connect, read, command, offline, and QCTEST packet builders */
size_t km001_build_handshake(uint8_t step, uint8_t out[KM001_PKT_LEN]);
size_t km001_build_read(uint16_t id, uint8_t arg, uint8_t out[KM001_PKT_LEN]);
size_t km001_build_offline_req(uint8_t group, uint16_t chunk, uint8_t out[KM001_PKT_LEN]);
size_t km001_build_cmd(uint16_t id, uint8_t sub, uint8_t value, uint8_t out[KM001_PKT_LEN]);
size_t km001_build_cmd_u16(uint16_t id, uint8_t sub, uint16_t value, uint8_t out[KM001_PKT_LEN]);
size_t km001_build_qctest(uint8_t op, uint16_t value, uint8_t out[KM001_PKT_LEN],
                          uint16_t *out_cmd_id, uint8_t *out_sub);

/* Serial number obfuscation decoder */
void   km001_decode_serial(const uint8_t raw[8], char out[13]);
void   km001_clean_serial(const char decoded[13], char *out, size_t cap);

/* Measurement parser (both sub=0 live block and sub=1 10 Hz stream frame) */
int    km001_parse_measure(const uint8_t *r, size_t n, km001_measure_t *out);
int    km001_parse_live_counters(const uint8_t *r, size_t n, km001_group_stat_t *out,
                                 bool *recording, uint8_t *rate_idx);

/* Settings page-0 parse & calibration-preserving RMW write */
int    km001_parse_config(const uint8_t *r, size_t n, km001_config_t *out);
size_t km001_build_config_write(const uint8_t *r, size_t n, const km001_config_t *want,
                                uint8_t set_mask, uint8_t out[KM001_PKT_LEN]);

/* 5-group stats & offline recording chunk helpers */
int      km001_parse_group_stats(const uint8_t *r, size_t n, uint8_t page,
                                 km001_group_stat_t out[2], uint8_t *first_group);
uint16_t km001_stat_points(const km001_group_stat_t *g);
int32_t  km001_stat_charge_uah(const km001_group_stat_t *g);
int32_t  km001_stat_energy_uwh(const km001_group_stat_t *g);
uint16_t km001_offline_chunks(uint16_t points);
uint8_t  km001_offline_last_chunk(uint16_t points);
int      km001_decode_offline_chunk(const uint8_t *r, size_t n, int n_samples,
                                    uint32_t interval_ms, km001_integrator_t *acc,
                                    km001_offline_sample_t *out);

/* FUSB302B 24-byte PHY register dump */
uint8_t  km001_regs_addr(int i);
int      km001_parse_regs(const uint8_t *r, size_t n, uint8_t *out, size_t cap);
