#pragma once

#include <pebble.h>
#include "pui_proto.h"

/* Convert PUI GColor8 argb byte to platform GColor with safe fallback */
GColor pui_gcolor(uint8_t argb, GColor fallback);
GFont  pui_font(uint8_t code);
void   pui_draw_txt(GContext *ctx, const char *s, uint8_t font_code,
                    GRect r, GTextAlignment al, GColor col);
void   pui_fill_rect(GContext *ctx, GRect r, uint16_t rad, GCornerMask mask, GColor col);

/* Draw a 24x24 icon (cached 1-bit hash if available, else built-in vector 1..24).
 * Marks cache misses into pui_cache for batched pui.icons fetching. */
void pui_draw_icon(GContext *ctx, GRect box, uint8_t icon_id, uint32_t icon_hash,
                   uint8_t color_argb, bool highlighted);

/* Draw a full Canvas screen (header, text, bar/radial, 1-up/2-up cards, graph, kv, divider, footer, alert) */
void pui_draw_canvas(GContext *ctx, GRect bounds, const pui_canvas_t *c,
                     const char *fallback_hdr, const char *link_badge, uint8_t link_color);

/* Draw a Menu row with optional left-side 24x24 icon, title, subtitle, and right badge */
void pui_draw_menu_row(GContext *ctx, const Layer *cell_layer, const pui_menu_row_t *row);

/* Draw floating Toast overlay at bottom of screen */
void pui_draw_toast(GContext *ctx, GRect bounds, const pui_toast_t *toast);

/* Interactive Modals (+ / check / - Adjuster & Confirm Modal) */
typedef void (*pui_modal_adjust_cb_t)(const char *path, const char *id, int32_t value);
typedef void (*pui_modal_confirm_cb_t)(const char *path, const char *id, bool confirmed);

void pui_modal_push(const pui_modal_t *modal,
                    pui_modal_adjust_cb_t on_adjust,
                    pui_modal_confirm_cb_t on_confirm);
bool pui_modal_is_open(void);
void pui_modal_close(void);
const pui_modal_t *pui_modal_current(void);
void pui_modal_set_graph_source(const pui_graph_t *graph_snap);
void pui_modal_notify_graph_updated(void);
