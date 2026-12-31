#ifndef BTGW_PUI_CORE_H
#define BTGW_PUI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * BTGW Dynamic Pebble UI Protocol (PUI v1) — Portable Core Engine
 *
 * Manages:
 *   - Strict attached-only Root UI Tree ("/") mounts from core & PEX modules
 *   - Screen schemas + FNV-1a hashes + dynamic values (cache hit/miss)
 *   - Dynamic auto-built & relocatable Main-Page Widget Deck
 *   - Multi-USB-Meter live + historical graphs (up to PUI_MAX_METERS = 4)
 *   - 24x24 1-bit Custom Icon registry (72 B raw -> 96 B base64)
 *   - Live differential value patches (text, bar/radial, menu row, graph append)
 */

#define PUI_MAX_MOUNTS      12u
#define PUI_MAX_SCREENS     40u
#define PUI_MAX_WIDGETS     16u
#define PUI_MAX_DECK        8u
#define PUI_MAX_ICONS       12u
#define PUI_MAX_METERS      4u
#define PUI_COMPACT_SCREENS 28u
#define PUI_COMPACT_WIDGETS 6u
#define PUI_COMPACT_METERS  0u
#define PUI_ICON_RAW_BYTES 72u   /* 24 * 24 / 8 */
#define PUI_ICON_B64_MAX   104u

#define PUI_SCHEMA_MAX     960u
#define PUI_VALS_MAX       768u
#define PUI_W_SCHEMA_MAX   512u
#define PUI_W_VALS_MAX     320u
#define PUI_DEMO_HIST_MAX  1024u
#define PUI_DEMO_CHANS     5u

#define PUI_FOCUS_DEFAULT_TTL_S 60u
#define PUI_METER_DEADBAND_MV   20u
#define PUI_METER_DEADBAND_MA   10u
#define PUI_METER_HEARTBEAT_MS  5000u

typedef struct pui_core_s pui_core_t;
typedef void *(*pui_alloc_fn)(size_t size, void *ctx);
typedef void  (*pui_free_fn)(void *ptr, void *ctx);
typedef void (*pui_emit_fn)(const char *topic, const char *json, void *ctx);
typedef void (*pui_deck_save_fn)(const char *deck_json, void *ctx);
typedef int  (*pui_act_fn)(const char *mod, const char *path, const char *params,
                           char *reply, size_t cap, void *ctx);

/* Legacy slot-0 meter history & sessions callbacks */
typedef int  (*pui_hist_req_fn)(uint32_t end_age_s, uint16_t stride_s,
                                uint8_t n_pts, uint8_t mask, void *ctx);
typedef void (*pui_sessions_req_fn)(pui_core_t *st, void *ctx);
typedef int  (*pui_session_sel_fn)(pui_core_t *st, int32_t act_id,
                                   char *reply, size_t cap, void *ctx);

/* Slot-aware multi-meter callbacks (slot 0..PUI_MAX_METERS-1) */
typedef int  (*pui_hist_req_slot_fn)(uint8_t slot, uint32_t end_age_s, uint16_t stride_s,
                                     uint8_t n_pts, uint8_t mask, void *ctx);
typedef void (*pui_sessions_req_slot_fn)(pui_core_t *st, uint8_t slot, void *ctx);
typedef int  (*pui_session_sel_slot_fn)(pui_core_t *st, uint8_t slot, int32_t act_id,
                                        char *reply, size_t cap, void *ctx);

typedef struct {
    uint32_t reports;
    uint32_t heap_free;
    uint16_t rtt_avg_ms;
    uint16_t rtt_max_ms;
    uint16_t rtt_n;
    uint16_t draw_max_ms;
    uint16_t err_parse;
    uint16_t err_tx;
    uint16_t err_timeout;
    char     tr[8];        /* "ble" | "am" */
    char     last_err[32];
} pui_watch_diag_t;
typedef void (*pui_watch_diag_fn)(const pui_watch_diag_t *diag, void *ctx);

typedef struct {
    char    title[24];
    char    sub[28];
    char    badge[10];
    uint8_t badge_col;
    int32_t act_id;       /* 30 = Live Capture, 31..69 = archived SD capture */
    char    open_path[40];/* optional: navigate to subpath (e.g. More... page) instead of act */
} pui_sess_row_t;

typedef struct {
    bool     used;
    char     id[24];
    char     title[32];
    char     sub[48];
    char     badge[20];
    uint8_t  badge_col;
    uint32_t icon;       /* 0 = none, 1..31 = built-in, >=256 = custom hash */
    char     path[40];
} pui_mount_t;

typedef struct {
    bool     used;
    char     path[40];
    uint32_t hash;
    uint32_t last_patch_hash;
    char    *schema;
    char    *vals;
    uint16_t schema_cap;
    uint16_t vals_cap;
} pui_screen_t;

typedef struct {
    bool     used;
    char     mod[24];
    char     wid[24];
    char     title[32];
    char     size[12];   /* "compact" | "bar" | "cards" | "graph" */
    uint32_t icon;
    char     target[40];
    uint32_t hash;
    uint32_t last_patch_hash;
    char    *schema;
    char    *vals;
    uint16_t schema_cap;
    uint16_t vals_cap;
} pui_widget_t;

typedef struct {
    char mod[24];
    char wid[24];
} pui_deck_item_t;

typedef struct {
    bool     used;
    uint32_t hash;
    uint8_t  w;
    uint8_t  h_px;
    char     b64[PUI_ICON_B64_MAX];
} pui_icon_t;

typedef struct {
    bool     mounted;
    bool     ext_feed;
    bool     streaming;
    bool     archive_mode;
    uint8_t  gmask;          /* bitmask: 0x03 = VBUS+IBUS default */
    uint16_t hist_head;      /* next write index in circular buffer */
    uint16_t hist_n;         /* valid sample count (0..PUI_DEMO_HIST_MAX) */
    uint8_t  hist[PUI_DEMO_CHANS][PUI_DEMO_HIST_MAX];     /* legacy default-quantized view */
    uint16_t hist_raw[PUI_DEMO_CHANS][PUI_DEMO_HIST_MAX]; /* full-precision raw: mV, mA, mV, mV, 10mW */
    bool     sep_y;          /* false = shared Y-axis, true = separate per-channel Y-axes */
    int32_t  y_min;          /* shared scale min in 0.1 units (default 0 -> 0.0) */
    int32_t  y_max;          /* shared scale max in 0.1 units (default 280 -> 28.0) */
    int32_t  ch_ymin[PUI_DEMO_CHANS];  /* per-ch display min (V:0.1V, A:0.01A, W:1W) */
    int32_t  ch_ymax[PUI_DEMO_CHANS];  /* per-ch display max */
    uint8_t  ch_style[PUI_DEMO_CHANS]; /* per-ch line style 1..8 */
    uint8_t  ch_color[PUI_DEMO_CHANS]; /* per-ch GColor8 ARGB2222 */
    uint32_t vbus_mv;
    uint32_t ibus_ma;
    uint32_t cc1_mv;
    uint32_t cc2_mv;
    uint32_t pwr_mw;
    uint32_t last_tx_vbus_mv;
    uint32_t last_tx_ibus_ma;
    uint32_t last_tx_ms;
    bool     has_last_tx;
    uint32_t total_hist_s;   /* full session span in seconds (RAM + SD rollups) */
    uint32_t energy_mwh;
    uint32_t charge_mah;
    uint16_t sps;
    char     model[24];
    char     serial[32];
    char     title[28];      /* display title, e.g. "KM003C" or "KM003C #2" */
    char     hdr_label[28];  /* archive header label */
} pui_meter_slot_t;

typedef struct {
    pui_screen_t     *screens;
    uint8_t           max_screens;
    pui_widget_t     *widgets;
    uint8_t           max_widgets;
    pui_meter_slot_t *meters;
    uint8_t           max_meters;
    pui_alloc_fn      alloc_fn;
    pui_free_fn       free_fn;
    void             *alloc_ctx;
} pui_core_bufs_t;

struct pui_core_s {
    pui_mount_t       mounts[PUI_MAX_MOUNTS];
    pui_screen_t     *screens;
    pui_widget_t     *widgets;
    pui_meter_slot_t *meters;
    uint8_t           max_screens;
    uint8_t           max_widgets;
    uint8_t           max_meters;
    bool              own_bufs;
    pui_alloc_fn      alloc_fn;
    pui_free_fn       free_fn;
    void             *alloc_ctx;
    pui_deck_item_t   deck[PUI_MAX_DECK];
    uint8_t           deck_len;
    bool              deck_custom;
    pui_icon_t        icons[PUI_MAX_ICONS];
    uint32_t          ico_radio;
    uint32_t          ico_pulse;

    char     active_path[40];
    bool     home_active;
    bool     stream_armed;
    bool     focus_pending_anchor;
    bool     has_now_ms;
    uint32_t now_ms;
    uint32_t focus_ttl_ms;
    uint32_t focus_expire_ms;
    uint32_t tree_rev;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t patches_sent;
    uint32_t tick_count;

    /* BLE status snapshot for pui.status */
    bool     ble_registered;
    char     ble_peer[20];
    uint16_t ble_mtu;
    int      ble_sub_mode;
    uint32_t ble_rx_msgs;
    uint32_t ble_tx_msgs;

    /* Watch telemetry diagnostics (from pui.act path="/sys", id=99) */
    pui_watch_diag_t         watch_diag;
    pui_watch_diag_fn        on_watch_diag;
    void                    *watch_diag_ctx;

    pui_emit_fn              emit;
    pui_deck_save_fn         on_deck_save;
    void                    *cb_ctx;
    pui_act_fn               on_act;
    void                    *act_ctx;
    pui_hist_req_fn          hist_req;
    pui_hist_req_slot_fn     hist_req_slot;
    void                    *hist_req_ctx;
    pui_sessions_req_fn      sessions_req;
    pui_session_sel_fn       session_sel;
    pui_sessions_req_slot_fn sessions_req_slot;
    pui_session_sel_slot_fn  session_sel_slot;
    void                    *sessions_ctx;
};

uint32_t pui_fnv1a(const void *data, size_t len);
size_t   pui_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap);

void pui_core_init(pui_core_t *st, pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx);
void pui_core_init_ext(pui_core_t *st, const pui_core_bufs_t *bufs,
                       pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx);
void pui_core_deinit(pui_core_t *st);
void pui_core_set_act_handler(pui_core_t *st, pui_act_fn on_act, void *ctx);
void pui_core_set_hist_req_handler(pui_core_t *st, pui_hist_req_fn fn, void *ctx);
void pui_core_set_hist_req_slot_handler(pui_core_t *st, pui_hist_req_slot_fn fn, void *ctx);
void pui_core_set_sessions_req_handler(pui_core_t *st, pui_sessions_req_fn req_fn,
                                       pui_session_sel_fn sel_fn, void *ctx);
void pui_core_set_sessions_req_slot_handler(pui_core_t *st, pui_sessions_req_slot_fn req_fn,
                                            pui_session_sel_slot_fn sel_fn, void *ctx);
void pui_core_set_watch_diag_handler(pui_core_t *st, pui_watch_diag_fn fn, void *ctx);
size_t pui_core_format_watch_diag(const pui_watch_diag_t *diag, char *out, size_t cap);

/* Register/update a custom 24x24 1-bit icon (72 raw bytes). Returns hash or 0. */
uint32_t pui_core_reg_icon_raw(pui_core_t *st, const uint8_t raw[PUI_ICON_RAW_BYTES]);
uint32_t pui_core_reg_icon_b64(pui_core_t *st, uint8_t w, uint8_t h_px, const char *b64);

/* Mount/unmount root tree entry. */
int pui_core_mount(pui_core_t *st, const char *id, const char *title,
                   const char *sub, uint32_t icon, const char *path,
                   const char *badge, uint8_t badge_col);
int pui_core_unmount(pui_core_t *st, const char *id);

/* Register/update/remove a screen or relocatable home widget. */
int pui_core_set_screen(pui_core_t *st, const char *path, const char *schema_json,
                        const char *vals_json);
int pui_core_remove_screen(pui_core_t *st, const char *path);
int pui_core_set_widget(pui_core_t *st, const char *mod, const char *wid,
                        const char *title, const char *size, uint32_t icon,
                        const char *target, const char *schema_json,
                        const char *vals_json);
int pui_core_remove_widget(pui_core_t *st, const char *mod, const char *wid);

/* Load persisted deck JSON array [["mod","wid"], ...]. Empty [] restores auto mode. */
bool pui_core_load_deck_json(pui_core_t *st, const char *deck_json);

/* Real USB meter telemetry & multi-hour history integration (slot-aware + slot-0 wrappers) */
uint8_t pui_core_quant_meter_ch(uint8_t ch, uint32_t val);
uint8_t pui_core_quant_meter_slot_raw(const pui_meter_slot_t *ms, uint8_t ch, uint32_t raw_eng);
void    pui_core_fmt_elapsed_dhms(uint32_t secs, char *out, size_t cap);
void    pui_core_fmt_wh(uint32_t mwh, char *out, size_t cap);

void pui_core_reset_meter_hist_slot(pui_core_t *st, uint8_t slot);
void pui_core_push_meter_hist_slot(pui_core_t *st, uint8_t slot,
                                   uint32_t vbus_mv, uint32_t ibus_ma,
                                   uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw);
void pui_core_prepend_meter_hist_slot(pui_core_t *st, uint8_t slot,
                                      const uint8_t *ch0, const uint8_t *ch1,
                                      const uint8_t *ch2, const uint8_t *ch3,
                                      const uint8_t *ch4, uint16_t count);
void pui_core_prepend_meter_hist_raw_slot(pui_core_t *st, uint8_t slot,
                                          const uint16_t *ch0, const uint16_t *ch1,
                                          const uint16_t *ch2, const uint16_t *ch3,
                                          const uint16_t *ch4, uint16_t count);
void pui_core_set_meter_meta_slot(pui_core_t *st, uint8_t slot,
                                  const char *model, const char *serial,
                                  uint32_t total_hist_s, uint16_t sps, bool streaming,
                                  uint32_t energy_mwh, uint32_t charge_mah);
void pui_core_unmount_meter_slot(pui_core_t *st, uint8_t slot);
void pui_core_deliver_hist_window_slot(pui_core_t *st, uint8_t slot,
                                       uint32_t end_age_s, uint16_t stride_s,
                                       uint8_t mask, uint8_t n_pts,
                                       const uint8_t *ch0, const uint8_t *ch1,
                                       const uint8_t *ch2, const uint8_t *ch3,
                                       const uint8_t *ch4);
void pui_core_feed_meter_slot(pui_core_t *st, uint8_t slot,
                              uint32_t vbus_mv, uint32_t ibus_ma,
                              uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw);
int  pui_core_set_sessions_menu_slot(pui_core_t *st, uint8_t slot,
                                     const pui_sess_row_t *rows, uint8_t count);
int  pui_core_set_sessions_menu_page_slot(pui_core_t *st, uint8_t slot, uint8_t page,
                                          const pui_sess_row_t *rows, uint8_t count);
void pui_core_set_archive_mode_slot(pui_core_t *st, uint8_t slot, bool archive,
                                    const char *label, uint32_t total_hist_s);
void pui_core_refresh_graph_slot(pui_core_t *st, uint8_t slot, bool emit_patch);

/* Slot-0 backward-compatible wrappers */
void pui_core_reset_meter_hist(pui_core_t *st);
void pui_core_push_meter_hist(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                              uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw);
void pui_core_prepend_meter_hist(pui_core_t *st,
                                 const uint8_t *ch0, const uint8_t *ch1,
                                 const uint8_t *ch2, const uint8_t *ch3,
                                 const uint8_t *ch4, uint16_t count);
void pui_core_set_meter_meta(pui_core_t *st, const char *model, const char *serial,
                             uint32_t total_hist_s, uint16_t sps, bool streaming,
                             uint32_t energy_mwh, uint32_t charge_mah);
void pui_core_deliver_hist_window(pui_core_t *st, uint32_t end_age_s, uint16_t stride_s,
                                  uint8_t mask, uint8_t n_pts,
                                  const uint8_t *ch0, const uint8_t *ch1,
                                  const uint8_t *ch2, const uint8_t *ch3,
                                  const uint8_t *ch4);
void pui_core_feed_meter(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                         uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw);
int  pui_core_set_sessions_menu(pui_core_t *st, const pui_sess_row_t *rows, uint8_t count);
void pui_core_set_archive_mode(pui_core_t *st, bool archive, const char *label,
                               uint32_t total_hist_s);
void pui_core_refresh_graph(pui_core_t *st, bool emit_patch);

/* Periodic 1 Hz tick to update built-in sys & live attached meter metrics & push patches. */
void pui_core_set_now_ms(pui_core_t *st, uint32_t now_ms);
void pui_core_tick(pui_core_t *st, uint32_t uptime_ms, uint32_t heap_pct,
                   const char *wifi_label, bool emit_patches);

/* Dispatch a pui.* RPC op; writes JSON result into reply and returns length (>=0) or <0 error. */
int pui_core_dispatch(pui_core_t *st, const char *op, const char *params,
                      char *reply, size_t cap);

/* Dispatch a complete JSON-RPC request frame (from BLE PUI channel or AppMessage),
 * writing a complete {"id":N,"ok":true,"result":...} response frame into out_frame. */
int pui_core_handle_rpc_frame(pui_core_t *st, const char *req_json,
                              char *out_frame, size_t cap);

#endif
