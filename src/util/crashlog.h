#ifndef BTGW_CRASHLOG_H
#define BTGW_CRASHLOG_H

/*
 * SD-card crash & event logging (crash_reports/<category>/<file>.json).
 *
 * Main-context capture is pure RAM (fixed 6-slot ring, no heap, no SD/LittleFS
 * calls inside callbacks, ISR no-op). The storage worker (src/sd/sd_crash.c)
 * drains the queue on its cooperative slices, borrowing an idle HTTP transfer
 * ring to render JSON and prune old reports beyond max_per_cat.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef CRASHLOG_HOST_TEST
#include "autoconf.h"
#endif

typedef enum {
    CRASHLOG_CAT_FAULT = 0,
    CRASHLOG_CAT_WIFI  = 1,
    CRASHLOG_CAT_RADIO = 2,
    CRASHLOG_CAT_WG    = 3,
    CRASHLOG_CAT_ETH   = 4,
    CRASHLOG_CAT_BT    = 5,
    CRASHLOG_CAT_USB   = 6,
    CRASHLOG_CAT_COUNT = 7,
} crashlog_cat_t;

#define CRASHLOG_QUEUE_LEN       6
#define CRASHLOG_BT_SNAP_MAX     3
#define CRASHLOG_REASON_MAX      24
#define CRASHLOG_DETAIL_MAX      64
#define CRASHLOG_MIN_MAX_PER_CAT 5
#define CRASHLOG_MAX_MAX_PER_CAT 500
#define CRASHLOG_DEF_MAX_PER_CAT 50
#define CRASHLOG_MAX_COOLDOWN_S  3600
#define CRASHLOG_DEF_COOLDOWN_S  30

/* Record flags */
#define CRASHLOG_FLAG_TEST       (1u << 0)
#define CRASHLOG_FLAG_UNIX_VALID (1u << 1)
#define CRASHLOG_FLAG_WIFI       (1u << 2)
#define CRASHLOG_FLAG_BT         (1u << 3)
#define CRASHLOG_FLAG_RADIO      (1u << 4)
#define CRASHLOG_FLAG_WG         (1u << 5)
#define CRASHLOG_FLAG_ETH        (1u << 6)
#define CRASHLOG_FLAG_FAULT      (1u << 7)
#define CRASHLOG_FLAG_USB        (1u << 8)

typedef struct {
    bool     enabled;
    bool     cat[CRASHLOG_CAT_COUNT];
    uint16_t max_per_cat;   /* 5..500 */
    uint16_t cooldown_s;    /* 0..3600 (fault exempt) */
} crashlog_cfg_t;

typedef struct {
    uint32_t queued;
    uint32_t written;
    uint32_t dropped;
    uint32_t suppressed;
    uint32_t per_cat[CRASHLOG_CAT_COUNT];
} crashlog_stats_t;

typedef struct {
    uint16_t mtu;
    uint8_t  addr[6];
    uint8_t  role;          /* 1=central, 2=peripheral */
    uint8_t  valid;
} crashlog_bt_link_t;

typedef struct {
    uint8_t  cat;
    uint8_t  _pad0;
    uint16_t flags;
    uint16_t suppressed_since_last;
    uint16_t _pad1;
    uint32_t uptime_ms;
    int64_t  unix_sec;
    char     reason[CRASHLOG_REASON_MAX];
    char     detail[CRASHLOG_DETAIL_MAX];

    /* System point-in-time snapshot */
    uint32_t boot_count;
    uint32_t c_heap_free;
    uint32_t stack_max;
    uint16_t pbuf_used;
    uint16_t pbuf_avail;
    uint32_t pbuf_err;
    uint32_t radio_wait_max_us;
    uint32_t radio_wait_max_at_ms;
    uint32_t radio_wait_total_ms;
    uint32_t radio_wait_usb_max_us;

    /* Compact Wi-Fi snapshot */
    uint8_t  wifi_mode;       /* 0=down, 1=idle, 2=connecting, 3=sta, 4=ap */
    uint8_t  wifi_flags;      /* bit0=driver,1=ap,2=scan,3=link,4=def_bt */
    int8_t   wifi_dhcp;
    uint8_t  bt_meta;         /* bit7=scanning, bits0..3=total active links */
    uint32_t wifi_join_state;
    uint32_t wifi_ip4;
    uint16_t wifi_fw_rejoins;
    uint16_t wifi_win_count;
    char     wifi_ssid[33];

    /* Compact active BLE links snapshot */
    crashlog_bt_link_t bt_links[CRASHLOG_BT_SNAP_MAX];

    /* Category-specific payload (24 bytes max) */
    union {
        struct {
            uint32_t last_crumb;
            uint32_t last_fault_pc;
            uint8_t  wd_reboot;
            uint8_t  safe_mode;
            uint8_t  prev_valid;
            uint8_t  prev_fault;
        } fault;
        struct {
            uint32_t last_join_ms;
            uint16_t live_ok;
            uint16_t live_fail;
            char     last_err[16];
        } wifi;
        struct {
            uint32_t ioctl_errs;
            uint32_t ioctl_timeouts;
            uint32_t ioctl_slow;
            uint32_t last_cmd;
            uint32_t last_us;
            int32_t  last_rc;
        } radio;
        struct {
            uint32_t handshakes;
            uint32_t tx_bytes;
            uint32_t rx_bytes;
            uint32_t last_rx_age_ms;
            uint32_t endpoint_ip4;
            uint16_t endpoint_port;
            uint8_t  wg_flags;   /* bit0=cfg, bit1=conn, bit2=confirmed */
            char     uplink[1];  /* 'w','e','b', or 0 */
        } wg;
        struct {
            uint32_t ip4;
            uint32_t tx_timeouts;
            uint32_t resyncs;
            uint32_t tx_dropped;
            uint16_t txq_full;
            uint16_t rx_nomem;
            uint8_t  eth_flags;  /* bit0=present,1=link,2=full_dup,3=100M */
            int8_t   dhcp_state;
        } eth;
        struct {
            uint8_t  peer_addr[6];
            uint8_t  hci_reason;
            uint8_t  stage;
            uint16_t mtu;
            uint16_t link_count;
        } bt;
        struct {
            uint32_t sof_max_gap_us;
            uint16_t mounts;
            uint16_t umounts;
            uint16_t timeouts;
            uint16_t aborts;
            uint16_t stalls;
            uint16_t dead_cutoffs;
            uint16_t resets;
            uint16_t vbus_cycles;
            uint16_t event_drops;
            int8_t   last_err_code;
            uint8_t  last_err_ep;
        } usb;
    } u;
} crashlog_rec_t;

_Static_assert(sizeof(crashlog_rec_t) <= 264, "crashlog_rec_t must stay compact");

#if CONFIG_SD_CRASHLOG || defined(CRASHLOG_HOST_TEST)

/* Pure helpers (also exercised by test/host/crashlog_test.c). */
const char *crashlog_cat_name(crashlog_cat_t cat);
int         crashlog_cat_from_name(const char *name); /* -1 if invalid */
void        crashlog_cfg_defaults(crashlog_cfg_t *cfg);
bool        crashlog_cfg_parse(const char *json, crashlog_cfg_t *cfg, const char **why);
size_t      crashlog_cfg_json(const crashlog_cfg_t *cfg, char *dst, size_t cap);
size_t      crashlog_usb_snap_json(const crashlog_rec_t *r, char *dst, size_t cap);
void        crashlog_unix_to_utc(int64_t unix_sec, int *year, int *mon, int *day,
                                 int *hour, int *min, int *sec);
size_t      crashlog_format_filename(int64_t unix_sec, uint32_t seq, uint8_t collision,
                                     char *dst, size_t cap);

/* Core queue & cooldown logic (host-testable). */
bool crashlog_record_at(crashlog_cat_t cat, const char *reason, const char *detail,
                        uint32_t now_ms, int64_t unix_sec, bool bypass_cooldown,
                        const uint8_t *bt_peer, uint8_t hci_reason, uint8_t bt_stage);

/* Firmware main-context API. */
void crashlog_init(void);
void crashlog_poll(void);
bool crashlog_record(crashlog_cat_t cat, const char *reason, const char *detail);
bool crashlog_record_bt(const char *reason, const char *detail,
                        const uint8_t *peer_addr, uint8_t hci_reason, uint8_t stage);
bool crashlog_test(crashlog_cat_t cat);
bool crashlog_set_from_json(const char *json, const char **why);
bool crashlog_request_clear(int cat_or_all); /* -1 = all categories */
bool crashlog_is_clearing(void);

const crashlog_cfg_t   *crashlog_cfg(void);
const crashlog_stats_t *crashlog_stats(void);
uint8_t                 crashlog_pending_count(void);

/* Worker-side queue access (src/sd/sd_crash.c). */
bool                  crashlog_has_work(void);
const crashlog_rec_t *crashlog_peek(void);
void                  crashlog_on_written(bool ok);
uint8_t               crashlog_take_clear_mask(void);
void                  crashlog_clear_done(void);

#ifdef CRASHLOG_HOST_TEST
void crashlog_reset_for_test(void);
void crashlog_set_usb_snap_for_test(uint16_t mounts, uint16_t umounts, uint16_t timeouts,
                                    uint16_t aborts, uint16_t stalls, uint16_t dead_cutoffs,
                                    uint16_t resets, uint16_t vbus_cycles, uint16_t event_drops,
                                    uint32_t sof_max_gap_us, int8_t last_err_code, uint8_t last_err_ep);
#endif

#else /* !CONFIG_SD_CRASHLOG */

static inline void crashlog_init(void) {}
static inline void crashlog_poll(void) {}
static inline bool crashlog_record(crashlog_cat_t cat, const char *reason, const char *detail) {
    (void)cat; (void)reason; (void)detail; return false;
}
static inline bool crashlog_record_bt(const char *reason, const char *detail,
                                      const uint8_t *peer_addr, uint8_t hci_reason, uint8_t stage) {
    (void)reason; (void)detail; (void)peer_addr; (void)hci_reason; (void)stage; return false;
}

#endif

#endif /* BTGW_CRASHLOG_H */
