#include <pebble.h>
#include <stdio.h>
#include <string.h>

#include "pui_proto.h"
#include "pui_cache.h"
#include "pui_transport.h"
#include "pui_widgets.h"
#include "pui_graph.h"

#if defined(PBL_TOUCH) && defined(_PBL_API_EXISTS_tap_recognizer_create)
#define PUI_HAS_TOUCH 1
#endif

static uint32_t now_ms_approx(void) {
  time_t sec = 0;
  uint16_t ms = 0;
  time_ms(&sec, &ms);
  return (uint32_t)((uint32_t)(sec & 0xFFFFu) * 1000u + ms);
}

static uint32_t elapsed_ms(uint32_t now, uint32_t start) {
  return (now >= start) ? (now - start) : ((65536000u - start) + now);
}

static __attribute__((noinline)) void copy_str(char *dst, size_t cap, const char *src) {
  if (!dst || cap == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

static __attribute__((noinline)) void cancel_timer(AppTimer **t) {
  if (*t) {
    app_timer_cancel(*t);
    *t = NULL;
  }
}

/* ---- Pending RPC Tracker (maps Pipe Protocol v2 reply `id` -> op + sent_ms) ---- */
typedef enum {
  RPC_NONE = 0,
  RPC_HOME,
  RPC_OPEN,
  RPC_WIDGETS,
  RPC_ICONS,
  RPC_ACT,
} rpc_kind_t;

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
#define MAX_INFLIGHT_RPCS 6
#else
#define MAX_INFLIGHT_RPCS 3
#endif
typedef struct {
  uint32_t   id;
  uint32_t   sent_ms;
  rpc_kind_t kind;
  char       path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
} rpc_tag_t;

typedef enum {
  UTIL_NONE = 0,
  UTIL_DECK_EDIT,
  UTIL_ADD_WIDGET,
  UTIL_BLE_SCAN,
  UTIL_CACHE_STATS,
  UTIL_BOARDS,
} util_kind_t;

#define DIAG_PERIOD_MS   30000u
#define DIAG_DEBOUNCE_MS 5000u
#define DIAG_DEFER_MS    2000u
#define IDLE_TIMEOUT_MS  30000u

/* ---- Core UI + Graph Nav + Telemetry State (grouped for compact Thumb-2 PIE addressing) ---- */
static pui_home_t           s_home;
static pui_screen_t         s_screen;
static pui_widget_catalog_t *s_catalog;
static pui_graph_t          *s_graph_snap;
static char                  s_graph_snap_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
static char                  s_tx_tmp[PUI_TX_MSG_MAX];

static rpc_tag_t   s_rpcs[MAX_INFLIGHT_RPCS];
static pui_nav_t   s_nav;
static pui_toast_t s_toast;

static struct {
  /* Windows & layers */
  Window     *home_win;
  Layer      *home_layer;
  Window     *scr_win;
  MenuLayer  *scr_menu;
  Layer      *scr_canvas;
  Window     *util_win;
  MenuLayer  *util_ml;
  ClickConfigProvider menu_orig_ccp;

  /* Timers */
  AppTimer   *toast_timer;
  AppTimer   *icon_timer;
  AppTimer   *g_sync_timer;
  AppTimer   *g_load_timer;
  AppTimer   *open_timer;
  AppTimer   *menu_open_timer;
  AppTimer   *home_retry_timer;
  AppTimer   *d_timer;
  AppTimer   *idle_timer;

  /* Graph nav + saved viewport */
  uint32_t    g_inflight_ms;
  uint32_t    g_rpc_id;
  uint32_t    g_last_ms;
  uint32_t    saved_buf_end_age;
  uint32_t    saved_total_hist;
  uint16_t    saved_pan_offset;
  uint16_t    saved_stride;

  /* Watch-to-BTGW latency & error telemetry */
  uint32_t    d_rtt_sum;
  uint32_t    d_last_sent_ms;
  uint32_t    d_last_rpc_id;
  uint16_t    d_rtt_cnt;
  uint16_t    d_rtt_max;
  uint16_t    d_draw_max;
  uint16_t    d_err_parse;
  uint16_t    d_err_to;
  uint16_t    d_sent_ep;
  uint16_t    d_sent_et;
  uint16_t    d_sent_erx;
  uint16_t    d_sent_eto;

  /* Compact flags & small indices */
  uint8_t     home_sel;
  uint8_t     home_state;      /* 0=loading, 1=loaded ok, 2=offline/error */
  uint8_t     scr_mode;
  uint8_t     util_kind;
  uint8_t     g_hold_streak;
  int8_t      g_dir;
  uint8_t     saved_nav_mode;
  uint8_t     saved_view_count;
  bool        toast_active;
  bool        g_inflight;
  bool        g_pending_refetch;
  bool        saved_backfill;
  bool        d_have_sent;
  bool        d_urgent;
  bool        d_local_err_new;
  bool        is_idle;
#if PUI_MULTI_BLE_BOARDS
  int8_t      ble_pend_board;
  bool        ble_pend_bmenu;
  bool        ble_in_bmenu;
  char        ble_pend_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
#endif

  char        scr_last_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char        saved_gpath[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char        menu_open_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
  char        d_last_err[14];
} s_st;

static void rpc_track(uint32_t id, rpc_kind_t kind, const char *path) {
  int slot = 0;
  for (int i = 0; i < MAX_INFLIGHT_RPCS; i++) {
    if (s_rpcs[i].id == 0) { slot = i; break; }
  }
  s_rpcs[slot].id = id;
  s_rpcs[slot].sent_ms = now_ms_approx();
  s_rpcs[slot].kind = kind;
  copy_str(s_rpcs[slot].path, sizeof(s_rpcs[slot].path), path);
}

static __attribute__((noinline)) bool tx_send_tracked(int n, uint32_t id, rpc_kind_t kind, const char *path) {
  if (n <= 0 || n >= (int)sizeof(s_tx_tmp)) return false;
  if (kind != RPC_NONE) rpc_track(id, kind, path);
  return pui_transport_send(s_tx_tmp, (size_t)n);
}

static bool rpc_take(uint32_t id, rpc_kind_t *out_kind, char out_path[PUI_W_PATH_CAP + 4],
                     uint32_t *out_sent_ms) {
  for (int i = 0; i < MAX_INFLIGHT_RPCS; i++) {
    if (s_rpcs[i].id == id) {
      if (out_kind) *out_kind = s_rpcs[i].kind;
      if (out_path) memcpy(out_path, s_rpcs[i].path, sizeof(s_rpcs[i].path));
      if (out_sent_ms) *out_sent_ms = s_rpcs[i].sent_ms;
      s_rpcs[i].id = 0;
      s_rpcs[i].kind = RPC_NONE;
      return true;
    }
  }
  return false;
}

/* Forward declarations */
static void send_pui_home(void);
static void send_pui_open(const char *path, bool push_nav);
#if PUI_MULTI_BLE_BOARDS
static void send_pui_open_raw(const char *wire_path, const char *nav_path, bool push_nav);
static bool ble_multi_active(void);
static void ble_cache_root_from_menu(const pui_menu_t *m);
static void ble_cache_root_from_home(const pui_home_t *h);
static void ble_build_unified_root(const pui_menu_t *live_root_opt);
#endif
static uint32_t send_pui_act(const char *path, const char *id, const char *act,
                             bool has_val, int32_t val, bool has_ok, bool ok);
static void send_pui_widgets(void);
static void schedule_icon_fetch(void);
static void show_screen_window(void);
static void refresh_active_ui(void);
static void push_util_menu(util_kind_t kind);
static void restore_saved_graph_view(bool apply_backfill);
static void graph_fire_prefetch(uint32_t req_end_age, uint16_t req_stride, uint8_t dir_code, bool hold);
static void graph_arm_load_timeout(void);

/* ---- Telemetry Helpers ---- */
static void diag_record_draw(uint32_t t0) {
  uint32_t dt = elapsed_ms(now_ms_approx(), t0);
  if (dt <= 5000u && dt > s_st.d_draw_max) s_st.d_draw_max = (uint16_t)dt;
}

static void diag_timer_cb(void *ctx) {
  (void)ctx;
  s_st.d_timer = NULL;
  if (pui_transport_state() != PUI_LINK_READY) return;

  /* Defer 2s so telemetry never competes with active panning/zooming or SD reads */
  if (s_st.g_inflight || s_st.g_hold_streak > 0u || s_st.g_sync_timer != NULL) {
    s_st.d_timer = app_timer_register(DIAG_DEFER_MS, diag_timer_cb, NULL);
    return;
  }

  uint16_t et = 0, erx = 0;
  char tr_err[20];
  tr_err[0] = '\0';
  const char *tr_mode = "am";
  pui_transport_get_diag(&et, &erx, tr_err, sizeof(tr_err), &tr_mode);

  uint32_t ep32 = (uint32_t)s_st.d_err_parse + erx;
  uint16_t ep = (uint16_t)(ep32 > 0xFFFFu ? 0xFFFFu : ep32);
  uint16_t eto = s_st.d_err_to;
  bool err_inc = (ep != s_st.d_sent_ep) || (et != s_st.d_sent_et) || (eto != s_st.d_sent_eto);

  if (s_st.d_rtt_cnt > 0u || err_inc || s_st.d_urgent) {
    uint16_t ra = s_st.d_rtt_cnt ? (uint16_t)(s_st.d_rtt_sum / s_st.d_rtt_cnt) : 0u;
    const char *err_str = (s_st.d_local_err_new && s_st.d_last_err[0]) ? s_st.d_last_err
                        : (((et != s_st.d_sent_et || erx != s_st.d_sent_erx) && tr_err[0]) ? tr_err
                        : (s_st.d_last_err[0] ? s_st.d_last_err : tr_err));

    uint32_t id = pui_transport_next_id();
    int n = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.act\",\"params\":{\"path\":\"/sys\",\"id\":99,"
                     "\"ra\":%u,\"rx\":%u,\"rn\":%u,\"dm\":%u,\"hf\":%lu,"
                     "\"ep\":%u,\"et\":%u,\"eto\":%u,\"tr\":\"%s\",\"err\":\"%.13s\"}}",
                     (unsigned long)id,
                     (unsigned)ra, (unsigned)s_st.d_rtt_max, (unsigned)s_st.d_rtt_cnt,
                     (unsigned)s_st.d_draw_max, (unsigned long)heap_bytes_free(),
                     (unsigned)ep, (unsigned)et, (unsigned)eto,
                     tr_mode, err_str);
    if (tx_send_tracked(n, 0, RPC_NONE, NULL)) {
      s_st.d_last_rpc_id = id;
      s_st.d_last_sent_ms = now_ms_approx();
      s_st.d_have_sent = true;
      s_st.d_urgent = false;
      s_st.d_local_err_new = false;
      s_st.d_rtt_sum = 0;
      s_st.d_rtt_cnt = 0;
      s_st.d_rtt_max = 0;
      s_st.d_draw_max = 0;
      s_st.d_sent_ep = ep;
      s_st.d_sent_et = et;
      s_st.d_sent_erx = erx;
      s_st.d_sent_eto = eto;
    } else if (n > 0 && n < (int)sizeof(s_tx_tmp)) {
      s_st.d_timer = app_timer_register(DIAG_DEBOUNCE_MS, diag_timer_cb, NULL);
      return;
    }
  }

  s_st.d_timer = app_timer_register(DIAG_PERIOD_MS, diag_timer_cb, NULL);
}

static void diag_record_err(uint16_t *ctr, const char *tag) {
  if (ctr && *ctr < 0xFFFFu) (*ctr)++;
  if (tag && tag[0]) {
    copy_str(s_st.d_last_err, sizeof(s_st.d_last_err), tag);
    s_st.d_local_err_new = true;
  }
  s_st.d_urgent = true;
  if (pui_transport_state() != PUI_LINK_READY) return;
  uint32_t delay = 500u;
  if (s_st.d_have_sent) {
    uint32_t since = elapsed_ms(now_ms_approx(), s_st.d_last_sent_ms);
    if (since < DIAG_DEBOUNCE_MS) delay = DIAG_DEBOUNCE_MS - since;
  }
  cancel_timer(&s_st.d_timer);
  s_st.d_timer = app_timer_register(delay, diag_timer_cb, NULL);
}

/* ---- Helpers ---- */
static void style_menu(MenuLayer *ml) {
  menu_layer_set_normal_colors(ml, GColorBlack, GColorWhite);
#if defined(PBL_COLOR)
  menu_layer_set_highlight_colors(ml, GColorCobaltBlue, GColorWhite);
#else
  menu_layer_set_highlight_colors(ml, GColorWhite, GColorBlack);
#endif
}

static uint8_t link_status_color(pui_link_state_t st) {
  static const uint8_t k_col[8] = {
    PUI_COLOR_DARK_GRAY, PUI_COLOR_COBALT, PUI_COLOR_COBALT, PUI_COLOR_COBALT,
    PUI_COLOR_COBALT, PUI_COLOR_GREEN, PUI_COLOR_ORANGE, PUI_COLOR_RED
  };
  return k_col[(unsigned)st < 8u ? (unsigned)st : 0u];
}

static void toast_expire_cb(void *ctx) {
  (void)ctx;
  s_st.toast_timer = NULL;
  s_st.toast_active = false;
  refresh_active_ui();
}

static __attribute__((noinline)) void show_toast(const char *text, uint8_t color, uint16_t ms) {
  if (!text || !text[0]) return;
  copy_str(s_toast.text, sizeof(s_toast.text), text);
  s_toast.color = color ? color : PUI_COLOR_COBALT;
  s_toast.duration_ms = ms ? ms : 1800;
  s_st.toast_active = true;
  cancel_timer(&s_st.toast_timer);
  s_st.toast_timer = app_timer_register(s_toast.duration_ms, toast_expire_cb, NULL);
  refresh_active_ui();
}

static void idle_timer_cb(void *ctx) {
  (void)ctx;
  s_st.idle_timer = NULL;
  s_st.is_idle = true;
  pui_transport_send_ctl("idle");
}

static __attribute__((noinline)) void note_user_activity(void) {
  if (s_st.is_idle) {
    s_st.is_idle = false;
    pui_transport_send_ctl("wake");
  }
  cancel_timer(&s_st.idle_timer);
  s_st.idle_timer = app_timer_register(IDLE_TIMEOUT_MS, idle_timer_cb, NULL);
}

static __attribute__((noinline)) bool require_ready(void) {
  if (pui_transport_state() == PUI_LINK_READY) return true;
  show_toast("Offline - reconnecting", PUI_COLOR_ORANGE, 1600);
  if (pui_transport_kind() == PUI_XPORT_APPMESSAGE) {
    pui_transport_send_ctl("retry");
  }
  pui_transport_reconnect();
  return false;
}

static __attribute__((noinline)) pui_graph_t *active_graph(bool require_nav) {
  if (s_screen.kind != PUI_KIND_CANVAS || !s_screen.u.canvas.has_graph) return NULL;
  pui_graph_t *g = &s_screen.u.canvas.graph;
  return (!require_nav || g->nav_enabled) ? g : NULL;
}

static void icon_fetch_cb(void *ctx) {
  (void)ctx;
  s_st.icon_timer = NULL;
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
  tx_send_tracked(off, id, RPC_ICONS, NULL);
}

static void schedule_icon_fetch(void) {
  if (!s_st.icon_timer) {
    s_st.icon_timer = app_timer_register(40, icon_fetch_cb, NULL);
  }
}

/* ---- PUI v1 Outbound RPC Builders ---- */
static void home_retry_cb(void *ctx) {
  (void)ctx;
  s_st.home_retry_timer = NULL;
  if (!s_st.is_idle && s_home.count == 0 && !s_st.scr_win &&
      pui_transport_state() == PUI_LINK_READY) {
    if (s_st.home_state == 0u) {
      /* Previous pui.home got no reply within timeout -> show offline & retry */
      s_st.home_state = 2u;
      if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
    }
    if (pui_transport_kind() == PUI_XPORT_APPMESSAGE) pui_transport_send_ctl("resume");
    send_pui_home();
  }
}

static __attribute__((noinline)) void home_empty_retry(void) {
  if (pui_transport_state() == PUI_LINK_READY) {
    if (pui_transport_kind() == PUI_XPORT_APPMESSAGE) pui_transport_send_ctl("retry");
    send_pui_home();
  } else {
    pui_transport_reconnect();
  }
}

static void send_pui_home(void) {
  cancel_timer(&s_st.home_retry_timer);
  if (s_home.count == 0) {
    if (s_st.home_state != 2u) s_st.home_state = 0u;
    if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
    if (!s_st.is_idle) {
      s_st.home_retry_timer = app_timer_register(6000, home_retry_cb, NULL);
    }
  }
  GRect b = s_st.home_win ? layer_get_bounds(window_get_root_layer(s_st.home_win))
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
  tx_send_tracked(off, id, RPC_HOME, "home");
}

static void open_timeout_cb(void *ctx) {
  (void)ctx;
  s_st.open_timer = NULL;
  if (!s_st.scr_win || !s_nav.want_path[0]) return;
  diag_record_err(&s_st.d_err_to, "open_to");
  if (pui_transport_state() != PUI_LINK_READY) {
    show_toast("Link offline", PUI_COLOR_RED, 1800);
    pui_transport_reconnect();
  } else {
    show_toast("Open timed out", PUI_COLOR_ORANGE, 1800);
  }
  refresh_active_ui();
}

#if PUI_MULTI_BLE_BOARDS
static __attribute__((noinline)) void send_pui_open_raw(const char *wire_path, const char *nav_path, bool push_nav) {
#else
static __attribute__((noinline)) void send_pui_open(const char *path, bool push_nav) {
  const char *wire_path = path;
  const char *nav_path = path;
#endif
  if (!wire_path || !wire_path[0]) wire_path = "/";
  if (!nav_path || !nav_path[0]) nav_path = wire_path;
  if (!require_ready()) return;

  if (push_nav) {
    pui_nav_push(&s_nav, nav_path);
  } else {
    copy_str(s_nav.want_path, sizeof(s_nav.want_path), nav_path);
  }

  /* Instant cache hit preview if layout is cached (skip raw "/" in BLE multi-board mode) */
  uint32_t have = 0;
#if PUI_MULTI_BLE_BOARDS
  if (!(ble_multi_active() && strcmp(wire_path, "/") == 0))
#endif
  {
    char *cbuf = malloc(PUI_SCHEMA_MAX_BYTES + 1);
    if (cbuf) {
      if (pui_cache_schema_get(nav_path, &have, cbuf, PUI_SCHEMA_MAX_BYTES + 1)) {
        if (pui_parse_screen(cbuf, strlen(cbuf), &s_screen)) {
          copy_str(s_screen.path, sizeof(s_screen.path), nav_path);
          restore_saved_graph_view(false);
          show_screen_window();
        }
      }
      free(cbuf);
    }
  }

  uint32_t id = pui_transport_next_id();
  s_nav.open_rpc_id = id;
  cancel_timer(&s_st.open_timer);
  s_st.open_timer = app_timer_register(4000, open_timeout_cb, NULL);
  int n = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                   "{\"id\":%lu,\"op\":\"pui.open\",\"params\":{\"path\":\"%s\",\"have\":%lu}}",
                   (unsigned long)id, wire_path, (unsigned long)have);
  tx_send_tracked(n, id, RPC_OPEN, nav_path);
}

#if PUI_MULTI_BLE_BOARDS
static bool ble_multi_active(void) {
  return pui_transport_kind() == PUI_XPORT_BLE && pui_cache_boards_get()->count >= 2u;
}

static void ble_cache_root_from_menu(const pui_menu_t *m) {
  int8_t bi = pui_transport_ble_active_board();
  if (!m || bi < 0) return;
  pui_board_root_t br;
  memset(&br, 0, sizeof(br));
  /* Prioritize non-/sys devices first, then /sys if space remains */
  for (int pass = 0; pass < 2 && br.count < PUI_BOARD_MAX_DEVS; pass++) {
    for (uint8_t i = 0; i < m->row_count && br.count < PUI_BOARD_MAX_DEVS; i++) {
      const pui_menu_row_t *r = &m->rows[i];
      if (!r->target[0]) continue;
      bool is_sys = (strcmp(r->target, "/sys") == 0);
      if ((pass == 0 && is_sys) || (pass == 1 && !is_sys)) continue;
      pui_board_dev_t *d = &br.devs[br.count++];
      copy_str(d->title, sizeof(d->title), r->title[0] ? r->title : r->target);
      copy_str(d->path, sizeof(d->path), r->target);
      d->icon_id = r->icon_id;
      d->icon_color = r->icon_color;
    }
  }
  pui_cache_board_root_put((uint8_t)bi, &br);
}

static void ble_cache_root_from_home(const pui_home_t *h) {
  int8_t bi = pui_transport_ble_active_board();
  if (!h || h->count == 0 || bi < 0) return;
  pui_board_root_t existing;
  if (pui_cache_board_root_get((uint8_t)bi, &existing) && existing.count > 0) return;
  pui_board_root_t br;
  memset(&br, 0, sizeof(br));
  for (uint8_t i = 0; i < h->count && br.count < PUI_BOARD_MAX_DEVS; i++) {
    const pui_widget_t *w = &h->widgets[i];
    if (!w->path[0]) continue;
    pui_board_dev_t *d = &br.devs[br.count++];
    copy_str(d->title, sizeof(d->title), w->title[0] ? w->title : w->path);
    copy_str(d->path, sizeof(d->path), w->path);
    d->icon_id = w->icon_id;
    d->icon_color = w->color;
  }
  if (br.count > 0) pui_cache_board_root_put((uint8_t)bi, &br);
}

static void ble_build_unified_root(const pui_menu_t *live_root_opt) {
  if (live_root_opt) ble_cache_root_from_menu(live_root_opt);
  const pui_board_list_t *bl = pui_cache_boards_get();
  int8_t active = pui_transport_ble_active_board();
  bool ready = (pui_transport_state() == PUI_LINK_READY);

  uint16_t total = 0;
  pui_board_root_t br;
  for (uint8_t bi = 0; bi < bl->count; bi++) {
    if (pui_cache_board_root_get(bi, &br) && br.count > 0) total += br.count;
    else total += 1u;
  }

  memset(&s_screen, 0, sizeof(s_screen));
  s_screen.kind = PUI_KIND_MENU;
  copy_str(s_screen.path, sizeof(s_screen.path), "/");
  copy_str(s_screen.u.menu.title, sizeof(s_screen.u.menu.title), "All Boards");

  bool flat = (total <= PUI_MAX_MENU_ROWS);
  uint8_t rn = 0;
  for (uint8_t bi = 0; bi < bl->count && rn < PUI_MAX_MENU_ROWS; bi++) {
    const pui_saved_board_t *b = &bl->items[bi];
    bool is_live = (bi == active && ready);
    bool has_r = pui_cache_board_root_get(bi, &br) && br.count > 0;
    if (flat && has_r) {
      for (uint8_t di = 0; di < br.count && rn < PUI_MAX_MENU_ROWS; di++) {
        pui_menu_row_t *row = &s_screen.u.menu.rows[rn++];
        copy_str(row->title, sizeof(row->title), br.devs[di].title);
        if (is_live) copy_str(row->sub, sizeof(row->sub), b->name);
        else snprintf(row->sub, sizeof(row->sub), "Switch -> %s", b->tag);
        copy_str(row->badge, sizeof(row->badge), b->tag);
        row->badge_color = is_live ? PUI_COLOR_GREEN : PUI_COLOR_COBALT;
        row->icon_id = br.devs[di].icon_id ? br.devs[di].icon_id : 21;
        row->icon_color = br.devs[di].icon_color ? br.devs[di].icon_color : PUI_COLOR_CYAN;
        snprintf(row->target, sizeof(row->target), "/%u%s", (unsigned)bi, br.devs[di].path);
      }
    } else {
      pui_menu_row_t *row = &s_screen.u.menu.rows[rn++];
      copy_str(row->title, sizeof(row->title), b->name);
      if (has_r) {
        snprintf(row->sub, sizeof(row->sub), is_live ? "Live %u devs" : "%u devs · Tap", (unsigned)br.count);
      } else {
        copy_str(row->sub, sizeof(row->sub), is_live ? "Connected" : "Tap to connect");
      }
      copy_str(row->badge, sizeof(row->badge), b->tag);
      row->badge_color = is_live ? PUI_COLOR_GREEN : PUI_COLOR_DARK_GRAY;
      row->icon_id = 8;
      row->icon_color = is_live ? PUI_COLOR_GREEN : PUI_COLOR_CYAN;
      snprintf(row->target, sizeof(row->target), "/%u", (unsigned)bi);
    }
  }
  s_screen.u.menu.row_count = rn;
  show_screen_window();
  refresh_active_ui();
}
static __attribute__((noinline)) void send_pui_open(const char *path, bool push_nav) {
  if (!path || !path[0]) path = "/";
  if (ble_multi_active()) {
    if (strcmp(path, "/") == 0) {
      s_st.ble_pend_board = -1;
      s_st.ble_in_bmenu = false;
      if (push_nav) pui_nav_push(&s_nav, "/");
      else copy_str(s_nav.want_path, sizeof(s_nav.want_path), "/");
      ble_build_unified_root(NULL);
      if (pui_transport_state() == PUI_LINK_READY) {
        send_pui_open_raw("/", "/", false);
      }
      return;
    }
    int8_t bidx = -1;
    char local_path[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
    if (pui_ble_parse_vpath(path, &bidx, local_path, sizeof(local_path))) {
      const pui_board_list_t *bl = pui_cache_boards_get();
      if (bidx < 0 || bidx >= (int8_t)bl->count) {
        show_toast("Board not found", PUI_COLOR_RED, 1600);
        return;
      }
      bool is_bmenu = (strcmp(local_path, "/") == 0);
      const char *nav_p = is_bmenu ? path : local_path;
      if (bidx == pui_transport_ble_active_board() && pui_transport_state() == PUI_LINK_READY) {
        s_st.ble_pend_board = -1;
        s_st.ble_in_bmenu = is_bmenu;
        send_pui_open_raw(local_path, nav_p, push_nav);
        return;
      }
      s_st.ble_pend_board = bidx;
      s_st.ble_pend_bmenu = is_bmenu;
      copy_str(s_st.ble_pend_path, sizeof(s_st.ble_pend_path), local_path);
      if (push_nav) pui_nav_push(&s_nav, nav_p);
      else copy_str(s_nav.want_path, sizeof(s_nav.want_path), nav_p);
      char msg[28];
      snprintf(msg, sizeof(msg), "Switch -> %s...", bl->items[bidx].tag);
      show_toast(msg, PUI_COLOR_COBALT, 2500);
      pui_transport_ble_connect_board((uint8_t)bidx);
      return;
    }
    s_st.ble_in_bmenu = false;
  }
  send_pui_open_raw(path, path, push_nav);
}
#endif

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
    off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "%s[\"%.*s\",\"%s\"]",
                    first ? "" : ",", (int)(sl - pins->ids[i]), pins->ids[i], sl + 1);
    first = false;
  }
  off += snprintf(s_tx_tmp + off, sizeof(s_tx_tmp) - (size_t)off, "]}}");
  if (!first) tx_send_tracked(off, 0, RPC_NONE, NULL);
}

static __attribute__((noinline)) uint32_t send_pui_act(const char *path, const char *id_str, const char *act,
                                                       bool has_val, int32_t val, bool has_ok, bool ok) {
  uint32_t id = pui_transport_next_id();
  int off = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                     "{\"id\":%lu,\"op\":\"pui.act\",\"params\":{\"path\":\"%s\"",
                     (unsigned long)id, path ? path : "");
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
  return tx_send_tracked(off, id, RPC_ACT, path) ? id : 0u;
}

static void send_pui_widgets(void) {
  uint32_t id = pui_transport_next_id();
  int n = snprintf(s_tx_tmp, sizeof(s_tx_tmp),
                   "{\"id\":%lu,\"op\":\"pui.widgets\",\"params\":{}}",
                   (unsigned long)id);
  tx_send_tracked(n, id, RPC_WIDGETS, NULL);
}

/* ---- Modal Result Callbacks ---- */
static void on_modal_adjust(const char *path, const char *id, int32_t value) {
  const pui_modal_t *m = pui_modal_current();
  if (m && m->kind == PUI_MODAL_GRAPH_ADJUST && s_graph_snap) {
    pui_graph_commit_scale(s_graph_snap, m->ch, m->sep_y, m->bound, value);
  }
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
  if (s_screen.kind != PUI_KIND_MENU || !s_screen.u.menu.title[0]) return;
  pui_link_state_t ls = pui_transport_state();
  if (ls != PUI_LINK_READY) {
    GRect b = layer_get_bounds(cell);
#if defined(PBL_COLOR)
    bool err = (ls == PUI_LINK_ERROR || ls == PUI_LINK_IDLE);
    GColor bg = err ? GColorRed : GColorChromeYellow;
    GColor fg = err ? GColorWhite : GColorBlack;
#else
    GColor bg = GColorWhite;
    GColor fg = GColorBlack;
#endif
    pui_fill_rect(ctx, b, 0, GCornerNone, bg);
    char hdr[36];
    snprintf(hdr, sizeof(hdr), "%s · %s", s_screen.u.menu.title, pui_transport_state_str());
    pui_draw_txt(ctx, hdr, 1, GRect(4, -1, b.size.w - 8, b.size.h + 2),
                 PBL_IF_ROUND_ELSE(GTextAlignmentCenter, GTextAlignmentLeft), fg);
    return;
  }
  menu_cell_basic_header_draw(ctx, cell, s_screen.u.menu.title);
}

static void scr_menu_draw_row(GContext *ctx, const Layer *cell, MenuIndex *idx, void *data) {
  (void)data;
  if (s_screen.kind != PUI_KIND_MENU || idx->row >= s_screen.u.menu.row_count) return;
  pui_draw_menu_row(ctx, cell, &s_screen.u.menu.rows[idx->row]);
  schedule_icon_fetch();
}

static void menu_open_timer_cb(void *ctx) {
  (void)ctx;
  s_st.menu_open_timer = NULL;
  if (s_st.menu_open_path[0]) {
    char p[PUI_W_PATH_CAP + 4];
    copy_str(p, sizeof(p), s_st.menu_open_path);
    s_st.menu_open_path[0] = '\0';
    send_pui_open(p, true);
  }
}

static void scr_menu_activate(MenuIndex *idx, bool is_long) {
  note_user_activity();
  if (s_screen.kind != PUI_KIND_MENU || idx->row >= s_screen.u.menu.row_count) return;
  const pui_menu_row_t *r = &s_screen.u.menu.rows[idx->row];
  if (r->flags & PUI_ROW_FLAG_DISABLED) return;
  const char *tgt = is_long ? r->ltarget : r->target;
  if (is_long && !tgt[0]) return;
  bool allow_offline_switch = false;
#if PUI_MULTI_BLE_BOARDS
  if (!is_long && ble_multi_active() && tgt[0] == '/' && tgt[1] >= '0' && tgt[1] <= '9') {
    allow_offline_switch = true;
  }
#endif
  if (!allow_offline_switch && !require_ready()) return;
  if (is_long) vibes_short_pulse();
  bool do_act = is_long
      ? ((r->flags & PUI_ROW_FLAG_LACT) != 0)
      : ((r->flags & (PUI_ROW_FLAG_ACT | PUI_ROW_FLAG_TOGGLE)) != 0 || (!tgt[0] && r->id[0]));
  if (do_act) {
    send_pui_act(s_screen.path, r->id, tgt[0] ? tgt : "tap", false, 0, false, false);
  } else if (tgt[0]) {
    copy_str(s_st.menu_open_path, sizeof(s_st.menu_open_path), tgt);
    cancel_timer(&s_st.menu_open_timer);
    s_st.menu_open_timer = app_timer_register(1, menu_open_timer_cb, NULL);
  }
}

static void scr_menu_select(MenuLayer *ml, MenuIndex *idx, void *data) {
  (void)ml; (void)data;
  scr_menu_activate(idx, false);
}

static void scr_menu_long_select(MenuLayer *ml, MenuIndex *idx, void *data) {
  (void)ml; (void)data;
  scr_menu_activate(idx, true);
}

static void scr_canvas_draw(Layer *layer, GContext *ctx) {
  uint32_t t0 = now_ms_approx();
  GRect b = layer_get_bounds(layer);
  if (s_screen.kind == PUI_KIND_CANVAS) {
    pui_draw_canvas(ctx, b, &s_screen.u.canvas,
                    s_screen.path, pui_transport_state_str(),
                    link_status_color(pui_transport_state()));
  } else {
    pui_fill_rect(ctx, b, 0, GCornerNone, GColorBlack);
  }
  if (s_st.toast_active) pui_draw_toast(ctx, b, &s_toast);
  schedule_icon_fetch();
  diag_record_draw(t0);
}

static void dispatch_canvas_binding(const char *binding, const char *btn_name) {
  if (!binding || !binding[0]) {
    send_pui_act(s_screen.path, btn_name, "btn", false, 0, false, false);
  } else if (binding[0] == '/') {
    send_pui_open(binding, true);
  } else {
    send_pui_act(s_screen.path, btn_name, binding, false, 0, false, false);
  }
}

static const uint16_t k_strides[7] = { 1u, 2u, 4u, 10u, 30u, 60u, 300u };

static uint8_t stride_to_idx(uint16_t stride) {
  for (uint8_t i = 0; i < 7u; i++) {
    if (stride <= k_strides[i]) return i;
  }
  return 6u;
}

static void free_graph_snap(void) {
  if (s_graph_snap) {
    free(s_graph_snap);
    s_graph_snap = NULL;
  }
  s_graph_snap_path[0] = '\0';
  pui_modal_set_graph_source(NULL);
}

static void reset_saved_graph_viewport(void) {
  s_st.saved_gpath[0] = '\0';
  s_st.saved_buf_end_age = 0u;
  s_st.saved_stride = 1u;
  s_st.saved_pan_offset = 0u;
  s_st.saved_total_hist = 0u;
  s_st.saved_backfill = false;
}

static void reset_saved_graph_view(void) {
  reset_saved_graph_viewport();
  free_graph_snap();
}

static void restore_saved_graph_view(bool apply_backfill) {
  pui_graph_t *g = active_graph(true);
  if (g && s_st.saved_gpath[0] && strcmp(s_st.saved_gpath, s_screen.path) == 0) {
    if (apply_backfill && g->total_hist > 0u &&
        (s_st.saved_buf_end_age >= g->total_hist ||
         (s_st.saved_total_hist > 0u && g->total_hist < s_st.saved_total_hist))) {
      reset_saved_graph_view();
      return;
    }
    g->nav_mode = s_st.saved_nav_mode;
    if (s_st.saved_view_count >= 8u) g->view_count = s_st.saved_view_count;
    g->pan_offset = s_st.saved_pan_offset;
    g->buf_end_age = s_st.saved_buf_end_age;
    g->live_accum = 0u;
    if (s_st.saved_stride >= 1u) g->stride = s_st.saved_stride;
    if (apply_backfill) {
      bool need_backfill = s_st.saved_backfill && (s_st.saved_buf_end_age > 0u || s_st.saved_stride > 1u);
      uint32_t target_age = s_st.saved_buf_end_age;
      uint16_t target_str = s_st.saved_stride ? s_st.saved_stride : 1u;
      reset_saved_graph_view();
      if (need_backfill) {
        g->loading = true;
        graph_arm_load_timeout();
        graph_fire_prefetch(target_age, target_str, 0u, false);
      }
    }
  }
}

static uint8_t graph_max_series_pts(const pui_graph_t *g) {
  uint8_t mask = g->series_mask ? g->series_mask : 0x1Fu;
  uint8_t m = 0, any = 0;
  for (uint8_t i = 0; i < g->series_count && i < PUI_GRAPH_MAX_SERIES; i++) {
    uint8_t c = g->series[i].count;
    if (c > any) any = c;
    if ((mask & (1u << i)) && c > m) m = c;
  }
  return m ? m : any;
}

static void graph_load_timeout_cb(void *ctx) {
  (void)ctx;
  s_st.g_load_timer = NULL;
  s_st.g_inflight = false;
  s_st.g_pending_refetch = false;
  diag_record_err(&s_st.d_err_to, "sd_timeout");
  pui_graph_t *g = active_graph(false);
  if (g) {
    g->loading = false;
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
  }
}

static void graph_arm_load_timeout(void) {
  cancel_timer(&s_st.g_load_timer);
  s_st.g_load_timer = app_timer_register(2000, graph_load_timeout_cb, NULL);
}

static void graph_fire_prefetch(uint32_t req_end_age, uint16_t req_stride, uint8_t dir_code, bool hold) {
  uint32_t now = now_ms_approx();
  if (s_st.g_inflight) {
    if (elapsed_ms(now, s_st.g_inflight_ms) < 1800u) {
      s_st.g_pending_refetch = true;
      return;
    }
    diag_record_err(&s_st.d_err_to, "sd_timeout");
  }
  if (req_end_age > 0x1FFFFu) req_end_age = 0x1FFFFu;
  uint8_t scode = stride_to_idx(req_stride);
  int32_t packed = (int32_t)((req_end_age & 0x1FFFFu)
                 | ((uint32_t)(scode & 7u) << 17)
                 | ((uint32_t)(dir_code & 3u) << 20)
                 | ((uint32_t)(hold ? 1u : 0u) << 22)
                 | (1u << 23));
  s_st.g_inflight = true;
  s_st.g_pending_refetch = false;
  s_st.g_inflight_ms = now;
  s_st.g_rpc_id = send_pui_act(s_screen.path, "91", "view", true, packed, false, false);
}

static void graph_jump_to_live(pui_graph_t *g) {
  if (!g || !g->nav_enabled) return;
  cancel_timer(&s_st.g_sync_timer);
  cancel_timer(&s_st.g_load_timer);
  g->pan_offset = 0u;
  g->buf_end_age = 0u;
  g->stride = 1u;
  g->live_accum = 0u;
  g->nav_mode = 0u;
  g->loading = false;
  s_st.g_hold_streak = 0u;
  s_st.g_dir = 0;
  s_st.g_inflight = false;
  s_st.g_pending_refetch = false;
  graph_fire_prefetch(0u, 1u, 2u, false);
  vibes_short_pulse();
  if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
}

static void graph_maybe_prefetch(pui_graph_t *g, bool force_settle) {
  if (!g || !g->nav_enabled) return;
  uint8_t total = graph_max_series_pts(g);
  if (total == 0) return;
  uint16_t stride = g->stride ? g->stride : 1u;
  uint8_t sidx = stride_to_idx(stride);
  uint8_t vis = (g->view_count > 0 && g->view_count < total) ? g->view_count : total;
  uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
  uint16_t left_runway = (max_pan > g->pan_offset) ? (uint16_t)(max_pan - g->pan_offset) : 0;
  uint32_t cur_abs_age = g->buf_end_age + (uint32_t)g->pan_offset * stride;
  uint32_t buf_left_age = g->buf_end_age + (uint32_t)total * stride;
  bool holding = (s_st.g_hold_streak >= 2u);
  uint16_t trig = holding ? (uint16_t)(vis * 2u) : (uint16_t)(vis / 2u + 8u);

  if (g->nav_mode == 1) {
    if (s_st.g_dir < 0 && g->total_hist > buf_left_age && (left_runway <= trig || force_settle)) {
      uint32_t cushion = (uint32_t)(vis / 2u + 4u) * stride;
      graph_fire_prefetch(cur_abs_age > cushion ? cur_abs_age - cushion : 0u, stride, 1u, holding);
    } else if (s_st.g_dir > 0 && g->buf_end_age > 0u && (g->pan_offset <= trig || force_settle)) {
      uint32_t lead = (uint32_t)(holding ? 48u : 24u) * stride;
      graph_fire_prefetch(cur_abs_age > lead ? cur_abs_age - lead : 0u, stride, 2u, holding);
    }
  } else {
    if (s_st.g_dir > 0 && sidx < 6u && g->total_hist > (uint32_t)total * stride &&
        vis >= (uint8_t)((total * 3u) / 4u)) {
      uint16_t next_s = k_strides[sidx + 1u];
      uint32_t cushion = 12u * (uint32_t)next_s;
      graph_fire_prefetch(cur_abs_age > cushion ? cur_abs_age - cushion : 0u, next_s, 0u, holding);
    } else if (s_st.g_dir < 0 && sidx > 0u) {
      uint16_t next_s = k_strides[sidx - 1u];
      uint32_t vis_raw = (uint32_t)vis * stride;
      uint32_t finer_cap = (uint32_t)total * next_s;
      if (vis <= 10u || (vis <= 24u && vis_raw <= finer_cap) ||
          (force_settle && vis_raw <= finer_cap)) {
        uint32_t cushion = 12u * (uint32_t)next_s;
        graph_fire_prefetch(cur_abs_age > cushion ? cur_abs_age - cushion : 0u, next_s, 0u, holding);
      }
    }
  }
}

static void on_graph_patch_arrived(void) {
  s_st.g_inflight = false;
  cancel_timer(&s_st.g_load_timer);
  pui_graph_t *g = active_graph(false);
  if (g) {
    g->loading = false;
    bool want_chain = s_st.g_pending_refetch ||
                      (elapsed_ms(now_ms_approx(), s_st.g_last_ms) < 400u);
    s_st.g_pending_refetch = false;
    if (g->nav_enabled && want_chain) graph_maybe_prefetch(g, false);
  }
}

static void graph_sync_timer_cb(void *ctx) {
  (void)ctx;
  s_st.g_sync_timer = NULL;
  pui_graph_t *g = active_graph(true);
  if (!g) return;
  s_st.g_hold_streak = 0;
  graph_maybe_prefetch(g, true);
}

static void graph_schedule_sync(void) {
  cancel_timer(&s_st.g_sync_timer);
  s_st.g_sync_timer = app_timer_register(240, graph_sync_timer_cb, NULL);
}

static void graph_track_hold(int8_t dir) {
  uint32_t now = now_ms_approx();
  if (dir == s_st.g_dir && elapsed_ms(now, s_st.g_last_ms) < 280u) {
    if (s_st.g_hold_streak < 250u) s_st.g_hold_streak++;
  } else {
    s_st.g_hold_streak = 1u;
  }
  s_st.g_dir = dir;
  s_st.g_last_ms = now;
}

static bool canvas_move_focus(pui_canvas_t *c, int8_t delta) {
  if (!c || c->elem_count == 0) return false;
  uint8_t btn_cnt = 0;
  for (uint8_t i = 0; i < c->elem_count; i++) {
    if (c->elems[i].type == PUI_EL_BUTTON && !(c->elems[i].flags & PUI_EL_FLAG_HIDDEN)) btn_cnt++;
  }
  if (btn_cnt < 2) return false;
  int idx = (c->focus_idx < c->elem_count) ? (int)c->focus_idx : 0;
  for (uint8_t step = 0; step < c->elem_count; step++) {
    idx = (idx + delta + (int)c->elem_count) % (int)c->elem_count;
    if (c->elems[idx].type == PUI_EL_BUTTON && !(c->elems[idx].flags & PUI_EL_FLAG_HIDDEN)) {
      c->focus_idx = (uint8_t)idx;
      if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
      return true;
    }
  }
  return false;
}

static void scr_canvas_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  if (s_screen.kind == PUI_KIND_CANVAS) {
    pui_canvas_t *c = &s_screen.u.canvas;
    if (c->has_graph && c->graph.nav_enabled) {
      c->graph.nav_mode ^= 1u;
      s_st.g_hold_streak = 0;
      if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
      return;
    }
    if (c->focus_idx < c->elem_count) {
      const pui_elem_t *el = &c->elems[c->focus_idx];
      if (el->type == PUI_EL_BUTTON && !(el->flags & PUI_EL_FLAG_HIDDEN)) {
        if ((el->flags & PUI_EL_FLAG_ACT) || (!el->to[0] && el->id[0])) {
          send_pui_act(s_screen.path, el->id, el->to[0] ? el->to : "toggle", false, 0, false, false);
        } else if (el->to[0]) {
          dispatch_canvas_binding(el->to, "select");
        }
        return;
      }
    }
  }
  dispatch_canvas_binding(s_screen.u.canvas.on_select, "select");
}

static void scr_canvas_lsel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  pui_graph_t *g = active_graph(false);
  if (g && g->opt_path[0]) {
    copy_str(s_st.saved_gpath, sizeof(s_st.saved_gpath), s_screen.path);
    s_st.saved_nav_mode = g->nav_mode;
    s_st.saved_view_count = g->view_count;
    s_st.saved_pan_offset = g->pan_offset;
    s_st.saved_buf_end_age = g->buf_end_age;
    s_st.saved_stride = g->stride ? g->stride : 1u;
    s_st.saved_total_hist = g->total_hist;
    s_st.saved_backfill = (g->buf_end_age > 0u || s_st.saved_stride > 1u);
    if (!s_graph_snap) s_graph_snap = malloc(sizeof(*s_graph_snap));
    if (s_graph_snap) {
      *s_graph_snap = *g;
      copy_str(s_graph_snap_path, sizeof(s_graph_snap_path), s_screen.path);
      pui_modal_set_graph_source(s_graph_snap);
    }
    vibes_short_pulse();
    send_pui_open(g->opt_path, true);
    return;
  }
  vibes_short_pulse();
  if (s_screen.u.canvas.on_long_select[0]) {
    dispatch_canvas_binding(s_screen.u.canvas.on_long_select, "long_select");
  } else {
    send_pui_open(s_screen.path, false);
  }
}

static void scr_canvas_step(int8_t dir) {
  note_user_activity();
  pui_graph_t *g = active_graph(true);
  if (g) {
    uint8_t total = graph_max_series_pts(g);
    if (total == 0) return;
    graph_track_hold(dir);
    if (g->view_count == 0) g->view_count = total;
    uint8_t accel = (s_st.g_hold_streak >= 8u) ? 2u : 1u;
    if (g->nav_mode == 0) {
      uint8_t step = (uint8_t)((g->view_count / 7u) * accel);
      if (step < 2) step = 2;
      if (dir < 0) {
        g->view_count = (g->view_count > (uint8_t)(8 + step)) ? (uint8_t)(g->view_count - step) : 8;
      } else {
        uint16_t next = (uint16_t)g->view_count + step;
        if (next > PUI_GRAPH_MAX_PTS) next = PUI_GRAPH_MAX_PTS;
        if (total >= 8u && next > total) next = total;
        g->view_count = (uint8_t)next;
        uint8_t vis = (g->view_count < total) ? g->view_count : total;
        uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
        if (g->pan_offset > max_pan) g->pan_offset = max_pan;
      }
    } else {
      uint8_t vis = (g->view_count < total) ? g->view_count : total;
      uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
      uint8_t step = (uint8_t)((vis / 8u) * accel);
      if (step < 1) step = 1;
      if (dir < 0) {
        uint32_t next = (uint32_t)g->pan_offset + step;
        g->pan_offset = (uint16_t)(next > max_pan ? max_pan : next);
      } else {
        if (g->pan_offset == 0u && g->buf_end_age > 0u) {
          graph_jump_to_live(g);
          return;
        }
        g->pan_offset = (g->pan_offset > step) ? (uint16_t)(g->pan_offset - step) : 0;
      }
    }
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
    graph_maybe_prefetch(g, false);
    graph_schedule_sync();
    return;
  }
  const char *bind = (dir < 0) ? s_screen.u.canvas.on_up : s_screen.u.canvas.on_down;
  if (s_screen.kind == PUI_KIND_CANVAS && !bind[0] &&
      canvas_move_focus(&s_screen.u.canvas, dir)) {
    return;
  }
  dispatch_canvas_binding(bind, dir < 0 ? "up" : "down");
}

static void scr_canvas_up(ClickRecognizerRef r, void *ctx) { (void)r; (void)ctx; scr_canvas_step(-1); }
static void scr_canvas_dn(ClickRecognizerRef r, void *ctx) { (void)r; (void)ctx; scr_canvas_step(+1); }

static void graph_stop_nav(void) {
  cancel_timer(&s_st.g_sync_timer);
  cancel_timer(&s_st.g_load_timer);
  s_st.g_inflight = false;
  s_st.g_pending_refetch = false;
  s_st.g_hold_streak = 0;
}

static void scr_canvas_back(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  graph_stop_nav();
  cancel_timer(&s_st.open_timer);
  cancel_timer(&s_st.menu_open_timer);
  cancel_timer(&s_st.home_retry_timer);
  s_st.menu_open_path[0] = '\0';
  const char *prev = pui_nav_pop(&s_nav);
  if (prev && prev[0]) {
    if (pui_transport_state() == PUI_LINK_READY) {
      send_pui_open(prev, false);
    } else {
      /* Offline: pop cleanly back to Home instead of getting trapped on a stale submenu */
      pui_nav_reset(&s_nav);
      reset_saved_graph_view();
      window_stack_pop(true);
    }
  } else {
    reset_saved_graph_view();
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

static void scr_menu_ccp_wrap(void *ctx) {
  if (s_st.menu_orig_ccp && s_st.menu_orig_ccp != scr_menu_ccp_wrap) {
    s_st.menu_orig_ccp(ctx);
  }
  window_single_click_subscribe(BUTTON_ID_BACK, scr_canvas_back);
}

#ifdef PUI_HAS_TOUCH
static Recognizer *s_scr_recs[3];
static uint8_t     s_scr_rec_n;
static uint8_t     s_scr_touch_mode; /* 0=menu/bridge, 1=canvas, 2=graph */
static AppTimer   *s_scr_touch_timer;
static uint16_t    s_touch_pan_base;
static uint8_t     s_touch_view_base;
static int16_t     s_touch_prev_delta;
static bool        s_touch_snapped_live;

static void scr_detach_recognizers(Window *w) {
  for (uint8_t i = 0; i < s_scr_rec_n; i++) {
    if (s_scr_recs[i]) {
      window_detach_recognizer(w, s_scr_recs[i]);
      recognizer_destroy(s_scr_recs[i]);
      s_scr_recs[i] = NULL;
    }
  }
  s_scr_rec_n = 0;
}

static void scr_add_rec(Window *w, Recognizer *r) {
  if (!r || s_scr_rec_n >= 3) return;
  window_attach_recognizer(w, r);
  s_scr_recs[s_scr_rec_n++] = r;
}

static void scr_canvas_tap_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed) return;
  GPoint pt = tap_recognizer_get_tap_point(r);
  if (pt.y < 36) {
    scr_canvas_back(NULL, NULL);
    return;
  }
  scr_canvas_sel(NULL, NULL);
}

static void scr_canvas_swipe_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed) return;
  SwipeDirection d = swipe_recognizer_get_direction(r);
  if (d == SwipeDirection_Right) scr_canvas_back(NULL, NULL);
  else if (d == SwipeDirection_Up) scr_canvas_dn(NULL, NULL);
  else if (d == SwipeDirection_Down) scr_canvas_up(NULL, NULL);
}

static void scr_graph_tap_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed || !s_st.scr_win) return;
  GPoint pt = tap_recognizer_get_tap_point(r);
  GRect b = layer_get_bounds(window_get_root_layer(s_st.scr_win));
  if (pt.y < 36) {
    scr_canvas_back(NULL, NULL);
    return;
  }
  if (pt.y >= b.size.h - 28) {
    scr_canvas_lsel(NULL, NULL);
    return;
  }
  if (s_screen.kind == PUI_KIND_CANVAS && s_screen.u.canvas.has_graph &&
      s_screen.u.canvas.graph.nav_enabled) {
    pui_graph_t *g = &s_screen.u.canvas.graph;
    if ((g->pan_offset > 0u || g->buf_end_age > 0u) &&
        pt.y >= 36 && pt.y <= PBL_IF_ROUND_ELSE(96, 78) && pt.x >= b.size.w / 2) {
      graph_jump_to_live(g);
      return;
    }
  }
  scr_canvas_sel(NULL, NULL);
}

static void scr_graph_pan_h_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev == RecognizerEvent_Started) note_user_activity();
  if (s_screen.kind != PUI_KIND_CANVAS || !s_screen.u.canvas.has_graph ||
      !s_screen.u.canvas.graph.nav_enabled) return;
  pui_graph_t *g = &s_screen.u.canvas.graph;
  uint8_t total = graph_max_series_pts(g);
  if (total < 2) return;
  if (g->view_count == 0) g->view_count = total;
  uint8_t vis = (g->view_count < total) ? g->view_count : total;
  uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;

  if (ev == RecognizerEvent_Started) {
    s_touch_pan_base = g->pan_offset;
    s_touch_prev_delta = 0;
    s_touch_snapped_live = false;
    g->nav_mode = 1;
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
  } else if (ev == RecognizerEvent_Updated) {
    if (s_touch_snapped_live) return;
    int16_t dx = pan_recognizer_get_delta_since_start(r).x;
    int16_t plot_w = PBL_DISPLAY_WIDTH - 16;
    if (plot_w < 60) plot_w = 60;
    int32_t d_pts = (int32_t)dx * (int32_t)vis / plot_w;
    int32_t next = (int32_t)s_touch_pan_base + d_pts;
    int32_t overshoot_px = (int32_t)dx + ((int32_t)s_touch_pan_base * (int32_t)plot_w) / (int32_t)vis;
    if (overshoot_px < -15 && g->buf_end_age > 0u) {
      s_touch_snapped_live = true;
      graph_jump_to_live(g);
      return;
    }
    if (next < 0) next = 0;
    if (next > max_pan) next = max_pan;
    int8_t dir = (dx > s_touch_prev_delta) ? -1 : (dx < s_touch_prev_delta ? +1 : 0);
    s_touch_prev_delta = dx;
    g->pan_offset = (uint16_t)next;
    if (dir != 0) graph_track_hold(dir);
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
    graph_maybe_prefetch(g, false);
    graph_schedule_sync();
  } else if (ev == RecognizerEvent_Completed) {
    if (s_touch_snapped_live) {
      s_touch_snapped_live = false;
      return;
    }
    graph_maybe_prefetch(g, true);
    graph_schedule_sync();
  }
}

static void scr_graph_pan_v_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev == RecognizerEvent_Started) note_user_activity();
  if (s_screen.kind != PUI_KIND_CANVAS || !s_screen.u.canvas.has_graph ||
      !s_screen.u.canvas.graph.nav_enabled) return;
  pui_graph_t *g = &s_screen.u.canvas.graph;
  uint8_t total = graph_max_series_pts(g);
  if (total < 2) return;

  if (ev == RecognizerEvent_Started) {
    s_touch_view_base = g->view_count ? g->view_count : total;
    s_touch_prev_delta = 0;
    g->nav_mode = 0;
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
  } else if (ev == RecognizerEvent_Updated) {
    int16_t dy = pan_recognizer_get_delta_since_start(r).y;
    int32_t next = (int32_t)s_touch_view_base + ((int32_t)dy * (int32_t)s_touch_view_base) / 100;
    if (next < 8) next = 8;
    if (next > PUI_GRAPH_MAX_PTS) next = PUI_GRAPH_MAX_PTS;
    if (total >= 8u && next > total) next = total;
    int8_t dir = (dy > s_touch_prev_delta) ? +1 : (dy < s_touch_prev_delta ? -1 : 0);
    s_touch_prev_delta = dy;
    g->view_count = (uint8_t)next;
    uint8_t vis = (g->view_count < total) ? g->view_count : total;
    uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
    if (g->pan_offset > max_pan) g->pan_offset = max_pan;
    if (dir != 0) graph_track_hold(dir);
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
    graph_maybe_prefetch(g, false);
    graph_schedule_sync();
  } else if (ev == RecognizerEvent_Completed) {
    graph_maybe_prefetch(g, true);
    graph_schedule_sync();
  }
}

static void scr_apply_touch_mode(Window *w) {
  if (!w || !s_st.scr_win || w != s_st.scr_win) return;
  uint8_t want = 0;
  if (s_st.scr_mode == PUI_KIND_CANVAS) {
    want = (s_screen.u.canvas.has_graph && s_screen.u.canvas.graph.nav_enabled) ? 2 : 1;
  }
  if (want == s_scr_touch_mode) return;
  scr_detach_recognizers(w);
  s_scr_touch_mode = want;
  if (want == 0) {
    window_set_touch_bridge_disabled(w, false);
  } else if (want == 1) {
    window_set_touch_bridge_disabled(w, true);
    scr_add_rec(w, tap_recognizer_create(scr_canvas_tap_cb, NULL));
    scr_add_rec(w, swipe_recognizer_create(scr_canvas_swipe_cb, NULL,
                                           SwipeDirection_Up | SwipeDirection_Down | SwipeDirection_Right));
  } else {
    window_set_touch_bridge_disabled(w, true);
    scr_add_rec(w, tap_recognizer_create(scr_graph_tap_cb, NULL));
    scr_add_rec(w, pan_recognizer_create(scr_graph_pan_h_cb, NULL, PanAxis_Horizontal));
    scr_add_rec(w, pan_recognizer_create(scr_graph_pan_v_cb, NULL, PanAxis_Vertical));
  }
}

static void scr_touch_mode_timer_cb(void *ctx) {
  (void)ctx;
  s_scr_touch_timer = NULL;
  scr_apply_touch_mode(s_st.scr_win);
}

static void scr_update_touch_mode(Window *w) {
  if (!w) return;
  /* Defer recognizer re-attachment out of any active touch/swipe dispatch callback */
  cancel_timer(&s_scr_touch_timer);
  s_scr_touch_timer = app_timer_register(15, scr_touch_mode_timer_cb, NULL);
}
#endif

static void scr_attach_mode(Window *w, uint8_t kind) {
  Layer *root = window_get_root_layer(w);
  GRect b = layer_get_bounds(root);
  bool path_changed = (strcmp(s_st.scr_last_path, s_screen.path) != 0);
  copy_str(s_st.scr_last_path, sizeof(s_st.scr_last_path), s_screen.path);

  if (s_st.scr_mode == kind && (s_st.scr_menu || s_st.scr_canvas)) {
    if (s_st.scr_menu) {
      MenuIndex cur = menu_layer_get_selected_index(s_st.scr_menu);
      menu_layer_reload_data(s_st.scr_menu);
      if (path_changed) {
        menu_layer_set_selected_index(s_st.scr_menu, (MenuIndex){ 0, 0 }, MenuRowAlignTop, false);
      } else if (s_screen.u.menu.row_count > 0 && cur.row >= s_screen.u.menu.row_count) {
        menu_layer_set_selected_index(s_st.scr_menu,
            (MenuIndex){ 0, (uint16_t)(s_screen.u.menu.row_count - 1) },
            MenuRowAlignCenter, false);
      }
    }
    if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
#ifdef PUI_HAS_TOUCH
    scr_update_touch_mode(w);
#endif
    return;
  }

  if (s_st.scr_menu) {
    layer_remove_from_parent(menu_layer_get_layer(s_st.scr_menu));
    menu_layer_destroy(s_st.scr_menu);
    s_st.scr_menu = NULL;
  }
  if (s_st.scr_canvas) {
    layer_remove_from_parent(s_st.scr_canvas);
    layer_destroy(s_st.scr_canvas);
    s_st.scr_canvas = NULL;
  }

  s_st.scr_mode = kind;
  if (kind == PUI_KIND_MENU) {
    s_st.scr_menu = menu_layer_create(b);
    style_menu(s_st.scr_menu);
    menu_layer_set_callbacks(s_st.scr_menu, NULL, (MenuLayerCallbacks){
      .get_num_rows      = scr_menu_num_rows,
      .get_cell_height   = scr_menu_cell_height,
      .get_header_height = scr_menu_hdr_height,
      .draw_header       = scr_menu_draw_hdr,
      .draw_row          = scr_menu_draw_row,
      .select_click      = scr_menu_select,
      .select_long_click = scr_menu_long_select,
    });
    layer_add_child(root, menu_layer_get_layer(s_st.scr_menu));
    menu_layer_set_click_config_onto_window(s_st.scr_menu, w);
    ClickConfigProvider orig = window_get_click_config_provider(w);
    if (orig && orig != scr_menu_ccp_wrap) s_st.menu_orig_ccp = orig;
    window_set_click_config_provider_with_context(w, scr_menu_ccp_wrap,
                                                  window_get_click_config_context(w));
    menu_layer_reload_data(s_st.scr_menu);
  } else {
    s_st.scr_canvas = layer_create(b);
    layer_set_update_proc(s_st.scr_canvas, scr_canvas_draw);
    layer_add_child(root, s_st.scr_canvas);
    window_set_click_config_provider_with_context(w, scr_canvas_clicks, NULL);
  }
#ifdef PUI_HAS_TOUCH
  scr_update_touch_mode(w);
#endif
}

static void scr_win_load(Window *w) {
  scr_attach_mode(w, s_screen.kind ? s_screen.kind : PUI_KIND_CANVAS);
}

static void scr_win_unload(Window *w) {
  graph_stop_nav();
  cancel_timer(&s_st.open_timer);
  cancel_timer(&s_st.menu_open_timer);
  cancel_timer(&s_st.home_retry_timer);
  s_st.menu_open_path[0] = '\0';
#ifdef PUI_HAS_TOUCH
  cancel_timer(&s_scr_touch_timer);
  for (uint8_t i = 0; i < 3; i++) s_scr_recs[i] = NULL;
  s_scr_rec_n = 0;
  s_scr_touch_mode = 0;
#endif
  if (s_st.scr_menu) { menu_layer_destroy(s_st.scr_menu); s_st.scr_menu = NULL; }
  if (s_st.scr_canvas) { layer_destroy(s_st.scr_canvas); s_st.scr_canvas = NULL; }
  s_st.scr_mode = PUI_KIND_NONE;
  s_st.scr_last_path[0] = '\0';
  window_destroy(w);
  s_st.scr_win = NULL;
  pui_nav_reset(&s_nav);
  free_graph_snap();
}

static void show_screen_window(void) {
  if (s_st.scr_win) {
    scr_attach_mode(s_st.scr_win, s_screen.kind);
    return;
  }
  s_st.scr_win = window_create();
  window_set_background_color(s_st.scr_win, GColorBlack);
  window_set_window_handlers(s_st.scr_win, (WindowHandlers){
    .load   = scr_win_load,
    .unload = scr_win_unload,
  });
  window_stack_push(s_st.scr_win, true);
}

static void refresh_active_ui(void) {
  if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
  if (s_st.scr_canvas) layer_mark_dirty(s_st.scr_canvas);
  if (s_st.scr_menu)   menu_layer_reload_data(s_st.scr_menu);
  if (s_st.util_ml)    menu_layer_reload_data(s_st.util_ml);
}

/* ---- Local Watch Utility Menus ---- */
static uint16_t util_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  switch (s_st.util_kind) {
    case UTIL_DECK_EDIT:   return 8;
    case UTIL_ADD_WIDGET:  return (s_catalog && s_catalog->count) ? s_catalog->count : 1;
    case UTIL_BLE_SCAN:    return (uint16_t)(1 + pui_transport_scan_count());
    case UTIL_CACHE_STATS: return 5;
#if PUI_MULTI_BLE_BOARDS
    case UTIL_BOARDS:      return (uint16_t)(1 + pui_cache_boards_get()->count);
#endif
    default:               return 0;
  }
}

static int16_t util_hdr_height(MenuLayer *ml, uint16_t section, void *ctx) {
  (void)ml; (void)section; (void)ctx;
  return MENU_CELL_BASIC_HEADER_HEIGHT;
}

static void util_draw_hdr(GContext *ctx, const Layer *cell, uint16_t section, void *ctx2) {
  (void)section; (void)ctx2;
  static const char * const k_hdr[6] = {
    "Options", "Edit Home Deck", "Add Widget", "Add BTGW Board", "Cache Stats", "BTGW Boards"
  };
  menu_cell_basic_header_draw(ctx, cell, k_hdr[s_st.util_kind < 6u ? s_st.util_kind : 0u]);
}

static void util_draw_row(GContext *ctx, const Layer *cell, MenuIndex *idx, void *ctx2) {
  (void)ctx2;
  pui_menu_row_t r;
  memset(&r, 0, sizeof(r));
  r.icon_color = PUI_COLOR_CYAN;
  r.badge_color = PUI_COLOR_COBALT;

  if (s_st.util_kind == UTIL_DECK_EDIT) {
    static const struct { uint8_t ic; char title[14]; } k_deck[8] = {
      { 21, "Root Menu" },      { 24, "Add Widget" },
      { 22, "Move Up" },        { 22, "Move Down" },
      { 12, "Remove Widget" },  {  8, "BTGW Boards" },
      { 23, "Transport" },      { 16, "Cache Stats" },
    };
    if (idx->row < 8) {
      const pui_settings_t *cfg = pui_cache_settings_get();
      const char *xm = (cfg->xport_pref == PUI_XPORT_PREF_BLE) ? "BLE"
                     : (cfg->xport_pref == PUI_XPORT_PREF_APPMESSAGE ? "AppMsg" : "Auto");
      r.icon_id = k_deck[idx->row].ic;
      copy_str(r.title, sizeof(r.title), k_deck[idx->row].title);
      if (idx->row == 0) { copy_str(r.sub, sizeof(r.sub), "All screens"); r.badge[0] = '/'; }
      else if (idx->row == 1) copy_str(r.sub, sizeof(r.sub), "Pin widget");
      else if (idx->row == 2 || idx->row == 3) snprintf(r.sub, sizeof(r.sub), "Slot #%u", (unsigned)(s_st.home_sel + 1));
      else if (idx->row == 4) {
        r.icon_color = PUI_COLOR_ORANGE;
        copy_str(r.sub, sizeof(r.sub),
                 (s_st.home_sel < s_home.count) ? s_home.widgets[s_st.home_sel].title : "(none)");
      } else if (idx->row == 5) {
#if PUI_MULTI_BLE_BOARDS
        const pui_board_list_t *bl = pui_cache_boards_get();
        if (bl->count > 0) {
          snprintf(r.sub, sizeof(r.sub), "%u saved BLE", (unsigned)bl->count);
          snprintf(r.badge, sizeof(r.badge), "%u", (unsigned)bl->count);
        } else {
          copy_str(r.sub, sizeof(r.sub), "Add via BLE");
        }
#else
        copy_str(r.sub, sizeof(r.sub), pui_transport_ble_available() ? "BLE scan" : "PKJS / VPN");
#endif
      } else if (idx->row == 6) {
        snprintf(r.sub, sizeof(r.sub), "%s (%s)", pui_transport_kind_str(), xm);
        copy_str(r.badge, sizeof(r.badge), xm);
      } else if (idx->row == 7) {
        snprintf(r.sub, sizeof(r.sub), "I:%u S:%u RAM",
                 (unsigned)pui_cache_icon_ram_used(), (unsigned)pui_cache_schema_ram_used());
      }
    }
    pui_draw_menu_row(ctx, cell, &r);
    return;
  }

  if (s_st.util_kind == UTIL_ADD_WIDGET) {
    if (!s_catalog || s_catalog->count == 0) {
      menu_cell_basic_draw(ctx, cell, "Loading...", "Waiting", NULL);
      return;
    }
    const pui_widget_t *w = &s_catalog->items[idx->row];
    r.icon_id = w->icon_id ? w->icon_id : 24;
    r.icon_hash = w->icon_hash;
    r.icon_color = w->color;
    copy_str(r.title, sizeof(r.title), w->title);
    copy_str(r.sub, sizeof(r.sub), w->sub[0] ? w->sub : w->path);
    pui_draw_menu_row(ctx, cell, &r);
    schedule_icon_fetch();
    return;
  }

#if PUI_MULTI_BLE_BOARDS
  if (s_st.util_kind == UTIL_BOARDS) {
    if (idx->row == 0) {
      r.icon_id = 24;
      copy_str(r.title, sizeof(r.title), "Add Board");
      copy_str(r.sub, sizeof(r.sub), "Scan BLE nearby");
      copy_str(r.badge, sizeof(r.badge), "+");
      pui_draw_menu_row(ctx, cell, &r);
      return;
    }
    const pui_board_list_t *bl = pui_cache_boards_get();
    uint8_t bi = (uint8_t)(idx->row - 1);
    if (bi < bl->count) {
      const pui_saved_board_t *b = &bl->items[bi];
      int8_t act = pui_transport_ble_active_board();
      bool is_live = (bi == act && pui_transport_state() == PUI_LINK_READY);
      pui_board_root_t br;
      bool has_r = pui_cache_board_root_get(bi, &br) && br.count > 0;
      r.icon_id = 8;
      r.icon_color = is_live ? PUI_COLOR_GREEN : PUI_COLOR_CYAN;
      copy_str(r.title, sizeof(r.title), b->name);
      if (is_live) {
        if (has_r) snprintf(r.sub, sizeof(r.sub), "Live %u devs", (unsigned)br.count);
        else copy_str(r.sub, sizeof(r.sub), "Connected");
      } else if (bi == act && pui_transport_kind() == PUI_XPORT_BLE &&
                 pui_transport_state() == PUI_LINK_CONNECTING) {
        copy_str(r.sub, sizeof(r.sub), "Connecting...");
      } else if (has_r) {
        snprintf(r.sub, sizeof(r.sub), "%u devs Hold:Del", (unsigned)br.count);
      } else {
        copy_str(r.sub, sizeof(r.sub), "Tap:Go Hold:Del");
      }
      copy_str(r.badge, sizeof(r.badge), b->tag);
      r.badge_color = is_live ? PUI_COLOR_GREEN : PUI_COLOR_COBALT;
      pui_draw_menu_row(ctx, cell, &r);
    }
    return;
  }
#endif

  if (s_st.util_kind == UTIL_BLE_SCAN) {
    if (idx->row == 0) {
      menu_cell_basic_draw(ctx, cell, "Rescan BTGW", pui_transport_detail(), NULL);
      return;
    }
    const pui_scan_board_t *b = pui_transport_scan_item((uint8_t)(idx->row - 1));
    if (b) {
      const uint8_t *m = b->addr.bytes;
#if PUI_MULTI_BLE_BOARDS
      r.icon_id = 8;
      copy_str(r.title, sizeof(r.title), b->name);
      snprintf(r.sub, sizeof(r.sub), "%02X:%02X:%02X %ddB", m[3], m[4], m[5], (int)b->rssi);
      bool saved = (pui_cache_board_find_mac(m) >= 0);
      copy_str(r.badge, sizeof(r.badge), saved ? "SAVED" : "ADD");
      r.badge_color = saved ? PUI_COLOR_GREEN : PUI_COLOR_COBALT;
      pui_draw_menu_row(ctx, cell, &r);
#else
      char sub[28];
      snprintf(sub, sizeof(sub), "%02X:%02X:%02X:%02X:%02X:%02X %d",
               m[0], m[1], m[2], m[3], m[4], m[5], (int)b->rssi);
      menu_cell_basic_draw(ctx, cell, b->name, sub, NULL);
#endif
    }
    return;
  }

  if (s_st.util_kind == UTIL_CACHE_STATS) {
    const pui_cache_stats_t *st = pui_cache_stats();
    char sub[28];
    const char *ttl = "Clear Caches";
    if (idx->row <= 1) {
      ttl = idx->row ? "Schemas" : "Icons";
      snprintf(sub, sizeof(sub), "R:%lu F:%lu M:%lu",
               (unsigned long)(idx->row ? st->schema_ram_hits : st->icon_ram_hits),
               (unsigned long)(idx->row ? st->schema_flash_hits : st->icon_flash_hits),
               (unsigned long)(idx->row ? st->schema_misses : st->icon_misses));
    } else if (idx->row == 2) {
      ttl = "Evictions";
      snprintf(sub, sizeof(sub), "I:%lu S:%lu",
               (unsigned long)st->icon_evictions, (unsigned long)st->schema_evictions);
    } else if (idx->row == 3) {
      ttl = "Transport";
      snprintf(sub, sizeof(sub), "%s (%s)", pui_transport_kind_str(), pui_transport_state_str());
    } else {
      copy_str(sub, sizeof(sub), "Tap to wipe");
    }
    menu_cell_basic_draw(ctx, cell, ttl, sub, NULL);
  }
}

static void util_select(MenuLayer *ml, MenuIndex *idx, void *ctx) {
  (void)ml; (void)ctx;
  note_user_activity();
  if (s_st.util_kind == UTIL_DECK_EDIT) {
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
      case 3: {
        int8_t d = (idx->row == 2) ? -1 : 1;
        if (pui_cache_pins_move(s_st.home_sel, d)) {
          if (d < 0 && s_st.home_sel > 0) s_st.home_sel--;
          else if (d > 0) s_st.home_sel++;
          send_pui_home_set();
          send_pui_home();
          show_toast(d < 0 ? "Moved up" : "Moved down", PUI_COLOR_GREEN, 1200);
        }
        window_stack_pop(true);
        break;
      }
      case 4:
        if (pui_cache_pins_remove(s_st.home_sel)) {
          if (s_st.home_sel > 0 && s_st.home_sel >= pui_cache_pins_get()->count) s_st.home_sel--;
          send_pui_home_set();
          send_pui_home();
          show_toast("Removed", PUI_COLOR_ORANGE, 1200);
        }
        window_stack_pop(true);
        break;
      case 5:
        window_stack_pop(false);
#if PUI_MULTI_BLE_BOARDS
        if (pui_cache_boards_get()->count > 0) {
          push_util_menu(UTIL_BOARDS);
        } else {
          pui_transport_ble_scan_start(false);
          push_util_menu(UTIL_BLE_SCAN);
        }
#else
        pui_transport_ble_scan_start(false);
        push_util_menu(UTIL_BLE_SCAN);
#endif
        break;
      case 6:
        pui_transport_set_pref((pui_xport_pref_t)((pui_cache_settings_get()->xport_pref + 1) % 3));
        menu_layer_reload_data(s_st.util_ml);
        break;
      case 7:
        window_stack_pop(false);
        push_util_menu(UTIL_CACHE_STATS);
        break;
    }
    return;
  }

  if (s_st.util_kind == UTIL_ADD_WIDGET) {
    if (s_catalog && idx->row < s_catalog->count) {
      bool ok = pui_cache_pins_add(s_catalog->items[idx->row].id);
      if (ok) { send_pui_home_set(); send_pui_home(); }
      show_toast(ok ? "Pinned" : "Full / exists", ok ? PUI_COLOR_GREEN : PUI_COLOR_ORANGE, 1400);
      window_stack_pop(true);
    }
    return;
  }

#if PUI_MULTI_BLE_BOARDS
  if (s_st.util_kind == UTIL_BOARDS) {
    if (idx->row == 0) {
      window_stack_pop(false);
      pui_transport_ble_scan_start(false);
      push_util_menu(UTIL_BLE_SCAN);
      return;
    }
    uint8_t bi = (uint8_t)(idx->row - 1);
    const pui_board_list_t *bl = pui_cache_boards_get();
    if (bi < bl->count) {
      char msg[24];
      snprintf(msg, sizeof(msg), "Conn %s...", bl->items[bi].tag);
      s_st.ble_pend_board = -1;
      s_st.ble_in_bmenu = false;
      pui_transport_ble_connect_board(bi);
      show_toast(msg, PUI_COLOR_COBALT, 1800);
      window_stack_pop(true);
    }
    return;
  }
#endif

  if (s_st.util_kind == UTIL_BLE_SCAN) {
    if (idx->row == 0) {
      pui_transport_ble_scan_start(false);
    } else {
      pui_transport_ble_connect_idx((uint8_t)(idx->row - 1));
#if PUI_MULTI_BLE_BOARDS
      show_toast("Board saved", PUI_COLOR_GREEN, 1600);
#endif
      window_stack_pop(true);
    }
    return;
  }

  if (s_st.util_kind == UTIL_CACHE_STATS && idx->row == 4) {
    pui_cache_clear_all();
    vibes_short_pulse();
    show_toast("Caches cleared", PUI_COLOR_ORANGE, 1400);
    menu_layer_reload_data(s_st.util_ml);
  }
}

#if PUI_MULTI_BLE_BOARDS
static void util_long_select(MenuLayer *ml, MenuIndex *idx, void *ctx) {
  (void)ml; (void)ctx;
  note_user_activity();
  if (s_st.util_kind == UTIL_BOARDS && idx->row > 0) {
    uint8_t bi = (uint8_t)(idx->row - 1);
    if (pui_transport_ble_remove_board(bi)) {
      vibes_short_pulse();
      show_toast("Board removed", PUI_COLOR_ORANGE, 1400);
      if (s_st.util_ml) menu_layer_reload_data(s_st.util_ml);
    }
  }
}
#endif

static void util_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_st.util_ml = menu_layer_create(layer_get_bounds(root));
  style_menu(s_st.util_ml);
  menu_layer_set_callbacks(s_st.util_ml, NULL, (MenuLayerCallbacks){
    .get_num_rows      = util_num_rows,
    .get_header_height = util_hdr_height,
    .draw_header       = util_draw_hdr,
    .draw_row          = util_draw_row,
    .select_click      = util_select,
#if PUI_MULTI_BLE_BOARDS
    .select_long_click = util_long_select,
#endif
  });
  menu_layer_set_click_config_onto_window(s_st.util_ml, w);
  layer_add_child(root, menu_layer_get_layer(s_st.util_ml));
}

static void util_unload(Window *w) {
  if (s_st.util_ml) { menu_layer_destroy(s_st.util_ml); s_st.util_ml = NULL; }
  window_destroy(w);
  s_st.util_win = NULL;
  s_st.util_kind = UTIL_NONE;
}

static void push_util_menu(util_kind_t kind) {
  if (s_st.util_win) window_stack_remove(s_st.util_win, false);
  s_st.util_kind = (uint8_t)kind;
  s_st.util_win = window_create();
  window_set_background_color(s_st.util_win, GColorBlack);
  window_set_window_handlers(s_st.util_win, (WindowHandlers){
    .load   = util_load,
    .unload = util_unload,
  });
  window_stack_push(s_st.util_win, true);
}

/* ---- Home Deck Main Page (Relocatable Pinned Widgets) ---- */
static void fill_r(GContext *ctx, GRect r, uint16_t rad, GColor col) {
  pui_fill_rect(ctx, r, rad, rad ? GCornersAll : GCornerNone, col);
}

static __attribute__((noinline)) int16_t measure_w(const char *s, uint8_t fc, int16_t max_w) {
  return graphics_text_layout_get_content_size(s, pui_font(fc), GRect(0, 0, max_w, 36),
                                               GTextOverflowModeWordWrap, GTextAlignmentRight).w;
}

static __attribute__((noinline)) void draw_sub_pair(GContext *ctx, int16_t x, int16_t w,
                                                    int16_t bottom_y, const pui_widget_t *wt,
                                                    bool sel, GColor csub, GColor cfg,
                                                    uint8_t sf2, bool large) {
  int16_t sub2_w = 0;
  if (wt->sub2[0]) {
    GColor sub2_col = PBL_IF_COLOR_ELSE(sel ? GColorYellow : pui_gcolor(wt->sub2_color, GColorYellow), cfg);
    sub2_w = (int16_t)(measure_w(wt->sub2, sf2, w) + 4);
    int16_t max_s2w = (int16_t)(w * 60 / 100);
    if (sub2_w > max_s2w) sub2_w = max_s2w;
    int16_t s2h = large ? 21 : 17;
    pui_draw_txt(ctx, wt->sub2, sf2, GRect((int16_t)(x + w - sub2_w), (int16_t)(bottom_y - s2h), sub2_w, s2h),
                 GTextAlignmentRight, sub2_col);
  }
  if (wt->sub[0]) {
    int16_t sub_w = (int16_t)(w - (sub2_w ? (sub2_w + 4) : 0));
    pui_draw_txt(ctx, wt->sub, 0, GRect(x, (int16_t)(bottom_y - (large ? 18 : 16)), sub_w, 16),
                 GTextAlignmentLeft, csub);
  }
}

static __attribute__((noinline)) void draw_card_hdr(GContext *ctx, int16_t tx, int16_t tw,
                                                    const char *title, int16_t ty, uint8_t tf, GColor tcol,
                                                    const char *val, int16_t vy, uint8_t vf, int16_t vh,
                                                    int16_t max_pct, GColor vcol) {
  int16_t val_w = 0;
  if (val && val[0]) {
    val_w = (int16_t)(measure_w(val, vf, tw) + 4);
    int16_t max_vw = (int16_t)(tw * max_pct / 100);
    if (val_w > max_vw) val_w = max_vw;
    pui_draw_txt(ctx, val, vf, GRect((int16_t)(tx + tw - val_w), vy, val_w, vh),
                 GTextAlignmentRight, vcol);
  }
  pui_draw_txt(ctx, title, tf, GRect(tx, ty, (int16_t)(tw - val_w - (val_w ? 2 : 0)), 18),
               GTextAlignmentLeft, tcol);
}

static __attribute__((noinline)) void draw_home_bar(GContext *ctx, GRect r, int8_t pct, uint16_t rad,
                                                    GColor bg, GColor border, GColor fill) {
  int16_t ins = (r.size.h >= 8) ? 2 : 1;
  if (r.size.h >= 8) fill_r(ctx, r, rad, bg);
  graphics_context_set_stroke_color(ctx, border);
  graphics_draw_round_rect(ctx, r, rad);
  int16_t p = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
  int16_t fw = (int16_t)((r.size.w - ins * 2) * p / 100);
  if (fw > 0) {
    fill_r(ctx, GRect(r.origin.x + ins, r.origin.y + ins, fw, r.size.h - ins * 2),
           ins > 1 ? 2 : 1, fill);
  }
}

static __attribute__((noinline)) void draw_home_mini_graph(GContext *ctx, const pui_mini_graph_t *mg, GRect gr) {
  if (!mg) return;
  pui_graph_t *mg_tmp = calloc(1, sizeof(*mg_tmp));
  if (!mg_tmp) return;
  mg_tmp->bg_color = mg->bg_color;
  mg_tmp->border_color = mg->border_color;
  mg_tmp->grid_color = mg->grid_color;
  mg_tmp->grid_dash = pui_dash_pack(1, 3);
  mg_tmp->grid_nx = 4;
  mg_tmp->grid_ny = 2;
  mg_tmp->series_mask = 0x1Fu;
  uint8_t sc = mg->series_count <= PUI_MINI_SERIES ? mg->series_count : PUI_MINI_SERIES;
  mg_tmp->series_count = sc;
  for (uint8_t i = 0; i < sc; i++) {
    const pui_mini_series_t *src = &mg->series[i];
    pui_graph_series_t *dst = &mg_tmp->series[i];
    dst->style = src->style;
    dst->dash = src->dash;
    dst->fill = src->fill;
    dst->color = src->color;
    dst->fill_color = src->fill_color;
    uint8_t n = src->count <= PUI_MINI_PTS ? src->count : PUI_MINI_PTS;
    if (n > PUI_GRAPH_MAX_PTS) n = PUI_GRAPH_MAX_PTS;
    dst->count = n;
    if (n > 0) memcpy(dst->pts, src->pts, n);
  }
  pui_graph_draw_in_rect(ctx, mg_tmp, gr);
  free(mg_tmp);
}

#define HOME_IS_ROUND PBL_IF_ROUND_ELSE(1, 0)
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
#define HOME_IS_LARGE 1
#else
#define HOME_IS_LARGE 0
#endif

#ifdef PUI_HAS_TOUCH
typedef struct {
  int16_t y0;
  int16_t y1;
  uint8_t wi;
} home_card_hit_t;
static home_card_hit_t s_home_hits[4];
static uint8_t         s_home_hit_n;
#endif

static void home_draw(Layer *layer, GContext *ctx) {
  uint32_t t0 = now_ms_approx();
  GRect b = layer_get_bounds(layer);
#ifdef PUI_HAS_TOUCH
  s_home_hit_n = 0;
#endif
  const int16_t pad = HOME_IS_ROUND ? (HOME_IS_LARGE ? 30 : 22) : (HOME_IS_LARGE ? 6 : 4);

  fill_r(ctx, b, 0, GColorBlack);

  GColor hbg = PBL_IF_COLOR_ELSE(pui_gcolor(link_status_color(pui_transport_state()), GColorCobaltBlue),
                                 GColorWhite);
  GColor hfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
  int16_t y;

  char htitle[24];
  copy_str(htitle, sizeof(htitle), s_home.title[0] ? s_home.title : (HOME_IS_ROUND ? "BTGW" : "BTGW UI"));
#if PUI_MULTI_BLE_BOARDS
  if (ble_multi_active()) {
    int8_t act = pui_transport_ble_active_board();
    if (act >= 0) {
      const char *tg = pui_cache_boards_get()->items[act].tag;
      if (tg[0]) snprintf(htitle, sizeof(htitle), "%.4s %.18s", tg, s_home.title[0] ? s_home.title : "BTGW");
    }
  }
#endif

#if HOME_IS_ROUND
  {
    const int16_t pw = HOME_IS_LARGE ? 148 : 116;
    const int16_t py = HOME_IS_LARGE ? 16 : 12;
    const int16_t ph = HOME_IS_LARGE ? 20 : 18;
    GRect pill = GRect(b.size.w / 2 - pw / 2, py, pw, ph);
    fill_r(ctx, pill, ph / 2, hbg);
    char hdr[28];
    snprintf(hdr, sizeof(hdr), "%s | %s", htitle, pui_transport_state_str());
    pui_draw_txt(ctx, hdr, 1,
                 GRect(pill.origin.x + 6, pill.origin.y + (HOME_IS_LARGE ? 1 : 0), pill.size.w - 12, 18),
                 GTextAlignmentCenter, hfg);
    y = HOME_IS_LARGE ? 44 : 34;
  }
#else
  {
    const int16_t hh = HOME_IS_LARGE ? 22 : 19;
    fill_r(ctx, GRect(0, 0, b.size.w, hh), 0, hbg);
    pui_draw_txt(ctx, htitle,
                 HOME_IS_LARGE ? 3 : 1, GRect(4, 0, b.size.w - 52, hh), GTextAlignmentLeft, hfg);
    pui_draw_txt(ctx, pui_transport_state_str(), 1,
                 GRect(b.size.w - 50, 1, 46, hh), GTextAlignmentRight, hfg);
    y = (int16_t)(hh + 4);
  }
#endif

  if (s_home.count == 0) {
    bool ready = (pui_transport_state() == PUI_LINK_READY);
    static const char * const k_hl[3] = { "Loading...", "No devices", "Board offline" };
    static const char * const k_st[3] = { "Syncing boards...", "Press SEL for Root", "UP: Retry  SEL: Root" };
    uint8_t hs = s_st.home_state < 3u ? s_st.home_state : 1u;
    GColor dim = PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, ready ? k_hl[hs] : "BTGW Client",
                       pui_font(HOME_IS_LARGE ? 4 : 3),
                       GRect(pad, y + (HOME_IS_ROUND ? 22 : 16), b.size.w - 2 * pad, 46),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    char st[48];
    if (ready) {
      copy_str(st, sizeof(st), k_st[hs]);
    } else {
      snprintf(st, sizeof(st), "%s\n%s", pui_transport_kind_str(), pui_transport_detail());
    }
    graphics_context_set_text_color(ctx, dim);
    graphics_draw_text(ctx, st, pui_font(0), GRect(pad, y + 54, b.size.w - 2 * pad, 38),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    pui_draw_txt(ctx, "SEL: Root  HOLD: Deck", 0,
                 GRect(pad, b.size.h - (HOME_IS_ROUND ? 34 : 20), b.size.w - 2 * pad, 18),
                 GTextAlignmentCenter, dim);
    if (s_st.toast_active) pui_draw_toast(ctx, b, &s_toast);
    diag_record_draw(t0);
    return;
  }

  if (s_st.home_sel >= s_home.count) s_st.home_sel = (uint8_t)(s_home.count - 1);

  const int16_t foot_h = HOME_IS_ROUND ? (HOME_IS_LARGE ? 36 : 32) : 18;
  const int16_t gap = (HOME_IS_ROUND && HOME_IS_LARGE) ? 6 : 4;
  int16_t avail_h = (int16_t)(b.size.h - y - foot_h);
  const uint8_t max_vis = (!HOME_IS_ROUND && HOME_IS_LARGE) ? 3u : 2u;
  uint8_t visible = (s_home.count < max_vis) ? s_home.count : max_vis;
  int16_t max_ch;
#if HOME_IS_LARGE
#if HOME_IS_ROUND
  max_ch = (visible == 1) ? 104 : 74;
#else
  max_ch = (visible == 1) ? 120 : (visible == 2 ? 88 : 58);
#endif
#else
  max_ch = (visible == 1) ? 68 : (HOME_IS_ROUND ? 54 : 58);
#endif
  int16_t card_h = (int16_t)((avail_h - (visible - 1) * gap) / visible);
  if (card_h > max_ch) card_h = max_ch;
  if (card_h < 40) card_h = 40;

  int16_t deck_h = (int16_t)(visible * card_h + (visible - 1) * gap);
  if (avail_h > deck_h) y = (int16_t)(y + (avail_h - deck_h) / 2);

  uint8_t first = 0;
  if (s_st.home_sel >= visible) first = (uint8_t)(s_st.home_sel - visible + 1);
  if (first + visible > s_home.count) first = (uint8_t)(s_home.count - visible);
  int16_t deck_top_y = y;

  for (uint8_t slot = 0; slot < visible; slot++) {
    uint8_t wi = (uint8_t)(first + slot);
    const pui_widget_t *w = &s_home.widgets[wi];
    bool sel = (wi == s_st.home_sel);
    GRect cr = GRect(pad, y, b.size.w - 2 * pad, card_h);
#ifdef PUI_HAS_TOUCH
    if (s_home_hit_n < 4) {
      s_home_hits[s_home_hit_n].y0 = cr.origin.y;
      s_home_hits[s_home_hit_n].y1 = (int16_t)(cr.origin.y + cr.size.h);
      s_home_hits[s_home_hit_n].wi = wi;
      s_home_hit_n++;
    }
#endif

    GColor cbg = PBL_IF_COLOR_ELSE(sel ? GColorCobaltBlue : GColorOxfordBlue,
                                   sel ? GColorWhite : GColorBlack);
    GColor cfg = PBL_IF_COLOR_ELSE(GColorWhite, sel ? GColorBlack : GColorWhite);
    GColor csub = PBL_IF_COLOR_ELSE(sel ? GColorWhite : GColorLightGray, cfg);
    GColor accent = sel ? cfg : pui_gcolor(w->color, cfg);

    fill_r(ctx, cr, 5, cbg);
    if (sel || !PBL_IF_COLOR_ELSE(true, false)) {
      graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
      graphics_draw_round_rect(ctx, cr, 5);
    }

    int16_t ix = (int16_t)(cr.origin.x + 5);
    int16_t iw = (int16_t)(cr.size.w - 10);
    bool has_icon = (w->icon_id > 0 || w->icon_hash != 0);
    bool tall = HOME_IS_LARGE && (cr.size.h >= 70);
    int16_t tx = ix;

    if (w->style == PUI_WSTYLE_HERO_BAR) {
#if HOME_IS_LARGE
      if (has_icon) {
        pui_draw_icon(ctx, GRect(tx - 1, cr.origin.y + 2, 24, 24),
                      w->icon_id, w->icon_hash, w->color, sel);
        tx = (int16_t)(tx + 25);
      }
#endif
      draw_card_hdr(ctx, tx, (int16_t)(ix + iw - tx),
                    w->title, (int16_t)(cr.origin.y + (HOME_IS_LARGE ? 5 : 3)), 1, cfg,
                    w->val, (int16_t)(cr.origin.y + (HOME_IS_LARGE ? -2 : 0)),
                    HOME_IS_LARGE ? 4 : 3, HOME_IS_LARGE ? 28 : 22, 58, accent);
      int16_t bar_y = tall ? (int16_t)(cr.origin.y + (cr.size.h - 9) / 2 + 1)
                           : (int16_t)(cr.origin.y + (HOME_IS_LARGE ? 26 : 22));
      draw_home_bar(ctx, GRect(ix, bar_y, iw, 9), w->bar_pct, 3,
                    PBL_IF_COLOR_ELSE(GColorBlack, sel ? GColorWhite : GColorBlack), cfg, accent);
      pui_draw_txt(ctx, w->sub, 0, GRect(ix, cr.origin.y + cr.size.h - (tall ? 21 : 18), iw, 17),
                   GTextAlignmentLeft, csub);
    } else if (w->style == PUI_WSTYLE_HERO_VAL) {
      uint8_t vf = (HOME_IS_LARGE && cr.size.h >= 54) ? 5 : 4;
      int16_t val_w = 0;
      if (w->val[0]) {
        int16_t vw = measure_w(w->val, vf, iw);
#if HOME_IS_LARGE
        if (vf == 5 && vw > iw - 48) { vf = 4; vw = measure_w(w->val, vf, iw); }
#endif
        if (vf == 4 && vw > iw - 42) { vf = 3; vw = measure_w(w->val, vf, iw); }
        val_w = (int16_t)(vw + 4);
        if (val_w > iw) val_w = iw;
      }
#if HOME_IS_LARGE
      if (has_icon && (iw - val_w >= 84)) {
        pui_draw_icon(ctx, GRect(tx - 1, cr.origin.y + (tall ? 8 : 3), 24, 24),
                      w->icon_id, w->icon_hash, w->color, sel);
        tx = (int16_t)(tx + 25);
      }
#endif
      int16_t vy = (vf == 3) ? (tall ? 10 : 4)
                 : (vf == 4 ? (tall ? 7 : 1) : (tall ? 5 : -1));
      pui_draw_txt(ctx, w->title, 1,
                   GRect(tx, cr.origin.y + (tall ? 11 : 6), (int16_t)(ix + iw - tx - val_w - (val_w ? 2 : 0)), 18),
                   GTextAlignmentLeft, cfg);
      pui_draw_txt(ctx, w->val, vf, GRect(ix + iw - val_w, cr.origin.y + vy, val_w, 34),
                   GTextAlignmentRight, accent);
      pui_draw_txt(ctx, w->sub, 0, GRect(ix, cr.origin.y + cr.size.h - (tall ? 22 : 19), iw, 17),
                   HOME_IS_ROUND ? GTextAlignmentCenter : GTextAlignmentLeft, csub);
    } else if (w->style == PUI_WSTYLE_GRAPH && w->mini_slot >= 0 &&
               w->mini_slot < (int8_t)s_home.mini_graph_count) {
      bool has_sub = (w->sub[0] != '\0' || w->sub2[0] != '\0');
      int16_t sub_h = has_sub ? (HOME_IS_LARGE ? 19 : 15) : 0;
#if HOME_IS_LARGE
      if (has_icon && !has_sub && cr.size.h >= 68) {
        pui_draw_icon(ctx, GRect(tx, cr.origin.y + (cr.size.h - 24) / 2, 24, 24),
                      w->icon_id, w->icon_hash, w->color, sel);
        tx = (int16_t)(tx + 28);
      }
#endif
      int16_t tw = (int16_t)(ix + iw - tx);
      draw_card_hdr(ctx, tx, tw, w->title, (int16_t)(cr.origin.y + 1), 1, cfg,
                    w->val, (int16_t)(cr.origin.y + 1), 1, 17, 68, accent);
      int16_t gh = (int16_t)(cr.size.h - 19 - sub_h - (has_sub ? 1 : 3));
      if (gh < 12) gh = 12;
      draw_home_mini_graph(ctx, &s_home.mini_graphs[w->mini_slot],
                           GRect(tx, cr.origin.y + 18, tw, gh));
      if (has_sub) {
        draw_sub_pair(ctx, ix, iw, (int16_t)(cr.origin.y + cr.size.h), w, sel, csub, cfg,
                      HOME_IS_LARGE ? 3 : 1, HOME_IS_LARGE);
      }
    } else {
      if (has_icon) {
        pui_draw_icon(ctx, GRect(tx, cr.origin.y + (cr.size.h - 24) / 2, 24, 24),
                      w->icon_id, w->icon_hash, w->color, sel);
        tx = (int16_t)(tx + 28);
      }
      int16_t tw = (int16_t)(ix + iw - tx);
      bool long_val = strlen(w->val) > 8;
      draw_card_hdr(ctx, tx, tw, w->title, (int16_t)(cr.origin.y + 2), 1, cfg,
                    w->val, (int16_t)(cr.origin.y + (long_val ? 2 : 0)),
                    long_val ? 1 : 3, long_val ? 16 : 22, 58, accent);
      if (w->bar_pct >= 0) {
        draw_home_bar(ctx, GRect(tx, cr.origin.y + cr.size.h - 10, tw, 6),
                      w->bar_pct, 2, GColorBlack, cfg, accent);
      } else {
        draw_sub_pair(ctx, tx, tw, (int16_t)(cr.origin.y + cr.size.h), w, sel, csub, cfg,
                      HOME_IS_LARGE ? 3 : 1, HOME_IS_LARGE);
      }
    }
    y = (int16_t)(y + card_h + gap);
  }

#if !HOME_IS_ROUND
  if (s_home.count > visible && deck_h > 16) {
    int16_t thumb_h = (int16_t)(deck_h * visible / s_home.count);
    if (thumb_h < 10) thumb_h = 10;
    int16_t thumb_y = (int16_t)(deck_top_y + (deck_h - thumb_h) * first / (s_home.count - visible));
    fill_r(ctx, GRect(b.size.w - 3, deck_top_y, 2, deck_h), 0, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
    fill_r(ctx, GRect(b.size.w - 3, thumb_y, 2, thumb_h), 1, PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
  }
#else
  (void)deck_top_y;
#endif

  char foot[24];
  snprintf(foot, sizeof(foot), "%u/%u  HOLD: Deck",
           (unsigned)(s_st.home_sel + 1), (unsigned)s_home.count);
  pui_draw_txt(ctx, foot, 0,
               GRect(pad, b.size.h - (HOME_IS_ROUND ? (HOME_IS_LARGE ? 30 : 28) : 17), b.size.w - 2 * pad, 16),
               GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));

  if (s_st.toast_active) pui_draw_toast(ctx, b, &s_toast);
  schedule_icon_fetch();
  diag_record_draw(t0);
}

static void home_up(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  if (s_home.count == 0) { home_empty_retry(); return; }
  s_st.home_sel = (s_st.home_sel == 0) ? (uint8_t)(s_home.count - 1) : (uint8_t)(s_st.home_sel - 1);
  if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
}

static void home_dn(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  if (s_home.count == 0) { home_empty_retry(); return; }
  s_st.home_sel = (uint8_t)((s_st.home_sel + 1) % s_home.count);
  if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
}

static void home_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
#if PUI_MULTI_BLE_BOARDS
  if (ble_multi_active() && pui_transport_state() != PUI_LINK_READY) {
    send_pui_open("/", true);
    return;
  }
#endif
  if (!require_ready()) return;
  if (s_home.count > 0 && s_st.home_sel < s_home.count && s_home.widgets[s_st.home_sel].path[0]) {
    send_pui_open(s_home.widgets[s_st.home_sel].path, true);
  } else {
    send_pui_open("/", true);
  }
}

static void home_long_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  note_user_activity();
  push_util_menu(UTIL_DECK_EDIT);
}

static void home_clicks(void *ctx) {
  (void)ctx;
  window_single_click_subscribe(BUTTON_ID_UP, home_up);
  window_single_click_subscribe(BUTTON_ID_DOWN, home_dn);
  window_single_click_subscribe(BUTTON_ID_SELECT, home_sel);
  window_long_click_subscribe(BUTTON_ID_SELECT, 600, home_long_sel, NULL);
}

#ifdef PUI_HAS_TOUCH
static void home_tap_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed || !s_st.home_win) return;
  note_user_activity();
  GPoint pt = tap_recognizer_get_tap_point(r);
  GRect b = layer_get_bounds(window_get_root_layer(s_st.home_win));
  if (pt.y < (HOME_IS_ROUND ? 42 : 24)) {
    if (pui_transport_state() == PUI_LINK_READY) {
      send_pui_open("/", true);
    } else {
      if (pui_transport_kind() == PUI_XPORT_APPMESSAGE) pui_transport_send_ctl("retry");
      pui_transport_reconnect();
    }
    return;
  }
  if (pt.y >= b.size.h - (HOME_IS_ROUND ? 38 : 24)) {
    push_util_menu(UTIL_DECK_EDIT);
    return;
  }
  for (uint8_t i = 0; i < s_home_hit_n; i++) {
    if (pt.y >= s_home_hits[i].y0 && pt.y <= s_home_hits[i].y1) {
      s_st.home_sel = s_home_hits[i].wi;
      if (s_st.home_layer) layer_mark_dirty(s_st.home_layer);
      home_sel(NULL, NULL);
      return;
    }
  }
  home_sel(NULL, NULL);
}

static void home_swipe_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed) return;
  SwipeDirection d = swipe_recognizer_get_direction(r);
  if (d == SwipeDirection_Up) home_dn(NULL, NULL);
  else if (d == SwipeDirection_Down) home_up(NULL, NULL);
  else if (d == SwipeDirection_Left) {
    if (pui_transport_state() == PUI_LINK_READY) send_pui_open("/", true);
  }
}
#endif

static void home_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_st.home_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_st.home_layer, home_draw);
  layer_add_child(root, s_st.home_layer);
#ifdef PUI_HAS_TOUCH
  window_set_touch_bridge_disabled(w, true);
  window_attach_recognizer(w, tap_recognizer_create(home_tap_cb, NULL));
  window_attach_recognizer(w, swipe_recognizer_create(home_swipe_cb, NULL,
                                                      SwipeDirection_Up | SwipeDirection_Down | SwipeDirection_Left));
#endif
}

static void home_appear(Window *w) {
  (void)w;
  if (pui_transport_state() == PUI_LINK_READY) {
    send_pui_home();
  }
}

static void home_unload(Window *w) {
  (void)w;
  if (s_st.home_layer) { layer_destroy(s_st.home_layer); s_st.home_layer = NULL; }
}

/* ---- Incoming PUI v1 Message Dispatcher ---- */
static __attribute__((noinline)) bool jget_t(const char *o, size_t l, const char *k,
                                             uint8_t ty, pui_jval_t *v) {
  return pui_json_get(o, l, k, v) && v->type == ty;
}

static __attribute__((noinline)) bool jget_path(const char *o, size_t l, char *dst, size_t cap) {
  return pui_json_get_str(o, l, "p", dst, cap) || pui_json_get_str(o, l, "path", dst, cap);
}

static __attribute__((noinline)) bool try_push_modal(const char *p, size_t len) {
  pui_modal_t *m = malloc(sizeof(*m));
  if (!m) return false;
  bool ok = pui_parse_modal(p, len, m);
  if (ok) pui_modal_push(m, on_modal_adjust, on_modal_confirm);
  free(m);
  return ok;
}

static void handle_icons_payload(const char *obj, size_t len) {
  pui_jval_t arr, it, b64;
  if (!jget_t(obj, len, "icons", PUI_J_ARR, &arr)) return;
  size_t cur = 0;
  bool any = false;
  while (pui_json_arr_next(arr.p, arr.len, &cur, &it)) {
    uint32_t h = 0;
    if (it.type != PUI_J_OBJ || !pui_json_get_uint(it.p, it.len, "h", &h)) continue;
    if ((!jget_t(it.p, it.len, "d", PUI_J_STR, &b64) || b64.len < 2) &&
        (!jget_t(it.p, it.len, "b64", PUI_J_STR, &b64) || b64.len < 2)) continue;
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
  char path[36];
  path[0] = '\0';
  pui_json_get_str(obj, len, "path", path, sizeof(path));
  if (!path[0] && fallback_path) copy_str(path, sizeof(path), fallback_path);

  bool cached = false;
  if ((pui_json_get_bool(obj, len, "hit", &cached) && cached) ||
      (pui_json_get_bool(obj, len, "cached", &cached) && cached)) {
    if (path[0] && strcmp(s_screen.path, path) != 0) {
      uint32_t h = 0;
      char *cbuf = malloc(PUI_SCHEMA_MAX_BYTES + 1);
      if (cbuf) {
        if (pui_cache_schema_get(path, &h, cbuf, PUI_SCHEMA_MAX_BYTES + 1) &&
            pui_parse_screen(cbuf, strlen(cbuf), &s_screen)) {
          copy_str(s_screen.path, sizeof(s_screen.path), path);
          s_screen.hash = h;
          show_screen_window();
        }
        free(cbuf);
      }
    }
    pui_jval_t vv;
    if (jget_t(obj, len, "v", PUI_J_OBJ, &vv)) {
      pui_apply_values(vv.p, vv.len, &s_screen, &s_home);
    }
    restore_saved_graph_view(true);
    refresh_active_ui();
    return;
  }

  pui_jval_t sv, vv, wv;
  bool has_s = jget_t(obj, len, "s", PUI_J_OBJ, &sv);
  bool has_v = jget_t(obj, len, "v", PUI_J_OBJ, &vv);
  const char *s_ptr = has_s ? sv.p : obj;
  size_t      s_len = has_s ? sv.len : len;

  if (!path[0] && has_s) {
    pui_json_get_str(s_ptr, s_len, "path", path, sizeof(path));
  }

  uint32_t hash = 0;
  if (!pui_json_get_uint(obj, len, "hash", &hash) && has_s) {
    pui_json_get_uint(s_ptr, s_len, "hash", &hash);
  }
  if (hash == 0) hash = pui_fnv1a(s_ptr, s_len);
  bool skip_cache_put = false;
#if PUI_MULTI_BLE_BOARDS
  if (ble_multi_active() && strcmp(path, "/") == 0) skip_cache_put = true;
#endif
  if (path[0] && !skip_cache_put && s_len <= PUI_SCHEMA_MAX_BYTES) {
    pui_cache_schema_put(path, hash, s_ptr, s_len);
  }

  if (jget_t(s_ptr, s_len, "widgets", PUI_J_ARR, &wv) ||
      jget_t(s_ptr, s_len, "items", PUI_J_ARR, &wv)) {
    if (pui_parse_home(s_ptr, s_len, &s_home)) {
      s_st.home_state = 1u;
      cancel_timer(&s_st.home_retry_timer);
      if (s_st.home_sel >= s_home.count) s_st.home_sel = s_home.count ? (uint8_t)(s_home.count - 1) : 0;
      pui_cache_pins_sync_from_home(&s_home);
      if (has_v) pui_apply_values(vv.p, vv.len, NULL, &s_home);
#if PUI_MULTI_BLE_BOARDS
      if (pui_transport_kind() == PUI_XPORT_BLE) ble_cache_root_from_home(&s_home);
#endif
      refresh_active_ui();
    } else {
      diag_record_err(&s_st.d_err_parse, "parse_home");
    }
    return;
  }

  if (only_if_visible && (!s_st.scr_win || strcmp(s_screen.path, path) != 0)) return;

  if (pui_parse_screen(s_ptr, s_len, &s_screen)) {
    if (path[0]) copy_str(s_screen.path, sizeof(s_screen.path), path);
    s_screen.hash = hash;
    if (has_v) pui_apply_values(vv.p, vv.len, &s_screen, &s_home);
#if PUI_MULTI_BLE_BOARDS
    if (pui_transport_kind() == PUI_XPORT_BLE && s_screen.kind == PUI_KIND_MENU &&
        strcmp(path, "/") == 0) {
      ble_cache_root_from_menu(&s_screen.u.menu);
      if (ble_multi_active()) {
        if (s_st.ble_in_bmenu) {
          int8_t act = pui_transport_ble_active_board();
          if (act >= 0) {
            copy_str(s_screen.u.menu.title, sizeof(s_screen.u.menu.title),
                     pui_cache_boards_get()->items[act].name);
            snprintf(s_screen.path, sizeof(s_screen.path), "/%u", (unsigned)act);
          }
        } else {
          ble_build_unified_root(&s_screen.u.menu);
          return;
        }
      }
    }
#endif
    restore_saved_graph_view(true);
    show_screen_window();
    refresh_active_ui();
  } else {
    diag_record_err(&s_st.d_err_parse, "parse_scr");
  }
}

static void vibe_pat(const char *p) {
  if (strcmp(p, "double") == 0) vibes_double_pulse();
  else if (strcmp(p, "long") == 0) vibes_long_pulse();
  else vibes_short_pulse();
}

static void handle_toast_obj(const char *obj, size_t len) {
  pui_toast_t t;
  if (pui_parse_toast(obj, len, &t)) show_toast(t.text, t.color, t.duration_ms);
}

static void handle_vibe_payload(const char *obj, size_t len) {
  char p[12] = {0};
  if (!pui_json_get_str(obj, len, "pat", p, sizeof(p)) &&
      !pui_json_get_str(obj, len, "p", p, sizeof(p))) {
    pui_json_get_str(obj, len, "pattern", p, sizeof(p));
  }
  vibe_pat(p);
}

static void apply_act_patch(const char *p, size_t len, uint32_t rid) {
  if (s_graph_snap && s_graph_snap_path[0] &&
      strcmp(s_screen.path, s_graph_snap_path) != 0) {
    char pp[36] = {0};
    if (jget_path(p, len, pp, sizeof(pp)) && strcmp(pp, s_graph_snap_path) == 0) {
      if (pui_apply_graph_patch(p, len, s_graph_snap)) {
        pui_modal_notify_graph_updated();
      }
    }
  }
  uint8_t ch = pui_apply_patch(p, len, &s_screen, &s_home);
  if (ch & PUI_PATCH_GRAPH) {
    on_graph_patch_arrived();
  } else if (rid && rid == s_st.g_rpc_id) {
    s_st.g_inflight = false;
  }
  if (ch) refresh_active_ui();
}

static bool json_has_any(const char *p, size_t len, const char * const *keys, uint8_t n) {
  pui_jval_t tmp;
  for (uint8_t i = 0; i < n; i++) {
    if (pui_json_get(p, len, keys[i], &tmp)) return true;
  }
  return false;
}

static void handle_event_topic(const char *topic, const char *data, size_t dlen) {
  if (strncmp(topic, "pui.", 4) != 0) return;
  const char *sub = topic + 4;
  if (strcmp(sub, "patch") == 0) {
    if (s_st.saved_gpath[0] && strcmp(s_screen.path, s_st.saved_gpath) != 0) {
      char pp[36] = {0};
      uint32_t gage = 1u;
      int32_t gpan = 1;
      if (jget_path(data, dlen, pp, sizeof(pp)) &&
          strcmp(pp, s_st.saved_gpath) == 0 &&
          pui_json_get_uint(data, dlen, "gage", &gage) && gage == 0u &&
          pui_json_get_int(data, dlen, "gpan", &gpan) && gpan == 0) {
        reset_saved_graph_viewport();
      }
    }
    apply_act_patch(data, dlen, 0u);
  } else if (strcmp(sub, "replace") == 0) {
    handle_screen_payload(data, dlen, NULL, true);
  } else if (strcmp(sub, "tree") == 0) {
    pui_jval_t wv;
    if (jget_t(data, dlen, "widgets", PUI_J_ARR, &wv) ||
        jget_t(data, dlen, "items", PUI_J_ARR, &wv)) {
      handle_screen_payload(data, dlen, "home", false);
    } else {
      if (s_st.scr_win) {
        if (strcmp(s_screen.path, "/") == 0 && strcmp(s_nav.want_path, "/") == 0) {
          if (pui_json_get(data, dlen, "rows", &wv) || pui_json_get(data, dlen, "s", &wv)) {
            handle_screen_payload(data, dlen, "/", true);
          } else {
            send_pui_open("/", false);
          }
        }
      } else {
        send_pui_home();
      }
    }
  } else if (strcmp(sub, "home") == 0) {
    handle_screen_payload(data, dlen, "home", false);
  } else if (strcmp(sub, "modal") == 0) {
    try_push_modal(data, dlen);
  } else if (strcmp(sub, "toast") == 0) {
    handle_toast_obj(data, dlen);
  } else if (strcmp(sub, "vibe") == 0) {
    handle_vibe_payload(data, dlen);
  } else if (strcmp(sub, "icons") == 0) {
    handle_icons_payload(data, dlen);
  }
}

static void on_pui_rx(const char *json, size_t len) {
  if (!json || len < 2) return;

  char evt[28];
  if (pui_json_get_str(json, len, "evt", evt, sizeof(evt))) {
    pui_jval_t dv;
    bool has_d = jget_t(json, len, "data", PUI_J_OBJ, &dv);
    handle_event_topic(evt, has_d ? dv.p : json, has_d ? dv.len : len);
    return;
  }

  uint32_t rid = 0;
  if (pui_json_get_uint(json, len, "id", &rid)) {
    if (s_st.d_last_rpc_id && rid == s_st.d_last_rpc_id) {
      s_st.d_last_rpc_id = 0;
      return;
    }

    bool ok = true;
    pui_json_get_bool(json, len, "ok", &ok);
    rpc_kind_t rkind = RPC_NONE;
    char rpath[PUI_W_PATH_CAP + 4];
    rpath[0] = '\0';
    uint32_t rsent_ms = 0;
    bool known = rpc_take(rid, &rkind, rpath, &rsent_ms);
    if (known && rkind != RPC_NONE) {
      uint32_t rtt = elapsed_ms(now_ms_approx(), rsent_ms);
      if (rtt <= 30000u) {
        s_st.d_rtt_sum += rtt;
        if (s_st.d_rtt_cnt < 0xFFFFu) s_st.d_rtt_cnt++;
        if (rtt > s_st.d_rtt_max) s_st.d_rtt_max = (uint16_t)rtt;
      }
    }

    if (!ok) {
      diag_record_err(&s_st.d_err_parse, "rpc_err");
      pui_jval_t ev;
      char err_msg[36] = {0};
      if (jget_t(json, len, "error", PUI_J_OBJ, &ev)) {
        if (!pui_json_get_str(ev.p, ev.len, "message", err_msg, sizeof(err_msg))) {
          pui_json_get_str(ev.p, ev.len, "code", err_msg, sizeof(err_msg));
        }
      }
      if (rkind == RPC_HOME && s_home.count == 0) {
        s_st.home_state = 2u;
        cancel_timer(&s_st.home_retry_timer);
        if (!s_st.is_idle && pui_transport_state() == PUI_LINK_READY) {
          s_st.home_retry_timer = app_timer_register(5000, home_retry_cb, NULL);
        }
        refresh_active_ui();
      }
      show_toast(err_msg[0] ? err_msg : "RPC error", PUI_COLOR_RED, 2000);
      return;
    }

    pui_jval_t res, tmp;
    if (!jget_t(json, len, "result", PUI_J_OBJ, &res)) {
      if (known) diag_record_err(&s_st.d_err_parse, "rpc_err");
      return;
    }

    if (jget_t(res.p, res.len, "modal", PUI_J_OBJ, &tmp)) {
      try_push_modal(tmp.p, tmp.len);
    }
    if (pui_json_get(res.p, res.len, "toast", &tmp)) {
      if (tmp.type == PUI_J_OBJ) {
        handle_toast_obj(tmp.p, tmp.len);
      } else if (tmp.type == PUI_J_STR) {
        char tb[44];
        if (pui_json_val_str(&tmp, tb, sizeof(tb))) show_toast(tb, PUI_COLOR_GREEN, 1600);
      }
    }
    if (pui_json_get(res.p, res.len, "vibe", &tmp)) {
      if (tmp.type == PUI_J_OBJ) {
        handle_vibe_payload(tmp.p, tmp.len);
      } else if (tmp.type == PUI_J_STR) {
        char vp[12] = {0};
        if (pui_json_val_str(&tmp, vp, sizeof(vp))) vibe_pat(vp);
      }
    }

    if (rkind == RPC_ACT) {
      bool loading = false;
      pui_json_get_bool(res.p, res.len, "loading", &loading);
      if (loading) {
        pui_graph_t *g = active_graph(false);
        if (g) {
          g->loading = true;
          graph_arm_load_timeout();
          refresh_active_ui();
        }
        return;
      }
      static const char * const k_act_scr[4] = { "rows", "els", "el", "s" };
      char open_path[36] = {0};
      if (jget_t(res.p, res.len, "patch", PUI_J_OBJ, &tmp)) {
        apply_act_patch(tmp.p, tmp.len, rid);
      } else if (pui_json_get_str(res.p, res.len, "open", open_path, sizeof(open_path)) && open_path[0]) {
        send_pui_open(open_path, true);
      } else if (try_push_modal(res.p, res.len)) {
        /* modal pushed */
      } else if (json_has_any(res.p, res.len, k_act_scr, 4)) {
        handle_screen_payload(res.p, res.len, rpath[0] ? rpath : NULL, false);
      } else {
        apply_act_patch(res.p, res.len, rid);
      }
      return;
    }

    static const char * const k_unk_scr[4] = { "s", "kind", "widgets", "items" };
    if (rkind == RPC_ICONS || pui_json_get(res.p, res.len, "icons", &tmp)) {
      handle_icons_payload(res.p, res.len);
    } else if (rkind == RPC_WIDGETS) {
      if (!s_catalog) s_catalog = calloc(1, sizeof(*s_catalog));
      if (s_catalog && pui_parse_widget_catalog(res.p, res.len, s_catalog)) refresh_active_ui();
    } else if (rkind == RPC_HOME) {
      handle_screen_payload(res.p, res.len, "home", false);
    } else if (rkind == RPC_OPEN) {
      char opath[36] = {0};
      if (!pui_json_get_str(res.p, res.len, "path", opath, sizeof(opath)) && rpath[0]) {
        copy_str(opath, sizeof(opath), rpath);
      }
      const char *chk_path = opath;
#if PUI_MULTI_BLE_BOARDS
      if (s_st.ble_in_bmenu && strcmp(opath, "/") == 0 && rpath[0] == '/' && rpath[1] >= '0' && rpath[1] <= '9') {
        chk_path = rpath;
      }
#endif
      if (pui_nav_accept_open(&s_nav, rid, chk_path)) {
        cancel_timer(&s_st.open_timer);
        handle_screen_payload(res.p, res.len, opath[0] ? opath : NULL, false);
      }
    } else if (!known && json_has_any(res.p, res.len, k_unk_scr, 4)) {
      handle_screen_payload(res.p, res.len, NULL, false);
    }
    return;
  }

  if (pui_json_get_str(json, len, "op", evt, sizeof(evt))) {
    handle_event_topic(evt, json, len);
  }
}

static void on_link_state(pui_link_state_t st, pui_xport_kind_t kind) {
  (void)kind;
  if (st == PUI_LINK_READY) {
#if PUI_MULTI_BLE_BOARDS
    if (kind == PUI_XPORT_BLE && s_st.ble_pend_board >= 0 &&
        pui_transport_ble_active_board() == s_st.ble_pend_board) {
      char ppath[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
      copy_str(ppath, sizeof(ppath), s_st.ble_pend_path);
      bool pbmenu = s_st.ble_pend_bmenu;
      int8_t pb = s_st.ble_pend_board;
      s_st.ble_pend_board = -1;
      s_st.ble_pend_bmenu = false;
      s_st.ble_in_bmenu = pbmenu;
      char nav_p[PUI_W_PATH_CAP + (PUI_PATH_EXTRA ? 4 : 0)];
      if (pbmenu) snprintf(nav_p, sizeof(nav_p), "/%u", (unsigned)pb);
      else copy_str(nav_p, sizeof(nav_p), ppath);
      send_pui_open_raw(ppath, nav_p, false);
      if (!s_st.d_timer) {
        s_st.d_timer = app_timer_register(s_st.d_urgent ? DIAG_DEBOUNCE_MS : DIAG_PERIOD_MS,
                                          diag_timer_cb, NULL);
      }
      refresh_active_ui();
      return;
    }
    if (kind != PUI_XPORT_BLE) {
      s_st.ble_pend_board = -1;
      s_st.ble_in_bmenu = false;
    }
#endif
    if (s_st.scr_win && s_nav.want_path[0]) {
      send_pui_open(s_nav.want_path, false);
    } else {
      send_pui_home();
    }
    if (!s_st.d_timer) {
      s_st.d_timer = app_timer_register(s_st.d_urgent ? DIAG_DEBOUNCE_MS : DIAG_PERIOD_MS,
                                        diag_timer_cb, NULL);
    }
  } else {
#if PUI_MULTI_BLE_BOARDS
    if (kind == PUI_XPORT_BLE && st == PUI_LINK_ERROR && s_st.ble_pend_board >= 0) {
      s_st.ble_pend_board = -1;
      s_st.ble_pend_bmenu = false;
      show_toast("Board offline", PUI_COLOR_RED, 2000);
    }
#endif
    cancel_timer(&s_st.d_timer);
    cancel_timer(&s_st.open_timer);
    cancel_timer(&s_st.home_retry_timer);
  }
  refresh_active_ui();
}

static void init(void) {
#if defined(PBL_TOUCH) && defined(_PBL_API_EXISTS_app_touch_navigation_enable)
  app_touch_navigation_enable(true);
#endif
#if PUI_MULTI_BLE_BOARDS
  s_st.ble_pend_board = -1;
#endif
  pui_cache_init();

  uint32_t h = 0;
  char *cbuf = malloc(PUI_SCHEMA_MAX_BYTES + 1);
  if (cbuf) {
    if (pui_cache_schema_get("home", &h, cbuf, PUI_SCHEMA_MAX_BYTES + 1)) {
      pui_parse_home(cbuf, strlen(cbuf), &s_home);
    }
    free(cbuf);
  }

  s_st.home_win = window_create();
  window_set_background_color(s_st.home_win, GColorBlack);
  window_set_click_config_provider(s_st.home_win, home_clicks);
  window_set_window_handlers(s_st.home_win, (WindowHandlers){
    .load   = home_load,
    .appear = home_appear,
    .unload = home_unload,
  });
  window_stack_push(s_st.home_win, true);

  pui_transport_init(on_pui_rx, on_link_state);
  note_user_activity();
}

static void deinit(void) {
  cancel_timer(&s_st.idle_timer);
  cancel_timer(&s_st.d_timer);
  cancel_timer(&s_st.open_timer);
  cancel_timer(&s_st.menu_open_timer);
  cancel_timer(&s_st.home_retry_timer);
  graph_stop_nav();
  cancel_timer(&s_st.toast_timer);
  cancel_timer(&s_st.icon_timer);
  pui_modal_close();
  free_graph_snap();
  pui_transport_send_ctl("bye");
  pui_transport_deinit();
  if (s_st.home_win) { window_destroy(s_st.home_win); s_st.home_win = NULL; }
}

int main(void) {
  init();
  app_event_loop();
  deinit();
  return 0;
}
