#pragma once

#include "pui_proto.h"

/* Pure geometry & pattern helpers (shared with host C tests) */
void pui_graph_compute_rect(const pui_graph_box_t *box,
                            int16_t screen_w, int16_t screen_h,
                            int16_t cur_y, bool is_round,
                            int16_t *rx, int16_t *ry, int16_t *rw, int16_t *rh);

bool pui_graph_fill_hit(uint8_t fill, int16_t x, int16_t y, bool is_color);
bool pui_graph_dash_on(uint8_t dash, uint16_t step);

/* Pure integer Y-axis remapping, fixed-point formatting, and scale/style commit helpers */
uint8_t pui_graph_remap_y(uint8_t pt, int32_t q_min, int32_t q_max,
                          int32_t d_min, int32_t d_max);
void    pui_fmt_fixed(int32_t val, uint8_t dec, const char *unit,
                      char *out, size_t cap);
void    pui_graph_commit_scale(pui_graph_t *g, int8_t ch, bool sep_y,
                               uint8_t bound, int32_t new_val);

/* Darken an ARGB2222 color by 1 step per channel for harmonized area fills */
static inline uint8_t pui_dim_argb(uint8_t c) {
  if (c == PUI_COLOR_CLEAR) return c;
  uint8_t r = (uint8_t)((c >> 4) & 3u);
  uint8_t g = (uint8_t)((c >> 2) & 3u);
  uint8_t b = (uint8_t)(c & 3u);
  if (r > 1u) r--;
  if (g > 1u) g--;
  if (b > 1u) b--;
  return (uint8_t)(0xC0u | (r << 4) | (g << 2) | b);
}

/* Convert a fixed-point integer between decimal precisions (0..2) */
static inline int32_t pui_scale_dec(int32_t v, uint8_t from_dec, uint8_t to_dec) {
  while (from_dec < to_dec) { v *= 10; from_dec++; }
  while (from_dec > to_dec) { v /= 10; from_dec--; }
  return v;
}

#ifndef PUI_HOST_TEST
/* Fast framebuffer ForecasWatch2 & WarnWeather graph renderer.
 * Returns bottom Y coordinate after graph (including X-axis labels if present). */
int16_t pui_graph_draw(GContext *ctx, const pui_graph_t *g, GRect bounds, int16_t cur_y);
/* Draw a graph directly into an explicit pixel rect (used by Home Deck mini-graph widgets). */
void    pui_graph_draw_in_rect(GContext *ctx, const pui_graph_t *g, GRect rect);
/* Draw a live preview graph inside rect for the graph_adjust modal (no ZOOM/PAN HUD). */
void    pui_graph_draw_preview(GContext *ctx, const pui_graph_t *g, GRect rect,
                               int8_t target_ch, uint8_t bound);
#endif
