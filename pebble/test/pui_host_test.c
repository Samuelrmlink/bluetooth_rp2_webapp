#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/c/pui_proto.h"
#include "../src/c/pui_cache.h"
#include "../src/c/pui_graph.h"

static int g_pass = 0;

#define CHECK(cond) do { \
  if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    return 1; \
  } \
  g_pass++; \
} while (0)

static int test_fnv1a(void) {
  CHECK(pui_fnv1a("", 0) == 2166136261u);
  CHECK(pui_fnv1a_str("a") == 0xe40c292cu);
  CHECK(pui_fnv1a_str("foobar") == 0xbf9cf968u);
  CHECK(pui_fnv1a_str("/dev/0") != pui_fnv1a_str("/dev/1"));
  return 0;
}

static int test_base64(void) {
  uint8_t out[96];
  int n = pui_base64_decode("SGVsbG8h", 8, out, sizeof(out));
  CHECK(n == 6);
  CHECK(memcmp(out, "Hello!", 6) == 0);

  n = pui_base64_decode("Zm9vYg==", 8, out, sizeof(out));
  CHECK(n == 4);
  CHECK(memcmp(out, "foob", 4) == 0);

  /* 72-byte 24x24 1-bit icon (all 0xAA = 96 chars of "qqqq...") */
  char icon_b64[97];
  memset(icon_b64, 'q', 96);
  icon_b64[96] = '\0';
  n = pui_base64_decode(icon_b64, 96, out, sizeof(out));
  CHECK(n == PUI_ICON_BYTES);
  CHECK(out[0] == 0xAA && out[71] == 0xAA);

  /* Invalid char should fail */
  CHECK(pui_base64_decode("!!!!", 4, out, sizeof(out)) == -1);
  return 0;
}

static int test_json_and_colors(void) {
  const char *j =
      "{\"str\":\"hi \\\"watch\\\"\\n2\",\"neg\":-42,\"u\":123456,\"ok\":true,"
      "\"c1\":\"#FF0000\",\"c2\":\"cyan\",\"c3\":204,\"d1\":[4,2],\"d2\":50,"
      "\"arr\":[10,20,30]}";
  size_t len = strlen(j);

  char sbuf[32];
  CHECK(pui_json_get_str(j, len, "str", sbuf, sizeof(sbuf)));
  CHECK(strcmp(sbuf, "hi \"watch\"\n2") == 0);

  int32_t iv = 0;
  CHECK(pui_json_get_int(j, len, "neg", &iv) && iv == -42);

  uint32_t uv = 0;
  CHECK(pui_json_get_uint(j, len, "u", &uv) && uv == 123456u);

  bool bv = false;
  CHECK(pui_json_get_bool(j, len, "ok", &bv) && bv == true);

  uint8_t col = 0;
  CHECK(pui_json_get_color(j, len, "c1", &col) && col == PUI_COLOR_RED);
  CHECK(pui_json_get_color(j, len, "c2", &col) && col == PUI_COLOR_CYAN);
  CHECK(pui_json_get_color(j, len, "c3", &col) && col == 204u);

  uint8_t d1 = pui_json_get_dash(j, len, "d1", 0);
  CHECK(pui_dash_on(d1) == 4 && pui_dash_gap(d1) == 2);
  uint8_t d2 = pui_json_get_dash(j, len, "d2", 0);
  CHECK(d2 == 50u && pui_dash_on(d2) == 3 && pui_dash_gap(d2) == 2);

  pui_jval_t av, it;
  CHECK(pui_json_get(j, len, "arr", &av) && av.type == PUI_J_ARR);
  size_t cur = 0;
  int32_t sum = 0;
  while (pui_json_arr_next(av.p, av.len, &cur, &it)) {
    int32_t x = 0;
    CHECK(pui_json_val_int(&it, &x));
    sum += x;
  }
  CHECK(sum == 60);
  return 0;
}

static int test_screens_graph_and_patches(void) {
  /* Parse menu with custom icon hash & badge */
  const char *menu_j =
      "{\"kind\":\"menu\",\"path\":\"/\",\"title\":\"Devices\","
      "\"rows\":[{\"id\":\"r0\",\"t\":\"Node A\",\"s\":\"Online\",\"b\":\"98%\","
      "\"to\":\"/node/a\",\"ic\":2,\"ih\":998877,\"c\":\"green\"}]}";
  pui_screen_t scr;
  CHECK(pui_parse_screen(menu_j, strlen(menu_j), &scr));
  CHECK(scr.kind == PUI_KIND_MENU);
  CHECK(scr.u.menu.row_count == 1);
  CHECK(strcmp(scr.u.menu.rows[0].title, "Node A") == 0);
  CHECK(strcmp(scr.u.menu.rows[0].badge, "98%") == 0);
  CHECK(scr.u.menu.rows[0].icon_hash == 998877u);

  /* Live row patch */
  const char *rpatch = "{\"r\":{\"id\":\"r0\",\"s\":\"Charging\",\"b\":\"99%\"}}";
  CHECK((pui_apply_patch(rpatch, strlen(rpatch), &scr, NULL) & PUI_PATCH_SCREEN) != 0);
  CHECK(strcmp(scr.u.menu.rows[0].sub, "Charging") == 0);
  CHECK(strcmp(scr.u.menu.rows[0].badge, "99%") == 0);

  /* Parse canvas with ForecasWatch2/WarnWeather graph, cards, bar, alert */
  const char *canvas_j =
      "{\"kind\":\"canvas\",\"path\":\"/wx\",\"els\":["
      "{\"k\":\"header\",\"id\":\"h\",\"t\":\"Telemetry\",\"v\":\"LIVE\",\"c\":\"cobalt\"},"
      "{\"k\":\"alert\",\"id\":\"al\",\"t\":\"High Load\",\"c\":\"red\",\"show\":false},"
      "{\"k\":\"bar\",\"id\":\"b0\",\"t\":\"SOC\",\"v\":72,\"lo\":20,\"hi\":40},"
      "{\"k\":\"card\",\"id\":\"c0\",\"t\":\"IN\",\"v\":\"120W\",\"col\":1,\"c\":\"green\"},"
      "{\"k\":\"card\",\"id\":\"c1\",\"t\":\"OUT\",\"v\":\"45W\",\"col\":2,\"c\":\"yellow\"},"
      "{\"k\":\"graph\",\"id\":\"g0\",\"box\":{\"h_pct\":40},\"ymin\":0,\"ymax\":100,"
      "\"xl\":\"00h\",\"xr\":\"24h\",\"grid\":{\"c\":\"darkgray\",\"d\":[1,3],\"nx\":4,\"ny\":2},"
      "\"bands\":[{\"x0\":200,\"x1\":500,\"f\":1,\"c\":\"darkgray\"}],"
      "\"series\":["
      "  {\"st\":7,\"f\":5,\"c\":\"blue\",\"p\":[10,40,120,200]},"
      "  {\"st\":3,\"d\":[4,2],\"f\":2,\"c\":\"cyan\",\"p64\":\"AB4yZIA=\"}"
      "],"
      "\"y_lines\":[{\"v\":50,\"c\":\"red\",\"d\":[3,2],\"l\":\"50%\",\"r\":true}]"
      "}]}";
  CHECK(pui_parse_screen(canvas_j, strlen(canvas_j), &scr));
  CHECK(scr.kind == PUI_KIND_CANVAS);
  CHECK(scr.u.canvas.elem_count == 6);
  CHECK((scr.u.canvas.elems[1].flags & PUI_EL_FLAG_HIDDEN) != 0);
  CHECK(scr.u.canvas.elems[2].num == 72);
  CHECK(scr.u.canvas.has_graph);
  CHECK(scr.u.canvas.graph.band_count == 1);
  CHECK(scr.u.canvas.graph.series_count == 2);
  CHECK(scr.u.canvas.graph.series[0].style == PUI_GST_BARS);
  CHECK(scr.u.canvas.graph.series[0].count == 4);
  CHECK(scr.u.canvas.graph.series[1].style == PUI_GST_DASHED);
  CHECK(scr.u.canvas.graph.series[1].count == 5);
  CHECK(scr.u.canvas.graph.series[1].pts[0] == 0x00);
  CHECK(scr.u.canvas.graph.series[1].pts[4] == 0x80);
  CHECK(scr.u.canvas.graph.yline_count == 1);
  CHECK(scr.u.canvas.graph.ylines[0].y_norm == 128);
  CHECK(strcmp(scr.u.canvas.graph.ylines[0].label, "50%") == 0);

  /* Live multi-op patch: update bar, show alert, append graph point, replace y_lines */
  const char *mpatch =
      "{\"ops\":["
      "{\"id\":\"b0\",\"v\":88},"
      "{\"id\":\"al\",\"a\":{\"show\":true,\"t\":\"Warn!\",\"c\":\"orange\"}},"
      "{\"g\":{\"si\":0,\"append\":240}},"
      "{\"y\":[{\"y\":200,\"c\":\"yellow\",\"d\":[2,2],\"l\":\"MAX\"}]}"
      "]}";
  uint8_t ch = pui_apply_patch(mpatch, strlen(mpatch), &scr, NULL);
  CHECK((ch & (PUI_PATCH_SCREEN | PUI_PATCH_GRAPH)) == (PUI_PATCH_SCREEN | PUI_PATCH_GRAPH));
  CHECK(scr.u.canvas.elems[2].num == 88);
  CHECK((scr.u.canvas.elems[1].flags & PUI_EL_FLAG_HIDDEN) == 0);
  CHECK(strcmp(scr.u.canvas.elems[1].t, "Warn!") == 0);
  CHECK(scr.u.canvas.graph.series[0].count == 5);
  CHECK(scr.u.canvas.graph.series[0].pts[4] == 240);
  CHECK(scr.u.canvas.graph.yline_count == 1 && scr.u.canvas.graph.ylines[0].y_norm == 200);

  /* Hot-replace `v` map application */
  const char *vmap = "{\"c0\":\"250W\",\"b0\":95}";
  CHECK((pui_apply_values(vmap, strlen(vmap), &scr, NULL) & PUI_PATCH_SCREEN) != 0);
  CHECK(strcmp(scr.u.canvas.elems[3].v, "250W") == 0);
  CHECK(scr.u.canvas.elems[2].num == 95);

  /* Modal parser */
  const char *mod_j =
      "{\"kind\":\"adjust\",\"id\":\"lim\",\"path\":\"/dev\",\"t\":\"Limit\","
      "\"min\":100,\"max\":1300,\"step\":50,\"v\":500,\"unit\":\"W\"}";
  pui_modal_t mod;
  CHECK(pui_parse_modal(mod_j, strlen(mod_j), &mod));
  CHECK(mod.kind == PUI_MODAL_ADJUST && mod.cur_val == 500 && mod.step == 50);
  return 0;
}

static int test_cache_and_pins(void) {
  pui_cache_init();
  pui_cache_clear_all();

  /* Fill 10 icons (RAM holds 8, flash holds 16 -> 2 RAM evictions, flash hit on reload!) */
  uint8_t bits[PUI_ICON_BYTES];
  for (uint32_t i = 1; i <= 10; i++) {
    memset(bits, (int)(i * 17u), sizeof(bits));
    pui_cache_icon_put(100u + i, bits);
  }
  CHECK(pui_cache_icon_ram_used() == PUI_ICON_RAM_SLOTS);
  CHECK(pui_cache_stats()->icon_evictions == 2);

  /* Icon 101 was evicted from RAM -> should hit Flash tier and promote back to RAM */
  const uint8_t *got = pui_cache_icon_get(101u);
  CHECK(got != NULL && got[0] == 17u);
  CHECK(pui_cache_stats()->icon_flash_hits == 1);

  /* Second lookup of 101 should hit RAM tier */
  got = pui_cache_icon_get(101u);
  CHECK(got != NULL && pui_cache_stats()->icon_ram_hits == 1);

  /* Miss tracking & batch take */
  CHECK(pui_cache_icon_get(99999u) == NULL);
  pui_cache_icon_mark_missing(99999u);
  pui_cache_icon_mark_missing(99999u); /* dedup */
  pui_cache_icon_mark_missing(88888u);
  uint32_t miss[4];
  CHECK(pui_cache_icon_take_missing(miss, 4) == 2);
  CHECK(miss[0] == 99999u && miss[1] == 88888u);
  CHECK(pui_cache_icon_take_missing(miss, 4) == 0);

  /* Schema cache RAM LRU (4) + Flash (6) */
  for (int i = 0; i < 6; i++) {
    char path[16], json[64];
    snprintf(path, sizeof(path), "/s/%d", i);
    snprintf(json, sizeof(json), "{\"kind\":\"menu\",\"title\":\"S%d\",\"rows\":[]}", i);
    pui_cache_schema_put(path, (uint32_t)(500 + i), json, strlen(json));
  }
  CHECK(pui_cache_schema_ram_used() == PUI_SCHEMA_RAM_SLOTS);
  CHECK(pui_cache_stats()->schema_evictions == 2);

  uint32_t sh = 0;
  char sbuf[PUI_SCHEMA_MAX_BYTES + 1];
  CHECK(pui_cache_schema_get("/s/0", &sh, sbuf, sizeof(sbuf)));
  CHECK(sh == 500u && strstr(sbuf, "\"S0\"") != NULL);
  CHECK(pui_cache_stats()->schema_flash_hits >= 1);

  /* Home deck pins add/move/remove */
  CHECK(pui_cache_pins_add("w_a"));
  CHECK(pui_cache_pins_add("w_b"));
  CHECK(pui_cache_pins_add("w_c"));
  CHECK(!pui_cache_pins_add("w_b")); /* duplicate rejected */
  CHECK(pui_cache_pins_move(2, -1));
  CHECK(strcmp(pui_cache_pins_get()->ids[1], "w_c") == 0);
  CHECK(pui_cache_pins_remove(0));
  CHECK(pui_cache_pins_get()->count == 2);
  CHECK(strcmp(pui_cache_pins_get()->ids[0], "w_c") == 0);
  return 0;
}

static int test_graph_math(void) {
  /* Quantization */
  CHECK(pui_graph_quantize_y(0, 0, 100) == 0);
  CHECK(pui_graph_quantize_y(50, 0, 100) == 128);
  CHECK(pui_graph_quantize_y(100, 0, 100) == 255);
  CHECK(pui_graph_quantize_y(-50, 0, 100) == 0);
  CHECK(pui_graph_quantize_y(200, 0, 100) == 255);

  /* Box rect: h_pct & normalized 0..1000 */
  pui_graph_box_t b1 = { .h_pct = 50, .use_rect = false };
  int16_t rx, ry, rw, rh;
  pui_graph_compute_rect(&b1, 200, 228, 30, false, &rx, &ry, &rw, &rh);
  CHECK(rx == 6 && ry == 30 && rw == 188 && rh == 114);

  pui_graph_box_t b2 = { .x = 100, .y = 200, .w = 800, .h = 500, .use_rect = true };
  pui_graph_compute_rect(&b2, 200, 200, 0, false, &rx, &ry, &rw, &rh);
  CHECK(rx == 20 && ry == 40 && rw == 160 && rh == 100);

  /* Dithering & B&W solid fallback */
  CHECK(pui_graph_fill_hit(PUI_GFILL_CHECKER_50, 0, 0, true) == true);
  CHECK(pui_graph_fill_hit(PUI_GFILL_CHECKER_50, 1, 0, true) == false);
  CHECK(pui_graph_fill_hit(PUI_GFILL_CHECKER_25, 0, 0, true) == true);
  CHECK(pui_graph_fill_hit(PUI_GFILL_CHECKER_25, 1, 0, true) == false);
  CHECK(pui_graph_fill_hit(PUI_GFILL_CHECKER_25, 0, 1, true) == false);
  CHECK(pui_graph_fill_hit(PUI_GFILL_SOLID, 1, 0, true) == true);
  CHECK(pui_graph_fill_hit(PUI_GFILL_SOLID, 1, 0, false) == false); /* B&W checker_50 fallback */

  /* Custom dash stepping: [3 on, 2 gap] -> period 5 */
  uint8_t d = pui_dash_pack(3, 2);
  CHECK(pui_graph_dash_on(d, 0) == true);
  CHECK(pui_graph_dash_on(d, 2) == true);
  CHECK(pui_graph_dash_on(d, 3) == false);
  CHECK(pui_graph_dash_on(d, 4) == false);
  CHECK(pui_graph_dash_on(d, 5) == true);
  return 0;
}

static int test_canonical_btgw_wire(void) {
  /* Exact canonical /demo/graph schema + values emitted by pex/modules/pebble_ui/pui_core.c */
  const char *s =
      "{\"kind\":\"canvas\",\"title\":\"Live Graph\",\"btn\":{\"up\":1,\"sel\":2,\"dn\":6},\"el\":["
      "{\"id\":0,\"type\":\"header\",\"bg\":195,\"fg\":255},"
      "{\"id\":1,\"type\":\"text\",\"font\":\"md\",\"align\":\"c\",\"fg\":255},"
      "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":58},"
      "\"y_min\":\"10V\",\"y_max\":\"24V\",\"grid\":{\"c\":213,\"d\":[1,4]},"
      "\"bands\":[[18,42,2,193],[72,88,1,193]],"
      "\"series\":[{\"st\":2,\"fill\":0,\"c\":240,\"ax\":0},{\"st\":3,\"d\":[4,3],\"fill\":1,\"c\":207,\"fc\":199,\"ax\":0},{\"st\":7,\"fill\":0,\"c\":204,\"ax\":1}],"
      "\"y_lines\":[{\"id\":0,\"y\":180,\"st\":3,\"d\":[4,3],\"c\":252,\"lbl\":\"REF\",\"ax\":0}]},"
      "{\"id\":3,\"type\":\"alert\",\"icon\":15,\"c\":240},"
      "{\"id\":4,\"type\":\"footer\",\"fg\":234}]}";
  const char *v =
      "{\"t\":[[0,\"LIVE GRAPH\",255],[1,\"19.90V  1.35A\",255]],"
      "\"g\":[[2,0,\"gIKDiIaIiQ==\",1],[2,1,\"PD4/QEFC\",1],[2,2,\"EBAQ\",1]],"
      "\"y\":[[2,0,128,3,207,\"REF\",0,[1,4]]],"
      "\"a\":[[3,1,\"HIGH\",240]]}";
  pui_screen_t scr;
  CHECK(pui_parse_screen(s, strlen(s), &scr));
  strncpy(scr.path, "/demo/graph", sizeof(scr.path) - 1);
  CHECK(scr.kind == PUI_KIND_CANVAS);
  CHECK(scr.u.canvas.elem_count == 5);
  CHECK(strcmp(scr.u.canvas.on_up, "1") == 0);
  CHECK(strcmp(scr.u.canvas.on_select, "2") == 0);
  CHECK(scr.u.canvas.has_graph);
  CHECK(scr.u.canvas.graph.band_count == 2);
  CHECK(scr.u.canvas.graph.bands[0].x0 == 180 && scr.u.canvas.graph.bands[0].x1 == 420);
  CHECK(scr.u.canvas.graph.series[0].style == PUI_GST_SOLID_2);
  CHECK(scr.u.canvas.graph.series[1].style == PUI_GST_DASHED);
  CHECK(scr.u.canvas.graph.series[2].style == PUI_GST_BARS);
  CHECK(strcmp(scr.u.canvas.graph.y_min_lbl, "10V") == 0);
  CHECK((scr.u.canvas.elems[3].flags & PUI_EL_FLAG_HIDDEN) != 0); /* alert initially hidden */

  uint8_t ch = pui_apply_values(v, strlen(v), &scr, NULL);
  CHECK((ch & (PUI_PATCH_SCREEN | PUI_PATCH_GRAPH)) != 0);
  CHECK(strcmp(scr.u.canvas.elems[0].t, "LIVE GRAPH") == 0);
  CHECK(strcmp(scr.u.canvas.elems[1].t, "19.90V  1.35A") == 0);
  CHECK(scr.u.canvas.graph.series[0].count == 7);
  CHECK(scr.u.canvas.graph.ylines[0].y_norm == 128);
  CHECK(scr.u.canvas.graph.ylines[0].dash == pui_dash_pack(1, 4));
  CHECK((scr.u.canvas.elems[3].flags & PUI_EL_FLAG_HIDDEN) == 0); /* alert shown */
  CHECK(strcmp(scr.u.canvas.elems[3].t, "HIGH") == 0);

  /* Canonical pui.home "items" + live mini_graph + widget patch */
  const char *home_j =
      "{\"deck\":[[\"sys\",\"status\"],[\"demo\",\"live_graph\"]],"
      "\"items\":["
      "{\"mod\":\"sys\",\"wid\":\"status\",\"title\":\"Board Status\",\"target\":\"/sys\",\"icon\":123456,\"s\":{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":207}]},\"v\":{\"b\":[[0,42,207,\"42% OK\"]]}},"
      "{\"mod\":\"demo\",\"wid\":\"live_graph\",\"title\":\"Live Telemetry\",\"target\":\"/demo/graph\",\"icon\":654321,\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"graph\",\"series\":[{\"st\":2,\"c\":240}]}]},\"v\":{\"t\":[[0,\"19.9V\"]],\"g\":[[1,0,\"gIKD\",1]]}}"
      "]}";
  pui_home_t home;
  CHECK(pui_parse_home(home_j, strlen(home_j), &home));
  CHECK(home.count == 2);
  CHECK(strcmp(home.widgets[0].id, "sys/status") == 0);
  CHECK(home.widgets[0].bar_pct == 42 && strcmp(home.widgets[0].val, "42% OK") == 0);
  CHECK(home.widgets[0].icon_hash == 123456u);
  CHECK(home.mini_graph_idx == 1 && home.mini_graph.series[0].count == 3);

  const char *wpatch = "{\"w\":[\"demo\",\"live_graph\"],\"t\":[[0,\"20.1V\"]],\"g\":[[1,0,\"iA==\"]]}";
  CHECK((pui_apply_patch(wpatch, strlen(wpatch), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(strcmp(home.widgets[1].val, "20.1V") == 0);
  CHECK(home.mini_graph.series[0].count == 4);

  /* Timer & duration-formatted preset modals */
  const char *tmod = "{\"kind\":\"adjust\",\"path\":\"/anker/inverter\",\"act\":103,"
                     "\"title\":\"AC Timer\",\"mode\":\"timer\",\"fmt\":\"dur_s\",\"min\":0,\"max\":86400,\"val\":1800}";
  pui_modal_t mod;
  CHECK(pui_parse_modal(tmod, strlen(tmod), &mod));
  CHECK(mod.mode == PUI_ADJ_TIMER && mod.fmt == PUI_FMT_DUR_S && mod.cur_val == 1800 && mod.max_val == 86400);

  const char *pmod = "{\"kind\":\"adjust\",\"path\":\"/anker/display\",\"act\":306,"
                     "\"title\":\"Auto-Off\",\"mode\":\"presets\",\"fmt\":\"dur_min\","
                     "\"presets\":[0,30,60,120,240],\"val\":120}";
  CHECK(pui_parse_modal(pmod, strlen(pmod), &mod));
  CHECK(mod.mode == PUI_ADJ_PRESETS && mod.fmt == PUI_FMT_DUR_MIN && mod.preset_count == 5);

  /* Interactive graph nav + zero-jump lookahead window stitch */
  const char *nav_s =
      "{\"kind\":\"canvas\",\"el\":[{\"id\":2,\"type\":\"graph\","
      "\"nav\":1,\"view\":32,\"mask\":3,\"dt\":1000,\"opt\":\"/demo/graph/opts\","
      "\"series\":[{\"n\":\"VBUS\",\"st\":2,\"c\":240},{\"n\":\"IBUS\",\"st\":3,\"c\":207}]}]}";
  pui_screen_t gscr;
  CHECK(pui_parse_screen(nav_s, strlen(nav_s), &gscr));
  strncpy(gscr.path, "/demo/graph", sizeof(gscr.path) - 1);
  CHECK(gscr.u.canvas.graph.nav_enabled == true);
  CHECK(gscr.u.canvas.graph.view_count == 32);
  CHECK(gscr.u.canvas.graph.series_mask == 3);
  CHECK(strcmp(gscr.u.canvas.graph.opt_path, "/demo/graph/opts") == 0);

  /* Simulate user panned to pan_offset=20 (abs_age=20, abs_span=32 at stride=1) then lookahead returns gage=12, gstr=2 */
  gscr.u.canvas.graph.pan_offset = 20;
  gscr.u.canvas.graph.buf_end_age = 0;
  gscr.u.canvas.graph.stride = 1;
  const char *lpatch = "{\"p\":\"/demo/graph\",\"gm\":7,\"gage\":12,\"gstr\":2,\"gtot\":256,"
                       "\"g\":[[2,0,\"gIGCg4SFhoeIiYqLjI2Oj5CRkpOUlZaXmJmam5ydnp+g\",1]]}";
  CHECK((pui_apply_patch(lpatch, strlen(lpatch), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.series_mask == 7);
  CHECK(gscr.u.canvas.graph.buf_end_age == 12);
  CHECK(gscr.u.canvas.graph.stride == 2);
  CHECK(gscr.u.canvas.graph.view_count == 16); /* 32 / 2 = 16 -> exact same time span! */
  CHECK(gscr.u.canvas.graph.pan_offset == 4);  /* (20 - 12) / 2 = 4 -> exact same timestamp, zero jump! */
  return 0;
}

int main(void) {
  if (test_fnv1a()) return 1;
  if (test_base64()) return 1;
  if (test_json_and_colors()) return 1;
  if (test_screens_graph_and_patches()) return 1;
  if (test_cache_and_pins()) return 1;
  if (test_graph_math()) return 1;
  if (test_canonical_btgw_wire()) return 1;
  printf("ALL %d PUI HOST TESTS PASSED!\n", g_pass);
  return 0;
}
