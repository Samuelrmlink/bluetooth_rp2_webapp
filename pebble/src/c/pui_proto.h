#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef PUI_HOST_TEST
/* Minimal Pebble color definitions for host unit tests */
#define PUI_COLOR_CLEAR      0x00
#define PUI_COLOR_BLACK      0xC0
#define PUI_COLOR_WHITE      0xFF
#define PUI_COLOR_RED        0xF0
#define PUI_COLOR_GREEN      0xCC
#define PUI_COLOR_BLUE       0xC3
#define PUI_COLOR_CYAN       0xCF
#define PUI_COLOR_YELLOW     0xFC
#define PUI_COLOR_ORANGE     0xF4
#define PUI_COLOR_DARK_GRAY  0xD5
#define PUI_COLOR_LIGHT_GRAY 0xEA
#define PUI_COLOR_COBALT     0xC7
#define PUI_COLOR_OXFORD     0xC1
#define PUI_COLOR_PURPLE     0xE7
#define PUI_COLOR_MAGENTA    0xF3
#else
#include <pebble.h>
#define PUI_COLOR_CLEAR      0x00
#define PUI_COLOR_BLACK      0xC0
#define PUI_COLOR_WHITE      0xFF
#define PUI_COLOR_RED        0xF0
#define PUI_COLOR_GREEN      0xCC
#define PUI_COLOR_BLUE       0xC3
#define PUI_COLOR_CYAN       0xCF
#define PUI_COLOR_YELLOW     0xFC
#define PUI_COLOR_ORANGE     0xF4
#define PUI_COLOR_DARK_GRAY  0xD5
#define PUI_COLOR_LIGHT_GRAY 0xEA
#define PUI_COLOR_COBALT     0xC7
#define PUI_COLOR_OXFORD     0xC1
#define PUI_COLOR_PURPLE     0xE7
#define PUI_COLOR_MAGENTA    0xF3
#endif

/* ---- Protocol Limits (platform-tuned for 64 KB vs 128 KB Pebble RAM) ---- */
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PUI_HOST_TEST)
#define PUI_MAX_MENU_ROWS       16
#define PUI_MAX_CANVAS_ELEMS    12
#define PUI_MAX_CATALOG_WIDGETS 16
#define PUI_GRAPH_MAX_PTS       128
#define PUI_GRAPH_MAX_YLINES    8
#define PUI_EL_ID_CAP           16
#define PUI_EL_T_CAP            36
#define PUI_EL_V_CAP            20
#define PUI_EL_S_CAP            28
#define PUI_EL_TO_CAP           28
#define PUI_BIND_CAP            32
#define PUI_W_PATH_CAP          28
#define PUI_W_TITLE_CAP         24
#define PUI_W_VAL_CAP           20
#define PUI_W_SUB_CAP           28
#define PUI_W_SUB2_CAP          16
#define PUI_MODAL_BODY_CAP      88
#define PUI_TOAST_CAP           48
#define PUI_PATH_EXTRA          8
#define PUI_MAX_HOME_WIDGETS    8
#define PUI_MAX_NAV_DEPTH       6
#define PUI_MODAL_MAX_PRESETS   12
#define PUI_GRAPH_MAX_BANDS     4
#define PUI_ROW_ID_CAP          12
#define PUI_ROW_TITLE_CAP       24
#define PUI_ROW_SUB_CAP         26
#define PUI_ROW_BADGE_CAP       10
#else
#define PUI_MAX_MENU_ROWS       10
#define PUI_MAX_CANVAS_ELEMS    7
#define PUI_MAX_CATALOG_WIDGETS 8
#define PUI_GRAPH_MAX_PTS       20
#define PUI_GRAPH_MAX_YLINES    2
#define PUI_GRAPH_MAX_BANDS     2
#define PUI_EL_ID_CAP           10
#define PUI_EL_T_CAP            22
#define PUI_EL_V_CAP            14
#define PUI_EL_S_CAP            14
#define PUI_EL_TO_CAP           28
#define PUI_BIND_CAP            20
#define PUI_W_PATH_CAP          28
#define PUI_W_TITLE_CAP         18
#define PUI_W_VAL_CAP           14
#define PUI_W_SUB_CAP           20
#define PUI_W_SUB2_CAP          10
#define PUI_MODAL_BODY_CAP      48
#define PUI_TOAST_CAP           32
#define PUI_PATH_EXTRA          0
#define PUI_MAX_HOME_WIDGETS    5
#define PUI_MAX_NAV_DEPTH       5
#define PUI_MODAL_MAX_PRESETS   12
#define PUI_ROW_ID_CAP          10
#define PUI_ROW_TITLE_CAP       18
#define PUI_ROW_SUB_CAP         18
#define PUI_ROW_BADGE_CAP       8
#endif

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PUI_HOST_TEST)
#define PUI_HOME_MINI_MAX       3
#define PUI_MINI_PTS            16
#else
#define PUI_HOME_MINI_MAX       1
#define PUI_MINI_PTS            12
#endif
#define PUI_MINI_SERIES         2

#define PUI_GRAPH_MAX_SERIES    5

#define PUI_ICON_W              24
#define PUI_ICON_H              24
#define PUI_ICON_BYTES          72   /* 24 * 24 / 8 */

/* ---- Graph Series Style Codes (`st` 1..7, canonical PUI v1 spec) ---- */
typedef enum {
  PUI_GST_NONE       = 0, /* defaults to solid_1 */
  PUI_GST_SOLID_1    = 1, /* 1px solid line */
  PUI_GST_SOLID_2    = 2, /* 2px solid line */
  PUI_GST_DASHED     = 3, /* custom dashed line (uses dash byte) */
  PUI_GST_DOTTED     = 4, /* 1px on / 2px gap dotted line */
  PUI_GST_DOTS       = 5, /* scatter dots (3x3 markers) */
  PUI_GST_SOLID_DOTS = 6, /* 1px line with 3x3 markers */
  PUI_GST_BARS       = 7, /* WarnWeather vertical base histogram bars */
  PUI_GST_STEP       = 8, /* optional step curve */
} pui_graph_style_t;

/* ---- Graph Fill Pattern Codes (`fill` 0..5) ---- */
typedef enum {
  PUI_GFILL_NONE       = 0,
  PUI_GFILL_CHECKER_50 = 1, /* (x + y) & 1 */
  PUI_GFILL_CHECKER_25 = 2, /* (x & 1) == 0 && (y & 1) == 0 */
  PUI_GFILL_HATCH_DIAG = 3, /* ((x + y) & 3) == 0 */
  PUI_GFILL_HATCH_VERT = 4, /* (x & 1) == 0 */
  PUI_GFILL_SOLID      = 5, /* solid (falls back to checker_50 on 1-bit B&W) */
} pui_graph_fill_t;

/* Pack/unpack custom 1-byte dash: high nibble = on_px (1..15), low nibble = gap_px (0..15) */
static inline uint8_t pui_dash_pack(uint8_t on_px, uint8_t gap_px) {
  if (on_px > 15) on_px = 15;
  if (gap_px > 15) gap_px = 15;
  return (uint8_t)((on_px << 4) | gap_px);
}
static inline uint8_t pui_dash_on(uint8_t dash) {
  uint8_t v = (uint8_t)(dash >> 4);
  return v ? v : 1;
}
static inline uint8_t pui_dash_gap(uint8_t dash) {
  return (uint8_t)(dash & 0x0F);
}

/* ---- Graph Structures (ForecasWatch2 & WarnWeather superset) ---- */
typedef struct {
  uint16_t x;     /* 0..1000 normalized */
  uint16_t y;     /* 0..1000 normalized */
  uint16_t w;     /* 0..1000 normalized */
  uint16_t h;     /* 0..1000 normalized */
  uint8_t  h_pct; /* 0..100 percent of screen height (if !use_rect) */
  bool     use_rect;
} pui_graph_box_t;

typedef struct {
  uint16_t x0;    /* 0..1000 */
  uint16_t x1;    /* 0..1000 */
  uint8_t  fill;  /* pui_graph_fill_t */
  uint8_t  color; /* GColor8 argb */
} pui_graph_band_t;

typedef struct {
  uint8_t style;      /* pui_graph_style_t 0..8 */
  uint8_t dash;       /* (on<<4)|gap */
  uint8_t fill;       /* pui_graph_fill_t 0..5 */
  uint8_t color;      /* GColor8 argb */
  uint8_t fill_color; /* GColor8 argb (0 => same as color) */
  uint8_t count;      /* 0..PUI_GRAPH_MAX_PTS */
  uint8_t y_dec;      /* 0..2 fixed-point decimals */
  char    unit[4];    /* short unit e.g. "V", "A", "W" */
  char    tag[4];     /* 1-3 char tag for B&W edge labels */
  int32_t q_min;      /* quantization domain min */
  int32_t q_max;      /* quantization domain max */
  int32_t d_min;      /* display range min */
  int32_t d_max;      /* display range max */
  uint8_t pts[PUI_GRAPH_MAX_PTS]; /* quantized 0..255 (0=bottom, 255=top) */
} pui_graph_series_t;

typedef struct {
  uint8_t y_norm;      /* 0..255 (0=bottom, 255=top) */
  bool    has_val;     /* if true, y_norm computed from val in [y_min..y_max] */
  int32_t val;
  uint8_t color;       /* GColor8 argb */
  uint8_t dash;        /* (on<<4)|gap, 0 => solid */
  bool    align_right; /* edge label alignment */
  char    label[14];
} pui_graph_yline_t;

typedef struct {
  pui_graph_box_t    box;
  uint8_t            bg_color;
  uint8_t            border_color;
  uint8_t            grid_color;
  uint8_t            grid_dash;
  uint8_t            grid_nx;
  uint8_t            grid_ny;
  int32_t            y_min;
  int32_t            y_max;
  int32_t            q_min;
  int32_t            q_max;
  uint32_t           buf_end_age; /* samples behind LIVE of buffer's rightmost point */
  uint32_t           total_hist;  /* total server history samples available (0 = local only) */
  uint32_t           sample_ms;   /* ms per raw sample for time labels (0 = sample count) */
  pui_graph_series_t series[PUI_GRAPH_MAX_SERIES];
  pui_graph_yline_t  ylines[PUI_GRAPH_MAX_YLINES];
  pui_graph_band_t   bands[PUI_GRAPH_MAX_BANDS];
  uint16_t           pan_offset;  /* samples scrolled back from buffer right edge */
  uint16_t           stride;      /* decimation stride (1,2,4,10,30,60,300; 0 treated as 1) */
  uint16_t           live_accum;  /* live tick accumulator for zoomed-out (stride > 1) live following */
  bool               sep_y;
  uint8_t            y_dec;
  uint8_t            band_count;
  uint8_t            series_count;
  uint8_t            yline_count;
  /* Interactive Zoom / Pan / Channel Mask state (generic across all graphs) */
  bool               nav_enabled;
  bool               loading;     /* true while async historical window read is in flight */
  uint8_t            nav_mode;    /* 0 = ZOOM, 1 = PAN */
  uint8_t            view_count;  /* visible samples (8..PUI_GRAPH_MAX_PTS; 0 = all) */
  uint8_t            series_mask; /* bit i = series[i] visible (default 0x1F) */
  char               y_unit[4];
  char               y_min_lbl[10];
  char               y_max_lbl[10];
  char               xl[14];
  char               xr[14];
  char               opt_path[PUI_BIND_CAP];/* screen path opened on 1s Long-Select */
} pui_graph_t;

/* ---- Menu Screen ---- */
#define PUI_ROW_FLAG_ACT      (1u << 0) /* invoke pui.act instead of pui.open */
#define PUI_ROW_FLAG_DISABLED (1u << 1)
#define PUI_ROW_FLAG_TOGGLE   (1u << 2)
#define PUI_ROW_FLAG_LACT     (1u << 3) /* invoke pui.act on long-select instead of pui.open */

typedef struct {
  uint32_t icon_hash;   /* custom 24x24 1-bit icon hash, 0=none */
  char     id[PUI_ROW_ID_CAP];
  char     title[PUI_ROW_TITLE_CAP];
  char     sub[PUI_ROW_SUB_CAP];
  char     badge[PUI_ROW_BADGE_CAP];
  char     target[28];
  char     ltarget[PUI_EL_TO_CAP]; /* long-select open path or act */
  uint8_t  icon_id;     /* 1..24 built-in, 0=none */
  uint8_t  icon_color;  /* GColor8 argb */
  uint8_t  badge_color; /* GColor8 argb */
  uint8_t  flags;
} pui_menu_row_t;

typedef struct {
  char           title[28];
  uint8_t        row_count;
  pui_menu_row_t rows[PUI_MAX_MENU_ROWS];
} pui_menu_t;

/* ---- Canvas Screen ---- */
typedef enum {
  PUI_EL_NONE    = 0,
  PUI_EL_HEADER  = 1,
  PUI_EL_TEXT    = 2,
  PUI_EL_BAR     = 3, /* rounded fill bar or radial ring (style=1) */
  PUI_EL_CARD    = 4, /* 1-up or 2-up stat card (col=1 left, col=2 right) */
  PUI_EL_GRAPH   = 5, /* ForecasWatch2 / WarnWeather graph */
  PUI_EL_KV      = 6, /* key-value row */
  PUI_EL_DIVIDER = 7,
  PUI_EL_FOOTER  = 8,
  PUI_EL_ALERT   = 9, /* conditional alert banner */
  PUI_EL_BUTTON  = 10, /* focusable button / toggle pill */
} pui_elem_type_t;

#define PUI_EL_FLAG_HIDDEN (1u << 0)
#define PUI_EL_FLAG_ACT    (1u << 1)
#define PUI_EL_FLAG_ON     (1u << 2)

typedef struct {
  int32_t  num;        /* 0..100 for bar/radial */
  uint32_t icon_hash;
  char     id[PUI_EL_ID_CAP];
  char     t[PUI_EL_T_CAP];  /* title / text / key */
  char     v[PUI_EL_V_CAP];  /* primary value / badge */
  char     s[PUI_EL_S_CAP];  /* subtitle */
  char     to[PUI_EL_TO_CAP];/* optional click target */
  uint8_t  type;       /* pui_elem_type_t */
  uint8_t  color;      /* GColor8 argb */
  uint8_t  bg_color;   /* GColor8 argb */
  uint8_t  style;      /* bar: 0=rect, 1=radial */
  uint8_t  font;       /* 0=14, 1=14b, 2=18, 3=18b, 4=24b, 5=28b, 6=32/38num */
  uint8_t  align;      /* 0=left, 1=center, 2=right */
  uint8_t  col;        /* card: 0=full, 1=left half, 2=right half */
  uint8_t  lo;         /* bar low threshold % */
  uint8_t  hi;         /* bar high threshold % */
  uint8_t  flags;
  uint8_t  icon_id;
} pui_elem_t;

typedef struct {
  uint8_t     bg_color;
  uint8_t     elem_count;
  uint8_t     focus_idx; /* focused PUI_EL_BUTTON index, or 0xFF if none */
  pui_elem_t  elems[PUI_MAX_CANVAS_ELEMS];
  bool        has_graph;
  pui_graph_t graph;
  char        on_select[PUI_BIND_CAP];
  char        on_up[PUI_BIND_CAP];
  char        on_down[PUI_BIND_CAP];
  char        on_long_select[PUI_BIND_CAP];
} pui_canvas_t;

typedef enum {
  PUI_KIND_NONE   = 0,
  PUI_KIND_MENU   = 1,
  PUI_KIND_CANVAS = 2,
} pui_screen_kind_t;

typedef struct {
  uint8_t  kind;
  char     path[PUI_W_PATH_CAP + PUI_PATH_EXTRA];
  uint32_t hash;
  union {
    pui_menu_t   menu;
    pui_canvas_t canvas;
  } u;
} pui_screen_t;

/* ---- Home Deck (Relocatable Pinned Widgets) ---- */
#define PUI_WSTYLE_DEFAULT  0
#define PUI_WSTYLE_HERO_BAR 1  /* Big value + chunky rounded fill bar + status subline */
#define PUI_WSTYLE_HERO_VAL 2  /* Big bold primary metric + full-width smaller subline */
#define PUI_WSTYLE_GRAPH    3  /* Compact title/value + live mini-graph */

typedef struct {
  uint8_t style;      /* pui_graph_style_t 0..8 */
  uint8_t dash;       /* (on<<4)|gap */
  uint8_t fill;       /* pui_graph_fill_t 0..5 */
  uint8_t color;      /* GColor8 argb */
  uint8_t fill_color; /* GColor8 argb (0 => same as color) */
  uint8_t count;      /* 0..PUI_MINI_PTS */
  uint8_t pts[PUI_MINI_PTS];
} pui_mini_series_t;

typedef struct {
  uint8_t           bg_color;
  uint8_t           border_color;
  uint8_t           grid_color;
  uint8_t           series_count;
  pui_mini_series_t series[PUI_MINI_SERIES];
} pui_mini_graph_t;

typedef struct {
  uint32_t icon_hash;
  char     id[20];
  char     path[PUI_W_PATH_CAP];
  char     title[PUI_W_TITLE_CAP];
  char     val[PUI_W_VAL_CAP];
  char     sub[PUI_W_SUB_CAP];
  char     sub2[PUI_W_SUB2_CAP];
  uint8_t  icon_id;
  uint8_t  color;
  uint8_t  sub2_color;
  int8_t   bar_pct;   /* -1 = none, 0..100 = bar */
  uint8_t  style;     /* PUI_WSTYLE_* */
  int8_t   mini_slot; /* -1 = none, 0..PUI_HOME_MINI_MAX-1 */
} pui_widget_t;

typedef struct {
  char             title[24];
  uint32_t         hash;
  uint8_t          count;
  pui_widget_t     widgets[PUI_MAX_HOME_WIDGETS];
  uint8_t          mini_graph_count;
  pui_mini_graph_t mini_graphs[PUI_HOME_MINI_MAX];
} pui_home_t;

typedef struct {
  uint8_t      count;
  pui_widget_t items[PUI_MAX_CATALOG_WIDGETS];
} pui_widget_catalog_t;

/* ---- Modals & Toast ---- */
typedef enum {
  PUI_MODAL_NONE         = 0,
  PUI_MODAL_ADJUST       = 1,
  PUI_MODAL_CONFIRM      = 2,
  PUI_MODAL_GRAPH_ADJUST = 3,
} pui_modal_kind_t;

typedef enum {
  PUI_ADJ_LINEAR  = 0,
  PUI_ADJ_PRESETS = 1,
  PUI_ADJ_TIMER   = 2,
} pui_adj_mode_t;

typedef enum {
  PUI_FMT_NUM     = 0,
  PUI_FMT_DUR_S   = 1,
  PUI_FMT_DUR_MIN = 2,
} pui_adj_fmt_t;

typedef struct {
  int32_t min_val;
  int32_t max_val;
  int32_t step;
  int32_t cur_val;
  int32_t other_val; /* paired bound value (PUI_MODAL_GRAPH_ADJUST) */
  int32_t presets[PUI_MODAL_MAX_PRESETS];
  uint8_t kind;
  uint8_t mode;    /* pui_adj_mode_t */
  uint8_t fmt;     /* pui_adj_fmt_t */
  uint8_t preset_count;
  bool    danger;
  int8_t  ch;        /* -1 = shared Y-axis, 0..4 = specific series */
  uint8_t bound;     /* 0 = min, 1 = max, 2 = color, 3 = style */
  uint8_t dec;       /* 0..2 fixed-point decimals */
  bool    sep_y;     /* 0 = shared, 1 = separate per-channel Y-axes */
  char    id[PUI_W_TITLE_CAP];
  char    path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char    gpath[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char    title[PUI_W_TITLE_CAP];
  char    body[PUI_MODAL_BODY_CAP];
  char    hint[PUI_BIND_CAP];
  char    unit[10];
} pui_modal_t;

typedef struct {
  char     text[PUI_TOAST_CAP];
  uint8_t  color;
  uint16_t duration_ms;
} pui_toast_t;

/* ---- Patch Change Flags ---- */
#define PUI_PATCH_SCREEN (1u << 0)
#define PUI_PATCH_HOME   (1u << 1)
#define PUI_PATCH_GRAPH  (1u << 2)

/* ---- Zero-Malloc JSON Value View ---- */
typedef enum {
  PUI_J_NONE = 0,
  PUI_J_OBJ  = 1,
  PUI_J_ARR  = 2,
  PUI_J_STR  = 3,
  PUI_J_NUM  = 4,
  PUI_J_BOOL = 5,
  PUI_J_NULL = 6,
} pui_jtype_t;

typedef struct {
  const char *p;
  size_t      len;
  uint8_t     type;
} pui_jval_t;

/* ---- Hashing & Base64 ---- */
uint32_t pui_fnv1a(const void *data, size_t len);
uint32_t pui_fnv1a_str(const char *s);
int      pui_base64_decode(const char *src, size_t src_len, uint8_t *dst, size_t dst_cap);
uint8_t  pui_parse_color(const char *s, size_t len);

/* ---- Streaming JSON Helpers ---- */
bool    pui_json_get(const char *obj, size_t obj_len, const char *key, pui_jval_t *out);
bool    pui_json_get_str(const char *obj, size_t obj_len, const char *key, char *dst, size_t cap);
bool    pui_json_get_int(const char *obj, size_t obj_len, const char *key, int32_t *out);
bool    pui_json_get_uint(const char *obj, size_t obj_len, const char *key, uint32_t *out);
bool    pui_json_get_bool(const char *obj, size_t obj_len, const char *key, bool *out);
bool    pui_json_get_color(const char *obj, size_t obj_len, const char *key, uint8_t *out);
uint8_t pui_json_get_dash(const char *obj, size_t obj_len, const char *key, uint8_t def_dash);
bool    pui_json_arr_next(const char *arr, size_t arr_len, size_t *cursor, pui_jval_t *out);
bool    pui_json_val_str(const pui_jval_t *v, char *dst, size_t cap);
bool    pui_json_val_int(const pui_jval_t *v, int32_t *out);
bool    pui_json_val_uint(const pui_jval_t *v, uint32_t *out);

/* ---- PUI v1 High-Level Parsers ---- */
bool    pui_parse_graph(const char *json, size_t len, pui_graph_t *out);
bool    pui_parse_screen(const char *json, size_t len, pui_screen_t *out);
bool    pui_parse_home(const char *json, size_t len, pui_home_t *out);
bool    pui_parse_widget_catalog(const char *json, size_t len, pui_widget_catalog_t *out);
bool    pui_parse_modal(const char *json, size_t len, pui_modal_t *out);
bool    pui_parse_toast(const char *json, size_t len, pui_toast_t *out);
uint8_t pui_apply_patch(const char *json, size_t len, pui_screen_t *scr, pui_home_t *home);
uint8_t pui_apply_values(const char *v_json, size_t v_len, pui_screen_t *scr, pui_home_t *home);
bool    pui_apply_graph_patch(const char *json, size_t len, pui_graph_t *g);

/* ---- Navigation Stack & Stale-Open Guard ---- */
typedef struct {
  uint8_t  depth;
  uint32_t open_rpc_id;
  char     paths[PUI_MAX_NAV_DEPTH][PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char     want_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
} pui_nav_t;

void        pui_nav_reset(pui_nav_t *nav);
void        pui_nav_push(pui_nav_t *nav, const char *path);
const char *pui_nav_pop(pui_nav_t *nav);
bool        pui_nav_accept_open(const pui_nav_t *nav, uint32_t rid, const char *path);

/* Quantize a raw value in [y_min..y_max] to 0..255 (0=bottom, 255=top) */
uint8_t pui_graph_quantize_y(int32_t val, int32_t y_min, int32_t y_max);
