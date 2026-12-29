#include "pui_widgets.h"
#include "pui_cache.h"
#include "pui_graph.h"
#include <stdio.h>
#include <string.h>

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

static GFont pui_font(uint8_t code) {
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
  graphics_context_set_stroke_color(ctx, tint);
  graphics_context_set_fill_color(ctx, tint);
  graphics_context_set_stroke_width(ctx, 2);

  int16_t cx = (int16_t)(ox + 12);
  int16_t cy = (int16_t)(oy + 12);

  switch (id) {
    case 1: /* Bolt / Power */
      graphics_draw_line(ctx, GPoint(ox + 14, oy + 3), GPoint(ox + 7, oy + 13));
      graphics_draw_line(ctx, GPoint(ox + 7, oy + 13), GPoint(ox + 13, oy + 13));
      graphics_draw_line(ctx, GPoint(ox + 13, oy + 13), GPoint(ox + 9, oy + 21));
      break;
    case 2: /* Battery */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_round_rect(ctx, GRect(ox + 3, oy + 7, 16, 10), 2);
      graphics_fill_rect(ctx, GRect(ox + 19, oy + 10, 2, 4), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(ox + 5, oy + 9, 9, 6), 1, GCornersAll);
      break;
    case 3: /* Plug / AC */
      graphics_draw_line(ctx, GPoint(ox + 8, oy + 4), GPoint(ox + 8, oy + 9));
      graphics_draw_line(ctx, GPoint(ox + 16, oy + 4), GPoint(ox + 16, oy + 9));
      graphics_fill_rect(ctx, GRect(ox + 6, oy + 9, 12, 6), 2, GCornersBottom);
      graphics_draw_line(ctx, GPoint(cx, oy + 15), GPoint(cx, oy + 21));
      break;
    case 4: /* USB */
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(cx, oy + 20));
      graphics_draw_line(ctx, GPoint(cx, oy + 13), GPoint(ox + 7, oy + 9));
      graphics_draw_line(ctx, GPoint(cx, oy + 11), GPoint(ox + 17, oy + 8));
      graphics_fill_circle(ctx, GPoint(cx, oy + 19), 2);
      graphics_fill_circle(ctx, GPoint(ox + 7, oy + 8), 2);
      graphics_fill_rect(ctx, GRect(ox + 15, oy + 6, 4, 4), 0, GCornerNone);
      break;
    case 5: /* Sun / Solar */
      graphics_fill_circle(ctx, GPoint(cx, cy), 4);
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_line(ctx, GPoint(cx, oy + 3), GPoint(cx, oy + 6));
      graphics_draw_line(ctx, GPoint(cx, oy + 18), GPoint(cx, oy + 21));
      graphics_draw_line(ctx, GPoint(ox + 3, cy), GPoint(ox + 6, cy));
      graphics_draw_line(ctx, GPoint(ox + 18, cy), GPoint(ox + 21, cy));
      graphics_draw_line(ctx, GPoint(ox + 6, oy + 6), GPoint(ox + 8, oy + 8));
      graphics_draw_line(ctx, GPoint(ox + 16, oy + 16), GPoint(ox + 18, oy + 18));
      graphics_draw_line(ctx, GPoint(ox + 18, oy + 6), GPoint(ox + 16, oy + 8));
      graphics_draw_line(ctx, GPoint(ox + 8, oy + 16), GPoint(ox + 6, oy + 18));
      break;
    case 6: /* Thermometer */
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(cx, oy + 16));
      graphics_fill_circle(ctx, GPoint(cx, oy + 17), 4);
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_round_rect(ctx, GRect(cx - 2, oy + 3, 5, 13), 2);
      break;
    case 7: /* Wi-Fi */
      graphics_draw_arc(ctx, GRect(ox + 3, oy + 6, 18, 18), GOvalScaleModeFitCircle,
                        DEG_TO_TRIGANGLE(-50), DEG_TO_TRIGANGLE(50));
      graphics_draw_arc(ctx, GRect(ox + 7, oy + 10, 10, 10), GOvalScaleModeFitCircle,
                        DEG_TO_TRIGANGLE(-50), DEG_TO_TRIGANGLE(50));
      graphics_fill_circle(ctx, GPoint(cx, oy + 18), 2);
      break;
    case 8: /* Bluetooth */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_line(ctx, GPoint(cx, oy + 3), GPoint(cx, oy + 21));
      graphics_draw_line(ctx, GPoint(cx, oy + 3), GPoint(ox + 17, oy + 8));
      graphics_draw_line(ctx, GPoint(ox + 17, oy + 8), GPoint(ox + 7, oy + 16));
      graphics_draw_line(ctx, GPoint(ox + 7, oy + 8), GPoint(ox + 17, oy + 16));
      graphics_draw_line(ctx, GPoint(ox + 17, oy + 16), GPoint(cx, oy + 21));
      break;
    case 9: /* Gauge / Meter */
      graphics_draw_arc(ctx, GRect(ox + 3, oy + 5, 18, 18), GOvalScaleModeFitCircle,
                        DEG_TO_TRIGANGLE(-110), DEG_TO_TRIGANGLE(110));
      graphics_draw_line(ctx, GPoint(cx, oy + 15), GPoint(ox + 17, oy + 9));
      graphics_fill_circle(ctx, GPoint(cx, oy + 15), 2);
      break;
    case 10: /* Graph / Chart */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 4), GPoint(ox + 4, oy + 20));
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 20), GPoint(ox + 20, oy + 20));
      graphics_context_set_stroke_width(ctx, 2);
      graphics_draw_line(ctx, GPoint(ox + 6, oy + 16), GPoint(ox + 10, oy + 11));
      graphics_draw_line(ctx, GPoint(ox + 10, oy + 11), GPoint(ox + 14, oy + 14));
      graphics_draw_line(ctx, GPoint(ox + 14, oy + 14), GPoint(ox + 19, oy + 7));
      break;
    case 11: /* Gear / Settings */
      graphics_draw_circle(ctx, GPoint(cx, cy), 5);
      graphics_fill_rect(ctx, GRect(cx - 1, oy + 3, 3, 3), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(cx - 1, oy + 18, 3, 3), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(ox + 3, cy - 1, 3, 3), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(ox + 18, cy - 1, 3, 3), 0, GCornerNone);
      break;
    case 12: /* Warning / Alert */
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(ox + 4, oy + 19));
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 19), GPoint(ox + 20, oy + 19));
      graphics_draw_line(ctx, GPoint(ox + 20, oy + 19), GPoint(cx, oy + 4));
      graphics_draw_line(ctx, GPoint(cx, oy + 10), GPoint(cx, oy + 14));
      graphics_draw_pixel(ctx, GPoint(cx, oy + 17));
      break;
    case 13: /* Check / OK */
      graphics_draw_line(ctx, GPoint(ox + 5, oy + 12), GPoint(ox + 10, oy + 17));
      graphics_draw_line(ctx, GPoint(ox + 10, oy + 17), GPoint(ox + 19, oy + 7));
      break;
    case 14: /* Clock / Timer */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_circle(ctx, GPoint(cx, cy), 8);
      graphics_context_set_stroke_width(ctx, 2);
      graphics_draw_line(ctx, GPoint(cx, cy), GPoint(cx, oy + 7));
      graphics_draw_line(ctx, GPoint(cx, cy), GPoint(ox + 16, cy));
      break;
    case 15: /* Light / Bulb */
      graphics_draw_circle(ctx, GPoint(cx, oy + 10), 5);
      graphics_fill_rect(ctx, GRect(cx - 3, oy + 16, 7, 3), 1, GCornersAll);
      graphics_draw_line(ctx, GPoint(cx - 2, oy + 20), GPoint(cx + 2, oy + 20));
      break;
    case 16: /* Chip / MCU */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_rect(ctx, GRect(ox + 7, oy + 7, 10, 10));
      graphics_fill_rect(ctx, GRect(ox + 10, oy + 10, 4, 4), 0, GCornerNone);
      for (int16_t k = 9; k <= 15; k += 3) {
        graphics_draw_line(ctx, GPoint(ox + k, oy + 4), GPoint(ox + k, oy + 7));
        graphics_draw_line(ctx, GPoint(ox + k, oy + 17), GPoint(ox + k, oy + 20));
        graphics_draw_line(ctx, GPoint(ox + 4, oy + k), GPoint(ox + 7, oy + k));
        graphics_draw_line(ctx, GPoint(ox + 17, oy + k), GPoint(ox + 20, oy + k));
      }
      break;
    case 17: /* Cloud */
      graphics_fill_circle(ctx, GPoint(ox + 9, oy + 14), 4);
      graphics_fill_circle(ctx, GPoint(ox + 15, oy + 14), 4);
      graphics_fill_circle(ctx, GPoint(cx, oy + 11), 5);
      graphics_fill_rect(ctx, GRect(ox + 8, oy + 13, 8, 5), 0, GCornerNone);
      break;
    case 18: /* Rain / Drop */
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(ox + 7, oy + 14));
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(ox + 17, oy + 14));
      graphics_fill_circle(ctx, GPoint(cx, oy + 15), 5);
      break;
    case 19: /* Wind */
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 9), GPoint(ox + 17, oy + 9));
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 13), GPoint(ox + 20, oy + 13));
      graphics_draw_line(ctx, GPoint(ox + 6, oy + 17), GPoint(ox + 15, oy + 17));
      break;
    case 20: /* Home */
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(ox + 4, oy + 11));
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(ox + 20, oy + 11));
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_rect(ctx, GRect(ox + 6, oy + 11, 12, 9));
      graphics_fill_rect(ctx, GRect(cx - 2, oy + 14, 4, 6), 0, GCornerNone);
      break;
    case 21: /* Folder / Menu */
      graphics_context_set_stroke_width(ctx, 2);
      graphics_draw_line(ctx, GPoint(ox + 5, oy + 7), GPoint(ox + 19, oy + 7));
      graphics_draw_line(ctx, GPoint(ox + 5, oy + 12), GPoint(ox + 19, oy + 12));
      graphics_draw_line(ctx, GPoint(ox + 5, oy + 17), GPoint(ox + 19, oy + 17));
      break;
    case 22: /* Sliders / Adjust */
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 8), GPoint(ox + 20, oy + 8));
      graphics_draw_line(ctx, GPoint(ox + 4, oy + 16), GPoint(ox + 20, oy + 16));
      graphics_fill_circle(ctx, GPoint(ox + 10, oy + 8), 3);
      graphics_fill_circle(ctx, GPoint(ox + 15, oy + 16), 3);
      break;
    case 23: /* Signal / Radio */
      graphics_fill_rect(ctx, GRect(ox + 5, oy + 15, 3, 5), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(ox + 10, oy + 11, 3, 9), 0, GCornerNone);
      graphics_fill_rect(ctx, GRect(ox + 15, oy + 6, 3, 14), 0, GCornerNone);
      break;
    case 24: /* Star / Pin */
    default:
      graphics_draw_line(ctx, GPoint(cx, oy + 4), GPoint(cx, oy + 20));
      graphics_draw_line(ctx, GPoint(ox + 5, oy + 8), GPoint(ox + 19, oy + 16));
      graphics_draw_line(ctx, GPoint(ox + 19, oy + 8), GPoint(ox + 5, oy + 16));
      break;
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
static void draw_stat_card(GContext *ctx, GRect r, const pui_elem_t *el, bool large) {
#if defined(PBL_COLOR)
  GColor bg = pui_gcolor(el->bg_color, GColorOxfordBlue);
  GColor accent = pui_gcolor(el->color, GColorCyan);
  GColor sub_col = GColorLightGray;
  graphics_context_set_fill_color(ctx, bg);
  graphics_fill_rect(ctx, r, 4, GCornersAll);
#else
  GColor accent = GColorWhite;
  GColor sub_col = GColorWhite;
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_draw_round_rect(ctx, r, 4);
#endif
  graphics_context_set_text_color(ctx, accent);
  graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                     GRect(r.origin.x + 2, r.origin.y + 1, r.size.w - 4, 16),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  graphics_draw_text(ctx, el->v,
                     fonts_get_system_font(large ? FONT_KEY_GOTHIC_24_BOLD : FONT_KEY_GOTHIC_18_BOLD),
                     GRect(r.origin.x + 2, r.origin.y + (large ? 14 : 13), r.size.w - 4, 26),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  if (el->s[0] && r.size.h >= 46) {
    graphics_context_set_text_color(ctx, sub_col);
    graphics_draw_text(ctx, el->s, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(r.origin.x + 2, r.origin.y + r.size.h - 17, r.size.w - 4, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
}

/* ---- Generic Canvas Screen Renderer ---- */
void pui_draw_canvas(GContext *ctx, GRect b, const pui_canvas_t *c,
                     const char *fallback_hdr, const char *link_badge, uint8_t link_color) {
  bool is_round = PBL_IF_ROUND_ELSE(true, false);
  bool large = (b.size.w >= 180);
  int16_t pad = is_round ? 22 : 6;

  graphics_context_set_fill_color(ctx, pui_gcolor(c->bg_color, GColorBlack));
  graphics_fill_rect(ctx, b, 0, GCornerNone);

  /* Optional outer radial ring on round screens if any bar has style==1 */
  for (uint8_t i = 0; i < c->elem_count; i++) {
    const pui_elem_t *el = &c->elems[i];
    if (el->type == PUI_EL_BAR && el->style == 1 && is_round) {
      GRect ring = grect_inset(b, GEdgeInsets(4));
      graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
      graphics_fill_radial(ctx, ring, GOvalScaleModeFitCircle, 8, 0, TRIG_MAX_ANGLE);
      int32_t pct = el->num;
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      int32_t sweep = (int32_t)((uint32_t)pct * TRIG_MAX_ANGLE / 100u);
      graphics_context_set_fill_color(ctx, bar_fill_color(pct, el->lo, el->hi, el->color));
      graphics_fill_radial(ctx, ring, GOvalScaleModeFitCircle, 8, 0, sweep);
      break;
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
          graphics_context_set_fill_color(ctx, hbg);
          graphics_fill_rect(ctx, pill, 10, GCornersAll);
          graphics_context_set_text_color(ctx, hfg);
          graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                             GRect(pill.origin.x + 6, pill.origin.y + 1, pill.size.w - 12, 18),
                             GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
          y = (int16_t)(y + 24);
        } else {
          int16_t hh = large ? 22 : 19;
          graphics_context_set_fill_color(ctx, hbg);
          graphics_fill_rect(ctx, GRect(0, y, b.size.w, hh), 0, GCornerNone);
          graphics_context_set_text_color(ctx, hfg);
          graphics_draw_text(ctx, el->t,
                             fonts_get_system_font(large ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_14_BOLD),
                             GRect(4, y, b.size.w - 44, hh),
                             GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
          const char *badge = el->v[0] ? el->v : (link_badge ? link_badge : "");
          if (badge[0]) {
            graphics_draw_text(ctx, badge, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                               GRect(b.size.w - 44, y + 1, 40, hh),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
          }
          y = (int16_t)(y + hh + 3);
        }
        break;
      }

      case PUI_EL_ALERT: {
        GColor abg = PBL_IF_COLOR_ELSE(pui_gcolor(el->bg_color ? el->bg_color : el->color, GColorRed),
                                       GColorWhite);
        GColor afg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
        GRect ar = GRect(pad, y, b.size.w - 2 * pad, 18);
        graphics_context_set_fill_color(ctx, abg);
        graphics_fill_rect(ctx, ar, 4, GCornersAll);
        graphics_context_set_text_color(ctx, afg);
        graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                           GRect(ar.origin.x + 4, ar.origin.y, ar.size.w - 8, 17),
                           GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
        y = (int16_t)(y + 21);
        break;
      }

      case PUI_EL_TEXT: {
        GFont f = pui_font(el->font);
        int16_t lh = (el->font >= 6) ? 38 : (el->font == 5 ? 30 : (el->font == 4 ? 26 : (el->font >= 2 ? 20 : 16)));
        graphics_context_set_text_color(ctx, pui_gcolor(el->color, GColorWhite));
        graphics_draw_text(ctx, el->t, f, GRect(pad, y, b.size.w - 2 * pad, lh + 2),
                           GTextOverflowModeTrailingEllipsis,
                           is_round ? GTextAlignmentCenter : pui_align(el->align), NULL);
        y = (int16_t)(y + lh + 2);
        break;
      }

      case PUI_EL_BAR: {
        if (el->style == 1 && is_round) {
          /* Outer radial ring already drawn; render hero value + optional subline */
          if (el->v[0]) {
            graphics_context_set_text_color(ctx, GColorWhite);
            graphics_draw_text(ctx, el->v, fonts_get_system_font(FONT_KEY_LECO_38_BOLD_NUMBERS),
                               GRect(pad, y - 2, b.size.w - 2 * pad, 42),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
            y = (int16_t)(y + 40);
          }
          if (el->t[0]) {
            graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
            graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                               GRect(pad, y, b.size.w - 2 * pad, 17),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
            y = (int16_t)(y + 18);
          }
          break;
        }
        if (el->style == 1 && el->v[0]) {
          /* Hero percentage gauge on rectangular displays (big value left, meta right, fill bar below) */
          int16_t cw = (int16_t)(b.size.w - 2 * pad);
          int16_t vh = large ? 30 : 25;
          GFont vf = fonts_get_system_font(large ? FONT_KEY_GOTHIC_28_BOLD : FONT_KEY_GOTHIC_24_BOLD);
          graphics_context_set_text_color(ctx, GColorWhite);
          graphics_draw_text(ctx, el->v, vf, GRect(pad, y - 4, cw / 2, vh + 4),
                             GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
          if (el->t[0]) {
            graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
            graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                               GRect(pad + cw / 2 - 14, y + (large ? 8 : 5), cw / 2 + 14, 18),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
          }
          y = (int16_t)(y + vh);
        } else if (el->t[0] || el->v[0]) {
          graphics_context_set_text_color(ctx, GColorWhite);
          if (el->t[0]) {
            graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                               GRect(pad, y, (b.size.w - 2 * pad) / 2, 16),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
          }
          if (el->v[0]) {
            graphics_draw_text(ctx, el->v, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                               GRect(pad + (b.size.w - 2 * pad) / 2, y, (b.size.w - 2 * pad) / 2, 16),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
          }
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
          /* 2-up paired stat cards */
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
        int16_t rw = (int16_t)(cw - lw);
        graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
        graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                           GRect(kpad, y, lw + 4, 16),
                           GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
        graphics_context_set_text_color(ctx, pui_gcolor(el->color, GColorWhite));
        graphics_draw_text(ctx, el->v, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                           GRect(kpad + lw, y, rw, 16),
                           GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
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
        graphics_context_set_text_color(ctx, pui_gcolor(el->color, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite)));
        graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                           GRect(fpad, fy, b.size.w - 2 * fpad, 16),
                           GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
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
        graphics_context_set_fill_color(ctx, bg);
        graphics_fill_rect(ctx, br, 4, GCornersAll);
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
          graphics_context_set_fill_color(ctx, pbg);
          graphics_fill_rect(ctx, pr, 3, GCornersAll);
          graphics_context_set_text_color(ctx, pfg);
          graphics_draw_text(ctx, el->v, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                             GRect(pr.origin.x + 1, pr.origin.y, pr.size.w - 2, 16),
                             GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
        }
        graphics_context_set_text_color(ctx, fg);
        graphics_draw_text(ctx, el->t, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                           GRect(br.origin.x + 6, br.origin.y + 3, br.size.w - rw - 12, 18),
                           GTextOverflowModeTrailingEllipsis,
                           el->v[0] ? GTextAlignmentLeft : GTextAlignmentCenter, NULL);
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
    graphics_context_set_fill_color(ctx, hbg);
    graphics_fill_rect(ctx, GRect(0, 0, b.size.w, 18), 0, GCornerNone);
    graphics_context_set_text_color(ctx, hfg);
    graphics_draw_text(ctx, fallback_hdr, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(4, 0, b.size.w - 8, 17),
                       GTextOverflowModeTrailingEllipsis,
                       is_round ? GTextAlignmentCenter : GTextAlignmentLeft, NULL);
  }
}

/* ---- Generic Menu Row with Optional 24x24 Left Icon & Right Badge ---- */
void pui_draw_menu_row(GContext *ctx, const Layer *cell_layer, const pui_menu_row_t *row) {
  GRect b = layer_get_bounds(cell_layer);
  bool hi = menu_cell_layer_is_highlighted(cell_layer);
  bool is_round = PBL_IF_ROUND_ELSE(true, false);

  GColor fg = PBL_IF_COLOR_ELSE(GColorWhite, hi ? GColorBlack : GColorWhite);
  GColor sub_fg = PBL_IF_COLOR_ELSE(hi ? GColorWhite : GColorLightGray, hi ? GColorBlack : GColorWhite);

  int16_t lx = is_round ? 16 : 6;
  int16_t rx = (int16_t)(b.size.w - (is_round ? 16 : 6));

  bool has_icon = (row->icon_id > 0 || row->icon_hash != 0);
  if (has_icon) {
    GRect ibox = GRect(lx, (b.size.h - PUI_ICON_H) / 2, PUI_ICON_W, PUI_ICON_H);
    pui_draw_icon(ctx, ibox, row->icon_id, row->icon_hash, row->icon_color, hi);
    lx = (int16_t)(lx + PUI_ICON_W + 6);
  }

  int16_t badge_w = 0;
  if (row->badge[0]) {
    badge_w = (int16_t)(strlen(row->badge) * 7 + 8);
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
    graphics_context_set_fill_color(ctx, bbg);
    graphics_fill_rect(ctx, br, 4, GCornersAll);
    graphics_context_set_text_color(ctx, bfg);
    graphics_draw_text(ctx, row->badge, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(br.origin.x + 2, br.origin.y, br.size.w - 4, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    rx = (int16_t)(rx - badge_w - 4);
  }

  int16_t tw = (int16_t)(rx - lx);
  if (tw < 16) tw = 16;

  graphics_context_set_text_color(ctx, fg);
  if (row->sub[0]) {
    graphics_draw_text(ctx, row->title, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(lx, 2, tw, 22),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_context_set_text_color(ctx, sub_fg);
    graphics_draw_text(ctx, row->sub, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(lx, 23, tw, 17),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  } else {
    graphics_draw_text(ctx, row->title, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(lx, (b.size.h - 22) / 2 - 1, tw, 22),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }
}

void pui_draw_toast(GContext *ctx, GRect b, const pui_toast_t *toast) {
  if (!toast || !toast->text[0]) return;
  int16_t pad = PBL_IF_ROUND_ELSE(24, 8);
  GRect r = GRect(pad, b.size.h - PBL_IF_ROUND_ELSE(44, 28), b.size.w - 2 * pad, 22);
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(pui_gcolor(toast->color, GColorCobaltBlue),
                                                         GColorWhite));
  graphics_fill_rect(ctx, r, 6, GCornersAll);
  graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack));
  graphics_draw_text(ctx, toast->text, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                     GRect(r.origin.x + 4, r.origin.y + 2, r.size.w - 8, 18),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

/* ---- Interactive + / check / - Adjuster & Confirm Modals ---- */
static Window                 *s_modal_win;
static Layer                  *s_modal_layer;
static pui_modal_t             s_modal;
static int32_t                 s_orig_val;
static uint8_t                 s_preset_idx;
static pui_modal_adjust_cb_t   s_on_adjust;
static pui_modal_confirm_cb_t  s_on_confirm;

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

static void fmt_adj_val(int32_t v, char *buf, size_t cap) {
  if (s_modal.fmt == PUI_FMT_DUR_S) {
    if (v <= 0) { snprintf(buf, cap, "Off"); return; }
    if (v < 60) { snprintf(buf, cap, "%ld sec", (long)v); return; }
    int32_t hrs = v / 3600;
    int32_t mins = (v % 3600) / 60;
    if (hrs == 0) snprintf(buf, cap, "%ld min", (long)mins);
    else if (mins == 0) snprintf(buf, cap, "%ld hr", (long)hrs);
    else snprintf(buf, cap, "%ldh %ldm", (long)hrs, (long)mins);
    return;
  }
  if (s_modal.fmt == PUI_FMT_DUR_MIN) {
    if (v <= 0) { snprintf(buf, cap, "Never"); return; }
    if (v < 60) { snprintf(buf, cap, "%ld min", (long)v); return; }
    int32_t hrs = v / 60;
    int32_t rem = v % 60;
    if (rem == 0) snprintf(buf, cap, "%ld hr", (long)hrs);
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

  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    graphics_context_set_fill_color(ctx,
        PBL_IF_COLOR_ELSE(s_modal.danger ? GColorDarkCandyAppleRed : GColorOxfordBlue, GColorBlack));
    graphics_fill_rect(ctx, b, 0, GCornerNone);
    graphics_context_set_text_color(ctx, GColorWhite);

    int16_t pad = PBL_IF_ROUND_ELSE(28, 10);
    graphics_draw_text(ctx, s_modal.title, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                       GRect(pad, PBL_IF_ROUND_ELSE(36, 16), b.size.w - 2 * pad, 30),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    graphics_draw_text(ctx, s_modal.body, fonts_get_system_font(FONT_KEY_GOTHIC_18),
                       GRect(pad, PBL_IF_ROUND_ELSE(74, 52), b.size.w - 2 * pad, 80),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    graphics_draw_text(ctx, "UP: Confirm  DN: Cancel", fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(pad, b.size.h - PBL_IF_ROUND_ELSE(56, 28), b.size.w - 2 * pad, 22),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    return;
  }

  /* Adjuster (+ / check / - right-edge rail, matching pebble_ble_anker/src/c/ui_menu.c) */
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, b, 0, GCornerNone);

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

  graphics_context_set_fill_color(ctx, rail_bg);
  graphics_fill_rect(ctx, GRect(bar_x, bar_y, bar_w, bar_h),
                     PBL_IF_ROUND_ELSE(10, 0),
                     PBL_IF_ROUND_ELSE(GCornersLeft, GCornerNone));

  int cx   = bar_x + bar_w / 2 - PBL_IF_ROUND_ELSE(2, 0);
  int y_up = bar_y + bar_h / 6;
  int y_ok = bar_y + bar_h / 2;
  int y_dn = bar_y + (5 * bar_h) / 6;

  /* + icon */
  graphics_context_set_fill_color(ctx, adj_at_max() ? rail_dim : rail_fg);
  graphics_fill_rect(ctx, GRect(cx - 5, y_up - 1, 11, 2), 0, GCornerNone);
  graphics_fill_rect(ctx, GRect(cx - 1, y_up - 5, 2, 11), 0, GCornerNone);

  /* checkmark icon */
  graphics_context_set_stroke_color(ctx, rail_fg);
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_line(ctx, GPoint(cx - 5, y_ok), GPoint(cx - 1, y_ok + 4));
  graphics_draw_line(ctx, GPoint(cx - 1, y_ok + 4), GPoint(cx + 6, y_ok - 4));
  graphics_context_set_stroke_width(ctx, 1);

  /* - icon */
  graphics_context_set_fill_color(ctx, adj_at_min() ? rail_dim : rail_fg);
  graphics_fill_rect(ctx, GRect(cx - 5, y_dn - 1, 11, 2), 0, GCornerNone);

  int cw      = bar_x - left_pad - 6;
  int y_title = PBL_IF_ROUND_ELSE(44, PBL_IF_COLOR_ELSE(18, 10));
  int y_hint  = y_title + PBL_IF_COLOR_ELSE(24, 20);
  int y_val   = b.size.h / 2 - PBL_IF_COLOR_ELSE(22, 18);
  int y_bar   = y_val + PBL_IF_COLOR_ELSE(42, 34);
  int y_foot  = y_bar + 12;

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, s_modal.title,
                     fonts_get_system_font(PBL_IF_COLOR_ELSE(FONT_KEY_GOTHIC_18_BOLD, FONT_KEY_GOTHIC_14_BOLD)),
                     GRect(left_pad, y_title, cw, 24),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  char hint_buf[32];
  if (s_modal.hint[0]) {
    strncpy(hint_buf, s_modal.hint, sizeof(hint_buf) - 1);
    hint_buf[sizeof(hint_buf) - 1] = '\0';
  } else {
    snprintf(hint_buf, sizeof(hint_buf), "%ld - %ld %s",
             (long)s_modal.min_val, (long)s_modal.max_val, s_modal.unit);
  }
  graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
  graphics_draw_text(ctx, hint_buf, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(left_pad, y_hint, cw, 18),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  char val_buf[24];
  fmt_adj_val(s_modal.cur_val, val_buf, sizeof(val_buf));
  bool changed = (s_modal.cur_val != s_orig_val);
  graphics_context_set_text_color(ctx, changed ? PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite) : GColorWhite);
  graphics_draw_text(ctx, val_buf,
                     fonts_get_system_font(PBL_IF_COLOR_ELSE(FONT_KEY_GOTHIC_28_BOLD, FONT_KEY_GOTHIC_24_BOLD)),
                     GRect(left_pad, y_val, cw, 36),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  /* Progress track */
  int track_x = left_pad + 6, track_w = cw - 12;
  if (track_w > 20) {
    graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
    graphics_fill_rect(ctx, GRect(track_x, y_bar, track_w, 6), 3, GCornersAll);
#if !defined(PBL_COLOR)
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_draw_round_rect(ctx, GRect(track_x, y_bar, track_w, 6), 3);
#endif
    int pct = adj_pct();
    int fill_w = (track_w * pct) / 100;
    if (fill_w < 6 && pct > 0) fill_w = 6;
    if (fill_w > 0) {
      graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorCyan, GColorWhite));
      graphics_fill_rect(ctx, GRect(track_x, y_bar, fill_w, 6), 3, GCornersAll);
    }
  }

  char foot[32];
  if (changed) {
    char ob[18];
    fmt_adj_val(s_orig_val, ob, sizeof(ob));
    snprintf(foot, sizeof(foot), "Was: %s", ob);
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
  } else {
    snprintf(foot, sizeof(foot), "UP/DN adj, SEL set");
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite));
  }
  graphics_draw_text(ctx, foot, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(left_pad, y_foot, cw, 20),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void prv_modal_up(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    pui_modal_confirm_cb_t cb = s_on_confirm;
    s_on_confirm = NULL;
    window_stack_pop(true);
    vibes_short_pulse();
    if (cb) cb(s_modal.path, s_modal.id, true);
    return;
  }
  if (s_modal.preset_count > 0) {
    if (s_preset_idx + 1 < s_modal.preset_count) {
      s_preset_idx++;
      s_modal.cur_val = s_modal.presets[s_preset_idx];
    }
  } else if (s_modal.mode == PUI_ADJ_TIMER) {
    s_modal.cur_val = timer_step_up(s_modal.cur_val, s_modal.max_val);
  } else {
    int32_t next = s_modal.cur_val + s_modal.step;
    if (next > s_modal.max_val) next = s_modal.max_val;
    s_modal.cur_val = next;
  }
  if (s_modal_layer) layer_mark_dirty(s_modal_layer);
}

static void prv_modal_dn(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_modal.kind == PUI_MODAL_CONFIRM) {
    pui_modal_confirm_cb_t cb = s_on_confirm;
    s_on_confirm = NULL;
    window_stack_pop(true);
    if (cb) cb(s_modal.path, s_modal.id, false);
    return;
  }
  if (s_modal.preset_count > 0) {
    if (s_preset_idx > 0) {
      s_preset_idx--;
      s_modal.cur_val = s_modal.presets[s_preset_idx];
    }
  } else if (s_modal.mode == PUI_ADJ_TIMER) {
    s_modal.cur_val = timer_step_down(s_modal.cur_val, s_modal.min_val);
  } else {
    int32_t next = s_modal.cur_val - s_modal.step;
    if (next < s_modal.min_val) next = s_modal.min_val;
    s_modal.cur_val = next;
  }
  if (s_modal_layer) layer_mark_dirty(s_modal_layer);
}

static void prv_modal_sel(ClickRecognizerRef r, void *ctx) {
  (void)r; (void)ctx;
  if (s_modal.kind != PUI_MODAL_ADJUST) return;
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
    window_single_repeating_click_subscribe(BUTTON_ID_UP, 100, prv_modal_up);
    window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 100, prv_modal_dn);
    window_single_click_subscribe(BUTTON_ID_SELECT, prv_modal_sel);
  }
}

static void prv_modal_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_modal_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_modal_layer, prv_modal_draw);
  layer_add_child(root, s_modal_layer);
}

static void prv_modal_unload(Window *w) {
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
  if (s_modal.preset_count > 0) {
    int32_t best_diff = 0x7FFFFFFF;
    for (uint8_t i = 0; i < s_modal.preset_count; i++) {
      int32_t d = s_modal.presets[i] - s_modal.cur_val;
      if (d < 0) d = -d;
      if (d < best_diff) { best_diff = d; s_preset_idx = i; }
    }
    s_modal.cur_val = s_modal.presets[s_preset_idx];
  } else {
    if (s_modal.cur_val < s_modal.min_val) s_modal.cur_val = s_modal.min_val;
    if (s_modal.cur_val > s_modal.max_val) s_modal.cur_val = s_modal.max_val;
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
