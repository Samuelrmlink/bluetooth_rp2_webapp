#pragma once

#include "meter_abi.h"
#include <stddef.h>
#include <stdint.h>

/*
 * Common USB meter logging engine (RAM ring + SD card binary .mlog / .mpd).
 *
 * Designed to be freestanding and host-testable via pluggable FS/allocator
 * ops (`meter_log_fs_t`), supporting both synchronous FS (LittleFS / host
 * POSIX stdio) and asynchronous callback-driven FS (`sd:/` returning
 * PEX_EPENDING).
 */

#define MLOG_MAGIC            0x474F4C4Du /* 'M','L','O','G' LE */
#define MLOG_VERSION          1u
#define MPD_MAGIC             0x44504D55u /* 'U','M','P','D' LE */
#define MPD_VERSION           1u
#define MROL_MAGIC            0x4C4F524Du /* 'M','R','O','L' LE */
#define MROL_VERSION          1u
#define MROL_MINMAX_CH        2u          /* VBUS (ch 0) + IBUS (ch 1) */

/* Rollup tier IDs & bitmask (shared with usb_meter wire protocol) */
#define MLOG_TIER_RAW         0u
#define MLOG_TIER_100MS       1u
#define MLOG_TIER_1S          2u
#define MLOG_TIER_10S         3u
#define MLOG_TIER_1M          4u
#define MLOG_NUM_ROLLUPS      4u
#define MLOG_TIER_AUTO        0xFEu
#define MLOG_TIER_INVALID     0xFFu

#define MLOG_TIER_BIT_RAW     (1u << MLOG_TIER_RAW)
#define MLOG_TIER_BIT_100MS   (1u << MLOG_TIER_100MS)
#define MLOG_TIER_BIT_1S      (1u << MLOG_TIER_1S)
#define MLOG_TIER_BIT_10S     (1u << MLOG_TIER_10S)
#define MLOG_TIER_BIT_1M      (1u << MLOG_TIER_1M)

#define MROL_PSRAM_CAP_100MS  (16u * 1024u)
#define MROL_PSRAM_CAP_1S     (8u  * 1024u)
#define MROL_PSRAM_CAP_10S    (4u  * 1024u)
#define MROL_PSRAM_CAP_1M     (4u  * 1024u)
#define MROL_PSRAM_TX_CAP     4096u

#define MROL_SRAM_CAP_1S      1024u
#define MROL_SRAM_CAP_10S     512u
#define MROL_SRAM_CAP_1M      512u
#define MROL_SRAM_TX_CAP      512u

#if defined(PEX_HOST_SIDE) || defined(METER_LOG_HOST_TEST)
#define METER_LOG_CHUNK_BYTES 4096u       /* 4 KiB SD write staging buffer */
#define METER_LOG_PD_BUF_CAP  1024u       /* 1 KiB SD PD staging buffer */
#define METER_LOG_RAM_CAP     256u        /* per-meter in-RAM sample ring */
#define METER_LOG_PD_RAM_CAP  64u         /* per-meter in-RAM PD ring */
#define METER_LOG_MAX_SESSIONS 48u        /* cached SD session directory cap */
#else
#define METER_LOG_CHUNK_BYTES 2048u       /* 2 KiB (4 SD sectors) write staging buffer */
#define METER_LOG_PD_BUF_CAP  512u        /* 512 B (1 SD sector) PD staging buffer */
#define METER_LOG_RAM_CAP     32u         /* per-meter in-RAM sample ring (SD holds full history) */
#define METER_LOG_PD_RAM_CAP  16u         /* per-meter in-RAM PD ring */
#define METER_LOG_MAX_SESSIONS 32u        /* cached SD session directory cap */
#endif
#define METER_LOG_PSRAM_SD_CAP    (256u * 1024u) /* 256 KiB PSRAM circular SD staging buffer */
#define METER_LOG_PSRAM_SD_TX_CAP (32u * 1024u)  /* 32 KiB (1 FAT32 cluster) inflight SD write chunk */
#define METER_LOG_PSRAM_PD_CAP    (8u * 1024u)   /* 8 KiB PSRAM circular PD staging buffer */
#define METER_LOG_PSRAM_PD_TX_CAP 4096u          /* 4 KiB inflight PD write chunk from PSRAM */
#define METER_LOG_PSRAM_RAM_CAP   2048u         /* 2048-sample PSRAM sample ring */
#define METER_LOG_PSRAM_PD_RAM    256u          /* 256-event PSRAM PD ring */
#define METER_LOG_DEFAULT_SPS     10u           /* default persisted auto-start rate */
#define METER_LOG_DEFAULT_QUOTA_MB 64u    /* default SD log quota */
#define METER_LOG_DEFAULT_MIN_FREE_PCT 10u /* default min free SD % (0..50) */
#define METER_LOG_DEL_Q_CAP   4u          /* async background deletion queue cap */
#define METER_LIVE_RAW_CAP        704u    /* <= 704 B -> <= 940 B b64 -> < 1200 B JSON (SRAM fallback) */
#define METER_LIVE_PSRAM_RAW_CAP  1792u   /* <= 1792 B -> <= 2392 B b64 -> < 2700 B JSON (~68 fmt:2 pts in PSRAM) */

#define METER_LOG_FS_READ     0
#define METER_LOG_FS_WRITE    1
#define METER_LOG_FS_APPEND   2

/* Mirrors PEX_EPENDING (-21) so PEX modules pass pex_fs_* return codes straight through. */
#define METER_LOG_EPENDING    (-21)

typedef void (*meter_fs_cb_t)(void *arg, int rc);

typedef struct {
    char     name[65];
    uint8_t  is_dir;
    uint32_t size;
} meter_fs_entry_t;

typedef void (*meter_fs_list_cb_t)(void *arg, const meter_fs_entry_t *e);

typedef struct {
    int      sd_ok;
    uint64_t sd_free;
    uint64_t sd_total;
} meter_fs_media_t;

/* Pluggable FS + memory + clock backend (wired to pex_fs_* in usb_meter_app.c,
 * or to stdio/mock FS in host_test_log.c). */
typedef struct {
    int     (*media)(meter_fs_media_t *out);
    int     (*open)(const char *path, int mode, meter_fs_cb_t cb, void *arg);
    int     (*read)(int fd, void *buf, size_t n, meter_fs_cb_t cb, void *arg);
    int     (*write)(int fd, const void *buf, size_t n, meter_fs_cb_t cb, void *arg);
    int     (*seek)(int fd, uint32_t pos, meter_fs_cb_t cb, void *arg);
    int32_t (*size)(int fd);
    int     (*close)(int fd);
    int     (*mkdir)(const char *path, meter_fs_cb_t cb, void *arg);
    int     (*remove)(const char *path, meter_fs_cb_t cb, void *arg);
    int     (*rename)(const char *from, const char *to, meter_fs_cb_t cb, void *arg);
    int     (*list)(const char *dir, meter_fs_list_cb_t each, void *arg);
    void   *(*alloc)(size_t n);
    void    (*free)(void *p);
    void   *(*psram_alloc)(size_t n);
    void    (*psram_free)(void *p);
    uint32_t (*now_ms)(void);
    int64_t  (*unix_s)(void);
} meter_log_fs_t;

/* On-disk fixed .mlog header (starts at byte 0).
 * Sample records follow immediately at offset `hdr_size` with fixed stride
 * `rec_size = 12 + 4 * n_channels`:
 *   [0..7]   uint64_t ts_us (LE)
 *   [8..11]  uint32_t seq   (LE)
 *   [12..]   int32_t  values[n_channels] (LE) */
typedef struct {
    uint32_t     magic;
    uint16_t     version;
    uint16_t     hdr_size;
    uint16_t     rec_size;
    uint16_t     n_channels;
    uint32_t     reserved;
    uint64_t     start_ts_us;
    int64_t      start_unix_s;
    char         session_id[32];
    meter_desc_t desc;
} mlog_file_hdr_t;

/* On-disk fixed .mpd header (starts at byte 0).
 * `meter_pd_event_t` records follow at offset `hdr_size` with fixed stride
 * `rec_size = sizeof(meter_pd_event_t)`. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t hdr_size;
    uint16_t rec_size;
    uint16_t reserved;
    int64_t  start_unix_s;
    char     serial[32];
    char     session_id[32];
    uint8_t  _pad[44];
} mpd_file_hdr_t;

/* On-disk fixed 64-byte MROL header (.m100ms, .m1s, .m10s, .m1m).
 * Records follow at offset 64 with fixed stride `8 + 4*n_channels + 8*minmax_ch`:
 *   [0..3]                 uint32_t bucket_idx (LE)
 *   [4..5]                 uint16_t count      (LE)
 *   [6..7]                 uint16_t flags      (LE)
 *   [8 .. 8+4*n_ch-1]      int32_t  mean[n_ch] (LE)
 *   [.. +4*minmax_ch]      int32_t  min[minmax_ch] (LE)
 *   [.. +4*minmax_ch]      int32_t  max[minmax_ch] (LE) */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t hdr_size;
    uint16_t rec_size;
    uint8_t  tier_id;        /* 1..4 (t100ms..t1m) */
    uint8_t  n_channels;
    uint8_t  minmax_ch;      /* 2 (or n_channels if < 2) */
    uint8_t  flags;
    uint16_t reserved;
    uint32_t bucket_us;      /* 100000 / 1000000 / 10000000 / 60000000 */
    uint32_t reserved2;
    uint64_t t0_us;          /* first_ts - first_ts % bucket_us */
    char     session_id[32];
} mrol_file_hdr_t;

typedef struct {
    uint32_t bucket_idx;
    uint16_t count;
    uint16_t flags;
    int32_t  mean[METER_MAX_CHANNELS];
    int32_t  min[MROL_MINMAX_CH];
    int32_t  max[MROL_MINMAX_CH];
} mrol_record_t;

typedef struct {
    uint8_t  active;
    uint8_t  has_open;
    uint8_t  hdr_queued;
    uint8_t  dirty;
    uint8_t  force_flush;
    uint8_t  _pad[3];
    uint64_t t0_us;
    uint32_t bucket_idx;
    uint32_t count;
    int64_t  sum[METER_MAX_CHANNELS];
    int32_t  min[MROL_MINMAX_CH];
    int32_t  max[MROL_MINMAX_CH];
    uint8_t *buf;
    uint32_t cap;
    uint32_t rd;
    uint32_t fill;
    uint32_t bytes_written;
    uint32_t last_flush_ms;
} mrol_tier_t;

typedef struct {
    mrol_tier_t tiers[MLOG_NUM_ROLLUPS];
    /* Staging ring buffers follow inline in the same PSRAM/SRAM allocation */
} mrol_state_t;

/* Global logger configuration */
typedef struct {
    uint8_t  auto_log;       /* 1 = auto-create SD .mlog/.mpd on meter attach */
    uint8_t  ram_only;       /* 1 = disable SD writes even when card is mounted */
    uint8_t  pd_enabled;     /* 1 = log PD events to .mpd (default 1) */
    uint8_t  min_free_pct;   /* min free SD % before pruning old sessions (0..50, default 10) */
    uint16_t flush_ms;       /* periodic flush interval for partial buffers (ms) */
    uint16_t default_sps;    /* persisted auto-start rate (1..1000, default 10) */
    uint32_t quota_mb;       /* SD log quota in MiB before oldest-session rotation */
    char     root_dir[48];   /* default "sd:/meter_logs" */
} meter_log_cfg_t;

/* Metadata for a discovered SD or RAM session */
typedef struct {
    char     session_id[32];
    char     serial[32];
    char     model[24];
    char     path[120];
    uint32_t mlog_bytes;
    uint32_t mpd_bytes;
    uint32_t rollup_bytes;
    uint32_t sample_count;
    uint32_t pd_count;
    uint64_t t_start_us;
    uint64_t t_end_us;
    int64_t  energy_nwh;
    int64_t  charge_nah;
    uint8_t  active;         /* 1 = currently recording live */
    uint8_t  on_sd;          /* 1 = backed by .mlog on SD */
    uint8_t  has_pd;         /* 1 = has .mpd or RAM PD events */
    uint8_t  has_energy;     /* 1 = energy_nwh is valid for this session */
    uint8_t  has_meta;       /* 1 = .meta sidecar present on SD */
    uint8_t  meta_checked;   /* 1 = .meta or MROL fallback scan attempted */
    uint8_t  n_channels;
    uint8_t  tiers_mask;     /* bit0=raw, bit1=t100ms, bit2=t1s, bit3=t10s, bit4=t1m */
} meter_log_session_t;

#define MLOG_REC_STOPPED      0u
#define MLOG_REC_RECORDING    1u
#define MLOG_REC_PAUSED       2u

#define MLOG_ACT_STOP         0u
#define MLOG_ACT_START        1u
#define MLOG_ACT_PAUSE        2u
#define MLOG_ACT_RESUME       3u
#define MLOG_ACT_RESTART      4u

/* Active logging stream bound to one connected meter */
typedef struct {
    uint8_t      in_use;
    uint8_t      rec_state;      /* MLOG_REC_STOPPED / RECORDING / PAUSED */
    uint32_t     dev_id;
    meter_desc_t desc;
    char         session_id[32];
    char         dir_path[96];
    char         mlog_path[128];
    char         mpd_path[128];

    /* In-RAM circular sample ring */
    meter_sample_t *ram_ring;
    uint32_t        ram_cap;
    uint32_t        ram_head;    /* next write index */
    uint32_t        ram_count;   /* valid entries (<= ram_cap) */
    uint64_t        total_samples;
    uint64_t        first_ts_us;
    uint64_t        last_ts_us;

    /* In-RAM circular PD ring */
    meter_pd_event_t *pd_ring;
    uint32_t          pd_cap;
    uint32_t          pd_head;
    uint32_t          pd_count;
    uint32_t          total_pd;

    /* Circular SD write staging buffer (.mlog): 64 KiB PSRAM or 2/4 KiB SRAM fallback */
    uint8_t     *sd_buf;
    uint32_t     sd_cap;
    uint32_t     sd_rd;
    uint32_t     sd_fill;
    uint8_t     *sd_tx;          /* inflight write copy */
    uint32_t     sd_tx_cap;
    uint32_t     sd_tx_len;
    uint32_t     sd_tx_off;
    uint32_t     sd_bytes_written;
    uint8_t      sd_hdr_queued;
    uint8_t      sd_dirs_ready;
    uint8_t      sd_dirty;
    uint8_t      sd_closing;
    uint32_t     last_flush_ms;

    /* Circular SD write staging buffer (.mpd): 4 KiB PSRAM or 512/1024 B SRAM fallback */
    uint8_t     *pd_buf;
    uint32_t     pd_buf_cap;
    uint32_t     pd_rd;
    uint32_t     pd_fill;
    uint8_t     *pd_tx;
    uint32_t     pd_tx_cap;
    uint32_t     pd_tx_len;
    uint32_t     pd_tx_off;
    uint32_t     pd_bytes_written;
    uint8_t      pd_hdr_queued;
    uint8_t      pd_dirty;
    uint32_t     pd_last_flush_ms;

    /* PSRAM allocation ownership flags (0 = SRAM/static fallback, 1 = PSRAM) */
    uint8_t      ram_in_psram;
    uint8_t      pd_ring_in_psram;
    uint8_t      sd_in_psram;
    uint8_t      pd_sd_in_psram;

    /* Multi-rate LOD rollup state (PSRAM or compact SRAM fallback) */
    mrol_state_t *mrol;
    uint16_t      cur_sps;
    uint8_t       mrol_in_psram;
    uint8_t       tiers_mask;
    uint8_t       pending_restart;   /* 1 = start fresh session as soon as stop flush drains */
    uint8_t       restart_completed; /* 1 = fresh session just opened (consumed by coordinator) */
    uint8_t       meta_dirty;        /* 1 = write <session_id>.meta sidecar on SD */
    int64_t       energy_nwh;
    int64_t       charge_nah;
} meter_log_stream_t;

/* Decimated query result (compact packed records ready for base64 encoding) */
typedef struct {
    uint64_t t0_us;           /* base timestamp for dt_us deltas in payload */
    uint64_t t_start_us;      /* first sample ts in whole range */
    uint64_t t_end_us;        /* last sample ts in whole range */
    uint32_t total_records;   /* total raw records in [t_start_us, t_end_us] */
    uint32_t stride_records;  /* boxcar bucket size (>= 1) */
    uint32_t cursor_next;     /* next bucket/record index (0 = done) */
    uint8_t  done;            /* 1 = no more pages */
    uint8_t  n_channels;
    uint16_t n_points;        /* points packed into raw[] */
    uint16_t raw_len;         /* bytes in raw[] (each point = 4 + 4*n_ch B) */
    uint8_t  raw[680];        /* <= 680 B raw -> <= 908 B base64 -> <= 1200 B JSON */
} meter_log_query_res_t;

/* Paged PD query result */
typedef struct {
    uint32_t total_events;
    uint32_t cursor_next;
    uint8_t  done;
    uint8_t  n_events;
    meter_pd_event_t events[16];
} meter_pd_query_res_t;

/* Async SD I/O scheduler state (single active SD operation to respect host 4-FD cap) */
typedef enum {
    MLOG_IO_IDLE = 0,
    MLOG_IO_MKDIR_ROOT,
    MLOG_IO_MKDIR_SER,
    MLOG_IO_OPEN_MLOG,
    MLOG_IO_WRITE_MLOG,
    MLOG_IO_OPEN_MPD,
    MLOG_IO_WRITE_MPD,
    MLOG_IO_OPEN_MROL,
    MLOG_IO_WRITE_MROL,
    MLOG_IO_OPEN_META,
    MLOG_IO_WRITE_META,
    MLOG_IO_LIST_ROOT,
    MLOG_IO_LIST_SER,
    MLOG_IO_DEL_FILE,
    MLOG_IO_REN_FILE,
    MLOG_IO_READ_META_OPEN,
    MLOG_IO_READ_META_DATA,
    MLOG_IO_SCAN_MROL_OPEN,
    MLOG_IO_SCAN_MROL_HDR,
    MLOG_IO_SCAN_MROL_DATA,
} meter_log_io_state_t;

typedef struct {
    char     serial[32];
    char     session_id[32];
    uint64_t freed_bytes;
} meter_log_del_req_t;

typedef struct {
    meter_log_fs_t      fs;
    meter_log_cfg_t     cfg;
    meter_log_stream_t  streams[METER_MAX_DEVICES];
    uint32_t            session_seq;

    /* Cached SD session listing */
    meter_log_session_t sessions[METER_LOG_MAX_SESSIONS];
    uint32_t            n_sessions;
    uint64_t            total_sd_bytes;
    uint8_t             sd_present;
    uint8_t             sd_full;
    uint64_t            sd_free_bytes;
    uint64_t            sd_total_bytes;

    /* Single serialized async SD I/O job */
    meter_log_io_state_t io_state;
    int                  io_fd;
    int                  io_slot;
    uint8_t              io_tier;          /* 0..3 for MLOG_IO_*_MROL */
    uint8_t              io_is_first_write;
    uint8_t              io_in_kick;
    uint32_t             io_open_written;
    uint8_t              scan_requested;
    uint8_t              scan_active;
    uint32_t             scan_dir_idx;
    uint32_t             scan_n_dirs;
    char                 scan_dirs[16][32];
    char                 del_base_path[112];
    uint8_t              del_file_idx;     /* 0..6 across 7 session extensions */
    uint8_t              del_pending;
    meter_log_del_req_t  del_q[METER_LOG_DEL_Q_CAP];
    uint8_t              del_q_head;
    uint8_t              del_q_cnt;
    uint64_t             del_cur_bytes;
    uint64_t             del_pending_bytes;
    /* Non-blocking async session rename state (all 7 extensions) */
    char                 ren_old_base[112];
    char                 ren_new_base[112];
    uint8_t              ren_file_idx;
    uint8_t              ren_pending;
    /* Non-blocking .meta sidecar write / scan-read & legacy MROL hydration buffers */
    char                 meta_buf[256];
    uint16_t             meta_len;
    uint16_t             meta_off;
    uint8_t              meta_scan_active;
    uint32_t             meta_scan_idx;
    mrol_file_hdr_t      scan_mrol_hdr;
    uint32_t             scan_mrol_first_idx;
    uint32_t             scan_mrol_last_idx;
    uint32_t             scan_mrol_recs;
    uint32_t             scan_mrol_samples;
    int64_t              scan_mrol_energy_nwh;
    int64_t              scan_mrol_charge_nah;
    uint16_t             scan_mrol_carry;
    /* Shared rollup inflight write buffer (4 KiB PSRAM or 512 B SRAM) */
    uint8_t             *mrol_tx;
    uint32_t             mrol_tx_cap;
    uint32_t             mrol_tx_len;
    uint32_t             mrol_tx_off;
    uint8_t              mrol_tx_in_psram;
    uint32_t             last_media_ms;
    uint32_t             quota_drops;
    uint32_t             sd_drops;
    uint32_t             write_errors;
} meter_logger_t;

/* Lifecycle */
void meter_log_init(meter_logger_t *lg, const meter_log_fs_t *fs);
void meter_log_deinit(meter_logger_t *lg);
void meter_log_set_cfg(meter_logger_t *lg, const meter_log_cfg_t *cfg);
void meter_log_poll(meter_logger_t *lg);
int  meter_log_has_urgent_write(const meter_logger_t *lg);

/* Stream open/close/ingest */
meter_log_stream_t *meter_log_stream_open(meter_logger_t *lg, uint32_t dev_id, const meter_desc_t *desc);
void meter_log_stream_close(meter_logger_t *lg, uint32_t dev_id);
meter_log_stream_t *meter_log_stream_find(meter_logger_t *lg, uint32_t dev_id);
meter_log_stream_t *meter_log_stream_find_serial(meter_logger_t *lg, const char *serial);

int meter_log_push_samples(meter_logger_t *lg, uint32_t dev_id,
                           const meter_sample_t *samples, size_t count);
int meter_log_push_pd(meter_logger_t *lg, uint32_t dev_id, const meter_pd_event_t *ev);
int meter_log_rec_control(meter_logger_t *lg, uint32_t dev_id, uint8_t action);
int meter_log_stream_is_flushing(const meter_logger_t *lg, uint32_t dev_id);
int meter_log_take_restart_completed(meter_logger_t *lg, uint32_t dev_id);
void meter_log_set_stream_sps(meter_logger_t *lg, uint32_t dev_id, uint16_t sps);
void meter_log_set_stream_energy(meter_logger_t *lg, uint32_t dev_id,
                                 int64_t energy_nwh, int64_t charge_nah);
void meter_log_finalize_all(meter_logger_t *lg);
void meter_log_flush_all(meter_logger_t *lg);
uint32_t meter_log_stream_rollup_bytes(const meter_log_stream_t *st);

/* Directory scan, rename & deletion */
void meter_log_request_scan(meter_logger_t *lg);
int  meter_log_rename_session(meter_logger_t *lg, const char *serial,
                              const char *old_id, const char *new_id,
                              char *sanitized_out, size_t sanitized_cap);
int  meter_log_delete_session(meter_logger_t *lg, const char *serial, const char *session_id);
void meter_log_enforce_quota(meter_logger_t *lg);

/* Query engine:
 * - RAM ring query (always synchronous)
 * - .mlog binary file query (synchronous on sync FS; returns METER_LOG_EPENDING
 *   if file I/O would block on async SD)
 * - .mpd / RAM PD query */
int meter_log_query_ram(const meter_log_stream_t *st,
                        uint64_t t_start_us, uint64_t t_end_us,
                        uint32_t max_points, uint32_t cursor,
                        meter_log_query_res_t *out);

int meter_log_query_file_sync(const meter_log_fs_t *fs, const char *mlog_path,
                              uint64_t t_start_us, uint64_t t_end_us,
                              uint32_t max_points, uint32_t cursor,
                              meter_log_query_res_t *out, mlog_file_hdr_t *hdr_out);

int meter_log_pd_query_ram(const meter_log_stream_t *st,
                           uint64_t t_start_us, uint64_t t_end_us,
                           uint32_t max_events, uint32_t cursor,
                           meter_pd_query_res_t *out);

int meter_log_pd_query_file_sync(const meter_log_fs_t *fs, const char *mpd_path,
                                 uint64_t t_start_us, uint64_t t_end_us,
                                 uint32_t max_events, uint32_t cursor,
                                 meter_pd_query_res_t *out);

/* Helpers */
size_t meter_log_record_size(uint8_t n_channels);
size_t meter_log_pack_sample(uint8_t *dst, const meter_sample_t *s, uint8_t n_channels);
void   meter_log_unpack_sample(const uint8_t *src, uint8_t n_channels, meter_sample_t *out);
size_t meter_log_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);
void   meter_log_sanitize_id(const char *in, char *out, size_t cap);

/* Multi-rate LOD rollup helpers */
const char *meter_log_tier_name(uint8_t tier_id);
const char *meter_log_tier_ext(uint8_t tier_id);
uint32_t    meter_log_tier_bucket_us(uint8_t tier_id);
uint8_t     meter_log_tier_from_name(const char *name);
size_t      meter_log_mrol_rec_size(uint8_t n_channels, uint8_t minmax_ch);
size_t      meter_log_pack_mrol(uint8_t *dst, const mrol_record_t *r,
                                uint8_t n_ch, uint8_t minmax_ch);
void        meter_log_unpack_mrol(const uint8_t *src, uint8_t n_ch, uint8_t minmax_ch,
                                  mrol_record_t *out);
void        meter_log_build_tier_path(const meter_logger_t *lg, const char *serial,
                                      const char *session_id, uint8_t tier_id,
                                      char *out, size_t cap);

typedef void (*mrol_rec_cb_t)(void *ctx, const mrol_record_t *rec);

int      meter_log_mrol_stream_info(const meter_log_stream_t *st, uint8_t tier_id,
                                    uint64_t *t0_us_out, uint32_t *disk_recs_out);
uint32_t meter_log_mrol_ram_tail(const meter_log_stream_t *st, uint8_t tier_id,
                                 uint32_t min_bucket_idx, uint32_t max_bucket_idx,
                                 mrol_rec_cb_t cb, void *ctx);
int      meter_log_mrol_read_file_sync(const meter_log_fs_t *fs, const char *mrol_path,
                                       uint32_t start_bucket_idx, uint32_t end_bucket_idx,
                                       mrol_file_hdr_t *hdr_out,
                                       mrol_rec_cb_t cb, void *ctx);

/* Zero-drop live sample batch packer (fmt 1 full records & fmt 2 compact delta-ts).
 * When a push would overflow METER_LIVE_RAW_CAP or break fmt-2 delta/seq continuity,
 * `flush_fn(flush_ctx)` is invoked BEFORE packing the new sample so zero samples
 * are dropped. */
typedef struct {
    uint8_t  fmt;         /* 1 = full (12 + 4*n_ch), 2 = delta-ts (2 + 4*n_ch) */
    uint8_t  n_ch;
    uint16_t pts;
    uint16_t len;
    uint64_t t0_us;
    uint64_t last_ts_us;
    uint32_t seq0;
    uint32_t last_seq;
    uint8_t *ext_raw;     /* optional PSRAM-backed staging buffer (>= METER_LIVE_RAW_CAP) */
    uint16_t ext_cap;
    uint8_t  raw[METER_LIVE_RAW_CAP];
} meter_live_batch_t;

static inline uint8_t *meter_live_batch_buf(meter_live_batch_t *b) {
    return (b && b->ext_raw && b->ext_cap >= METER_LIVE_RAW_CAP) ? b->ext_raw : b->raw;
}
static inline uint16_t meter_live_batch_cap(const meter_live_batch_t *b) {
    return (b && b->ext_raw && b->ext_cap >= METER_LIVE_RAW_CAP) ? b->ext_cap : (uint16_t)METER_LIVE_RAW_CAP;
}

typedef void (*meter_live_flush_fn)(void *ctx);

void     meter_live_batch_reset(meter_live_batch_t *b);
uint16_t meter_live_batch_stride(uint8_t fmt, uint8_t n_ch);
void     meter_live_batch_push(meter_live_batch_t *b, uint8_t n_ch, uint16_t eff_sps,
                               uint64_t ts_us, uint32_t seq, const int32_t *vals,
                               meter_live_flush_fn flush_fn, void *flush_ctx);
