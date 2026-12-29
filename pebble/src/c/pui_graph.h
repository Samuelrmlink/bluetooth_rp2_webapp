#pragma once

#include "pui_proto.h"

/* Pure geometry & pattern helpers (shared with host C tests) */
void pui_graph_compute_rect(const pui_graph_box_t *box,
                            int16_t screen_w, int16_t screen_h,
                            int16_t cur_y, bool is_round,
                            int16_t *rx, int16_t *ry, int16_t *rw, int16_t *rh);

bool pui_graph_fill_hit(uint8_t fill, int16_t x, int16_t y, bool is_color);
bool pui_graph_dash_on(uint8_t dash, uint16_t step);

#ifndef PUI_HOST_TEST
/* Fast framebuffer ForecasWatch2 & WarnWeather graph renderer.
 * Returns bottom Y coordinate after graph (including X-axis labels if present). */
int16_t pui_graph_draw(GContext *ctx, const pui_graph_t *g, GRect bounds, int16_t cur_y);
/* Draw a graph directly into an explicit pixel rect (used by Home Deck mini-graph widgets). */
void    pui_graph_draw_in_rect(GContext *ctx, const pui_graph_t *g, GRect rect);
#endif
