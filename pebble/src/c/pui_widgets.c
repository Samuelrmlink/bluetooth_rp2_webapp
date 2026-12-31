#include "pui_widgets.h"
#include "pui_cache.h"
#include "pui_graph.h"
#include <stdio.h>
#include <string.h>

#if defined(PBL_TOUCH) && defined(_PBL_API_EXISTS_tap_recognizer_create)
#define PUI_HAS_TOUCH 1
#endif

GColor pui_gcolor(uint8_t argb, GColor fallback) {
#if defined(PBL_COLOR)
  if (argb == PUI_COLOR_CLEAR) return fallback;
  return (GColor8){ .argb = argb };
#else
  if (argb == PUI_COLOR_CLEAR) return fallback;
  if (argb == PUI_COLOR_BLACK) return GColorBlack;
  return GColorWhite;
#endif
}

GFont pui_font(uint8_t code) {
  switch (code) {
    case 1:  return fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
    case 2:  return fonts_get_system_font(FONT_KEY_GOTHIC_18);
    case 3:  return fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
    case 4:  return fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
    case 5:  return fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD);
    case 6:  return fonts_get_system_font(PBL_IF_ROUND_ELSE(FONT_KEY_LECO_38_BOLD_NUMBERS,
                                                            FONT_KEY_LECO_32_BOLD_NUMBERS));
    default: return fonts_get_system_font(FONT_KEY_GOTHIC_14);
  }
}

static GTextAlignment pui_align(uint8_t a) {
  if (a == 1) return GTextAlignmentCenter;
  if (a == 2) return GTextAlignmentRight;
  return GTextAlignmentLeft;
}

__attribute__((noinline)) void pui_draw_txt(GContext *ctx, const char *s, uint8_t font_code,
                                            GRect r, GTextAlignment al, GColor col) {
  if (!s || !s[0] || r.size.w <= 0) return;
  graphics_context_set_text_color(ctx, col);
  graphics_draw_text(ctx, s, pui_font(font_code), r, GTextOverflowModeTrailingEllipsis, al, NULL);
}

__attribute__((noinline)) void pui_fill_rect(GContext *ctx, GRect r, uint16_t rad,
                                             GCornerMask mask, GColor col) {
  graphics_context_set_fill_color(ctx, col);
  graphics_fill_rect(ctx, r, rad, mask);
}
#define w_draw_txt  pui_draw_txt
#define w_fill_rect pui_fill_rect

/* ---- 24x24 1-Bit Cached Icon Blitter + 24 Built-In Vector Icons ---- */
static void blit_1bit_24x24(GContext *ctx, int16_t ox, int16_t oy,
                            const uint8_t bits[PUI_ICON_BYTES], GColor tint) {
  graphics_context_set_stroke_color(ctx, tint);
  graphics_context_set_fill_color(ctx, tint);
  for (int16_t y = 0; y < PUI_ICON_H; y++) {
    const uint8_t *row = bits + y * 3;
    for (int16_t x = 0; x < PUI_ICON_W; x++) {
      if (row[x >> 3] & (uint8_t)(0x80u >> (x & 7))) {
        graphics_draw_pixel(ctx, GPoint(ox + x, oy + y));
      }
    }
  }
}

static void draw_builtin_icon(GContext *ctx, int16_t ox, int16_t oy,
                              uint8_t id, GColor tint) {
  /* Compact bytecode for 24 vector icons (pixel-identical, ~2.5 KB smaller than switch) */
  enum {
    IO_END = 0, IO_L, IO_FR, IO_RR, IO_FRR, IO_FC, IO_DC, IO_SW, IO_PX, IO_ARC, IO_FRB
  };
  static const uint8_t k_ops[] = {
    /* 1: Bolt */
    IO_L,14,3,7,13, IO_L,7,13,13,13, IO_L,13,13,9,21, IO_END,
    /* 2: Battery */
    IO_SW,1, IO_RR,3,7,16,10,2, IO_FR,19,10,2,4, IO_FRR,5,9,9,6,1, IO_END,
    /* 3: Plug */
    IO_L,8,4,8,9, IO_L,16,4,16,9, IO_FRB,6,9,12,6,2, IO_L,12,15,12,21, IO_END,
    /* 4: USB */
    IO_L,12,4,12,20, IO_L,12,13,7,9, IO_L,12,11,17,8, IO_FC,12,19,2, IO_FC,7,8,2, IO_FR,15,6,4,4, IO_END,
    /* 5: Sun */
    IO_FC,12,12,4, IO_SW,1, IO_L,12,3,12,6, IO_L,12,18,12,21, IO_L,3,12,6,12, IO_L,18,12,21,12,
    IO_L,6,6,8,8, IO_L,16,16,18,18, IO_L,18,6,16,8, IO_L,8,16,6,18, IO_END,
    /* 6: Thermometer */
    IO_L,12,4,12,16, IO_FC,12,17,4, IO_SW,1, IO_RR,10,3,5,13,2, IO_END,
    /* 7: Wi-Fi */
    IO_ARC,3,6,18,18,50, IO_ARC,7,10,10,10,50, IO_FC,12,18,2, IO_END,
    /* 8: Bluetooth */
    IO_SW,1, IO_L,12,3,12,21, IO_L,12,3,17,8, IO_L,17,8,7,16, IO_L,7,8,17,16, IO_L,17,16,12,21, IO_END,
    /* 9: Gauge */
    IO_ARC,3,5,18,18,110, IO_L,12,15,17,9, IO_FC,12,15,2, IO_END,
    /* 10: Graph */
    IO_SW,1, IO_L,4,4,4,20, IO_L,4,20,20,20, IO_SW,2, IO_L,6,16,10,11, IO_L,10,11,14,14, IO_L,14,14,19,7, IO_END,
    /* 11: Gear */
    IO_DC,12,12,5, IO_FR,11,3,3,3, IO_FR,11,18,3,3, IO_FR,3,11,3,3, IO_FR,18,11,3,3, IO_END,
    /* 12: Warning */
    IO_L,12,4,4,19, IO_L,4,19,20,19, IO_L,20,19,12,4, IO_L,12,10,12,14, IO_PX,12,17, IO_END,
    /* 13: Check */
    IO_L,5,12,10,17, IO_L,10,17,19,7, IO_END,
    /* 14: Clock */
    IO_SW,1, IO_DC,12,12,8, IO_SW,2, IO_L,12,12,12,7, IO_L,12,12,16,12, IO_END,
    /* 15: Bulb */
    IO_DC,12,10,5, IO_FRR,9,16,7,3,1, IO_L,10,20,14,20, IO_END,
    /* 16: Chip */
    IO_SW,1, IO_RR,7,7,10,10,0, IO_FR,10,10,4,4,
    IO_L,9,4,9,7, IO_L,9,17,9,20, IO_L,4,9,7,9, IO_L,17,9,20,9,
    IO_L,12,4,12,7, IO_L,12,17,12,20, IO_L,4,12,7,12, IO_L,17,12,20,12,
    IO_L,15,4,15,7, IO_L,15,17,15,20, IO_L,4,15,7,15, IO_L,17,15,20,15, IO_END,
    /* 17: Cloud */
    IO_FC,9,14,4, IO_FC,15,14,4, IO_FC,12,11,5, IO_FR,8,13,8,5, IO_END,
    /* 18: Rain */
    IO_L,12,4,7,14, IO_L,12,4,17,14, IO_FC,12,15,5, IO_END,
    /* 19: Wind */
    IO_L,4,9,17,9, IO_L,4,13,20,13, IO_L,6,17,15,17, IO_END,
    /* 20: Home */
    IO_L,12,4,4,11, IO_L,12,4,20,11, IO_SW,1, IO_RR,6,11,12,9,0, IO_FR,10,14,4,6, IO_END,
    /* 21: Folder */
    IO_L,5,7,19,7, IO_L,5,12,19,12, IO_L,5,17,19,17, IO_END,
    /* 22: Sliders */
    IO_SW,1, IO_L,4,8,20,8, IO_L,4,16,20,16, IO_FC,10,8,3, IO_FC,15,16,3, IO_END,
    /* 23: Signal */
    IO_FR,5,15,3,5, IO_FR,10,11,3,9, IO_FR,15,6,3,14, IO_END,
    /* 24: Star */
    IO_L,12,4,12,20, IO_L,5,8,19,16, IO_L,19,8,5,16, IO_END,
  };
  static const uint8_t k_arglen[11] = { 0, 4, 4, 5, 5, 3, 3, 1, 2, 5, 5 };

  uint8_t idx = (id >= 1 && id <= 24) ? (uint8_t)(id - 1) : 23;
  const uint8_t *p = k_ops;
  while (idx > 0) {
    uint8_t op = *p++;
    if (op == IO_END) idx--;
    else p += k_arglen[op];
  }

  graphics_context_set_stroke_color(ctx, tint);
  graphics_context_set_fill_color(ctx, tint);
  graphics_context_set_stroke_width(ctx, 2);

  for (;;) {
    uint8_t op = *p++;
    if (op == IO_END) break;
    switch (op) {
      case IO_L:
        graphics_draw_line(ctx, GPoint(ox + p[0], oy + p[1]), GPoint(ox + p[2], oy + p[3]));
        break;
      case IO_FR:
        graphics_fill_rect(ctx, GRect(ox + p[0], oy + p[1], p[2], p[3]), 0, GCornerNone);
        break;
      case IO_RR:
        graphics_draw_round_rect(ctx, GRect(ox + p[0], oy + p[1], p[2], p[3]), p[4]);
        break;
      case IO_FRR:
        graphics_fill_rect(ctx, GRect(ox + p[0], oy + p[1], p[2], p[3]), p[4], GCornersAll);
        break;
      case IO_FRB:
        graphics_fill_rect(ctx, GRect(ox + p[0], oy + p[1], p[2], p[3]), p[4], GCornersBottom);
        break;
      case IO_FC:
        graphics_fill_circle(ctx, GPoint(ox + p[0], oy + p[1]), p[2]);
        break;
      case IO_DC:
        graphics_draw_circle(ctx, GPoint(ox + p[0], oy + p[1]), p[2]);
        break;
      case IO_SW:
        graphics_context_set_stroke_width(ctx, p[0]);
        break;
      case IO_PX:
        graphics_draw_pixel(ctx, GPoint(ox + p[0], oy + p[1]));
        break;
      case IO_ARC: {
        int deg = (int)p[4];
        graphics_draw_arc(ctx, GRect(ox + p[0], oy + p[1], p[2], p[3]),
                          GOvalScaleModeFitCircle,
                          DEG_TO_TRIGANGLE(-deg), DEG_TO_TRIGANGLE(deg));
        break;
      }
      default: break;
    }
    p += k_arglen[op];
  }
  graphics_context_set_stroke_width(ctx, 1);
}

void pui_draw_icon(GContext *ctx, GRect box, uint8_t icon_id, uint32_t icon_hash,
                   uint8_t color_argb, bool highlighted) {
  int16_t ox = (int16_t)(box.origin.x + (box.size.w - PUI_ICON_W) / 2);
  int16_t oy = (int16_t)(box.origin.y + (box.size.h - PUI_ICON_H) / 2);
  GColor tint;
#if defined(PBL_COLOR)
  tint = highlighted ? GColorWhite : pui_gcolor(color_argb, GColorWhite);
#else
  (void)color_argb;
  tint = highlighted ? GColorBlack : GColorWhite;
#endif

  if (icon_hash != 0) {
    const uint8_t *bits = pui_cache_icon_get(icon_hash);
    if (bits) {
      blit_1bit_24x24(ctx, ox, oy, bits, tint);
      return;
    }
    pui_cache_icon_mark_missing(icon_hash);
  }
  if (icon_id > 0) {
    draw_builtin_icon(ctx, ox, oy, icon_id, tint);
  } else if (icon_hash != 0) {
    /* Subtle loading placeholder box while icon downloads */
    graphics_context_set_stroke_color(ctx, tint);
    graphics_draw_round_rect(ctx, GRect(ox + 4, oy + 4, 16, 16), 3);
  }
}

/* ---- Rounded Fill Bar & Radial Ring Gauge (pebble_ble_anker style) ---- */
static GColor bar_fill_color(int32_t pct, uint8_t lo, uint8_t hi, uint8_t explicit_col) {
#if defined(PBL_COLOR)
  if (explicit_col != PUI_COLOR_CLEAR && explicit_col != PUI_COLOR_WHITE) {
    return (GColor8){ .argb = explicit_col };
  }
  if (pct <= (int32_t)lo) return GColorRed;
  if (pct <= (int32_t)hi) return GColorChromeYellow;
  return GColorBrightGreen;
#else
  (void)pct; (void)lo; (void)hi; (void)explicit_col;
  return GColorWhite;
#endif
}

static void draw_rounded_bar(GContext *ctx, GRect r, int32_t pct,
                             uint8_t lo, uint8_t hi, uint8_t col_argb) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_round_rect(ctx, r, 3);

  int16_t inner_w = (int16_t)(r.size.w - 4);
  int16_t fill_w = (int16_t)(inner_w * pct / 100);
  if (fill_w > 0 && r.size.h > 4) {
    graphics_context_set_fill_color(ctx, bar_fill_color(pct, lo, hi, col_argb));
    graphics_fill_rect(ctx, GRect(r.origin.x + 2, r.origin.y + 2, fill_w, r.size.h - 4),
                       2, GCornersAll);
  }
}

/* ---- Stat Card (1-up or 2-up, pebble_ble_anker style) ---- */
static __attribute__((noinline)) void draw_stat_card(GContext *ctx, GRect r, const pui_elem_t *el, bool large) {
#if defined(PBL_COLOR)
  GColor bg = pui_gcolor(el->bg_color, GColorOxfordBlue);
  GColor accent = pui_gcolor(el->color, GColorCyan);
  GColor sub_col = GColorLightGray;
  w_fill_rect(ctx, r, 4, GCornersAll, bg);
#else
  GColor accent = GColorWhite;
  GColor sub_col = GColorWhite;
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_draw_round_rect(ctx, r, 4);
#endif
  w_draw_txt(ctx, el->t, 1, GRect(r.origin.x + 2, r.origin.y + 1, r.size.w - 4, 16),
             GTextAlignmentCenter, accent);
  w_draw_txt(ctx, el->v, large ? 4 : 3,
             GRect(r.origin.x + 2, r.origin.y + (large ? 14 : 13), r.size.w - 4, 26),
             GTextAlignmentCenter, accent);
  if (el->s[0] && r.size.h >= 46) {
    w_draw_txt(ctx, el->s, 0, GRect(r.origin.x + 2, r.origin.y + r.size.h - 17, r.size.w - 4, 16),
               GTextAlignmentCenter, sub_col);
  }
}

/* ---- Generic Canvas Screen Renderer ---- */
void pui_draw_canvas(GContext *ctx, GRect b, const pui_canvas_t *c,
                     const char *fallback_hdr, const char *link_badge, uint8_t link_color) {
  const bool is_round = PBL_IF_ROUND_ELSE(true, false);
  const bool large = (PBL_DISPLAY_WIDTH >= 180);
  int16_t pad = is_round ? 22 : 6;

  w_fill_rect(ctx, b, 0, GCornerNone, pui_gcolor(c->bg_color, GColorBlack));

  /* Optional outer radial ring on round screens if any bar has style==1 */
  if (is_round) {
    for (uint8_t i = 0; i < c->elem_count; i++) {
      const pui_elem_t *el = &c->elems[i];
      if (el->type == PUI_EL_BAR && el->style == 1) {
        GRect ring = grect_inset(b, GEdgeInsets(4));
        graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
        graphics_fill_radial(ctx, ring, GOvalScaleModeFitCircle, 8, 0, TRIG_MAX_ANGLE);
        int32_t pct = el->num < 0 ? 0 : (el->num > 100 ? 100 : el->num);
        int32_t sweep = (int32_t)((uint32_t)pct * TRIG_MAX_ANGLE / 100u);
        graphics_context_set_fill_color(ctx, bar_fill_color(pct, el->lo, el->hi, el->color));
        graphics_fill_radial(ctx, ring, GOvalScaleModeFitCircle, 8, 0, sweep);
        break;
      }
    }
  }

  int16_t y = is_round ? 18 : 0;
  bool drew_header = false;
  bool drew_graph = false;

  for (uint8_t i = 0; i < c->elem_count; i++) {
    const pui_elem_t *el = &c->elems[i];
    if (el->flags & PUI_EL_FLAG_HIDDEN) continue;

    switch (el->type) {
      case PUI_EL_HEADER: {
        drew_header = true;
        GColor hbg = PBL_IF_COLOR_ELSE(pui_gcolor(el->bg_color ? el->bg_color : el->color, GColorCobaltBlue),
                                       GColorWhite);
        GColor hfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
        if (is_round) {
          GRect pill = GRect(b.size.w / 2 - 68, y, 136, 20);
          w_fill_rect(ctx, pill, 10, GCornersAll, hbg);
          w_draw_txt(ctx, el->t, 1, GRect(pill.origin.x + 6, pill.origin.y + 1, pill.size.w - 12, 18),
                     GTextAlignmentCenter, hfg);
          y = (int16_t)(y + 24);
        } else {
          int16_t hh = large ? 22 : 19;
          w_fill_rect(ctx, GRect(0, y, b.size.w, hh), 0, GCornerNone, hbg);
          w_draw_txt(ctx, el->t, large ? 3 : 1, GRect(4, y, b.size.w - 44, hh), GTextAlignmentLeft, hfg);
          const char *badge = el->v[0] ? el->v : (link_badge ? link_badge : "");
          w_draw_txt(ctx, badge, 1, GRect(b.size.w - 44, y + 1, 40, hh), GTextAlignmentRight, hfg);
          y = (int16_t)(y + hh + 3);
        }
        break;
      }

      case PUI_EL_ALERT: {
        GColor abg = PBL_IF_COLOR_ELSE(pui_gcolor(el->bg_color ? el->bg_color : el->color, GColorRed),
                                       GColorWhite);
        GColor afg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
        GRect ar = GRect(pad, y, b.size.w - 2 * pad, 18);
        w_fill_rect(ctx, ar, 4, GCornersAll, abg);
        w_draw_txt(ctx, el->t, 1, GRect(ar.origin.x + 4, ar.origin.y, ar.size.w - 8, 17),
                   GTextAlignmentCenter, afg);
        y = (int16_t)(y + 21);
        break;
      }

      case PUI_EL_TEXT: {
        int16_t lh = (el->font >= 6) ? 38 : (el->font == 5 ? 30 : (el->font == 4 ? 26 : (el->font >= 2 ? 20 : 16)));
        w_draw_txt(ctx, el->t, el->font, GRect(pad, y, b.size.w - 2 * pad, lh + 2),
                   is_round ? GTextAlignmentCenter : pui_align(el->align),
                   pui_gcolor(el->color, GColorWhite));
        y = (int16_t)(y + lh + 2);
        break;
      }

      case PUI_EL_BAR: {
        if (el->style == 1 && is_round) {
          if (el->v[0]) {
            w_draw_txt(ctx, el->v, 6, GRect(pad, y - 2, b.size.w - 2 * pad, 42),
                       GTextAlignmentCenter, GColorWhite);
            y = (int16_t)(y + 40);
          }
          if (el->t[0]) {
            w_draw_txt(ctx, el->t, 1, GRect(pad, y, b.size.w - 2 * pad, 17),
                       GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
            y = (int16_t)(y + 18);
          }
          break;
        }
        if (el->style == 1 && el->v[0]) {
          int16_t cw = (int16_t)(b.size.w - 2 * pad);
          int16_t vh = large ? 30 : 25;
          w_draw_txt(ctx, el->v, large ? 5 : 4, GRect(pad, y - 4, cw / 2, vh + 4),
                     GTextAlignmentLeft, GColorWhite);
          w_draw_txt(ctx, el->t, 1, GRect(pad + cw / 2 - 14, y + (large ? 8 : 5), cw / 2 + 14, 18),
                     GTextAlignmentRight, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
          y = (int16_t)(y + vh);
        } else if (el->t[0] || el->v[0]) {
          int16_t hw = (int16_t)((b.size.w - 2 * pad) / 2);
          w_draw_txt(ctx, el->t, 1, GRect(pad, y, hw, 16), GTextAlignmentLeft, GColorWhite);
          w_draw_txt(ctx, el->v, 1, GRect(pad + hw, y, hw, 16), GTextAlignmentRight, GColorWhite);
          y = (int16_t)(y + 16);
        }
        int16_t bh = large ? 12 : 9;
        draw_rounded_bar(ctx, GRect(pad, y, b.size.w - 2 * pad, bh),
                         el->num, el->lo, el->hi, el->color);
        y = (int16_t)(y + bh + 5);
        break;
      }

      case PUI_EL_CARD: {
        int16_t ch = large ? 56 : 44;
        if (el->col == 1 && i + 1 < c->elem_count && c->elems[i + 1].type == PUI_EL_CARD &&
            c->elems[i + 1].col == 2) {
          int16_t half_w = (int16_t)((b.size.w - 2 * pad - 6) / 2);
          draw_stat_card(ctx, GRect(pad, y, half_w, ch), el, large);
          draw_stat_card(ctx, GRect(pad + half_w + 6, y, half_w, ch), &c->elems[i + 1], large);
          i++;
        } else {
          draw_stat_card(ctx, GRect(pad, y, b.size.w - 2 * pad, ch), el, large);
        }
        y = (int16_t)(y + ch + 5);
        break;
      }

      case PUI_EL_GRAPH: {
        if (c->has_graph && !drew_graph) {
          y = pui_graph_draw(ctx, &c->graph, b, y);
          drew_graph = true;
        }
        break;
      }

      case PUI_EL_KV: {
        int16_t kpad = is_round ? 34 : pad;
        int16_t cw = (int16_t)(b.size.w - 2 * kpad);
        int16_t lw = (int16_t)(cw * 38 / 100);
        w_draw_txt(ctx, el->t, 0, GRect(kpad, y, lw + 4, 16), GTextAlignmentLeft,
                   PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
        w_draw_txt(ctx, el->v, 1, GRect(kpad + lw, y, (int16_t)(cw - lw), 16), GTextAlignmentRight,
                   pui_gcolor(el->color, GColorWhite));
        y = (int16_t)(y + 17);
        break;
      }

      case PUI_EL_DIVIDER: {
        graphics_context_set_stroke_color(ctx, pui_gcolor(el->color, GColorDarkGray));
        graphics_draw_line(ctx, GPoint(pad, y + 2), GPoint(b.size.w - pad, y + 2));
        y = (int16_t)(y + 5);
        break;
      }

      case PUI_EL_FOOTER: {
        int16_t fpad = is_round ? 42 : pad;
        int16_t fy = (int16_t)(b.size.h - (is_round ? 34 : 18));
        w_draw_txt(ctx, el->t, 0, GRect(fpad, fy, b.size.w - 2 * fpad, 16), GTextAlignmentCenter,
                   pui_gcolor(el->color, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite)));
        break;
      }

      case PUI_EL_BUTTON: {
        bool focused = (c->focus_idx == i);
        int16_t bpad = is_round ? 28 : pad;
        GRect br = GRect(bpad, y, b.size.w - 2 * bpad, 24);
        GColor bg = PBL_IF_COLOR_ELSE(
            focused ? GColorCobaltBlue : pui_gcolor(el->bg_color, GColorOxfordBlue),
            focused ? GColorWhite : GColorBlack);
        GColor fg = PBL_IF_COLOR_ELSE(GColorWhite, focused ? GColorBlack : GColorWhite);
        w_fill_rect(ctx, br, 4, GCornersAll, bg);
        if (focused || !PBL_IF_COLOR_ELSE(true, false)) {
          graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
          graphics_draw_round_rect(ctx, br, 4);
        }
        int16_t rw = el->v[0] ? 38 : 0;
        if (el->v[0]) {
          GRect pr = GRect(br.origin.x + br.size.w - rw - 3, br.origin.y + 3, rw, 18);
          GColor pbg = PBL_IF_COLOR_ELSE(((el->flags & PUI_EL_FLAG_ON) != 0) ? GColorIslamicGreen : GColorDarkGray,
                                         focused ? GColorBlack : GColorWhite);
          GColor pfg = PBL_IF_COLOR_ELSE(GColorWhite, focused ? GColorWhite : GColorBlack);
          w_fill_rect(ctx, pr, 3, GCornersAll, pbg);
          w_draw_txt(ctx, el->v, 1, GRect(pr.origin.x + 1, pr.origin.y, pr.size.w - 2, 16),
                     GTextAlignmentCenter, pfg);
        }
        w_draw_txt(ctx, el->t, 1, GRect(br.origin.x + 6, br.origin.y + 3, br.size.w - rw - 12, 18),
                   el->v[0] ? GTextAlignmentLeft : GTextAlignmentCenter, fg);
        y = (int16_t)(y + 28);
        break;
      }

      default:
        break;
    }
  }

  /* If no explicit header element was provided, draw a slim fallback status bar */
  if (!drew_header && fallback_hdr && fallback_hdr[0]) {
    GColor hbg = PBL_IF_COLOR_ELSE(pui_gcolor(link_color, GColorCobaltBlue), GColorWhite);
    GColor hfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
    w_fill_rect(ctx, GRect(0, 0, b.size.w, 18), 0, GCornerNone, hbg);
    w_draw_txt(ctx, fallback_hdr, 1, GRect(4, 0, b.size.w - 8, 17),
               is_round ? GTextAlignmentCenter : GTextAlignmentLeft, hfg);
  }
}

/* ---- Generic Menu Row with Optional 24x24 Left Icon & Right Badge ---- */
void pui_draw_menu_row(GContext *ctx, const Layer *cell_layer, const pui_menu_row_t *row) {
  GRect b = layer_get_bounds(cell_layer);
  bool hi = menu_cell_layer_is_highlighted(cell_layer);
  const bool is_round = PBL_IF_ROUND_ELSE(true, false);

  GColor fg = PBL_IF_COLOR_ELSE(GColorWhite, hi ? GColorBlack : GColorWhite);
  GColor sub_fg = PBL_IF_COLOR_ELSE(hi ? GColorWhite : GColorLightGray, hi ? GColorBlack : GColorWhite);

  int16_t lx = is_round ? 16 : 6;
  int16_t rx = (int16_t)(b.size.w - (is_round ? 16 : 6));

  if (row->icon_id > 0 || row->icon_hash != 0) {
    GRect ibox = GRect(lx, (b.size.h - PUI_ICON_H) / 2, PUI_ICON_W, PUI_ICON_H);
    pui_draw_icon(ctx, ibox, row->icon_id, row->icon_hash, row->icon_color, hi);
    lx = (int16_t)(lx + PUI_ICON_W + 6);
  }

  if (row->badge[0]) {
    int16_t badge_w = (int16_t)(strlen(row->badge) * 7 + 8);
    if (badge_w > 54) badge_w = 54;
    GRect br = GRect(rx - badge_w, (b.size.h - 18) / 2, badge_w, 18);
    GColor bbg = PBL_IF_COLOR_ELSE(hi ? GColorOxfordBlue : pui_gcolor(row->badge_color, GColorCobaltBlue),
                                   hi ? GColorBlack : GColorWhite);
#if defined(PBL_COLOR)
    unsigned br_r = (bbg.argb >> 4) & 3u, br_g = (bbg.argb >> 2) & 3u, br_b = bbg.argb & 3u;
    GColor bfg = (!hi && (br_r + br_g * 2u + br_b) >= 7u) ? GColorBlack : GColorWhite;
#else
    GColor bfg = hi ? GColorWhite : GColorBlack;
#endif
    w_fill_rect(ctx, br, 4, GCornersAll, bbg);
    w_draw_txt(ctx, row->badge, 1, GRect(br.origin.x + 2, br.origin.y, br.size.w - 4, 16),
               GTextAlignmentCenter, bfg);
    rx = (int16_t)(rx - badge_w - 4);
  }

  int16_t tw = (int16_t)(rx - lx);
  if (tw < 16) tw = 16;

  if (row->sub[0]) {
    w_draw_txt(ctx, row->title, 3, GRect(lx, 2, tw, 22), GTextAlignmentLeft, fg);
    w_draw_txt(ctx, row->sub, 0, GRect(lx, 23, tw, 17), GTextAlignmentLeft, sub_fg);
  } else {
    w_draw_txt(ctx, row->title, 3, GRect(lx, (b.size.h - 22) / 2 - 1, tw, 22), GTextAlignmentLeft, fg);
  }
}

void pui_draw_toast(GContext *ctx, GRect b, const pui_toast_t *toast) {
  if (!toast || !toast->text[0]) return;
  int16_t pad = PBL_IF_ROUND_ELSE(24, 8);
  GRect r = GRect(pad, b.size.h - PBL_IF_ROUND_ELSE(44, 28), b.size.w - 2 * pad, 22);
  w_fill_rect(ctx, r, 6, GCornersAll,
              PBL_IF_COLOR_ELSE(pui_gcolor(toast->color, GColorCobaltBlue), GColorWhite));
  w_draw_txt(ctx, toast->text, 1, GRect(r.origin.x + 4, r.origin.y + 2, r.size.w - 8, 18),
             GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack));
}

/* ---- Interactive + / check / - Adjuster, Live Graph Preview & Confirm Modals ---- */
static Window                 *s_modal_win;
static Layer                  *s_modal_layer;
static pui_modal_t             s_modal;
static int32_t                 s_orig_val;
static uint8_t                 s_preset_idx;
static pui_modal_adjust_cb_t   s_on_adjust;
static pui_modal_confirm_cb_t  s_on_confirm;
static const pui_graph_t      *s_graph_snap;
static uint32_t                s_adj_last_ms;
static uint8_t                 s_adj_hold_streak;
static int8_t                  s_adj_dir;
#ifdef PUI_HAS_TOUCH
static Recognizer             *s_modal_recs[2];
static uint8_t                 s_modal_rec_n;
static int32_t                 s_modal_touch_base;
static uint8_t                 s_modal_touch_pidx;
#endif

/* Built-in palettes (flat char arrays avoid PIE pointer relocations in .data) */
static const struct { uint8_t col; char name[8]; } k_gcolors[10] = {
  { 240, "Red"     },
  { 207, "Cyan"    },
  { 204, "Green"   },
  { 252, "Yellow"  },
  { 244, "Orange"  },
  { 255, "White"   },
  { 195, "Blue"    },
  { 243, "Magenta" },
  { 231, "Purple"  },
  { 234, "Gray"    },
};

static const char k_gstyles[8][10] = {
  "Solid 1px", "Solid 2px", "Dashed", "Dotted",
  "Dots", "Line+Dots", "Bars", "Step",
};

static __attribute__((noinline)) int32_t w_clamp(int32_t v, int32_t lo, int32_t hi) {
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static uint32_t modal_now_ms(void) {
  time_t sec = 0;
  uint16_t ms = 0;
  time_ms(&sec, &ms);
  return (uint32_t)((uint32_t)(sec & 0xFFFFu) * 1000u + ms);
}

static uint8_t graph_adj_accel(int8_t dir) {
  uint32_t now = modal_now_ms();
  uint32_t dt = (now >= s_adj_last_ms) ? (now - s_adj_last_ms) : ((65536000u - s_adj_last_ms) + now);
  if (dir == s_adj_dir && dt < 280u) {
    if (s_adj_hold_streak < 250u) s_adj_hold_streak++;
  } else {
    s_adj_hold_streak = 1u;
  }
  s_adj_dir = dir;
  s_adj_last_ms = now;
  return (s_adj_hold_streak >= 8u) ? 2u : 1u;
}

static void graph_adj_limits(int32_t *lo_out, int32_t *hi_out) {
  int32_t lo = s_modal.min_val;
  int32_t hi = s_modal.max_val;
  int32_t step = s_modal.step > 0 ? s_modal.step : 1;
  if (s_modal.bound == 1) {
    int32_t min_allowed = s_modal.other_val + step;
    if (min_allowed > lo) lo = min_allowed;
  } else if (s_modal.bound == 0) {
    int32_t max_allowed = s_modal.other_val - step;
    if (max_allowed < hi) hi = max_allowed;
  }
  if (lo > hi) {
    if (s_modal.bound == 1) lo = hi;
    else hi = lo;
  }
  *lo_out = lo;
  *hi_out = hi;
}

static __attribute__((noinline)) void fmt_graph_adj_val(int32_t v, char *buf, size_t cap) {
  if (s_modal.bound == 2) {
    uint8_t c8 = (uint8_t)(v & 0xFF);
    for (size_t i = 0; i < sizeof(k_gcolors) / sizeof(k_gcolors[0]); i++) {
      if (k_gcolors[i].col == c8) {
        snprintf(buf, cap, "%s", k_gcolors[i].name);
        return;
      }
    }
    snprintf(buf, cap, "#%02X", (unsigned)c8);
    return;
  }
  if (s_modal.bound == 3) {
    if (v >= 1 && v <= 8) {
      snprintf(buf, cap, "%s", k_gstyles[v - 1]);
    } else {
      snprintf(buf, cap, "Style %ld", (long)v);
    }
    return;
  }
  pui_fmt_fixed(v, s_modal.dec, s_modal.unit, buf, cap);
}

static __attribute__((noinline)) void draw_graph_adjust_modal(GContext *ctx, GRect b) {
  const bool is_round = PBL_IF_ROUND_ELSE(true, false);
  const bool large = (PBL_DISPLAY_WIDTH >= 180);
  bool changed = (s_modal.cur_val != s_orig_val);

  w_fill_rect(ctx, b, 0, GCornerNone, GColorBlack);

  char val_buf[18], hdr[48];
  fmt_graph_adj_val(s_modal.cur_val, val_buf, sizeof(val_buf));
  snprintf(hdr, sizeof(hdr), "%s: %s", s_modal.title[0] ? s_modal.title : "Y Scale", val_buf);

  GColor bbg = PBL_IF_COLOR_ELSE(changed ? GColorIslamicGreen : GColorCobaltBlue, GColorWhite);
  GColor bfg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);

  const int16_t by = is_round ? (large ? 22 : 16) : 0;
  const int16_t bh = is_round ? (large ? 24 : 20) : (large ? 28 : 24);
  const int16_t bx = is_round ? (large ? 42 : 26) : 0;
  const int16_t bw = (int16_t)(b.size.w - 2 * bx);
  w_fill_rect(ctx, GRect(bx, by, bw, bh), is_round ? (bh / 2) : 0,
              is_round ? GCornersAll : GCornerNone, bbg);

  int16_t tx = (int16_t)(bx + (is_round ? 6 : 4));
  int16_t tw = (int16_t)(bw - (is_round ? 12 : 8));
#if defined(PBL_COLOR)
  if (s_modal.bound == 2) {
    int16_t ssz = is_round ? 10 : 12;
    GRect sw = GRect(bx + (is_round ? 7 : 5), by + (bh - ssz) / 2, ssz, ssz);
    w_fill_rect(ctx, sw, 2, GCornersAll, pui_gcolor((uint8_t)s_modal.cur_val, GColorWhite));
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_draw_round_rect(ctx, sw, 2);
    tx = (int16_t)(bx + 20);
    tw = (int16_t)(bw - (is_round ? 26 : 24));
  }
#endif
  w_draw_txt(ctx, hdr, (!is_round && large) ? 3 : 1,
             GRect(tx, by + (is_round ? (large ? 3 : 1) : (large ? 2 : 3)), tw, bh),
             GTextAlignmentCenter, bfg);

  const int16_t plot_x = is_round ? (large ? 22 : 14) : (large ? 6 : 4);
  const int16_t plot_y = (int16_t)(by + bh + (large ? 4 : 2));
  const int16_t plot_w = (int16_t)(b.size.w - 2 * plot_x);
  const int16_t foot_y = (int16_t)(b.size.h - (is_round ? (large ? 51 : 41) : (large ? 44 : 36)));
  const int16_t plot_h = (int16_t)(foot_y - plot_y - 2);
  GRect plot_rect = GRect(plot_x, plot_y, plot_w, plot_h);

  if (s_graph_snap && plot_h >= 20) {
    /* Temporarily patch live graph snapshot in-place and restore immediately after draw (0 heap!) */
    pui_graph_t *g = (pui_graph_t *)s_graph_snap;
    bool sv_sep = g->sep_y;
    uint8_t sv_mask = g->series_mask;
    uint8_t sv_shdr[offsetof(pui_graph_series_t, pts)];
    int32_t sv_gi[4] = { g->y_min, g->y_max, g->q_min, g->q_max };
    uint8_t sv_gdec = g->y_dec;
    char sv_gu[24];
    bool mod_s = (s_modal.ch >= 0 && s_modal.ch < PUI_GRAPH_MAX_SERIES);
    bool mod_g = (!mod_s && s_modal.bound <= 1);
    if (mod_s) {
      pui_graph_series_t *ps = &g->series[s_modal.ch];
      memcpy(sv_shdr, ps, sizeof(sv_shdr));
      g->series_mask |= (uint8_t)(1u << s_modal.ch);
      if (s_modal.bound == 2) {
        uint8_t nc = (uint8_t)(s_modal.cur_val & 0xFF);
        g->sep_y = s_modal.sep_y;
        ps->color = nc;
        ps->fill_color = pui_dim_argb(nc);
      } else if (s_modal.bound == 3) {
        uint8_t st = (uint8_t)w_clamp(s_modal.cur_val, 1, 8);
        g->sep_y = s_modal.sep_y;
        ps->style = st;
        if (st == PUI_GST_DASHED && ps->dash == 0) ps->dash = pui_dash_pack(4, 2);
      } else {
        g->sep_y = true;
        if (!sv_sep || ps->q_max <= ps->q_min) {
          int32_t gq0 = (g->q_max > g->q_min) ? g->q_min : g->y_min;
          int32_t gq1 = (g->q_max > g->q_min) ? g->q_max : g->y_max;
          if (gq1 > gq0) {
            ps->q_min = pui_scale_dec(gq0, g->y_dec, s_modal.dec);
            ps->q_max = pui_scale_dec(gq1, g->y_dec, s_modal.dec);
          }
        }
        ps->d_min = (s_modal.bound == 0) ? s_modal.cur_val : s_modal.other_val;
        ps->d_max = (s_modal.bound == 1) ? s_modal.cur_val : s_modal.other_val;
        ps->y_dec = s_modal.dec;
        if (s_modal.unit[0]) { strncpy(ps->unit, s_modal.unit, 3); ps->unit[3] = '\0'; }
      }
    } else {
      g->sep_y = s_modal.sep_y;
      if (mod_g) {
        memcpy(sv_gu, g->y_unit, 4);
        memcpy(sv_gu + 4, g->y_min_lbl, 10);
        memcpy(sv_gu + 14, g->y_max_lbl, 10);
        int32_t c0 = (s_modal.bound == 0) ? s_modal.cur_val : s_modal.other_val;
        int32_t c1 = (s_modal.bound == 1) ? s_modal.cur_val : s_modal.other_val;
        if (g->q_max <= g->q_min && g->y_max > g->y_min) { g->q_min = g->y_min; g->q_max = g->y_max; }
        g->y_min = c0; g->y_max = c1; g->y_dec = s_modal.dec;
        if (s_modal.unit[0]) { strncpy(g->y_unit, s_modal.unit, 3); g->y_unit[3] = '\0'; }
        pui_fmt_fixed(c0, s_modal.dec, s_modal.unit, g->y_min_lbl, sizeof(g->y_min_lbl));
        pui_fmt_fixed(c1, s_modal.dec, s_modal.unit, g->y_max_lbl, sizeof(g->y_max_lbl));
      }
    }
    pui_graph_draw_preview(ctx, g, plot_rect, s_modal.ch, s_modal.bound);
    if (mod_s) {
      memcpy(&g->series[s_modal.ch], sv_shdr, sizeof(sv_shdr));
    } else if (mod_g) {
      g->y_min = sv_gi[0]; g->y_max = sv_gi[1]; g->q_min = sv_gi[2]; g->q_max = sv_gi[3]; g->y_dec = sv_gdec;
      memcpy(g->y_unit, sv_gu, 4);
      memcpy(g->y_min_lbl, sv_gu + 4, 10);
      memcpy(g->y_max_lbl, sv_gu + 14, 10);
    }
    g->sep_y = sv_sep;
    g->series_mask = sv_mask;
  } else {
    graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorWhite));
    graphics_draw_rect(ctx, plot_rect);
    w_draw_txt(ctx, "No graph data", 0,
               GRect(plot_x + 4, plot_y + plot_h / 2 - 9, plot_w - 8, 18),
               GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
  }

  const int16_t fpad1 = is_round ? (large ? 36 : 24) : 4;
  const int16_t fpad2 = is_round ? (large ? 54 : 40) : 4;
  char line1[36];
  const char *l1_ptr = (is_round && !large) ? "UP/DN  SEL:Save" : "UP/DN:Adj  SEL:Save";
  if (changed) {
    char orig_buf[18];
    fmt_graph_adj_val(s_orig_val, orig_buf, sizeof(orig_buf));
    snprintf(line1, sizeof(line1), "Was %s | SEL:Save", orig_buf);
    l1_ptr = line1;
  }
  w_draw_txt(ctx, l1_ptr, changed ? 1 : 0, GRect(fpad1, foot_y, b.size.w - 2 * fpad1, 17),
             GTextAlignmentCenter,
             changed ? PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite)
                     : PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
  w_draw_txt(ctx, "BACK:Cancel", 0,
             GRect(fpad2, foot_y + (large ? 18 : 15), b.size.w - 2 * fpad2, 16),
             GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
}

static bool adj_at_max(void) {
  if (s_modal.preset_count > 0) return s_preset_idx + 1 >= s_modal.preset_count;
  return s_modal.cur_val >= s_modal.max_val;
}

static bool adj_at_min(void) {
  if (s_modal.preset_count > 0) return s_preset_idx == 0;
  return s_modal.cur_val <= s_modal.min_val;
}

static int adj_pct(void) {
  if (s_modal.preset_count > 1) {
    return (int)((uint32_t)s_preset_idx * 100u / (s_modal.preset_count - 1));
  }
  int32_t span = s_modal.max_val - s_modal.min_val;
  if (span <= 0) return 100;
  int32_t pos = s_modal.cur_val - s_modal.min_val;
  if (pos < 0) pos = 0;
  if (pos > span) pos = span;
  return (int)(pos * 100 / span);
}

static __attribute__((noinline)) void fmt_adj_val(int32_t v, char *buf, size_t cap) {
  if (s_modal.fmt == PUI_FMT_DUR_S || s_modal.fmt == PUI_FMT_DUR_MIN) {
    bool is_s = (s_modal.fmt == PUI_FMT_DUR_S);
    if (v <= 0) { snprintf(buf, cap, "%s", is_s ? "Off" : "Never"); return; }
    if (is_s && v < 60) { snprintf(buf, cap, "%ld sec", (long)v); return; }
    int32_t mins = is_s ? (v / 60) : v;
    int32_t hrs = mins / 60, rem = mins % 60;
    if (hrs == 0) snprintf(buf, cap, "%ld min", (long)rem);
    else if (rem == 0) snprintf(buf, cap, "%ld hr", (long)hrs);
    else snprintf(buf, cap, "%ldh %ldm", (long)hrs, (long)rem);
    return;
  }
  if (s_modal.unit[0]) snprintf(buf, cap, "%ld %s", (long)v, s_modal.unit);
  else snprintf(buf, cap, "%ld", (long)v);
}

static int32_t timer_step_up(int32_t v, int32_t max_v) {
  int32_t step = (v < 1800) ? 300 : (v < 7200) ? 900 : (v < 21600) ? 1800 : 3600;
  int32_t next = ((v / step) + 1) * step;
  return next > max_v ? max_v : next;
}

static int32_t timer_step_down(int32_t v, int32_t min_v) {
  if (v <= min_v) return min_v;
  int32_t step = (v <= 1800) ? 300 : (v <= 7200) ? 900 : (v <= 21600) ? 1800 : 3600;
  int32_t next = ((v - 1) / step) * step;
  return next < min_v ? min_v : next;
}

static void prv_modal_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);

  if (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) {
    draw_graph_adjust_modal(ctx, b);
    return;
  }

  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    w_fill_rect(ctx, b, 0, GCornerNone,
                PBL_IF_COLOR_ELSE(s_modal.danger ? GColorDarkCandyAppleRed : GColorOxfordBlue, GColorBlack));
    int16_t pad = PBL_IF_ROUND_ELSE(28, 10);
    w_draw_txt(ctx, s_modal.title, 4, GRect(pad, PBL_IF_ROUND_ELSE(36, 16), b.size.w - 2 * pad, 30),
               GTextAlignmentCenter, GColorWhite);
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, s_modal.body, pui_font(2),
                       GRect(pad, PBL_IF_ROUND_ELSE(74, 52), b.size.w - 2 * pad, 80),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    w_draw_txt(ctx, "UP: Confirm  DN: Cancel", 1,
               GRect(pad, b.size.h - PBL_IF_ROUND_ELSE(56, 28), b.size.w - 2 * pad, 22),
               GTextAlignmentCenter, GColorWhite);
    return;
  }

  /* Adjuster (+ / check / - right-edge rail, matching pebble_ble_anker/src/c/ui_menu.c) */
  w_fill_rect(ctx, b, 0, GCornerNone, GColorBlack);

#if defined(PBL_ROUND)
  int bar_w = 34, bar_x = b.size.w - bar_w, bar_y = 34, bar_h = b.size.h - 68, left_pad = 22;
#elif defined(PBL_COLOR)
  int bar_w = 28, bar_x = b.size.w - bar_w, bar_y = 0, bar_h = b.size.h, left_pad = 10;
#else
  int bar_w = 22, bar_x = b.size.w - bar_w, bar_y = 0, bar_h = b.size.h, left_pad = 6;
#endif

  GColor rail_bg  = PBL_IF_COLOR_ELSE(GColorCobaltBlue, GColorWhite);
  GColor rail_fg  = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
  GColor rail_dim = PBL_IF_COLOR_ELSE(GColorDukeBlue, GColorBlack);

  w_fill_rect(ctx, GRect(bar_x, bar_y, bar_w, bar_h),
              PBL_IF_ROUND_ELSE(10, 0), PBL_IF_ROUND_ELSE(GCornersLeft, GCornerNone), rail_bg);

  int cx   = bar_x + bar_w / 2 - PBL_IF_ROUND_ELSE(2, 0);
  int y_up = bar_y + bar_h / 6;
  int y_ok = bar_y + bar_h / 2;
  int y_dn = bar_y + (5 * bar_h) / 6;

  /* + icon */
  GColor up_c = adj_at_max() ? rail_dim : rail_fg;
  w_fill_rect(ctx, GRect(cx - 5, y_up - 1, 11, 2), 0, GCornerNone, up_c);
  w_fill_rect(ctx, GRect(cx - 1, y_up - 5, 2, 11), 0, GCornerNone, up_c);

  /* checkmark icon */
  graphics_context_set_stroke_color(ctx, rail_fg);
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_line(ctx, GPoint(cx - 5, y_ok), GPoint(cx - 1, y_ok + 4));
  graphics_draw_line(ctx, GPoint(cx - 1, y_ok + 4), GPoint(cx + 6, y_ok - 4));
  graphics_context_set_stroke_width(ctx, 1);

  /* - icon */
  w_fill_rect(ctx, GRect(cx - 5, y_dn - 1, 11, 2), 0, GCornerNone, adj_at_min() ? rail_dim : rail_fg);

  int cw      = bar_x - left_pad - 6;
  int y_title = PBL_IF_ROUND_ELSE(44, PBL_IF_COLOR_ELSE(18, 10));
  int y_hint  = y_title + PBL_IF_COLOR_ELSE(24, 20);
  int y_val   = b.size.h / 2 - PBL_IF_COLOR_ELSE(22, 18);
  int y_bar   = y_val + PBL_IF_COLOR_ELSE(42, 34);
  int y_foot  = y_bar + 12;

  w_draw_txt(ctx, s_modal.title, PBL_IF_COLOR_ELSE(3, 1),
             GRect(left_pad, y_title, cw, 24), GTextAlignmentCenter, GColorWhite);

  char hint_buf[32];
  if (s_modal.hint[0]) {
    strncpy(hint_buf, s_modal.hint, sizeof(hint_buf) - 1);
    hint_buf[sizeof(hint_buf) - 1] = '\0';
  } else {
    snprintf(hint_buf, sizeof(hint_buf), "%ld - %ld %s",
             (long)s_modal.min_val, (long)s_modal.max_val, s_modal.unit);
  }
  w_draw_txt(ctx, hint_buf, 0, GRect(left_pad, y_hint, cw, 18),
             GTextAlignmentCenter, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));

  char val_buf[24];
  fmt_adj_val(s_modal.cur_val, val_buf, sizeof(val_buf));
  bool changed = (s_modal.cur_val != s_orig_val);
  w_draw_txt(ctx, val_buf, PBL_IF_COLOR_ELSE(5, 4), GRect(left_pad, y_val, cw, 36),
             GTextAlignmentCenter, changed ? PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite) : GColorWhite);

  /* Progress track */
  int track_x = left_pad + 6, track_w = cw - 12;
  if (track_w > 20) {
    w_fill_rect(ctx, GRect(track_x, y_bar, track_w, 6), 3, GCornersAll,
                PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
#if !defined(PBL_COLOR)
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_draw_round_rect(ctx, GRect(track_x, y_bar, track_w, 6), 3);
#endif
    int pct = adj_pct();
    int fill_w = (track_w * pct) / 100;
    if (fill_w < 6 && pct > 0) fill_w = 6;
    if (fill_w > 0) {
      w_fill_rect(ctx, GRect(track_x, y_bar, fill_w, 6), 3, GCornersAll,
                  PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
    }
  }

  char foot[32];
  if (changed) {
    char ob[18];
    fmt_adj_val(s_orig_val, ob, sizeof(ob));
    snprintf(foot, sizeof(foot), "Was: %s", ob);
  } else {
    snprintf(foot, sizeof(foot), "UP/DN adj, SEL set");
  }
  w_draw_txt(ctx, foot, 0, GRect(left_pad, y_foot, cw, 20), GTextAlignmentCenter,
             changed ? PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite)
                     : PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
}

static __attribute__((noinline)) void prv_modal_step_graph(int8_t dir) {
  if (s_modal.bound == 2 || s_modal.bound == 3) {
    if (s_modal.preset_count > 0) {
      if (dir > 0) {
        s_preset_idx = (uint8_t)((s_preset_idx + 1u) % s_modal.preset_count);
      } else {
        s_preset_idx = (uint8_t)((s_preset_idx + s_modal.preset_count - 1u) % s_modal.preset_count);
      }
      s_modal.cur_val = s_modal.presets[s_preset_idx];
    }
    if (s_modal_layer) layer_mark_dirty(s_modal_layer);
    return;
  }

  int32_t lo = 0, hi = 0;
  graph_adj_limits(&lo, &hi);
  if (s_modal.preset_count > 0) {
    int16_t idx = (int16_t)s_preset_idx + dir;
    while (idx >= 0 && idx < (int16_t)s_modal.preset_count) {
      int32_t pv = s_modal.presets[idx];
      if (pv >= lo && pv <= hi) {
        s_preset_idx = (uint8_t)idx;
        s_modal.cur_val = pv;
        break;
      }
      idx = (int16_t)(idx + dir);
    }
  } else {
    uint8_t accel = graph_adj_accel(dir);
    s_modal.cur_val = w_clamp(s_modal.cur_val + s_modal.step * (int32_t)accel * (int32_t)dir, lo, hi);
  }
  if (s_modal_layer) layer_mark_dirty(s_modal_layer);
}

static void prv_modal_step(int8_t dir) {
  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    pui_modal_confirm_cb_t cb = s_on_confirm;
    s_on_confirm = NULL;
    window_stack_pop(true);
    if (dir > 0) vibes_short_pulse();
    if (cb) cb(s_modal.path, s_modal.id, dir > 0);
    return;
  }
  if (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) {
    prv_modal_step_graph(dir);
    return;
  }
  if (s_modal.preset_count > 0) {
    int16_t ni = (int16_t)s_preset_idx + dir;
    if (ni >= 0 && ni < (int16_t)s_modal.preset_count) {
      s_preset_idx = (uint8_t)ni;
      s_modal.cur_val = s_modal.presets[s_preset_idx];
    }
  } else if (s_modal.mode == PUI_ADJ_TIMER) {
    s_modal.cur_val = (dir > 0) ? timer_step_up(s_modal.cur_val, s_modal.max_val)
                                : timer_step_down(s_modal.cur_val, s_modal.min_val);
  } else {
    s_modal.cur_val = w_clamp(s_modal.cur_val + (dir > 0 ? s_modal.step : -s_modal.step),
                              s_modal.min_val, s_modal.max_val);
  }
  if (s_modal_layer) layer_mark_dirty(s_modal_layer);
}

static void prv_modal_up(ClickRecognizerRef r, void *ctx) { (void)r; (void)ctx; prv_modal_step(+1); }
static void prv_modal_dn(ClickRecognizerRef r, void *ctx) { (void)r; (void)ctx; prv_modal_step(-1); }

static void prv_modal_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_modal.kind != PUI_MODAL_ADJUST && s_modal.kind != PUI_MODAL_GRAPH_ADJUST) return;
  pui_modal_adjust_cb_t cb = s_on_adjust;
  int32_t val = s_modal.cur_val;
  s_on_adjust = NULL;
  vibes_short_pulse();
  window_stack_pop(true);
  if (cb) cb(s_modal.path, s_modal.id, val);
}

static void prv_modal_clicks(void *ctx) {
  (void)ctx;
  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    window_single_click_subscribe(BUTTON_ID_UP, prv_modal_up);
    window_single_click_subscribe(BUTTON_ID_DOWN, prv_modal_dn);
  } else {
    uint16_t rep_ms = (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) ? 80u : 100u;
    window_single_repeating_click_subscribe(BUTTON_ID_UP, rep_ms, prv_modal_up);
    window_single_repeating_click_subscribe(BUTTON_ID_DOWN, rep_ms, prv_modal_dn);
    window_single_click_subscribe(BUTTON_ID_SELECT, prv_modal_sel);
  }
}

#ifdef PUI_HAS_TOUCH
static void prv_modal_detach_recs(Window *w) {
  for (uint8_t i = 0; i < s_modal_rec_n; i++) {
    if (s_modal_recs[i]) {
      window_detach_recognizer(w, s_modal_recs[i]);
      recognizer_destroy(s_modal_recs[i]);
      s_modal_recs[i] = NULL;
    }
  }
  s_modal_rec_n = 0;
}

static void prv_modal_pan_v_cb(const Recognizer *r, RecognizerEvent ev) {
  if (s_modal.kind != PUI_MODAL_GRAPH_ADJUST) return;
  if (ev == RecognizerEvent_Started) {
    s_modal_touch_base = s_modal.cur_val;
    s_modal_touch_pidx = s_preset_idx;
    return;
  }
  if (ev != RecognizerEvent_Updated) return;
  int16_t dy = pan_recognizer_get_delta_since_start(r).y;
  int32_t steps = -(int32_t)dy / ((s_modal.preset_count > 0) ? 14 : 10);
  if (s_modal.preset_count > 0) {
    int32_t n = (int32_t)s_modal.preset_count;
    int32_t idx;
    if (s_modal.bound == 2 || s_modal.bound == 3) {
      idx = ((int32_t)s_modal_touch_pidx + steps) % n;
      if (idx < 0) idx += n;
    } else {
      idx = (int32_t)s_modal_touch_pidx + steps;
      if (idx < 0) idx = 0;
      if (idx >= n) idx = n - 1;
      int32_t lo = 0, hi = 0;
      graph_adj_limits(&lo, &hi);
      if (s_modal.presets[idx] < lo || s_modal.presets[idx] > hi) return;
    }
    s_preset_idx = (uint8_t)idx;
    s_modal.cur_val = s_modal.presets[s_preset_idx];
  } else {
    int32_t lo = 0, hi = 0;
    graph_adj_limits(&lo, &hi);
    int32_t next = s_modal_touch_base + steps * s_modal.step;
    if (next < lo) next = lo;
    if (next > hi) next = hi;
    s_modal.cur_val = next;
  }
  if (s_modal_layer) layer_mark_dirty(s_modal_layer);
}

static void prv_modal_tap_cb(const Recognizer *r, RecognizerEvent ev) {
  if (ev != RecognizerEvent_Completed || !s_modal_win || s_modal.kind != PUI_MODAL_GRAPH_ADJUST) return;
  GPoint pt = tap_recognizer_get_tap_point(r);
  GRect b = layer_get_bounds(window_get_root_layer(s_modal_win));
  if (pt.y < PBL_IF_ROUND_ELSE(48, 28)) {
    window_stack_pop(true);
    return;
  }
  if (pt.y >= b.size.h - 48) {
    prv_modal_sel(NULL, NULL);
    return;
  }
  if (pt.y < b.size.h / 2) prv_modal_step_graph(+1);
  else prv_modal_step_graph(-1);
}
#endif

static void prv_modal_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_modal_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_modal_layer, prv_modal_draw);
  layer_add_child(root, s_modal_layer);
#ifdef PUI_HAS_TOUCH
  if (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) {
    window_set_touch_bridge_disabled(w, true);
    Recognizer *pan = pan_recognizer_create(prv_modal_pan_v_cb, NULL, PanAxis_Vertical);
    Recognizer *tap = tap_recognizer_create(prv_modal_tap_cb, NULL);
    if (pan && s_modal_rec_n < 2) { window_attach_recognizer(w, pan); s_modal_recs[s_modal_rec_n++] = pan; }
    if (tap && s_modal_rec_n < 2) { window_attach_recognizer(w, tap); s_modal_recs[s_modal_rec_n++] = tap; }
  }
#endif
}

static void prv_modal_unload(Window *w) {
#ifdef PUI_HAS_TOUCH
  prv_modal_detach_recs(w);
#endif
  if (s_modal_layer) {
    layer_destroy(s_modal_layer);
    s_modal_layer = NULL;
  }
  window_destroy(w);
  s_modal_win = NULL;
}

void pui_modal_push(const pui_modal_t *modal,
                    pui_modal_adjust_cb_t on_adjust,
                    pui_modal_confirm_cb_t on_confirm) {
  if (!modal || modal->kind == PUI_MODAL_NONE) return;
  if (s_modal_win) {
    window_stack_remove(s_modal_win, false);
  }
  s_modal = *modal;
  s_orig_val = modal->cur_val;
  s_preset_idx = 0;
  s_adj_hold_streak = 0;
  s_adj_dir = 0;
  s_adj_last_ms = 0;

  if (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) {
    if (s_modal.bound == 2 && s_modal.preset_count == 0) {
      for (uint8_t i = 0; i < 10; i++) s_modal.presets[i] = (int32_t)k_gcolors[i].col;
      s_modal.preset_count = 10;
    } else if (s_modal.bound == 3 && s_modal.preset_count == 0) {
      for (uint8_t i = 0; i < 8; i++) s_modal.presets[i] = (int32_t)(i + 1u);
      s_modal.preset_count = 8;
    }
  }

  if (s_modal.preset_count > 0) {
    bool exact = false;
    int32_t best_diff = 0x7FFFFFFF;
    for (uint8_t i = 0; i < s_modal.preset_count; i++) {
      if (s_modal.presets[i] == s_modal.cur_val) {
        s_preset_idx = i;
        exact = true;
        break;
      }
      int32_t d = s_modal.presets[i] - s_modal.cur_val;
      if (d < 0) d = -d;
      if (d < best_diff) { best_diff = d; s_preset_idx = i; }
    }
    if (exact || s_modal.kind != PUI_MODAL_GRAPH_ADJUST || (s_modal.bound != 2 && s_modal.bound != 3)) {
      s_modal.cur_val = s_modal.presets[s_preset_idx];
    } else {
      s_preset_idx = 0;
    }
  } else {
    int32_t lo = s_modal.min_val, hi = s_modal.max_val;
    if (s_modal.kind == PUI_MODAL_GRAPH_ADJUST) graph_adj_limits(&lo, &hi);
    s_modal.cur_val = w_clamp(s_modal.cur_val, lo, hi);
  }
  s_on_adjust = on_adjust;
  s_on_confirm = on_confirm;

  s_modal_win = window_create();
  window_set_background_color(s_modal_win, GColorBlack);
  window_set_click_config_provider(s_modal_win, prv_modal_clicks);
  window_set_window_handlers(s_modal_win, (WindowHandlers){
    .load   = prv_modal_load,
    .unload = prv_modal_unload,
  });
  window_stack_push(s_modal_win, true);
}

bool pui_modal_is_open(void) { return s_modal_win != NULL; }
void pui_modal_close(void) {
  if (s_modal_win) window_stack_remove(s_modal_win, true);
}
const pui_modal_t *pui_modal_current(void) { return &s_modal; }
void pui_modal_set_graph_source(const pui_graph_t *graph_snap) { s_graph_snap = graph_snap; }
void pui_modal_notify_graph_updated(void) {
  if (s_modal_win && s_modal_layer && s_modal.kind == PUI_MODAL_GRAPH_ADJUST) {
    layer_mark_dirty(s_modal_layer);
  }
}
