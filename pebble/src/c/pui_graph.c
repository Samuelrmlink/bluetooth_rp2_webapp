#include "pui_graph.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void pui_graph_compute_rect(const pui_graph_box_t *box,
                            int16_t screen_w, int16_t screen_h,
                            int16_t cur_y, bool is_round,
                            int16_t *rx, int16_t *ry, int16_t *rw, int16_t *rh) {
  int16_t pad_x = is_round ? 22 : 6;
  int16_t x, y, w, h;

  if (box && box->use_rect && box->w > 0 && box->h > 0) {
    x = (int16_t)((int32_t)box->x * screen_w / 1000);
    y = (int16_t)((int32_t)box->y * screen_h / 1000);
    w = (int16_t)((int32_t)box->w * screen_w / 1000);
    h = (int16_t)((int32_t)box->h * screen_h / 1000);
  } else {
    uint8_t pct = (box && box->h_pct > 0) ? box->h_pct : 45;
    x = pad_x;
    y = cur_y;
    w = (int16_t)(screen_w - 2 * pad_x);
    h = (int16_t)((int32_t)screen_h * pct / 100);
  }

  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (w < 16) w = 16;
  if (h < 16) h = 16;
  if (x + w > screen_w) w = (int16_t)(screen_w - x);
  if (y + h > screen_h) h = (int16_t)(screen_h - y);

  if (rx) *rx = x;
  if (ry) *ry = y;
  if (rw) *rw = w;
  if (rh) *rh = h;
}

bool pui_graph_fill_hit(uint8_t fill, int16_t x, int16_t y, bool is_color) {
  uint8_t effective = fill;
  if (effective == PUI_GFILL_SOLID && !is_color) {
    /* Auto-fallback to checker_50 on 1-bit B&W so curves/grid stay legible */
    effective = PUI_GFILL_CHECKER_50;
  }
  switch (effective) {
    case PUI_GFILL_CHECKER_50: return (((x + y) & 1) == 0);
    case PUI_GFILL_CHECKER_25: return (((x & 1) == 0) && ((y & 1) == 0));
    case PUI_GFILL_HATCH_DIAG: return (((x + y) & 3) == 0);
    case PUI_GFILL_HATCH_VERT: return ((x & 1) == 0);
    case PUI_GFILL_SOLID:      return true;
    default:                   return false;
  }
}

bool pui_graph_dash_on(uint8_t dash, uint16_t step) {
  if (dash == 0) return true;
  uint8_t on_px = pui_dash_on(dash);
  uint8_t gap_px = pui_dash_gap(dash);
  if (gap_px == 0) return true;
  uint16_t period = (uint16_t)(on_px + gap_px);
  return (step % period) < on_px;
}

#ifndef PUI_HOST_TEST

typedef struct {
  GBitmap       *fb;
  GBitmapFormat  fmt;
  bool           is_8bit;
  int16_t        fb_w;
  int16_t        fb_h;
  int16_t        clip_x0;
  int16_t        clip_y0;
  int16_t        clip_x1;
  int16_t        clip_y1;
} fb_ctx_t;

static inline uint8_t bw_pixel_from_argb(uint8_t argb) {
  if (argb == PUI_COLOR_CLEAR || argb == PUI_COLOR_BLACK) return 0;
  unsigned r = (unsigned)((argb >> 4) & 3u);
  unsigned g = (unsigned)((argb >> 2) & 3u);
  unsigned b = (unsigned)(argb & 3u);
  return (r + g + b) >= 2u ? 1u : 0u;
}

#ifdef PBL_BW
#define FB_IS_8BIT(f) (false)
#else
#define FB_IS_8BIT(f) ((f)->is_8bit)
#endif

static inline void row_put_px(GBitmapDataRowInfo row, bool is_8bit, int16_t x, uint8_t color_argb, uint8_t bw_bit) {
  if (is_8bit) {
    row.data[x] = color_argb;
  } else {
    uint8_t bit = (uint8_t)(1u << (x & 7));
    if (bw_bit) row.data[x >> 3] |= bit;
    else row.data[x >> 3] &= (uint8_t)~bit;
  }
}

static inline void fb_put_pixel(const fb_ctx_t *f, int16_t x, int16_t y, uint8_t color_argb) {
  if (color_argb == PUI_COLOR_CLEAR) return;
  if (x < f->clip_x0 || x >= f->clip_x1 || y < f->clip_y0 || y >= f->clip_y1) return;
  if (x < 0 || x >= f->fb_w || y < 0 || y >= f->fb_h) return;

  GBitmapDataRowInfo row = gbitmap_get_data_row_info(f->fb, y);
  if (x < row.min_x || x > row.max_x) return;
  row_put_px(row, FB_IS_8BIT(f), x, color_argb, bw_pixel_from_argb(color_argb));
}

/* Scanline-batched solid fill (1 gbitmap_get_data_row_info per row instead of per pixel!) */
static void fb_fill_rect_solid(const fb_ctx_t *f, int16_t x0, int16_t y0,
                               int16_t x1, int16_t y1, uint8_t color) {
  if (color == PUI_COLOR_CLEAR) return;
  if (x0 < f->clip_x0) x0 = f->clip_x0;
  if (y0 < f->clip_y0) y0 = f->clip_y0;
  if (x1 > f->clip_x1) x1 = f->clip_x1;
  if (y1 > f->clip_y1) y1 = f->clip_y1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > f->fb_w) x1 = f->fb_w;
  if (y1 > f->fb_h) y1 = f->fb_h;
  if (x0 >= x1 || y0 >= y1) return;

  uint8_t bw = bw_pixel_from_argb(color);
  for (int16_t y = y0; y < y1; y++) {
    GBitmapDataRowInfo row = gbitmap_get_data_row_info(f->fb, y);
    int16_t rx0 = x0 > row.min_x ? x0 : row.min_x;
    int16_t rx1 = x1 <= row.max_x ? x1 : (int16_t)(row.max_x + 1);
    if (rx0 >= rx1) continue;
    if (FB_IS_8BIT(f)) {
      memset(row.data + rx0, color, (size_t)(rx1 - rx0));
    } else {
      for (int16_t x = rx0; x < rx1; x++) row_put_px(row, false, x, color, bw);
    }
  }
}

/* Scanline-batched pattern fill (1 row lookup per scanline) */
static void fb_fill_rect_pattern(const fb_ctx_t *f, int16_t x0, int16_t y0,
                                 int16_t x1, int16_t y1, uint8_t fill,
                                 uint8_t color, bool is_color) {
  if (fill == PUI_GFILL_NONE || color == PUI_COLOR_CLEAR) return;
  if (fill == PUI_GFILL_SOLID && is_color) {
    fb_fill_rect_solid(f, x0, y0, x1, y1, color);
    return;
  }
  if (x0 < f->clip_x0) x0 = f->clip_x0;
  if (y0 < f->clip_y0) y0 = f->clip_y0;
  if (x1 > f->clip_x1) x1 = f->clip_x1;
  if (y1 > f->clip_y1) y1 = f->clip_y1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > f->fb_w) x1 = f->fb_w;
  if (y1 > f->fb_h) y1 = f->fb_h;
  if (x0 >= x1 || y0 >= y1) return;

  uint8_t bw = bw_pixel_from_argb(color);
  for (int16_t y = y0; y < y1; y++) {
    GBitmapDataRowInfo row = gbitmap_get_data_row_info(f->fb, y);
    int16_t rx0 = x0 > row.min_x ? x0 : row.min_x;
    int16_t rx1 = x1 <= row.max_x ? x1 : (int16_t)(row.max_x + 1);
    for (int16_t x = rx0; x < rx1; x++) {
      if (pui_graph_fill_hit(fill, x, y, is_color)) {
        row_put_px(row, FB_IS_8BIT(f), x, color, bw);
      }
    }
  }
}

static void fb_draw_hline_dashed(const fb_ctx_t *f, int16_t x0, int16_t x1,
                                 int16_t y, uint8_t color, uint8_t dash) {
  if (color == PUI_COLOR_CLEAR || y < f->clip_y0 || y >= f->clip_y1 || y < 0 || y >= f->fb_h) return;
  GBitmapDataRowInfo row = gbitmap_get_data_row_info(f->fb, y);
  int16_t sx0 = x0;
  if (x0 < f->clip_x0) x0 = f->clip_x0;
  if (x1 > f->clip_x1) x1 = f->clip_x1;
  if (x0 < row.min_x) x0 = row.min_x;
  if (x1 > row.max_x + 1) x1 = (int16_t)(row.max_x + 1);
  if (x0 >= x1) return;

  uint8_t bw = bw_pixel_from_argb(color);
  if (dash == 0 && FB_IS_8BIT(f)) {
    memset(row.data + x0, color, (size_t)(x1 - x0));
    return;
  }
  uint16_t step = (uint16_t)(x0 - sx0);
  for (int16_t x = x0; x < x1; x++, step++) {
    if (pui_graph_dash_on(dash, step)) {
      row_put_px(row, FB_IS_8BIT(f), x, color, bw);
    }
  }
}

static void fb_draw_vline_dashed(const fb_ctx_t *f, int16_t x, int16_t y0,
                                 int16_t y1, uint8_t color, uint8_t dash) {
  if (color == PUI_COLOR_CLEAR || x < f->clip_x0 || x >= f->clip_x1 || x < 0 || x >= f->fb_w) return;
  uint16_t step = 0;
  uint8_t bw = bw_pixel_from_argb(color);
  for (int16_t y = y0; y < y1; y++, step++) {
    if (y < f->clip_y0 || y >= f->clip_y1 || y < 0 || y >= f->fb_h) continue;
    if (pui_graph_dash_on(dash, step)) {
      GBitmapDataRowInfo row = gbitmap_get_data_row_info(f->fb, y);
      if (x >= row.min_x && x <= row.max_x) {
        row_put_px(row, FB_IS_8BIT(f), x, color, bw);
      }
    }
  }
}

static void fb_draw_line_styled(const fb_ctx_t *f, int16_t x0, int16_t y0,
                                int16_t x1, int16_t y1, uint8_t color,
                                uint8_t dash, bool thick, uint16_t *step_io) {
  int16_t dx = (int16_t)abs(x1 - x0);
  int16_t sx = (x0 < x1) ? 1 : -1;
  int16_t dy = (int16_t)-abs(y1 - y0);
  int16_t sy = (y0 < y1) ? 1 : -1;
  int16_t err = (int16_t)(dx + dy);
  uint16_t step = step_io ? *step_io : 0;

  for (;;) {
    if (pui_graph_dash_on(dash, step)) {
      fb_put_pixel(f, x0, y0, color);
      if (thick) {
        fb_put_pixel(f, x0, (int16_t)(y0 + 1), color);
        fb_put_pixel(f, (int16_t)(x0 + 1), y0, color);
      }
    }
    step++;
    if (x0 == x1 && y0 == y1) break;
    int16_t e2 = (int16_t)(2 * err);
    if (e2 >= dy) { err = (int16_t)(err + dy); x0 = (int16_t)(x0 + sx); }
    if (e2 <= dx) { err = (int16_t)(err + dx); y0 = (int16_t)(y0 + sy); }
  }
  if (step_io) *step_io = step;
}

static void fb_draw_dot_3x3(const fb_ctx_t *f, int16_t cx, int16_t cy, uint8_t color) {
  for (int16_t dy = -1; dy <= 1; dy++) {
    for (int16_t dx = -1; dx <= 1; dx++) {
      fb_put_pixel(f, (int16_t)(cx + dx), (int16_t)(cy + dy), color);
    }
  }
}

static inline int16_t series_x(int16_t px, int16_t pw, uint8_t idx, uint8_t count) {
  if (count <= 1) return (int16_t)(px + pw / 2);
  return (int16_t)(px + (int32_t)idx * (pw - 1) / (count - 1));
}

static inline int16_t series_y(int16_t py, int16_t ph, uint8_t val_0_255) {
  return (int16_t)(py + ph - 1 - (int32_t)val_0_255 * (ph - 1) / 255);
}

/* Compute visible [start, vis] slice inside s->pts[0..s->count-1] for Zoom/Pan */
static void series_viewport(const pui_graph_t *g, uint8_t total,
                            uint8_t *start_out, uint8_t *vis_out) {
  if (total == 0) { *start_out = 0; *vis_out = 0; return; }
  uint8_t vis = total;
  if (g->nav_enabled && g->view_count > 0 && g->view_count < total) {
    vis = g->view_count;
  }
  if (vis < 2 && total >= 2) vis = 2;
  uint16_t max_pan = (total > vis) ? (uint16_t)(total - vis) : 0;
  uint16_t pan = g->nav_enabled ? g->pan_offset : 0;
  if (pan > max_pan) pan = max_pan;
  *start_out = (uint8_t)(total - vis - pan);
  *vis_out = vis;
}

/* Reusable static scanline buffer for ultra-fast area fill (zero stack impact!) */
#ifdef PBL_DISPLAY_WIDTH
#define PUI_GRAPH_MAX_W PBL_DISPLAY_WIDTH
#else
#define PUI_GRAPH_MAX_W 260
#endif
static int16_t s_col_top[PUI_GRAPH_MAX_W];

static uint32_t samples_to_secs(uint32_t samples, uint32_t dt_ms) {
  if (dt_ms == 1000u) return samples;
  return (samples / 1000u) * dt_ms + ((samples % 1000u) * dt_ms + 500u) / 1000u;
}

static int16_t scale_u32_px(uint32_t num, int16_t px_w, uint32_t den) {
  if (den == 0u || px_w <= 0) return 0;
  while (den > 1000000u) {
    num >>= 4;
    den >>= 4;
  }
  return (int16_t)((num * (uint32_t)px_w) / den);
}

static void fmt_dur_hms(uint32_t secs, bool minus, char *buf, size_t cap) {
  const char *p = minus ? "-" : "";
  if (secs >= 3600u) {
    uint32_t hrs = secs / 3600u;
    uint32_t mins = (secs % 3600u) / 60u;
    snprintf(buf, cap, "%s%luh%02lum", p, (unsigned long)hrs, (unsigned long)mins);
  } else if (secs >= 60u) {
    snprintf(buf, cap, "%s%lum%02lus", p, (unsigned long)(secs / 60u), (unsigned long)(secs % 60u));
  } else {
    snprintf(buf, cap, "%s%lus", p, (unsigned long)secs);
  }
}

static void fmt_span_lbl(uint32_t samples, uint32_t dt_ms, bool is_offset, char *buf, size_t cap) {
  if (is_offset && samples == 0u) { snprintf(buf, cap, "LIVE"); return; }
  if (dt_ms > 0u) {
    fmt_dur_hms(samples_to_secs(samples, dt_ms), true, buf, cap);
  } else {
    if (is_offset) snprintf(buf, cap, "-%lu", (unsigned long)samples);
    else snprintf(buf, cap, "%lu pts", (unsigned long)samples);
  }
}

static void draw_graph_core(GContext *ctx, const pui_graph_t *g,
                            int16_t gx, int16_t gy, int16_t gw, int16_t gh, bool draw_labels) {
  bool is_color = PBL_IF_COLOR_ELSE(true, false);

  /* Inner plot area (1px border inset) */
  int16_t px = (int16_t)(gx + 1);
  int16_t py = (int16_t)(gy + 1);
  int16_t pw = (int16_t)(gw - 2);
  int16_t ph = (int16_t)(gh - 2);
  if (pw < 4 || ph < 4) return;

  uint8_t mask = g->series_mask ? g->series_mask : 0x1Fu;
  uint8_t max_total = 0;
  for (uint8_t si = 0; si < g->series_count && si < PUI_GRAPH_MAX_SERIES; si++) {
    if ((mask & (1u << si)) && g->series[si].count > max_total) {
      max_total = g->series[si].count;
    }
  }

  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (fb) {
    GRect fb_b = gbitmap_get_bounds(fb);
    GBitmapFormat fmt = gbitmap_get_format(fb);
    fb_ctx_t fc = {
      .fb      = fb,
      .fmt     = fmt,
      .is_8bit = (fmt == GBitmapFormat8Bit || fmt == GBitmapFormat8BitCircular),
      .fb_w    = fb_b.size.w,
      .fb_h    = fb_b.size.h,
      .clip_x0 = gx,
      .clip_y0 = gy,
      .clip_x1 = (int16_t)(gx + gw),
      .clip_y1 = (int16_t)(gy + gh),
    };

    /* 1. Background */
    if (g->bg_color != PUI_COLOR_CLEAR) {
      fb_fill_rect_solid(&fc, gx, gy, (int16_t)(gx + gw), (int16_t)(gy + gh), g->bg_color);
    }

    /* 2. Vertical shaded bands */
    for (uint8_t i = 0; i < g->band_count && i < PUI_GRAPH_MAX_BANDS; i++) {
      const pui_graph_band_t *b = &g->bands[i];
      if (b->x1 <= b->x0 || b->fill == PUI_GFILL_NONE) continue;
      int16_t bx0 = (int16_t)(px + (int32_t)b->x0 * pw / 1000);
      int16_t bx1 = (int16_t)(px + (int32_t)b->x1 * pw / 1000);
      fb_fill_rect_pattern(&fc, bx0, py, bx1, (int16_t)(py + ph), b->fill, b->color, is_color);
    }

    /* 3. Customizable gridlines */
    if (g->grid_color != PUI_COLOR_CLEAR) {
      for (uint8_t i = 1; i < g->grid_nx; i++) {
        int16_t lx = (int16_t)(px + (int32_t)i * pw / g->grid_nx);
        fb_draw_vline_dashed(&fc, lx, py, (int16_t)(py + ph), g->grid_color, g->grid_dash);
      }
      for (uint8_t i = 1; i < g->grid_ny; i++) {
        int16_t ly = (int16_t)(py + (int32_t)i * ph / g->grid_ny);
        fb_draw_hline_dashed(&fc, px, (int16_t)(px + pw), ly, g->grid_color, g->grid_dash);
      }
    }

    /* 4. Up to 5 overlaid series (respecting series_mask + Zoom/Pan viewport!) */
    int16_t bottom_y = (int16_t)(py + ph - 1);
    for (uint8_t si = 0; si < g->series_count && si < PUI_GRAPH_MAX_SERIES; si++) {
      if (!(mask & (1u << si))) continue;
      const pui_graph_series_t *s = &g->series[si];
      uint8_t start = 0, vis = 0;
      series_viewport(g, s->count, &start, &vis);
      if (vis == 0) continue;

      const uint8_t *pts = s->pts + start;
      uint8_t col = s->color ? s->color : PUI_COLOR_WHITE;
      uint8_t fcol = s->fill_color ? s->fill_color : col;

      if (s->style == PUI_GST_BARS) {
        int16_t slot_w = (int16_t)(pw / vis);
        if (slot_w < 1) slot_w = 1;
        int16_t bar_w = slot_w > 2 ? (int16_t)(slot_w - 1) : slot_w;
        uint8_t bfill = s->fill ? s->fill : PUI_GFILL_SOLID;
        for (uint8_t i = 0; i < vis; i++) {
          int16_t bx0 = (int16_t)(px + (int32_t)i * pw / vis);
          int16_t bx1 = (int16_t)(bx0 + bar_w);
          if (bx1 > px + pw) bx1 = (int16_t)(px + pw);
          int16_t top_y = series_y(py, ph, pts[i]);
          fb_fill_rect_pattern(&fc, bx0, top_y, bx1, (int16_t)(bottom_y + 1),
                               bfill, fcol, is_color);
          fb_draw_hline_dashed(&fc, bx0, bx1, top_y, col, 0);
        }
        continue;
      }

      /* Scanline-batched area fill beneath curve (1 row lookup per y instead of per pixel!) */
      if (s->fill != PUI_GFILL_NONE && vis >= 2 && pw <= PUI_GRAPH_MAX_W) {
        int16_t min_top = bottom_y + 1;
        for (int16_t k = 0; k < pw; k++) s_col_top[k] = (int16_t)(bottom_y + 1);
        for (uint8_t i = 0; i + 1 < vis; i++) {
          int16_t x0 = series_x(px, pw, i, vis);
          int16_t y0 = series_y(py, ph, pts[i]);
          int16_t x1 = series_x(px, pw, (uint8_t)(i + 1), vis);
          int16_t y1 = series_y(py, ph, pts[i + 1]);
          int16_t span = (int16_t)(x1 - x0);
          for (int16_t x = x0; x <= x1; x++) {
            int16_t col_i = (int16_t)(x - px);
            if (col_i < 0 || col_i >= pw) continue;
            int16_t cy = (span > 0)
                ? (int16_t)(y0 + (int32_t)(y1 - y0) * (x - x0) / span)
                : y0;
            if (cy < s_col_top[col_i]) s_col_top[col_i] = cy;
            if (cy < min_top) min_top = cy;
          }
        }
        if (min_top < py) min_top = py;
        uint8_t bw = bw_pixel_from_argb(fcol);
        for (int16_t y = min_top; y <= bottom_y; y++) {
          if (y < fc.clip_y0 || y >= fc.clip_y1 || y < 0 || y >= fc.fb_h) continue;
          GBitmapDataRowInfo row = gbitmap_get_data_row_info(fc.fb, y);
          int16_t rx0 = px > row.min_x ? px : row.min_x;
          int16_t rx1 = (px + pw) <= row.max_x ? (int16_t)(px + pw) : (int16_t)(row.max_x + 1);
          for (int16_t x = rx0; x < rx1; x++) {
            if (y >= s_col_top[x - px] && pui_graph_fill_hit(s->fill, x, y, is_color)) {
              row_put_px(row, FB_IS_8BIT(&fc), x, fcol, bw);
            }
          }
        }
      }

      /* Curve stroke */
      uint8_t dash = 0;
      bool thick = false;
      bool draw_line = true;
      bool draw_dots = false;
      switch (s->style) {
        case PUI_GST_NONE:
        case PUI_GST_SOLID_1:    dash = 0; break;
        case PUI_GST_SOLID_2:    dash = 0; thick = true; break;
        case PUI_GST_DASHED:     dash = s->dash ? s->dash : pui_dash_pack(4, 2); break;
        case PUI_GST_DOTTED:     dash = pui_dash_pack(1, 2); break;
        case PUI_GST_DOTS:       draw_line = false; draw_dots = true; break;
        case PUI_GST_SOLID_DOTS: dash = 0; draw_dots = true; break;
        case PUI_GST_STEP:       dash = 0; break;
        default: break;
      }

      uint16_t dash_step = 0;
      if (draw_line && vis >= 2) {
        for (uint8_t i = 0; i + 1 < vis; i++) {
          int16_t x0 = series_x(px, pw, i, vis);
          int16_t y0 = series_y(py, ph, pts[i]);
          int16_t x1 = series_x(px, pw, (uint8_t)(i + 1), vis);
          int16_t y1 = series_y(py, ph, pts[i + 1]);
          if (s->style == PUI_GST_STEP) {
            fb_draw_line_styled(&fc, x0, y0, x1, y0, col, dash, false, &dash_step);
            fb_draw_line_styled(&fc, x1, y0, x1, y1, col, dash, false, &dash_step);
          } else {
            fb_draw_line_styled(&fc, x0, y0, x1, y1, col, dash, thick, &dash_step);
          }
        }
      }
      if (draw_dots) {
        for (uint8_t i = 0; i < vis; i++) {
          int16_t x0 = series_x(px, pw, i, vis);
          int16_t y0 = series_y(py, ph, pts[i]);
          fb_draw_dot_3x3(&fc, x0, y0, col);
        }
      }
    }

    /* 5. Dynamic Y-axis reference lines (up to 8) */
    for (uint8_t i = 0; i < g->yline_count && i < PUI_GRAPH_MAX_YLINES; i++) {
      const pui_graph_yline_t *yl = &g->ylines[i];
      uint8_t yn = yl->has_val
          ? pui_graph_quantize_y(yl->val, g->y_min, g->y_max)
          : yl->y_norm;
      int16_t ly = series_y(py, ph, yn);
      uint8_t col = yl->color ? yl->color : PUI_COLOR_WHITE;
      fb_draw_hline_dashed(&fc, px, (int16_t)(px + pw), ly, col, yl->dash);
    }

    /* 6. Crisp 1px outer border + optional 2px viewport scrollbar thumb */
    if (g->border_color != PUI_COLOR_CLEAR) {
      fb_draw_hline_dashed(&fc, gx, (int16_t)(gx + gw), gy, g->border_color, 0);
      fb_draw_hline_dashed(&fc, gx, (int16_t)(gx + gw), (int16_t)(gy + gh - 1), g->border_color, 0);
      fb_draw_vline_dashed(&fc, gx, gy, (int16_t)(gy + gh), g->border_color, 0);
      fb_draw_vline_dashed(&fc, (int16_t)(gx + gw - 1), gy, (int16_t)(gy + gh), g->border_color, 0);
    }
    if (g->nav_enabled && max_total > 2) {
      uint8_t st = 0, vis = 0;
      series_viewport(g, max_total, &st, &vis);
      uint16_t stride = g->stride ? g->stride : 1u;
      uint32_t local_span = (uint32_t)max_total * stride;
      uint32_t tot_hist = (g->total_hist > local_span) ? g->total_hist : local_span;
      uint32_t vis_raw = (uint32_t)vis * stride;
      uint32_t right_age = g->buf_end_age + (uint32_t)(max_total - st - vis) * stride;
      if (vis_raw > 0u && vis_raw < tot_hist && tot_hist > 0u) {
        uint32_t left_pos = (tot_hist > right_age + vis_raw) ? (tot_hist - (right_age + vis_raw)) : 0u;
        int16_t tx0 = (int16_t)(px + scale_u32_px(left_pos, pw, tot_hist));
        int16_t tw  = scale_u32_px(vis_raw, pw, tot_hist);
        if (tw < 8) tw = 8;
        if (tw > pw) tw = pw;
        if (tx0 + tw > px + pw) tx0 = (int16_t)(px + pw - tw);
        uint8_t tcol = (g->nav_mode == 1) ? PUI_COLOR_ORANGE : PUI_COLOR_CYAN;
        fb_draw_hline_dashed(&fc, tx0, (int16_t)(tx0 + tw), (int16_t)(gy + gh - 2), tcol, 0);
        fb_draw_hline_dashed(&fc, tx0, (int16_t)(tx0 + tw), (int16_t)(gy + gh - 1), tcol, 0);
      }
    }

    graphics_release_frame_buffer(ctx, fb);
  }

  if (!draw_labels) return;

  /* 7. Edge labels for Y-axis min/max, Y-lines & Interactive Mode HUD */
  GFont f14 = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  if (g->y_max_lbl[0]) {
    int16_t lw = (int16_t)(strlen(g->y_max_lbl) * 7 + 4);
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, GRect(px + 1, py + 1, lw, 13), 2, GCornersAll);
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
    graphics_draw_text(ctx, g->y_max_lbl, f14, GRect(px + 3, py - 2, lw, 15),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }
  if (g->y_min_lbl[0]) {
    int16_t lw = (int16_t)(strlen(g->y_min_lbl) * 7 + 4);
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, GRect(px + 1, py + ph - 14, lw, 13), 2, GCornersAll);
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
    graphics_draw_text(ctx, g->y_min_lbl, f14, GRect(px + 3, py + ph - 17, lw, 15),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }

  /* Empty graph waiting state (no samples yet) */
  if (max_total == 0) {
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
    graphics_draw_text(ctx, g->loading ? "Loading..." : "Waiting...", f14,
                       GRect(px + 2, py + ph / 2 - 9, pw - 4, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }

  /* Interactive ZOOM / PAN mode pill in top-right corner */
  if (g->nav_enabled && (max_total > 0 || g->loading)) {
    char hud[22];
    uint32_t pan_raw = g->buf_end_age;
    if (max_total == 0) {
      snprintf(hud, sizeof(hud), "LOAD...");
    } else {
      uint8_t st = 0, vis = 0;
      series_viewport(g, max_total, &st, &vis);
      uint16_t stride = g->stride ? g->stride : 1u;
      uint32_t vis_raw = (uint32_t)vis * stride;
      pan_raw = g->buf_end_age + (uint32_t)(max_total - st - vis) * stride;
      char dur[14];
      if (pan_raw > 0u) {
        if (g->sample_ms > 0u) {
          fmt_dur_hms(samples_to_secs(pan_raw, g->sample_ms), true, dur, sizeof(dur));
        } else {
          snprintf(dur, sizeof(dur), "-%lu", (unsigned long)pan_raw);
        }
        if (g->nav_mode == 1) {
          snprintf(hud, sizeof(hud), "PAN %s", dur);
        } else {
          snprintf(hud, sizeof(hud), (pw >= 145) ? "%s >LIVE" : "%s >", dur);
        }
      } else if (g->nav_mode == 0) {
        if (g->sample_ms > 0u) {
          fmt_dur_hms(samples_to_secs(vis_raw, g->sample_ms), false, dur, sizeof(dur));
          snprintf(hud, sizeof(hud), "ZOOM %s", dur);
        } else {
          snprintf(hud, sizeof(hud), "ZOOM %lu", (unsigned long)vis_raw);
        }
      } else {
        snprintf(hud, sizeof(hud), "PAN LIVE");
      }
      if (g->loading) {
        size_t hl = strlen(hud);
        if (hl + 3u < sizeof(hud)) memcpy(hud + hl, "...", 4u);
      }
    }
    int16_t lw = (int16_t)(strlen(hud) * 7 + 12);
    if (lw > pw - 4) lw = (int16_t)(pw - 4);
    int16_t lx = (int16_t)(px + pw - lw - 2);
    GColor hbg = PBL_IF_COLOR_ELSE(
        (pan_raw > 0u) ? GColorOrange
                       : ((g->nav_mode == 0) ? GColorCobaltBlue : GColorIslamicGreen),
        GColorWhite);
    GColor hfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
    graphics_context_set_fill_color(ctx, hbg);
    graphics_fill_rect(ctx, GRect(lx, py + 1, lw, 14), 3, GCornersAll);
    graphics_context_set_text_color(ctx, hfg);
    graphics_draw_text(ctx, hud, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(lx + 1, py - 2, lw - 2, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }

  for (uint8_t i = 0; i < g->yline_count && i < PUI_GRAPH_MAX_YLINES; i++) {
    const pui_graph_yline_t *yl = &g->ylines[i];
    if (!yl->label[0]) continue;
    uint8_t yn = yl->has_val
        ? pui_graph_quantize_y(yl->val, g->y_min, g->y_max)
        : yl->y_norm;
    int16_t ly = series_y(py, ph, yn);
    int16_t ty = (int16_t)(ly - 14);
    if (ty < py + (g->nav_enabled ? 16 : 0)) ty = (int16_t)(ly + 2);
    if (ty + 14 > py + ph) ty = (int16_t)(py + ph - 14);

    int16_t lw = (int16_t)(strlen(yl->label) * 7 + 6);
    if (lw > pw - 4) lw = (int16_t)(pw - 4);
    int16_t lx = (int16_t)(px + pw - lw - 2);
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, GRect(lx, ty, lw, 13), 2, GCornersAll);

    GColor tc = PBL_IF_COLOR_ELSE((GColor8){ .argb = yl->color ? yl->color : PUI_COLOR_WHITE },
                                  GColorWhite);
    graphics_context_set_text_color(ctx, tc);
    graphics_draw_text(ctx, yl->label, f14,
                       GRect(lx + 1, ty - 3, lw - 2, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
}

void pui_graph_draw_in_rect(GContext *ctx, const pui_graph_t *g, GRect rect) {
  if (!ctx || !g) return;
  draw_graph_core(ctx, g, rect.origin.x, rect.origin.y, rect.size.w, rect.size.h, false);
}

int16_t pui_graph_draw(GContext *ctx, const pui_graph_t *g, GRect bounds, int16_t cur_y) {
  if (!ctx || !g) return cur_y;
  bool is_round = PBL_IF_ROUND_ELSE(true, false);
  int16_t gx, gy, gw, gh;
  pui_graph_compute_rect(&g->box, bounds.size.w, bounds.size.h, cur_y, is_round,
                         &gx, &gy, &gw, &gh);
  draw_graph_core(ctx, g, gx, gy, gw, gh, true);

  int16_t next_y = (int16_t)(gy + gh + 2);
  char xl_buf[16] = {0}, xr_buf[16] = {0};
  const char *xl = g->xl;
  const char *xr = g->xr;

  if (g->nav_enabled && !xl[0] && !xr[0]) {
    uint8_t mask = g->series_mask ? g->series_mask : 0x1Fu;
    uint8_t max_total = 0;
    for (uint8_t si = 0; si < g->series_count && si < PUI_GRAPH_MAX_SERIES; si++) {
      if ((mask & (1u << si)) && g->series[si].count > max_total) max_total = g->series[si].count;
    }
    if (max_total > 0) {
      uint8_t st = 0, vis = 0;
      series_viewport(g, max_total, &st, &vis);
      uint16_t stride = g->stride ? g->stride : 1u;
      uint32_t vis_raw = (uint32_t)vis * stride;
      uint32_t pan_raw = g->buf_end_age + (uint32_t)(max_total - st - vis) * stride;
      fmt_span_lbl(vis_raw + pan_raw, g->sample_ms, false, xl_buf, sizeof(xl_buf));
      fmt_span_lbl(pan_raw, g->sample_ms, true, xr_buf, sizeof(xr_buf));
      xl = xl_buf;
      xr = xr_buf;
    }
  }

  if (xl[0] || xr[0]) {
    GFont f14 = fonts_get_system_font(FONT_KEY_GOTHIC_14);
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
    if (xl[0]) {
      graphics_draw_text(ctx, xl, f14, GRect(gx, next_y - 2, gw / 2, 15),
                         GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    }
    if (xr[0]) {
      graphics_draw_text(ctx, xr, f14, GRect(gx + gw / 2, next_y - 2, gw / 2, 15),
                         GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
    }
    next_y = (int16_t)(next_y + 14);
  }
  return next_y;
}

#endif /* !PUI_HOST_TEST */
