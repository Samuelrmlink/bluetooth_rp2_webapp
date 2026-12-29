#include <pebble.h>
#include <stdio.h>
#include <string.h>

#include "pui_proto.h"
#include "pui_cache.h"
#include "pui_transport.h"
#include "pui_widgets.h"
#include "pui_graph.h"

/* ---- Pending RPC Tracker (maps Pipe Protocol v2 reply `id` -> op) ---- */
typedef enum {
  RPC_NONE = 0,
  RPC_HOME,
  RPC_OPEN,
  RPC_WIDGETS,
  RPC_ICONS,
  RPC_ACT,
} rpc_kind_t;

#define MAX_INFLIGHT_RPCS 6
typedef struct {
  uint32_t   id;
  rpc_kind_t kind;
  char       path[36];
} rpc_tag_t;

static rpc_tag_t s_rpcs[MAX_INFLIGHT_RPCS];

static void rpc_track(uint32_t id, rpc_kind_t kind, const char *path) {
  for (int i = 0; i < MAX_INFLIGHT_RPCS; i++) {
    if (s_rpcs[i].id == 0) {
      s_rpcs[i].id = id;
      s_rpcs[i].kind = kind;
      if (path) {
        strncpy(s_rpcs[i].path, path, sizeof(s_rpcs[i].path) - 1);
        s_rpcs[i].path[sizeof(s_rpcs[i].path) - 1] = '\0';
      } else {
        s_rpcs[i].path[0] = '\0';
      }
      return;
    }
  }
  /* Overwrite slot 0 if saturated */
  s_rpcs[0].id = id;
  s_rpcs[0].kind = kind;
  if (path) {
    strncpy(s_rpcs[0].path, path, sizeof(s_rpcs[0].path) - 1);
    s_rpcs[0].path[sizeof(s_rpcs[0].path) - 1] = '\0';
  } else {
    s_rpcs[0].path[0] = '\0';
  }
}

static bool rpc_take(uint32_t id, rpc_kind_t *out_kind, char out_path[36]) {
  for (int i = 0; i < MAX_INFLIGHT_RPCS; i++) {
    if (s_rpcs[i].id == id) {
      if (out_kind) *out_kind = s_rpcs[i].kind;
      if (out_path) memcpy(out_path, s_rpcs[i].path, 36);
      s_rpcs[i].id = 0;
      s_rpcs[i].kind = RPC_NONE;
      return true;
    }
  }
  return false;
}

/* ---- Core UI State (Zero Device-Specific Code!) ---- */
static pui_home_t           s_home;
static uint8_t              s_home_sel;
static pui_screen_t         s_screen;
static pui_widget_catalog_t *s_catalog;
static pui_modal_t          s_modal_tmp;
static char                 s_cached_tmp[PUI_SCHEMA_MAX_BYTES + 1];
static char                 s_tx_tmp[256];

static char    s_nav_paths[PUI_MAX_NAV_DEPTH][36];
static uint8_t s_nav_depth;

/* Windows & Layers */
static Window    *s_home_win;
static Layer     *s_home_layer;

static Window    *s_scr_win;
static MenuLayer *s_scr_menu;
static Layer     *s_scr_canvas;
static uint8_t    s_scr_mode; /* PUI_KIND_MENU or PUI_KIND_CANVAS */

/* Local Watch Utility Menus (Edit Home Deck, Add Widget, BLE Scanner, Cache Stats) */
typedef enum {
  UTIL_NONE = 0,
  UTIL_DECK_EDIT,
  UTIL_ADD_WIDGET,
  UTIL_BLE_SCAN,
  UTIL_CACHE_STATS,
} util_kind_t;

static Window     *s_util_win;
static MenuLayer  *s_util_ml;
static util_kind_t s_util_kind;

/* Toast & Icon Fetch Timers */
static pui_toast_t s_toast;
static bool        s_toast_active;
static AppTimer   *s_toast_timer;
static AppTimer   *s_icon_timer;

/* Forward declarations */
static void send_pui_home(void);
static void send_pui_open(const char *path, bool push_nav);
static void send_pui_act(const char *path, const char *id, const char *act,
                         bool has_val, int32_t val, bool has_ok, bool ok);
static void send_pui_widgets(void);
static void schedule_icon_fetch(void);
static void show_screen_window(void);
static void refresh_active_ui(void);
static void push_util_menu(util_kind_t kind);

/* ---- Helpers ---- */
static void style_menu(MenuLayer *ml) {
#if defined(PBL_COLOR)
  menu_layer_set_normal_colors(ml, GColorBlack, GColorWhite);
  menu_layer_set_highlight_colors(ml, GColorCobaltBlue, GColorWhite);
#else
  menu_layer_set_normal_colors(ml, GColorBlack, GColorWhite);
  menu_layer_set_highlight_colors(ml, GColorWhite, GColorBlack);
#endif
}

static uint8_t link_status_color(pui_link_state_t st) {
  switch (st) {
    case PUI_LINK_READY:       return PUI_COLOR_GREEN;
    case PUI_LINK_SCANNING:
    case PUI_LINK_CONNECTING:
    case PUI_LINK_OPENING_CH:
    case PUI_LINK_SUBSCRIBING: return PUI_COLOR_COBALT;
    case PUI_LINK_NO_CONSENT:  return PUI_COLOR_ORANGE;
    case PUI_LINK_ERROR:       return PUI_COLOR_RED;
    default:                   return PUI_COLOR_DARK_GRAY;
  }
}

static void toast_expire_cb(void *ctx) {
  (void)ctx;
  s_toast_timer = NULL;
  s_toast_active = false;
  refresh_active_ui();
}

static void show_toast(const char *text, uint8_t color, uint16_t ms) {
  if (!text || !text[0]) return;
  strncpy(s_toast.text, text, sizeof(s_toast.text) - 1);
  s_toast.text[sizeof(s_toast.text) - 1] = '\0';
  s_toast.color = color ? color : PUI_COLOR_COBALT;
  s_toast.duration_ms = ms ? ms : 1800;
  s_toast_active = true;
  if (s_toast_timer) app_timer_cancel(s_toast_timer);
  s_toast_timer = app_timer_register(s_toast.duration_ms, toast_expire_cb, NULL);
  refresh_active_ui();
}

static void icon_fetch_cb(void *ctx) {
  (void)ctx;
  s_icon_timer = NULL;
  uint32_t hashes[PUI_MAX_PENDING_ICONS];
  uint8_t n = pui_cache_icon_take_missing(hashes, PUI_MAX_PENDING_ICONS);
  if (n == 0) return;

  uint32_t id = pui_transport_next_id();
  int off = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.icons\",\"params\":{\"hashes\":[",
                     (unsigned long)id);
  for (uint8_t i = 0; i < n && off > 0 && off < (int)sizeof(s_tx_tmp) - 16; i++) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "%s%lu",
                    i ? "," : "", (unsigned long)hashes[i]);
  }
  off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "]}}");
  if (off > 0 && off < (int)sizeof(s_tx_tmp)) {
    rpc_track(id, RPC_ICONS, NULL);
    pui_transport_send(s_tx_tmp, (size_t)off);
  }
}

static void schedule_icon_fetch(void) {
  if (!s_icon_timer) {
    s_icon_timer = app_timer_register(40, icon_fetch_cb, NULL);
  }
}

/* ---- PUI v1 Outbound RPC Builders ---- */
static void send_pui_home(void) {
  GRect b = s_home_win ? layer_get_bounds(window_get_root_layer(s_home_win))
                       : GRect(0, 0, PBL_DISPLAY_WIDTH, PBL_DISPLAY_HEIGHT);
  uint32_t id = pui_transport_next_id();
  uint32_t have = pui_cache_schema_hash("home");
  const pui_home_pins_t *pins = pui_cache_pins_get();

  int off = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.home\",\"params\":{\"w\":%d,\"h\":%d,"
                     "\"round\":%d,\"color\":%d,\"have\":%lu",
                     (unsigned long)id, (int)b.size.w, (int)b.size.h,
                     PBL_IF_ROUND_ELSE(1, 0), PBL_IF_COLOR_ELSE(1, 0),
                     (unsigned long)have);
  if (pins->count > 0 && off > 0 && off < (int)sizeof(s_tx_tmp) - 24) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"pins\":[");
    for (uint8_t i = 0; i < pins->count && off < (int)sizeof(s_tx_tmp) - 26; i++) {
      off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "%s\"%s\"",
                      i ? "," : "", pins->ids[i]);
    }
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "]");
  }
  off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "}}");
  if (off > 0 && off < (int)sizeof(s_tx_tmp)) {
    rpc_track(id, RPC_HOME, "home");
    pui_transport_send(s_tx_tmp, (size_t)off);
  }
}

static void restore_saved_graph_view(void);

static void send_pui_open(const char *path, bool push_nav) {
  if (!path || !path[0]) path = "/";

  if (push_nav) {
    if (s_nav_depth == 0 || strcmp(s_nav_paths[s_nav_depth - 1], path) != 0) {
      if (s_nav_depth < PUI_MAX_NAV_DEPTH) {
        strncpy(s_nav_paths[s_nav_depth], path, sizeof(s_nav_paths[0]) - 1);
        s_nav_paths[s_nav_depth][sizeof(s_nav_paths[0]) - 1] = '\0';
        s_nav_depth++;
      } else {
        strncpy(s_nav_paths[PUI_MAX_NAV_DEPTH - 1], path, sizeof(s_nav_paths[0]) - 1);
        s_nav_paths[PUI_MAX_NAV_DEPTH - 1][sizeof(s_nav_paths[0]) - 1] = '\0';
      }
    }
  }

  /* Instant cache hit preview if layout is cached */
  uint32_t have = 0;
  if (pui_cache_schema_get(path, &have, s_cached_tmp, sizeof(s_cached_tmp))) {
    if (pui_parse_screen(s_cached_tmp, strlen(s_cached_tmp), &s_screen)) {
      strncpy(s_screen.path, path, sizeof(s_screen.path) - 1);
      s_screen.path[sizeof(s_screen.path) - 1] = '\0';
      restore_saved_graph_view();
      show_screen_window();
    }
  }

  uint32_t id = pui_transport_next_id();
  int n = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                   "{\"id\":%lu,\"op\":\"pui.open\",\"params\":{\"path\":\"%s\",\"have\":%lu}}",
                   (unsigned long)id, path, (unsigned long)have);
  if (n > 0 && n < (int)sizeof(s_tx_tmp)) {
    rpc_track(id, RPC_OPEN, path);
    pui_transport_send(s_tx_tmp, (size_t)n);
  }
}

static bool is_digits_str(const char *s) {
  if (!s || !s[0]) return false;
  if (*s == '-') s++;
  if (!*s) return false;
  while (*s) {
    if (*s < '0' || *s > '9') return false;
    s++;
  }
  return true;
}

static void send_pui_home_set(void) {
  const pui_home_pins_t *pins = pui_cache_pins_get();
  if (!pins || pins->count == 0) return;
  uint32_t id = pui_transport_next_id();
  int off = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.home_set\",\"params\":{\"deck\":[",
                     (unsigned long)id);
  bool first = true;
  for (uint8_t i = 0; i < pins->count && off < (int)sizeof(s_tx_tmp) - 40; i++) {
    const char *sl = strchr(pins->ids[i], '/');
    if (!sl) continue;
    int mlen = (int)(sl - pins->ids[i]);
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "%s[\"%.*s\",\"%s\"]",
                    first ? "" : ",", mlen, pins->ids[i], sl + 1);
    first = false;
  }
  off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "]}}");
  if (!first && off > 0 && off < (int)sizeof(s_tx_tmp)) {
    pui_transport_send(s_tx_tmp, (size_t)off);
  }
}

static void send_pui_act(const char *path, const char *id_str, const char *act,
                         bool has_val, int32_t val, bool has_ok, bool ok) {
  uint32_t id = pui_transport_next_id();
  int off = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.act\",\"params\":{\"path\":\"%s\"",
                     (unsigned long)id, path ? path : "");
  /* Prefer numeric action id in "id" when act or id_str is an integer (canonical PUI v1) */
  const char *num_id = is_digits_str(act) ? act : (is_digits_str(id_str) ? id_str : NULL);
  if (num_id) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"id\":%s", num_id);
  } else if (id_str && id_str[0]) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"id\":\"%s\"", id_str);
  }
  if (act && act[0] && act != num_id) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"act\":\"%s\"", act);
  }
  if (has_val) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"val\":%ld", (long)val);
  }
  if (has_ok) {
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, ",\"ok\":%s", ok ? "true" : "false");
  }
  off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "}}");
  if (off > 0 && off < (int)sizeof(s_tx_tmp)) {
    rpc_track(id, RPC_ACT, path);
    pui_transport_send(s_tx_tmp, (size_t)off);
  }
}

static void send_pui_widgets(void) {
  uint32_t id = pui_transport_next_id();
  char buf[96];
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":%lu,\"op\":\"pui.widgets\",\"params\":{}}",
                   (unsigned long)id);
  if (n > 0 && n < (int)sizeof(buf)) {
    rpc_track(id, RPC_WIDGETS, NULL);
    pui_transport_send(buf, (size_t)n);
  }
}

/* ---- Modal Result Callbacks ---- */
static void on_modal_adjust(const char *path, const char *id, int32_t value) {
  send_pui_act(path[0] ? path : s_screen.path, id, "set", true, value, false, false);
}

static void on_modal_confirm(const char *path, const char *id, bool confirmed) {
  if (confirmed) {
    send_pui_act(path[0] ? path : s_screen.path, id, "confirm", false, 0, true, true);
  }
}

/* ---- Dynamic Screen Window (Menu OR Canvas, Hot-Replaceable In Place!) ---- */
static uint16_t scr_menu_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  return (s_screen.kind == PUI_KIND_MENU) ? s_screen.u.menu.row_count : 0;
}

static int16_t scr_menu_cell_height(MenuLayer *ml, MenuIndex *idx, void *ctx) {
  (void)ml; (void)idx; (void)ctx;
  return 44;
}

static int16_t scr_menu_hdr_height(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  return (s_screen.kind == PUI_KIND_MENU && s_screen.u.menu.title[0])
      ? MENU_CELL_BASIC_HEADER_HEIGHT : 0;
}

static void scr_menu_draw_hdr(GContext *ctx, const Layer *cell, uint16_t section, void *data) {
  (void)section; (void)data;
  if (s_screen.kind == PUI_KIND_MENU && s_screen.u.menu.title[0]) {
    menu_cell_basic_header_draw(ctx, cell, s_screen.u.menu.title);
  }
}

static void scr_menu_draw_row(GContext *ctx, const Layer *cell, MenuIndex *idx, void *data) {
  (void)data;
  if (s_screen.kind != PUI_KIND_MENU || idx->row >= s_screen.u.menu.row_count) return;
  pui_draw_menu_row(ctx, cell, &s_screen.u.menu.rows[idx->row]);
  schedule_icon_fetch();
}

static void scr_menu_select(MenuLayer *ml, MenuIndex *idx, void *data) {
  (void)ml; (void)data;
  if (s_screen.kind != PUI_KIND_MENU || idx->row >= s_screen.u.menu.row_count) return;
  const pui_menu_row_t *r = &s_screen.u.menu.rows[idx->row];
  if (r->flags & PUI_ROW_FLAG_DISABLED) return;
  if ((r->flags & PUI_ROW_FLAG_ACT) || (!r->target[0] && r->id[0])) {
    send_pui_act(s_screen.path, r->id, r->target[0] ? r->target : "tap", false, 0, false, false);
  } else if (r->target[0]) {
    send_pui_open(r->target, true);
  }
}

static void scr_canvas_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  if (s_screen.kind == PUI_KIND_CANVAS) {
    pui_draw_canvas(ctx, b, &s_screen.u.canvas,
                    s_screen.path, pui_transport_state_str(),
                    link_status_color(pui_transport_state()));
  } else {
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, b, 0, GCornerNone);
  }
  if (s_toast_active) {
    pui_draw_toast(ctx, b, &s_toast);
  }
  schedule_icon_fetch();
}

static void dispatch_canvas_binding(const char *binding, const char *btn_name) {
  if (!binding || !binding[0]) {
    send_pui_act(s_screen.path, btn_name, "btn", false, 0, false, false);
    return;
  }
  if (binding[0] == '/') {
    send_pui_open(binding, true);
  } else {
    send_pui_act(s_screen.path, btn_name, binding, false, 0, false, false);
  }
}

static AppTimer *s_graph_sync_timer;
static bool      s_graph_inflight;
static uint32_t  s_graph_inflight_ms;
static uint32_t  s_graph_last_ms;
static uint8_t   s_graph_hold_streak;
static int8_t    s_graph_dir; /* -1 = left/zoom-in, +1 = right/zoom-out */

/* Saved viewport across Options menu push/pop */
static char      s_saved_gpath[36];
static uint8_t   s_saved_nav_mode;
static uint8_t   s_saved_view_count;
static uint16_t  s_saved_pan_offset;
static uint16_t  s_saved_buf_end_age;
static uint8_t   s_saved_stride;

static void restore_saved_graph_view(void) {
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.nav_enabled && s_saved_gpath[0] &&
      strcmp(s_saved_gpath, s_screen.path) == 0) {
    pui_graph_t *g = &s_screen.u.canvas.graph;
    g->nav_mode = s_saved_nav_mode;
    if (s_saved_view_count >= 8u) g->view_count = s_saved_view_count;
    g->pan_offset = s_saved_pan_offset;
    g->buf_end_age = s_saved_buf_end_age;
    if (s_saved_stride >= 1u) g->stride = s_saved_stride;
    s_saved_gpath[0] = '\0';
  }
}

static uint32_t now_ms_approx(void) {
  time_t sec = 0;
  uint16_t ms = 0;
  time_ms(&sec, &ms);
  return (uint32_t)((uint32_t)(sec & 0xFFFFu) * 1000u + ms);
}

static uint8_t graph_max_series_pts(const pui_graph_t *g) {
  uint8_t mask = g->series_mask ? g->series_mask : 0x1Fu;
  uint8_t m = 0;
  for (uint8_t i = 0; i < g->series_count && i < PUI_GRAPH_MAX_SERIES; i++) {
    if ((mask & (1u << i)) && g->series[i].count > m) m = g->series[i].count;
  }
  if (m == 0) {
    for (uint8_t i = 0; i < g->series_count && i < PUI_GRAPH_MAX_SERIES; i++) {
      if (g->series[i].count > m) m = g->series[i].count;
    }
  }
  return m;
}

static uint8_t stride_to_code(uint8_t stride) {
  if (stride <= 1) return 0;
  if (stride <= 2) return 1;
  if (stride <= 4) return 2;
  return 3;
}

/* Send packed preemptive lookahead / window fetch (act 91):
 * bits [0..13]  = desired buffer right-edge age (0..16383 raw samples behind LIVE)
 * bits [14..15] = desired stride code (0=1x, 1=2x, 2=4x, 3=8x)
 * bits [16..17] = travel dir (0=none, 1=older/left, 2=newer/right)
 * bit  [18]     = hold_intent (1 = user is continuously holding button -> server biases lookahead!) */
static void graph_fire_prefetch(uint16_t req_end_age, uint8_t req_stride, uint8_t dir_code, bool hold) {
  uint32_t now = now_ms_approx();
  if (s_graph_inflight && (now - s_graph_inflight_ms) < 900u) return;
  if (req_end_age > 16383u) req_end_age = 16383u;
  int32_t packed = (int32_t)(req_end_age & 0x3FFFu)
                 | ((int32_t)(stride_to_code(req_stride) & 3u) << 14)
                 | ((int32_t)(dir_code & 3u) << 16)
                 | ((int32_t)(hold ? 1 : 0) << 18);
  s_graph_inflight = true;
  s_graph_inflight_ms = now;
  send_pui_act(s_screen.path, "91", "view", true, packed, false, false);
}

static void graph_maybe_prefetch(pui_graph_t *g, bool force_settle) {
  if (!g || !g->nav_enabled) return;
  uint8_t total = graph_max_series_pts(g);
  if (total == 0) return;
  uint8_t stride = g->stride ? g->stride : 1;
  uint8_t vis = (g->view_count > 0 && g->view_count < total) ? g->view_count : total;
  uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
  uint16_t left_runway = (max_pan > g->pan_offset) ? (uint16_t)(max_pan - g->pan_offset) : 0;
  uint16_t right_runway = g->pan_offset;
  uint32_t cur_abs_age = (uint32_t)g->buf_end_age + (uint32_t)g->pan_offset * stride;
  uint32_t buf_left_age = (uint32_t)g->buf_end_age + (uint32_t)total * stride;
  bool holding = (s_graph_hold_streak >= 2u);
  uint16_t trig = holding ? (uint16_t)(vis * 2u) : (uint16_t)(vis / 2u + 8u);

  if (g->nav_mode == 1) {
    /* PAN mode lookahead */
    if (s_graph_dir < 0 && g->total_hist > buf_left_age && (left_runway <= trig || force_settle)) {
      /* User panning OLDER: shift buffer window left while keeping small right cushion */
      uint32_t cushion = (uint32_t)(vis / 2u + 4u) * stride;
      uint32_t req_end = (cur_abs_age > cushion) ? (cur_abs_age - cushion) : 0u;
      graph_fire_prefetch((uint16_t)req_end, stride, 1u, holding);
    } else if (s_graph_dir > 0 && g->buf_end_age > 0 && (right_runway <= trig || force_settle)) {
      /* User panning NEWER toward LIVE: shift buffer right edge closer to 0 (LIVE) */
      uint32_t lead = (uint32_t)(holding ? 48u : 24u) * stride;
      uint32_t req_end = (cur_abs_age > lead) ? (cur_abs_age - lead) : 0u;
      graph_fire_prefetch((uint16_t)req_end, stride, 2u, holding);
    }
  } else {
    /* ZOOM mode lookahead: preemptively switch decimation stride before hitting ceiling/floor */
    if (s_graph_dir > 0 && stride < 8u && g->total_hist > (uint32_t)total * stride &&
        (g->view_count >= (uint8_t)((total * 3u) / 4u) || force_settle)) {
      uint8_t next_s = (uint8_t)(stride * 2u);
      uint32_t cushion = (uint32_t)12u * next_s;
      uint32_t req_end = (cur_abs_age > cushion) ? (cur_abs_age - cushion) : 0u;
      graph_fire_prefetch((uint16_t)req_end, next_s, 0u, holding);
    } else if (s_graph_dir < 0 && stride > 1u && (g->view_count <= 28u || force_settle)) {
      uint8_t next_s = (uint8_t)(stride / 2u);
      uint32_t cushion = (uint32_t)12u * next_s;
      uint32_t req_end = (cur_abs_age > cushion) ? (cur_abs_age - cushion) : 0u;
      graph_fire_prefetch((uint16_t)req_end, next_s, 0u, holding);
    }
  }
}

static void graph_sync_timer_cb(void *ctx) {
  (void)ctx;
  s_graph_sync_timer = NULL;
  if (s_screen.kind != PUI_KIND_CANVAS || !s_screen.u.canvas.has_graph) return;
  pui_graph_t *g = &s_screen.u.canvas.graph;
  if (!g->nav_enabled) return;
  s_graph_hold_streak = 0;
  graph_maybe_prefetch(g, true);
}

static void graph_schedule_sync(void) {
  if (s_graph_sync_timer) app_timer_cancel(s_graph_sync_timer);
  s_graph_sync_timer = app_timer_register(240, graph_sync_timer_cb, NULL);
}

static void graph_track_hold(int8_t dir) {
  uint32_t now = now_ms_approx();
  if (dir == s_graph_dir && (now - s_graph_last_ms) < 280u) {
    if (s_graph_hold_streak < 250u) s_graph_hold_streak++;
  } else {
    s_graph_hold_streak = 1u;
  }
  s_graph_dir = dir;
  s_graph_last_ms = now;
}

static void scr_canvas_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.nav_enabled) {
    pui_graph_t *g = &s_screen.u.canvas.graph;
    g->nav_mode = (g->nav_mode == 0) ? 1 : 0;
    s_graph_hold_streak = 0;
    if (s_scr_canvas) layer_mark_dirty(s_scr_canvas);
    return;
  }
  dispatch_canvas_binding(s_screen.u.canvas.on_select, "select");
}
static void scr_canvas_lsel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.opt_path[0]) {
    /* Save viewport so returning via BACK preserves user's zoom & pan */
    pui_graph_t *g = &s_screen.u.canvas.graph;
    strncpy(s_saved_gpath, s_screen.path, sizeof(s_saved_gpath) - 1);
    s_saved_gpath[sizeof(s_saved_gpath) - 1] = '\0';
    s_saved_nav_mode = g->nav_mode;
    s_saved_view_count = g->view_count;
    s_saved_pan_offset = g->pan_offset;
    s_saved_buf_end_age = g->buf_end_age;
    s_saved_stride = g->stride;
    vibes_short_pulse();
    send_pui_open(g->opt_path, true);
    return;
  }
  if (s_screen.u.canvas.on_long_select[0]) {
    vibes_short_pulse();
    dispatch_canvas_binding(s_screen.u.canvas.on_long_select, "long_select");
  } else {
    send_pui_open(s_screen.path, false); /* Refresh current screen */
    vibes_short_pulse();
  }
}
static void scr_canvas_up(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.nav_enabled) {
    pui_graph_t *g = &s_screen.u.canvas.graph;
    graph_track_hold(-1);
    uint8_t total = graph_max_series_pts(g);
    if (g->view_count == 0) g->view_count = total ? total : 32;
    uint8_t accel = (s_graph_hold_streak >= 8u) ? 2u : 1u;
    if (g->nav_mode == 0) {
      /* ZOOM IN: fewer samples = finer timescale */
      uint8_t step = (uint8_t)((g->view_count / 7u) * accel);
      if (step < 2) step = 2;
      if (g->view_count > (uint8_t)(8 + step)) g->view_count = (uint8_t)(g->view_count - step);
      else g->view_count = 8;
    } else {
      /* PAN LEFT (older in time) */
      uint8_t vis = (g->view_count < total) ? g->view_count : total;
      uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
      uint8_t step = (uint8_t)((vis / 8u) * accel);
      if (step < 1) step = 1;
      uint32_t next = (uint32_t)g->pan_offset + step;
      g->pan_offset = (uint16_t)(next > max_pan ? max_pan : next);
    }
    if (s_scr_canvas) layer_mark_dirty(s_scr_canvas);
    graph_maybe_prefetch(g, false);
    graph_schedule_sync();
    return;
  }
  dispatch_canvas_binding(s_screen.u.canvas.on_up, "up");
}
static void scr_canvas_dn(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.nav_enabled) {
    pui_graph_t *g = &s_screen.u.canvas.graph;
    graph_track_hold(+1);
    uint8_t total = graph_max_series_pts(g);
    if (g->view_count == 0) g->view_count = total ? total : 32;
    uint8_t accel = (s_graph_hold_streak >= 8u) ? 2u : 1u;
    if (g->nav_mode == 0) {
      /* ZOOM OUT: more samples = wider time window */
      uint8_t step = (uint8_t)((g->view_count / 7u) * accel);
      if (step < 2) step = 2;
      uint16_t next = (uint16_t)g->view_count + step;
      if (next > PUI_GRAPH_MAX_PTS) next = PUI_GRAPH_MAX_PTS;
      if (total >= 8u && next > total) next = total;
      g->view_count = (uint8_t)next;
      uint8_t vis = (g->view_count < total) ? g->view_count : total;
      uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
      if (g->pan_offset > max_pan) g->pan_offset = max_pan;
    } else {
      /* PAN RIGHT (newer, toward LIVE = 0) */
      uint8_t vis = (g->view_count < total) ? g->view_count : total;
      uint8_t step = (uint8_t)((vis / 8u) * accel);
      if (step < 1) step = 1;
      if (g->pan_offset > step) g->pan_offset = (uint16_t)(g->pan_offset - step);
      else g->pan_offset = 0;
    }
    if (s_scr_canvas) layer_mark_dirty(s_scr_canvas);
    graph_maybe_prefetch(g, false);
    graph_schedule_sync();
    return;
  }
  dispatch_canvas_binding(s_screen.u.canvas.on_down, "down");
}
static void scr_canvas_back(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_graph_sync_timer) { app_timer_cancel(s_graph_sync_timer); s_graph_sync_timer = NULL; }
  s_graph_inflight = false;
  s_graph_hold_streak = 0;
  if (s_nav_depth > 1) {
    s_nav_depth--;
    send_pui_open(s_nav_paths[s_nav_depth - 1], false);
  } else {
    s_nav_depth = 0;
    window_stack_pop(true);
  }
}

static void scr_canvas_clicks(void *ctx) {
  (void)ctx;
  window_single_click_subscribe(BUTTON_ID_SELECT, scr_canvas_sel);
  window_long_click_subscribe(BUTTON_ID_SELECT, 900, scr_canvas_lsel, NULL);
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 80, scr_canvas_up);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 80, scr_canvas_dn);
  window_single_click_subscribe(BUTTON_ID_BACK, scr_canvas_back);
}

static ClickConfigProvider s_menu_orig_ccp;

static void scr_menu_ccp_wrap(void *ctx) {
  if (s_menu_orig_ccp) s_menu_orig_ccp(ctx);
  window_single_click_subscribe(BUTTON_ID_BACK, scr_canvas_back);
}

static void scr_attach_mode(Window *w, uint8_t kind) {
  Layer *root = window_get_root_layer(w);
  GRect b = layer_get_bounds(root);

  if (s_scr_mode == kind && (s_scr_menu || s_scr_canvas)) {
    if (s_scr_menu) {
      MenuIndex cur = menu_layer_get_selected_index(s_scr_menu);
      menu_layer_reload_data(s_scr_menu);
      if (s_screen.u.menu.row_count > 0 && cur.row >= s_screen.u.menu.row_count) {
        menu_layer_set_selected_index(s_scr_menu,
            (MenuIndex){ 0, (uint16_t)(s_screen.u.menu.row_count - 1) },
            MenuRowAlignCenter, false);
      }
    }
    if (s_scr_canvas) layer_mark_dirty(s_scr_canvas);
    return;
  }

  /* Tear down old child layer IN PLACE (supports hot-replace switching MENU <-> CANVAS!) */
  if (s_scr_menu) {
    layer_remove_from_parent(menu_layer_get_layer(s_scr_menu));
    menu_layer_destroy(s_scr_menu);
    s_scr_menu = NULL;
  }
  if (s_scr_canvas) {
    layer_remove_from_parent(s_scr_canvas);
    layer_destroy(s_scr_canvas);
    s_scr_canvas = NULL;
  }

  s_scr_mode = kind;
  if (kind == PUI_KIND_MENU) {
    s_scr_menu = menu_layer_create(b);
    style_menu(s_scr_menu);
    menu_layer_set_callbacks(s_scr_menu, NULL, (MenuLayerCallbacks){
      .get_num_rows      = scr_menu_num_rows,
      .get_cell_height   = scr_menu_cell_height,
      .get_header_height = scr_menu_hdr_height,
      .draw_header       = scr_menu_draw_hdr,
      .draw_row          = scr_menu_draw_row,
      .select_click      = scr_menu_select,
    });
    menu_layer_set_click_config_onto_window(s_scr_menu, w);
    s_menu_orig_ccp = window_get_click_config_provider(w);
    window_set_click_config_provider_with_context(w, scr_menu_ccp_wrap,
                                                  window_get_click_config_context(w));
    layer_add_child(root, menu_layer_get_layer(s_scr_menu));
  } else {
    s_scr_canvas = layer_create(b);
    layer_set_update_proc(s_scr_canvas, scr_canvas_draw);
    layer_add_child(root, s_scr_canvas);
    window_set_click_config_provider(w, scr_canvas_clicks);
  }
}

static void scr_win_load(Window *w) {
  scr_attach_mode(w, s_screen.kind ? s_screen.kind : PUI_KIND_CANVAS);
}

static void scr_win_unload(Window *w) {
  if (s_scr_menu) { menu_layer_destroy(s_scr_menu); s_scr_menu = NULL; }
  if (s_scr_canvas) { layer_destroy(s_scr_canvas); s_scr_canvas = NULL; }
  s_scr_mode = PUI_KIND_NONE;
  window_destroy(w);
  s_scr_win = NULL;
  s_nav_depth = 0;
}

static void show_screen_window(void) {
  if (s_scr_win) {
    /* Already visible: hot-replace in place without closing/reopening! */
    scr_attach_mode(s_scr_win, s_screen.kind);
    return;
  }
  s_scr_win = window_create();
  window_set_background_color(s_scr_win, GColorBlack);
  window_set_window_handlers(s_scr_win, (WindowHandlers){
    .load   = scr_win_load,
    .unload = scr_win_unload,
  });
  window_stack_push(s_scr_win, true);
}

static void refresh_active_ui(void) {
  if (s_home_layer) layer_mark_dirty(s_home_layer);
  if (s_scr_canvas) layer_mark_dirty(s_scr_canvas);
  if (s_scr_menu)   menu_layer_reload_data(s_scr_menu);
  if (s_util_ml)    menu_layer_reload_data(s_util_ml);
}

/* ---- Local Watch Utility Menus (Edit Home Deck, Add Widget, BLE Scanner, Cache Stats) ---- */
static uint16_t util_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  switch (s_util_kind) {
    case UTIL_DECK_EDIT:   return 8;
    case UTIL_ADD_WIDGET:  return (s_catalog && s_catalog->count) ? s_catalog->count : 1;
    case UTIL_BLE_SCAN:    return (uint16_t)(1 + pui_transport_scan_count());
    case UTIL_CACHE_STATS: return 5;
    default:               return 0;
  }
}

static int16_t util_hdr_height(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  return MENU_CELL_BASIC_HEADER_HEIGHT;
}

static void util_draw_hdr(GContext *ctx, const Layer *cell, uint16_t section, void *ctx2) {
  (void)section; (void)ctx2;
  const char *t = "Options";
  if (s_util_kind == UTIL_DECK_EDIT)   t = "Edit Home Deck";
  if (s_util_kind == UTIL_ADD_WIDGET)  t = "Add Widget";
  if (s_util_kind == UTIL_BLE_SCAN)    t = "BTGW Boards";
  if (s_util_kind == UTIL_CACHE_STATS) t = "Cache Stats";
  menu_cell_basic_header_draw(ctx, cell, t);
}

static void util_draw_row(GContext *ctx, const Layer *cell, MenuIndex *idx, void *ctx2) {
  (void)ctx2;
  pui_menu_row_t r;
  memset(&r, 0, sizeof(r));
  r.icon_color = PUI_COLOR_CYAN;
  r.badge_color = PUI_COLOR_COBALT;

  if (s_util_kind == UTIL_DECK_EDIT) {
    const pui_settings_t *cfg = pui_cache_settings_get();
    const char *xm = (cfg->xport_pref == PUI_XPORT_PREF_BLE) ? "BLE"
                   : (cfg->xport_pref == PUI_XPORT_PREF_APPMESSAGE ? "AppMsg" : "Auto");
    switch (idx->row) {
      case 0:
        r.icon_id = 21;
        strncpy(r.title, "Open Root Menu", sizeof(r.title) - 1);
        strncpy(r.sub, "Browse all BTGW screens", sizeof(r.sub) - 1);
        strncpy(r.badge, "/", sizeof(r.badge) - 1);
        break;
      case 1:
        r.icon_id = 24;
        strncpy(r.title, "Add Widget", sizeof(r.title) - 1);
        strncpy(r.sub, "Pin from pui.widgets", sizeof(r.sub) - 1);
        break;
      case 2:
        r.icon_id = 22;
        strncpy(r.title, "Move Widget Up", sizeof(r.title) - 1);
        snprintf(r.sub, sizeof(r.sub), "Slot #%u", (unsigned)(s_home_sel + 1));
        break;
      case 3:
        r.icon_id = 22;
        strncpy(r.title, "Move Widget Down", sizeof(r.title) - 1);
        snprintf(r.sub, sizeof(r.sub), "Slot #%u", (unsigned)(s_home_sel + 1));
        break;
      case 4:
        r.icon_id = 12;
        r.icon_color = PUI_COLOR_ORANGE;
        strncpy(r.title, "Remove Widget", sizeof(r.title) - 1);
        snprintf(r.sub, sizeof(r.sub), "%s",
                 (s_home_sel < s_home.count) ? s_home.widgets[s_home_sel].title : "(none)");
        break;
      case 5:
        r.icon_id = 8;
        strncpy(r.title, "Scan BTGW Board", sizeof(r.title) - 1);
        strncpy(r.sub, pui_transport_ble_available() ? "BLE Central scan" : "BLE N/A (AppMsg)",
                sizeof(r.sub) - 1);
        break;
      case 6:
        r.icon_id = 23;
        strncpy(r.title, "Transport Mode", sizeof(r.title) - 1);
        snprintf(r.sub, sizeof(r.sub), "Now: %s (%s)", pui_transport_kind_str(), xm);
        strncpy(r.badge, xm, sizeof(r.badge) - 1);
        break;
      case 7:
        r.icon_id = 16;
        strncpy(r.title, "Cache Stats", sizeof(r.title) - 1);
        snprintf(r.sub, sizeof(r.sub), "I:%u/8 S:%u/4 RAM",
                 (unsigned)pui_cache_icon_ram_used(), (unsigned)pui_cache_schema_ram_used());
        break;
    }
    pui_draw_menu_row(ctx, cell, &r);
    return;
  }

  if (s_util_kind == UTIL_ADD_WIDGET) {
    if (!s_catalog || s_catalog->count == 0) {
      menu_cell_basic_draw(ctx, cell, "Loading widgets...", "Waiting for pui.widgets", NULL);
      return;
    }
    const pui_widget_t *w = &s_catalog->items[idx->row];
    r.icon_id = w->icon_id ? w->icon_id : 24;
    r.icon_hash = w->icon_hash;
    r.icon_color = w->color;
    strncpy(r.title, w->title, sizeof(r.title) - 1);
    strncpy(r.sub, w->sub[0] ? w->sub : w->path, sizeof(r.sub) - 1);
    pui_draw_menu_row(ctx, cell, &r);
    schedule_icon_fetch();
    return;
  }

  if (s_util_kind == UTIL_BLE_SCAN) {
    if (idx->row == 0) {
      menu_cell_basic_draw(ctx, cell, "Rescan BTGW BLE",
                           pui_transport_detail(), NULL);
      return;
    }
    const pui_scan_board_t *b = pui_transport_scan_item((uint8_t)(idx->row - 1));
    if (b) {
      char sub[32];
      snprintf(sub, sizeof(sub), "%s %ddBm", b->mac_str, (int)b->rssi);
      menu_cell_basic_draw(ctx, cell, b->name, sub, NULL);
    }
    return;
  }

  if (s_util_kind == UTIL_CACHE_STATS) {
    const pui_cache_stats_t *st = pui_cache_stats();
    char sub[36];
    switch (idx->row) {
      case 0:
        snprintf(sub, sizeof(sub), "RAM:%lu Fl:%lu Miss:%lu",
                 (unsigned long)st->icon_ram_hits, (unsigned long)st->icon_flash_hits,
                 (unsigned long)st->icon_misses);
        menu_cell_basic_draw(ctx, cell, "Icon Cache (8+16)", sub, NULL);
        break;
      case 1:
        snprintf(sub, sizeof(sub), "RAM:%lu Fl:%lu Miss:%lu",
                 (unsigned long)st->schema_ram_hits, (unsigned long)st->schema_flash_hits,
                 (unsigned long)st->schema_misses);
        menu_cell_basic_draw(ctx, cell, "Schema Cache (4+6)", sub, NULL);
        break;
      case 2:
        snprintf(sub, sizeof(sub), "Icons:%lu Schemas:%lu",
                 (unsigned long)st->icon_evictions, (unsigned long)st->schema_evictions);
        menu_cell_basic_draw(ctx, cell, "LRU Evictions", sub, NULL);
        break;
      case 3:
        snprintf(sub, sizeof(sub), "%s (%s)", pui_transport_kind_str(), pui_transport_state_str());
        menu_cell_basic_draw(ctx, cell, "Active Transport", sub, NULL);
        break;
      case 4:
        menu_cell_basic_draw(ctx, cell, "Clear All Caches", "Tap to wipe RAM + flash", NULL);
        break;
    }
  }
}

static void util_select(MenuLayer *ml, MenuIndex *idx, void *ctx) {
  (void)ml; (void)ctx;
  if (s_util_kind == UTIL_DECK_EDIT) {
    switch (idx->row) {
      case 0:
        window_stack_pop(true);
        send_pui_open("/", true);
        break;
      case 1:
        window_stack_pop(false);
        send_pui_widgets();
        push_util_menu(UTIL_ADD_WIDGET);
        break;
      case 2:
        if (pui_cache_pins_move(s_home_sel, -1) && s_home_sel > 0) {
          s_home_sel--;
          send_pui_home_set();
          send_pui_home();
          show_toast("Moved up", PUI_COLOR_GREEN, 1200);
        }
        window_stack_pop(true);
        break;
      case 3:
        if (pui_cache_pins_move(s_home_sel, 1)) {
          s_home_sel++;
          send_pui_home_set();
          send_pui_home();
          show_toast("Moved down", PUI_COLOR_GREEN, 1200);
        }
        window_stack_pop(true);
        break;
      case 4:
        if (pui_cache_pins_remove(s_home_sel)) {
          if (s_home_sel > 0 && s_home_sel >= pui_cache_pins_get()->count) s_home_sel--;
          send_pui_home_set();
          send_pui_home();
          show_toast("Removed widget", PUI_COLOR_ORANGE, 1200);
        }
        window_stack_pop(true);
        break;
      case 5:
        window_stack_pop(false);
        pui_transport_ble_scan_start(false);
        push_util_menu(UTIL_BLE_SCAN);
        break;
      case 6: {
        const pui_settings_t *cfg = pui_cache_settings_get();
        pui_xport_pref_t next = (pui_xport_pref_t)((cfg->xport_pref + 1) % 3);
        pui_transport_set_pref(next);
        menu_layer_reload_data(s_util_ml);
        break;
      }
      case 7:
        window_stack_pop(false);
        push_util_menu(UTIL_CACHE_STATS);
        break;
    }
    return;
  }

  if (s_util_kind == UTIL_ADD_WIDGET) {
    if (s_catalog && idx->row < s_catalog->count) {
      if (pui_cache_pins_add(s_catalog->items[idx->row].id)) {
        send_pui_home_set();
        send_pui_home();
        show_toast("Widget pinned", PUI_COLOR_GREEN, 1400);
      } else {
        show_toast("Deck full / exists", PUI_COLOR_ORANGE, 1400);
      }
      window_stack_pop(true);
    }
    return;
  }

  if (s_util_kind == UTIL_BLE_SCAN) {
    if (idx->row == 0) {
      pui_transport_ble_scan_start(false);
    } else {
      pui_transport_ble_connect_idx((uint8_t)(idx->row - 1));
      window_stack_pop(true);
    }
    return;
  }

  if (s_util_kind == UTIL_CACHE_STATS && idx->row == 4) {
    pui_cache_clear_all();
    vibes_short_pulse();
    show_toast("Caches cleared", PUI_COLOR_ORANGE, 1400);
    menu_layer_reload_data(s_util_ml);
  }
}

static void util_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_util_ml = menu_layer_create(layer_get_bounds(root));
  style_menu(s_util_ml);
  menu_layer_set_callbacks(s_util_ml, NULL, (MenuLayerCallbacks){
    .get_num_rows      = util_num_rows,
    .get_header_height = util_hdr_height,
    .draw_header       = util_draw_hdr,
    .draw_row          = util_draw_row,
    .select_click      = util_select,
  });
  menu_layer_set_click_config_onto_window(s_util_ml, w);
  layer_add_child(root, menu_layer_get_layer(s_util_ml));
}

static void util_unload(Window *w) {
  if (s_util_ml) { menu_layer_destroy(s_util_ml); s_util_ml = NULL; }
  window_destroy(w);
  s_util_win = NULL;
  s_util_kind = UTIL_NONE;
}

static void push_util_menu(util_kind_t kind) {
  if (s_util_win) window_stack_remove(s_util_win, false);
  s_util_kind = kind;
  s_util_win = window_create();
  window_set_background_color(s_util_win, GColorBlack);
  window_set_window_handlers(s_util_win, (WindowHandlers){
    .load   = util_load,
    .unload = util_unload,
  });
  window_stack_push(s_util_win, true);
}

/* ---- Home Deck Main Page (Relocatable Pinned Widgets) ---- */
static void home_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  bool is_round = PBL_IF_ROUND_ELSE(true, false);
  bool large = (b.size.w >= 180);
  int16_t pad = is_round ? 22 : 6;

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, b, 0, GCornerNone);

  /* Header Bar / Round Pill */
  GColor hbg = PBL_IF_COLOR_ELSE(pui_gcolor(link_status_color(pui_transport_state()), GColorCobaltBlue),
                                 GColorWhite);
  GColor hfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
  int16_t y;

  if (is_round) {
    GRect pill = GRect(b.size.w / 2 - 68, 16, 136, 20);
    graphics_context_set_fill_color(ctx, hbg);
    graphics_fill_rect(ctx, pill, 10, GCornersAll);
    graphics_context_set_text_color(ctx, hfg);
    char hdr[28];
    snprintf(hdr, sizeof(hdr), "%s | %s",
             s_home.title[0] ? s_home.title : "BTGW",
             pui_transport_state_str());
    graphics_draw_text(ctx, hdr, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(pill.origin.x + 6, pill.origin.y + 1, pill.size.w - 12, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    y = 42;
  } else {
    int16_t hh = large ? 22 : 19;
    graphics_context_set_fill_color(ctx, hbg);
    graphics_fill_rect(ctx, GRect(0, 0, b.size.w, hh), 0, GCornerNone);
    graphics_context_set_text_color(ctx, hfg);
    graphics_draw_text(ctx, s_home.title[0] ? s_home.title : "BTGW UI",
                       fonts_get_system_font(large ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_14_BOLD),
                       GRect(4, 0, b.size.w - 52, hh),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    char badge[12];
    snprintf(badge, sizeof(badge), "%s", pui_transport_state_str());
    graphics_draw_text(ctx, badge, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(b.size.w - 50, 1, 46, hh),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
    y = (int16_t)(hh + 4);
  }

  /* Empty / Connecting state */
  if (s_home.count == 0) {
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, "BTGW Thin Client",
                       fonts_get_system_font(large ? FONT_KEY_GOTHIC_24_BOLD : FONT_KEY_GOTHIC_18_BOLD),
                       GRect(pad, y + 18, b.size.w - 2 * pad, 28),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
    char st[48];
    snprintf(st, sizeof(st), "%s\n%s", pui_transport_kind_str(), pui_transport_detail());
    graphics_draw_text(ctx, st, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(pad, y + 52, b.size.w - 2 * pad, 38),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    graphics_draw_text(ctx, "SEL: Root  HOLD: Deck",
                       fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(pad, b.size.h - (is_round ? 38 : 20), b.size.w - 2 * pad, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    if (s_toast_active) pui_draw_toast(ctx, b, &s_toast);
    return;
  }

  /* Visible window of pinned widgets (3 visible cards at a time, scrolling smoothly) */
  int16_t foot_h = is_round ? 30 : 18;
  int16_t avail_h = (int16_t)(b.size.h - y - foot_h);
  uint8_t visible = (s_home.count < 3) ? s_home.count : 3;
  int16_t card_h = (int16_t)((avail_h - (visible - 1) * 4) / visible);
  if (card_h > 56) card_h = 56;
  if (card_h < 36) card_h = 36;

  uint8_t first = 0;
  if (s_home_sel >= visible) {
    first = (uint8_t)(s_home_sel - visible + 1);
  }
  if (first + visible > s_home.count) {
    first = (uint8_t)(s_home.count - visible);
  }

  for (uint8_t slot = 0; slot < visible; slot++) {
    uint8_t wi = (uint8_t)(first + slot);
    const pui_widget_t *w = &s_home.widgets[wi];
    bool sel = (wi == s_home_sel);
    GRect cr = GRect(pad, y, b.size.w - 2 * pad, card_h);

    GColor cbg = PBL_IF_COLOR_ELSE(sel ? GColorCobaltBlue : GColorOxfordBlue,
                                   sel ? GColorWhite : GColorBlack);
    GColor cfg = PBL_IF_COLOR_ELSE(GColorWhite, sel ? GColorBlack : GColorWhite);
    GColor csub = PBL_IF_COLOR_ELSE(sel ? GColorWhite : GColorLightGray,
                                    sel ? GColorBlack : GColorWhite);

    graphics_context_set_fill_color(ctx, cbg);
    graphics_fill_rect(ctx, cr, 5, GCornersAll);
    if (sel || !PBL_IF_COLOR_ELSE(true, false)) {
      graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
      graphics_draw_round_rect(ctx, cr, 5);
    }

    int16_t tx = (int16_t)(cr.origin.x + 5);
    if (w->icon_id > 0 || w->icon_hash != 0) {
      pui_draw_icon(ctx, GRect(tx, cr.origin.y + (cr.size.h - 24) / 2, 24, 24),
                    w->icon_id, w->icon_hash, w->color, sel);
      tx = (int16_t)(tx + 28);
    }
    int16_t tw = (int16_t)(cr.origin.x + cr.size.w - tx - 5);

    graphics_context_set_text_color(ctx, cfg);
    int16_t val_w = w->val[0] ? (int16_t)(tw * 54 / 100) : 0;
    int16_t tit_w = (int16_t)(tw - val_w - (val_w ? 2 : 0));
    graphics_draw_text(ctx, w->title, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(tx, cr.origin.y + 2, tit_w, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);

    if (w->val[0]) {
      bool long_val = strlen(w->val) > 8;
      graphics_context_set_text_color(ctx, sel ? cfg : pui_gcolor(w->color, cfg));
      graphics_draw_text(ctx, w->val,
                         fonts_get_system_font(long_val ? FONT_KEY_GOTHIC_14_BOLD : FONT_KEY_GOTHIC_18_BOLD),
                         GRect(tx + tit_w + 2, cr.origin.y + (long_val ? 2 : 0), val_w, long_val ? 16 : 22),
                         GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
    }

    if (s_home.mini_graph_idx == (int8_t)wi && cr.size.h >= 36) {
      /* Render real live ForecasWatch2/WarnWeather mini-graph inside Home Deck card! */
      GRect gr = GRect(tx, cr.origin.y + 20, tw, cr.size.h - 23);
      pui_graph_draw_in_rect(ctx, &s_home.mini_graph, gr);
    } else if (w->bar_pct >= 0) {
      int16_t by = (int16_t)(cr.origin.y + cr.size.h - 10);
      graphics_context_set_stroke_color(ctx, cfg);
      graphics_draw_round_rect(ctx, GRect(tx, by, tw, 6), 2);
      int16_t fw = (int16_t)((tw - 2) * w->bar_pct / 100);
      if (fw > 0) {
        graphics_context_set_fill_color(ctx, sel ? cfg : pui_gcolor(w->color, cfg));
        graphics_fill_rect(ctx, GRect(tx + 1, by + 1, fw, 4), 1, GCornersAll);
      }
    } else if (w->sub[0]) {
      graphics_context_set_text_color(ctx, csub);
      graphics_draw_text(ctx, w->sub, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                         GRect(tx, cr.origin.y + cr.size.h - 18, tw, 16),
                         GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    }

    y = (int16_t)(y + card_h + 4);
  }

  /* Footer pagination / hint */
  char foot[32];
  snprintf(foot, sizeof(foot), "%u/%u  HOLD: Deck",
           (unsigned)(s_home_sel + 1), (unsigned)s_home.count);
  graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
  graphics_draw_text(ctx, foot, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(pad, b.size.h - (is_round ? 28 : 17), b.size.w - 2 * pad, 16),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  if (s_toast_active) pui_draw_toast(ctx, b, &s_toast);
  schedule_icon_fetch();
}

static void home_up(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_home.count == 0) return;
  s_home_sel = (s_home_sel == 0) ? (uint8_t)(s_home.count - 1) : (uint8_t)(s_home_sel - 1);
  if (s_home_layer) layer_mark_dirty(s_home_layer);
}

static void home_dn(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_home.count == 0) return;
  s_home_sel = (uint8_t)((s_home_sel + 1) % s_home.count);
  if (s_home_layer) layer_mark_dirty(s_home_layer);
}

static void home_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_home.count > 0 && s_home_sel < s_home.count && s_home.widgets[s_home_sel].path[0]) {
    send_pui_open(s_home.widgets[s_home_sel].path, true);
  } else if (pui_transport_state() == PUI_LINK_READY) {
    send_pui_open("/", true);
  } else {
    pui_transport_reconnect();
  }
}

static void home_long_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  push_util_menu(UTIL_DECK_EDIT);
}

static void home_clicks(void *ctx) {
  (void)ctx;
  window_single_click_subscribe(BUTTON_ID_UP, home_up);
  window_single_click_subscribe(BUTTON_ID_DOWN, home_dn);
  window_single_click_subscribe(BUTTON_ID_SELECT, home_sel);
  window_long_click_subscribe(BUTTON_ID_SELECT, 600, home_long_sel, NULL);
}

static void home_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_home_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_home_layer, home_draw);
  layer_add_child(root, s_home_layer);
}

static void home_unload(Window *w) {
  (void)w;
  if (s_home_layer) { layer_destroy(s_home_layer); s_home_layer = NULL; }
}

/* ---- Incoming PUI v1 Message Dispatcher (incl. Hot-Replace `pui.replace` & `pui.tree`) ---- */
static void handle_icons_payload(const char *obj, size_t len) {
  pui_jval_t arr;
  if (!pui_json_get(obj, len, "icons", &arr) || arr.type != PUI_J_ARR) return;
  size_t cur = 0;
  pui_jval_t it;
  bool any = false;
  while (pui_json_arr_next(arr.p, arr.len, &cur, &it)) {
    if (it.type != PUI_J_OBJ) continue;
    uint32_t h = 0;
    pui_jval_t b64;
    if (!pui_json_get_uint(it.p, it.len, "h", &h)) continue;
    if ((!pui_json_get(it.p, it.len, "d", &b64) || b64.type != PUI_J_STR || b64.len < 2) &&
        (!pui_json_get(it.p, it.len, "b64", &b64) || b64.type != PUI_J_STR || b64.len < 2)) continue;
    uint8_t bits[PUI_ICON_BYTES];
    if (pui_base64_decode(b64.p + 1, b64.len - 2, bits, sizeof(bits)) == PUI_ICON_BYTES) {
      pui_cache_icon_put(h, bits);
      any = true;
    }
  }
  if (any) refresh_active_ui();
}

static void handle_screen_payload(const char *obj, size_t len, const char *fallback_path,
                                  bool only_if_visible) {
  /* Check cache-hit confirmation (`{"hit":true}` or `{"cached":true}`) */
  bool cached = false;
  if ((pui_json_get_bool(obj, len, "hit", &cached) && cached) ||
      (pui_json_get_bool(obj, len, "cached", &cached) && cached)) {
    /* Apply any accompanying live values `v` and re-render */
    pui_jval_t vv;
    if (pui_json_get(obj, len, "v", &vv) && vv.type == PUI_J_OBJ) {
      pui_apply_values(vv.p, vv.len, &s_screen, &s_home);
      refresh_active_ui();
    }
    return;
  }

  /* Support wrapped schema (`"s":{...}` + optional `"v":{...}`) or flat screen object */
  pui_jval_t sv, vv;
  bool has_s = pui_json_get(obj, len, "s", &sv) && sv.type == PUI_J_OBJ;
  bool has_v = pui_json_get(obj, len, "v", &vv) && vv.type == PUI_J_OBJ;
  const char *s_ptr = has_s ? sv.p : obj;
  size_t      s_len = has_s ? sv.len : len;

  char path[36];
  path[0] = '\0';
  if (!pui_json_get_str(obj, len, "path", path, sizeof(path))) {
    if (has_s) pui_json_get_str(s_ptr, s_len, "path", path, sizeof(path));
  }
  if (!path[0] && fallback_path) {
    strncpy(path, fallback_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
  }

  uint32_t hash = 0;
  if (!pui_json_get_uint(obj, len, "hash", &hash) && has_s) {
    pui_json_get_uint(s_ptr, s_len, "hash", &hash);
  }
  if (hash == 0) hash = pui_fnv1a(s_ptr, s_len);

  /* Always update local schema cache for this path if it fits */
  if (path[0] && s_len <= PUI_SCHEMA_MAX_BYTES) {
    pui_cache_schema_put(path, hash, s_ptr, s_len);
  }

  /* Home deck update if path is "home" or schema has "widgets" or "items" */
  pui_jval_t wv;
  if ((pui_json_get(s_ptr, s_len, "widgets", &wv) && wv.type == PUI_J_ARR) ||
      (pui_json_get(s_ptr, s_len, "items", &wv) && wv.type == PUI_J_ARR)) {
    if (pui_parse_home(s_ptr, s_len, &s_home)) {
      if (s_home_sel >= s_home.count && s_home.count > 0) s_home_sel = (uint8_t)(s_home.count - 1);
      pui_cache_pins_sync_from_home(&s_home);
      if (has_v) pui_apply_values(vv.p, vv.len, NULL, &s_home);
      refresh_active_ui();
    }
    return;
  }

  /* For hot-replace (`pui.replace` / `pui.tree`), only swap visible screen if it matches current path */
  if (only_if_visible) {
    if (!s_scr_win || strcmp(s_screen.path, path) != 0) {
      return;
    }
  }

  if (pui_parse_screen(s_ptr, s_len, &s_screen)) {
    if (path[0]) {
      strncpy(s_screen.path, path, sizeof(s_screen.path) - 1);
      s_screen.path[sizeof(s_screen.path) - 1] = '\0';
    }
    s_screen.hash = hash;
    if (has_v) {
      pui_apply_values(vv.p, vv.len, &s_screen, &s_home);
    }
    restore_saved_graph_view();
    show_screen_window();
    refresh_active_ui();
  }
}

static void handle_vibe_payload(const char *obj, size_t len) {
  char p[12];
  p[0] = '\0';
  if (!pui_json_get_str(obj, len, "pat", p, sizeof(p)) &&
      !pui_json_get_str(obj, len, "p", p, sizeof(p))) {
    pui_json_get_str(obj, len, "pattern", p, sizeof(p));
  }
  if (strcmp(p, "double") == 0) vibes_double_pulse();
  else if (strcmp(p, "long") == 0) vibes_long_pulse();
  else vibes_short_pulse();
}

static void handle_event_topic(const char *topic, const char *data, size_t dlen) {
  if (strcmp(topic, "pui.patch") == 0) {
    uint8_t ch = pui_apply_patch(data, dlen, &s_screen, &s_home);
    if (ch) {
      if (ch & PUI_PATCH_GRAPH) {
        s_graph_inflight = false;
        if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
            s_screen.u.canvas.graph.nav_enabled &&
            (now_ms_approx() - s_graph_last_ms) < 260u) {
          /* User is still holding UP/DN — immediately chain next lookahead if needed! */
          graph_maybe_prefetch(&s_screen.u.canvas.graph, false);
        }
      }
      refresh_active_ui();
    }
  } else if (strcmp(topic, "pui.replace") == 0) {
    /* Real-time UI hot-replacement in place! */
    handle_screen_payload(data, dlen, NULL, true);
  } else if (strcmp(topic, "pui.tree") == 0) {
    /* Tree update: hot-replace Home Deck or Root menu `/` in place, or re-fetch if rev-only notice */
    pui_jval_t wv;
    if ((pui_json_get(data, dlen, "widgets", &wv) && wv.type == PUI_J_ARR) ||
        (pui_json_get(data, dlen, "items", &wv) && wv.type == PUI_J_ARR)) {
      handle_screen_payload(data, dlen, "home", false);
    } else if (s_scr_win && strcmp(s_screen.path, "/") == 0) {
      pui_jval_t rv;
      if (pui_json_get(data, dlen, "rows", &rv) || pui_json_get(data, dlen, "s", &rv)) {
        handle_screen_payload(data, dlen, "/", true);
      } else {
        send_pui_open("/", false);
      }
    } else if (!s_scr_win) {
      /* On Home page: re-sync home deck from BTGW */
      send_pui_home();
    }
  } else if (strcmp(topic, "pui.home") == 0) {
    handle_screen_payload(data, dlen, "home", false);
  } else if (strcmp(topic, "pui.modal") == 0) {
    if (pui_parse_modal(data, dlen, &s_modal_tmp)) {
      pui_modal_push(&s_modal_tmp, on_modal_adjust, on_modal_confirm);
    }
  } else if (strcmp(topic, "pui.toast") == 0) {
    pui_toast_t t;
    if (pui_parse_toast(data, dlen, &t)) {
      show_toast(t.text, t.color, t.duration_ms);
    }
  } else if (strcmp(topic, "pui.vibe") == 0) {
    handle_vibe_payload(data, dlen);
  } else if (strcmp(topic, "pui.icons") == 0) {
    handle_icons_payload(data, dlen);
  }
}

static void on_pui_rx(const char *json, size_t len) {
  if (!json || len < 2) return;

  /* 1. Pipe Protocol v2 Event: {"evt":"pui.*","data":{...}} */
  char evt[28];
  if (pui_json_get_str(json, len, "evt", evt, sizeof(evt))) {
    pui_jval_t dv;
    const char *dp = json;
    size_t dl = len;
    if (pui_json_get(json, len, "data", &dv) && dv.type == PUI_J_OBJ) {
      dp = dv.p;
      dl = dv.len;
    }
    handle_event_topic(evt, dp, dl);
    return;
  }

  /* 2. Pipe Protocol v2 RPC Reply: {"id":N,"ok":true,"result":{...}} */
  uint32_t rid = 0;
  if (pui_json_get_uint(json, len, "id", &rid)) {
    bool ok = true;
    pui_json_get_bool(json, len, "ok", &ok);
    rpc_kind_t rkind = RPC_NONE;
    char rpath[36];
    rpath[0] = '\0';
    bool known = rpc_take(rid, &rkind, rpath);

    if (!ok) {
      pui_jval_t ev;
      char err_msg[40];
      err_msg[0] = '\0';
      if (pui_json_get(json, len, "error", &ev) && ev.type == PUI_J_OBJ) {
        pui_json_get_str(ev.p, ev.len, "message", err_msg, sizeof(err_msg));
      }
      show_toast(err_msg[0] ? err_msg : "RPC error", PUI_COLOR_RED, 2000);
      return;
    }

    pui_jval_t res;
    if (!pui_json_get(json, len, "result", &res) || res.type != PUI_J_OBJ) return;

    /* Check if result itself carries a modal, toast, vibe, icons, or screen */
    pui_jval_t tmp;
    if (pui_json_get(res.p, res.len, "modal", &tmp) && tmp.type == PUI_J_OBJ) {
      if (pui_parse_modal(tmp.p, tmp.len, &s_modal_tmp)) pui_modal_push(&s_modal_tmp, on_modal_adjust, on_modal_confirm);
    }
    if (pui_json_get(res.p, res.len, "toast", &tmp)) {
      if (tmp.type == PUI_J_OBJ) {
        pui_toast_t t;
        if (pui_parse_toast(tmp.p, tmp.len, &t)) show_toast(t.text, t.color, t.duration_ms);
      } else if (tmp.type == PUI_J_STR) {
        char tb[48];
        if (pui_json_val_str(&tmp, tb, sizeof(tb))) show_toast(tb, PUI_COLOR_GREEN, 1600);
      }
    }
    if (pui_json_get(res.p, res.len, "vibe", &tmp)) {
      if (tmp.type == PUI_J_OBJ) {
        handle_vibe_payload(tmp.p, tmp.len);
      } else if (tmp.type == PUI_J_STR) {
        char vp[12] = {0};
        if (pui_json_val_str(&tmp, vp, sizeof(vp))) {
          if (strcmp(vp, "double") == 0) vibes_double_pulse();
          else if (strcmp(vp, "long") == 0) vibes_long_pulse();
          else vibes_short_pulse();
        }
      }
    }

    if (rkind == RPC_ACT) {
      if (pui_json_get(res.p, res.len, "patch", &tmp) && tmp.type == PUI_J_OBJ) {
        uint8_t ch = pui_apply_patch(tmp.p, tmp.len, &s_screen, &s_home);
        if (ch & PUI_PATCH_GRAPH) {
          s_graph_inflight = false;
          if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
              s_screen.u.canvas.graph.nav_enabled &&
              (now_ms_approx() - s_graph_last_ms) < 260u) {
            graph_maybe_prefetch(&s_screen.u.canvas.graph, false);
          }
        }
        if (ch) refresh_active_ui();
      } else {
        s_graph_inflight = false;
      }
      return;
    }

    if (rkind == RPC_ICONS || pui_json_get(res.p, res.len, "icons", &tmp)) {
      handle_icons_payload(res.p, res.len);
      return;
    }
    if (rkind == RPC_WIDGETS) {
      if (!s_catalog) s_catalog = calloc(1, sizeof(*s_catalog));
      if (s_catalog && pui_parse_widget_catalog(res.p, res.len, s_catalog)) {
        refresh_active_ui();
      }
      return;
    }
    if (rkind == RPC_HOME) {
      handle_screen_payload(res.p, res.len, "home", false);
      return;
    }
    if (rkind == RPC_OPEN || !known) {
      handle_screen_payload(res.p, res.len, rpath[0] ? rpath : NULL, false);
      return;
    }
    if (rkind == RPC_ACT) {
      /* Action replies may push a modal, patch current screen, or navigate to a new screen */
      if (pui_parse_modal(res.p, res.len, &s_modal_tmp)) {
        pui_modal_push(&s_modal_tmp, on_modal_adjust, on_modal_confirm);
      } else if (pui_json_get(res.p, res.len, "rows", &tmp) ||
                 pui_json_get(res.p, res.len, "els", &tmp) ||
                 pui_json_get(res.p, res.len, "s", &tmp)) {
        handle_screen_payload(res.p, res.len, rpath[0] ? rpath : NULL, false);
      } else if (pui_apply_patch(res.p, res.len, &s_screen, &s_home)) {
        refresh_active_ui();
      }
      return;
    }
    return;
  }

  /* 3. Flat direct PUI message fallback: {"op":"pui.*"} */
  char op[28];
  if (pui_json_get_str(json, len, "op", op, sizeof(op))) {
    handle_event_topic(op, json, len);
  }
}

static void on_link_state(pui_link_state_t st, pui_xport_kind_t kind) {
  (void)kind;
  if (st == PUI_LINK_READY) {
    send_pui_home();
  }
  refresh_active_ui();
}

static void init(void) {
  pui_cache_init();

  /* Pre-populate Home Deck immediately from flash schema cache if available */
  uint32_t h = 0;
  if (pui_cache_schema_get("home", &h, s_cached_tmp, sizeof(s_cached_tmp))) {
    pui_parse_home(s_cached_tmp, strlen(s_cached_tmp), &s_home);
  }

  s_home_win = window_create();
  window_set_background_color(s_home_win, GColorBlack);
  window_set_click_config_provider(s_home_win, home_clicks);
  window_set_window_handlers(s_home_win, (WindowHandlers){
    .load   = home_load,
    .unload = home_unload,
  });
  window_stack_push(s_home_win, true);

  pui_transport_init(on_pui_rx, on_link_state);
}

static void deinit(void) {
  if (s_toast_timer) { app_timer_cancel(s_toast_timer); s_toast_timer = NULL; }
  if (s_icon_timer)  { app_timer_cancel(s_icon_timer);  s_icon_timer = NULL; }
  pui_modal_close();
  pui_transport_deinit();
  if (s_home_win) { window_destroy(s_home_win); s_home_win = NULL; }
}

int main(void) {
  init();
  app_event_loop();
  deinit();
  return 0;
}
