#ifndef BTGW_PUI_CORE_H
#define BTGW_PUI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * BTGW Dynamic Pebble UI Protocol (PUI v1) — Portable Core Engine
 *
 * Manages:
 *   - Root UI Tree ("/") mounts from core & PEX modules
 *   - Screen schemas + FNV-1a hashes + dynamic values (cache hit/miss)
 *   - Relocatable Main-Page Widget Deck + per-module embeddable widgets
 *   - 24x24 1-bit Custom Icon registry (72 B raw -> 96 B base64)
 *   - Live differential value patches (text, bar/radial, menu row, graph append,
 *     dynamic colored/dashed Y-axis reference lines, conditional alert badges)
 */

#define PUI_MAX_MOUNTS     10u
#define PUI_MAX_SCREENS    18u
#define PUI_MAX_WIDGETS    14u
#define PUI_MAX_DECK       6u
#define PUI_MAX_ICONS      12u
#define PUI_ICON_RAW_BYTES 72u   /* 24 * 24 / 8 */
#define PUI_ICON_B64_MAX   104u

#define PUI_SCHEMA_MAX     960u
#define PUI_VALS_MAX       768u
#define PUI_W_SCHEMA_MAX   512u
#define PUI_W_VALS_MAX     320u
#define PUI_DEMO_HIST_MAX  512u
#define PUI_DEMO_CHANS     5u

typedef void (*pui_emit_fn)(const char *topic, const char *json, void *ctx);
typedef void (*pui_deck_save_fn)(const char *deck_json, void *ctx);
typedef int  (*pui_act_fn)(const char *mod, const char *path, const char *params,
                           char *reply, size_t cap, void *ctx);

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
    char     schema[PUI_SCHEMA_MAX];
    char     vals[PUI_VALS_MAX];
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
    char     schema[PUI_W_SCHEMA_MAX];
    char     vals[PUI_W_VALS_MAX];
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
    pui_mount_t     mounts[PUI_MAX_MOUNTS];
    pui_screen_t    screens[PUI_MAX_SCREENS];
    pui_widget_t    widgets[PUI_MAX_WIDGETS];
    pui_deck_item_t deck[PUI_MAX_DECK];
    uint8_t         deck_len;
    pui_icon_t      icons[PUI_MAX_ICONS];

    char     active_path[40];
    bool     home_active;
    uint32_t tree_rev;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t patches_sent;

    /* Demo/USB-Meter live 5-channel graph history (VBUS, IBUS, CC1, CC2, PWR) */
    uint32_t demo_tick;
    int32_t  demo_limit_w;
    bool     demo_output_on;
    uint8_t  demo_yline_y;
    uint8_t  demo_yline_dash_on;
    uint8_t  demo_yline_dash_gap;
    uint8_t  demo_yline_col;
    bool     demo_alert_on;
    uint8_t  demo_gmask;        /* bitmask: 0x03 = VBUS+IBUS default */
    uint16_t demo_hist_head;    /* next write index in circular buffer */
    uint16_t demo_hist_n;       /* valid sample count (0..PUI_DEMO_HIST_MAX) */
    uint8_t  demo_hist[PUI_DEMO_CHANS][PUI_DEMO_HIST_MAX];
    bool     demo_ext_feed;     /* true when real usb_meter telemetry is feeding samples */
    uint32_t demo_vbus_mv;
    uint32_t demo_ibus_ma;
    uint32_t demo_cc1_mv;
    uint32_t demo_cc2_mv;
    uint32_t demo_pwr_mw;

    /* BLE status snapshot for pui.status */
    bool     ble_registered;
    char     ble_peer[20];
    uint16_t ble_mtu;
    int      ble_sub_mode;
    uint32_t ble_rx_msgs;
    uint32_t ble_tx_msgs;

    pui_emit_fn      emit;
    pui_deck_save_fn on_deck_save;
    void            *cb_ctx;
    pui_act_fn       on_act;
    void            *act_ctx;
} pui_core_t;

uint32_t pui_fnv1a(const void *data, size_t len);
size_t   pui_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap);

void pui_core_init(pui_core_t *st, pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx);
void pui_core_set_act_handler(pui_core_t *st, pui_act_fn on_act, void *ctx);

/* Register/update a custom 24x24 1-bit icon (72 raw bytes). Returns hash or 0. */
uint32_t pui_core_reg_icon_raw(pui_core_t *st, const uint8_t raw[PUI_ICON_RAW_BYTES]);
uint32_t pui_core_reg_icon_b64(pui_core_t *st, uint8_t w, uint8_t h_px, const char *b64);

/* Mount/unmount root tree entry. */
int pui_core_mount(pui_core_t *st, const char *id, const char *title,
                   const char *sub, uint32_t icon, const char *path,
                   const char *badge, uint8_t badge_col);
int pui_core_unmount(pui_core_t *st, const char *id);

/* Register/update a screen or relocatable home widget. */
int pui_core_set_screen(pui_core_t *st, const char *path, const char *schema_json,
                        const char *vals_json);
int pui_core_set_widget(pui_core_t *st, const char *mod, const char *wid,
                        const char *title, const char *size, uint32_t icon,
                        const char *target, const char *schema_json,
                        const char *vals_json);

/* Load persisted deck JSON array [["mod","wid"], ...]. */
bool pui_core_load_deck_json(pui_core_t *st, const char *deck_json);

/* Optional: push real live USB meter readings into the 5-ch graph history */
void pui_core_feed_meter(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                         uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw);

/* Periodic 1 Hz tick to update built-in sys/demo live metrics & push patches. */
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
