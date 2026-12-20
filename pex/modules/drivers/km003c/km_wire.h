/* KM003C USB wire-protocol constants, framing types, and sample/offline/DFU
 * structs for the km003c.pex driver module.
 *
 * Pure freestanding C (no OS / SDK / stdio dependencies) so host unit tests
 * and PEX cross-builds share the exact same codec. */
#ifndef KM_WIRE_H
#define KM_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KM_VID 0x5FC9u
#define KM_PID 0x0063u

/* USB bulk max packet size for full-speed KM003C */
#define KM_BULK_MPS 64u

/* Packet types (< 0x40 control header, >= 0x40 data header) */
#define KM_PKT_SYNC            0x01u
#define KM_PKT_CONNECT         0x02u
#define KM_PKT_DISCONNECT      0x03u
#define KM_PKT_RESET           0x04u /* app: reboot; bootloader: reset back into DFU */
#define KM_PKT_ACCEPT          0x05u
#define KM_PKT_REJECTED        0x06u
#define KM_PKT_FINISHED        0x07u
#define KM_PKT_BOOT_RUN_APP    0x08u /* bootloader only: clear DFU magic + reset -> app */
#define KM_PKT_JUMP_BOOT       0x09u /* app -> HC32 bootloader (DFU) */
#define KM_PKT_GET_STATUS      0x0Au
#define KM_PKT_ERROR           0x0Bu
#define KM_PKT_GET_DATA        0x0Cu
#define KM_PKT_START_GRAPH     0x0Eu
#define KM_PKT_STOP_GRAPH      0x0Fu
#define KM_PKT_ENABLE_PD       0x10u
#define KM_PKT_DISABLE_PD      0x11u
#define KM_PKT_NOT_READABLE    0x27u
#define KM_PKT_HEAD            0x40u
#define KM_PKT_PUTDATA         0x41u
#define KM_PKT_DFU_START       0x42u /* bootloader: 68 B erase-and-arm descriptor */
#define KM_PKT_MEMORY_READ     0x44u
#define KM_PKT_SET_DATA        0x48u
#define KM_PKT_MEMORY_WRITE    0x4Au
#define KM_PKT_STREAMING_AUTH  0x4Cu

/* GET_DATA bitmask attributes */
#define KM_ATTR_ADC            0x0001u
#define KM_ATTR_ADCQUEUE       0x0002u
#define KM_ATTR_SETTINGS       0x0008u
#define KM_ATTR_PDPACKET       0x0010u
#define KM_ATTR_LOGMETADATA    0x0200u

/* SET_DATA raw attribute (not a bitmask) for rewriting the recording directory */
#define KM_ATTR_RECORD_DIR_W   0x0028u

#define KM_MAX_LOGICAL         16
#define KM_MAX_ADC_SAMPLES     64
#define KM_ADCQUEUE_SAMPLE     20u
#define KM_PD_STATUS_SIZE      12u
#define KM_PD_EVENT_HDR        6u

#define KM_AES_BLOCK           16u
#define KM_HWID_SIZE           12u
#define KM_INFO_BLOCK          64u

/* Fixed KM003C memory-map addresses (MEMORY_READ 0x44) */
#define KM_ADDR_DEVICE_INFO    0x00000420u
#define KM_ADDR_FIRMWARE       0x00004420u
#define KM_ADDR_CALIBRATION    0x03000C00u
#define KM_ADDR_HARDWARE_ID    0x40010450u
#define KM_ADDR_RECORD_BASE    0x00100000u /* legacy direct SPI offset */
#define KM_ADDR_QSPI_XIP       0x98000000u /* HC32F460 external QSPI XIP window */

/* On-meter recording directory & sample geometry */
#define KM_RECORD_ENTRY        48u
#define KM_RECORD_SAMPLE       16u
#define KM_DIR_MAX             21u /* max entries SET_DATA 10-bit size field can rewrite */
#define KM_MEMORY_WINDOW_MAX   1024u
#define KM_OFFLINE_NAME_MAX    17u

/* DFU bootloader bounds */
#define KM_DFU_APP_START       0x00004000u
#define KM_LEGACY_APP_CEILING  0x0006FFFEu /* HW 2.1 legacy bootloader max app size */
#define KM_DFU_MAX_BODY        (600u * 1024u)
#define KM_DFU_CHUNK_SIZE      240u
#define KM_DFU_START_PKT_LEN   68u
#define KM_DFU_HEAD_PKT_LEN    20u

/* Supported KM003C live sample rates */
enum km_rate {
    KM_RATE_2    = 0,
    KM_RATE_10   = 1,
    KM_RATE_50   = 2,
    KM_RATE_1000 = 3,
};

struct km_logical {
    uint16_t       attribute;
    const uint8_t *payload;
    size_t         payload_len;
};

struct km_raw_pkt {
    uint8_t           type;
    uint8_t           id;
    int               reserved;
    bool              encrypted; /* bit 16 on data header (>= 0x40) */
    uint16_t          attr;
    const uint8_t    *payload;
    size_t            payload_len;
    int               n_logical;
    struct km_logical logical[KM_MAX_LOGICAL];
};

enum km_parse_rc {
    KM_PARSE_OK        =  0,
    KM_PARSE_NEED_MORE =  1,
    KM_PARSE_ERR       = -1,
};

struct km_adc_sample {
    uint64_t t_us;
    uint16_t seq;
    uint16_t marker;
    int32_t  vbus_uv;
    int32_t  i_ua;
    int32_t  dp_uv;
    int32_t  dm_uv;
    int32_t  cc1_uv;
    int32_t  cc2_uv;
    int64_t  energy_nwh;
};

/* KM003C PD sniffer record kinds */
enum km_pd_kind {
    KM_PD_CONNECT = 0,
    KM_PD_DISCONNECT,
    KM_PD_MSG,
    KM_PD_HARD_RESET,
    KM_PD_CABLE_RESET,
    KM_PD_ERROR,
    KM_PD_OTHER,
};

#define KM_PD_EV_ATTACH      1u
#define KM_PD_EV_DETACH      2u
#define KM_PD_EV_HARD_RESET  4u
#define KM_PD_EV_CABLE_RESET 5u
#define KM_PD_EV_ERROR       6u

/* Lean zero-copy PD record passed to streaming callback (no 32x272 B scratch!) */
typedef struct {
    uint64_t       t_us;
    uint32_t       dev_ms;
    uint8_t        kind;     /* enum km_pd_kind */
    uint8_t        sop;      /* SOP byte (0=SOP, 1=SOP', 2=SOP'', ...) */
    uint8_t        ev;       /* raw event code byte (0 for PD messages) */
    uint8_t        tx;       /* 1 = sent by meter, 0 = sniffed RX */
    uint16_t       data_len; /* wire length of PD payload bytes */
    const uint8_t *data;     /* points directly into PUTDATA payload buffer */
} km_pd_record_t;

typedef void (*km_pd_cb_fn)(void *ctx, const km_pd_record_t *rec);

/* Offline recording entry flags */
enum km_offline_flags {
    KM_OFF_VALID         = 1u << 0,
    KM_OFF_ACTIVE        = 1u << 1,
    KM_OFF_RECORDING     = 1u << 2,
    KM_OFF_NATIVE_TOTALS = 1u << 3,
};

typedef struct {
    uint8_t  id;
    uint8_t  flags;
    char     name[KM_OFFLINE_NAME_MAX];
    uint16_t points;
    uint32_t interval_ms;
    uint32_t duration_s;
    int32_t  charge_uah;
    int32_t  energy_uwh;
    uint32_t native_bytes;
} km_offline_entry_t;

typedef struct {
    int32_t vbus_uv;
    int32_t ibus_ua;
    int32_t charge_uah;
    int32_t energy_uwh;
} km_offline_sample_t;

/* Exact signed 128-bit integer accumulator (portable across 32-bit ARM/RV32 and 64-bit host,
 * avoiding soft-float double dependencies in freestanding PEX modules). */
typedef struct {
    int64_t  hi;
    uint64_t lo;
} km_energy_accum_t;

/* Bulk IN ZLP boundary tracker for MEMORY_READ data phases */
typedef struct {
    size_t expected;
    size_t got;
    size_t mps;
    bool   need_zlp;
    bool   done;
} km_zlp_state_t;

/* Streaming Qt QDataStream .mencrypt header parser */
enum km_mencrypt_state {
    KM_MQ_COUNT = 0,
    KM_MQ_SLEN,
    KM_MQ_SBODY,
    KM_MQ_BLEN,
    KM_MQ_BODY,
    KM_MQ_ERR,
};

typedef struct {
    uint8_t  state;
    uint8_t  u32n;
    uint8_t  capture;
    uint8_t  _pad;
    uint32_t acc;
    uint32_t scount;
    uint32_t sidx;
    uint32_t slen;
    uint32_t sgot;
    uint32_t file_off;
    uint32_t body_off;
    uint32_t body_len;
    uint32_t declared_size;
    uint32_t send_len;
    uint32_t crc;
    size_t   caplen;
    uint8_t  cap[48];
    char     model[20];
    char     version[20];
    char     date[20];
    char     err[48];
} km_mencrypt_parser_t;

#endif /* KM_WIRE_H */
