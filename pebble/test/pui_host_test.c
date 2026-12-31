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
  CHECK(home.widgets[0].style == PUI_WSTYLE_DEFAULT);
  CHECK(home.widgets[1].style == PUI_WSTYLE_GRAPH);
  CHECK(home.widgets[1].mini_slot == 0 && home.mini_graph_count == 1);
  CHECK(home.mini_graphs[0].series[0].count == 3);

  const char *wpatch = "{\"w\":[\"demo\",\"live_graph\"],\"t\":[[0,\"20.1V\"]],\"g\":[[1,0,\"iA==\"]]}";
  CHECK((pui_apply_patch(wpatch, strlen(wpatch), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(strcmp(home.widgets[1].val, "20.1V") == 0);
  CHECK(home.mini_graphs[0].series[0].count == 4);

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

  /* Multi-hour uint32_t gtot/gage/gstr (stride=60 and stride=300) zero-jump stitch */
  gscr.u.canvas.graph.buf_end_age = 7200u; /* 2h ago */
  gscr.u.canvas.graph.stride = 60u;        /* 1 min/pt */
  gscr.u.canvas.graph.view_count = 30u;    /* 30 min window (1800s) */
  gscr.u.canvas.graph.pan_offset = 10u;    /* abs_age = 7200 + 600 = 7800s */
  const char *mh_patch =
      "{\"p\":\"/demo/graph\",\"gm\":3,\"gage\":6600,\"gstr\":300,\"gtot\":10800,"
      "\"g\":[[2,0,\"gIGCg4SFhoeIiYqLjI2Oj5CRkpOUlZaXmJmam5ydnp+g\",1],"
      "[2,1,\"PD4/QEFCQ0RFRkdISUpLTE1OT1BRUlNUVVZXWFlaW1w=\",1]]}";
  CHECK((pui_apply_patch(mh_patch, strlen(mh_patch), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.total_hist == 10800u);
  CHECK(gscr.u.canvas.graph.buf_end_age == 6600u);
  CHECK(gscr.u.canvas.graph.stride == 300u);
  CHECK(gscr.u.canvas.graph.view_count == 8u); /* 1800 / 300 = 6 -> clamped to min 8 */
  CHECK(gscr.u.canvas.graph.pan_offset == 4u); /* (7800 - 6600) / 300 = 4 -> exact timestamp! */

  /* Channel-mask toggle patch clears disabled series points cleanly */
  const char *mask_patch = "{\"p\":\"/demo/graph\",\"gm\":1}";
  CHECK((pui_apply_patch(mask_patch, strlen(mask_patch), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.series_mask == 1u);
  CHECK(gscr.u.canvas.graph.series[0].count > 0u);
  CHECK(gscr.u.canvas.graph.series[1].count == 0u);

  /* Empty graph replace (count == 0, no meter attached) without crash/div-by-zero */
  const char *empty_patch = "{\"p\":\"/demo/graph\",\"gage\":0,\"gstr\":1,\"gtot\":0,\"g\":[[2,0,\"\",1]]}";
  CHECK((pui_apply_patch(empty_patch, strlen(empty_patch), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.series[0].count == 0u);
  CHECK(gscr.u.canvas.graph.pan_offset == 0u);
  CHECK(gscr.u.canvas.graph.total_hist == 0u);

  /* Zoomed-out LIVE following (stride=4, buf_end_age=0, pan_offset=0): stays LIVE & shifts every 4 ticks */
  const char *zlive_init =
      "{\"p\":\"/demo/graph\",\"gm\":3,\"gage\":0,\"gstr\":4,\"gtot\":200,"
      "\"g\":[[2,0,\"ChQe\",1],[2,1,\"ICgw\",1]]}";
  CHECK((pui_apply_patch(zlive_init, strlen(zlive_init), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 0u && gscr.u.canvas.graph.pan_offset == 0u);
  CHECK(gscr.u.canvas.graph.stride == 4u && gscr.u.canvas.graph.live_accum == 0u);
  CHECK(gscr.u.canvas.graph.series[0].count == 3u && gscr.u.canvas.graph.series[0].pts[2] == 30u);
  CHECK(gscr.u.canvas.graph.series[1].count == 3u && gscr.u.canvas.graph.series[1].pts[2] == 48u);

  /* Ticks 1..3: buf_end_age stays 0, count stays 3, rightmost point updates immediately, live_accum increments once/tick */
  const char *zt1 = "{\"p\":\"/demo/graph\",\"g\":[[2,0,\"ZA==\"],[2,1,\"cA==\"]]}"; /* 100, 112 */
  const char *zt2 = "{\"p\":\"/demo/graph\",\"g\":[[2,0,\"aA==\"],[2,1,\"dA==\"]]}"; /* 104, 116 */
  const char *zt3 = "{\"p\":\"/demo/graph\",\"g\":[[2,0,\"bA==\"],[2,1,\"eA==\"]]}"; /* 108, 120 */
  const char *zt4 = "{\"p\":\"/demo/graph\",\"g\":[[2,0,\"gA==\"],[2,1,\"kA==\"]]}"; /* 128, 144 */
  CHECK((pui_apply_patch(zt1, strlen(zt1), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 0u && gscr.u.canvas.graph.live_accum == 1u);
  CHECK(gscr.u.canvas.graph.series[0].count == 3u && gscr.u.canvas.graph.series[0].pts[2] == 100u);
  CHECK(gscr.u.canvas.graph.series[1].count == 3u && gscr.u.canvas.graph.series[1].pts[2] == 112u);
  CHECK(gscr.u.canvas.graph.total_hist == 201u);

  CHECK((pui_apply_patch(zt2, strlen(zt2), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 0u && gscr.u.canvas.graph.live_accum == 2u);
  CHECK(gscr.u.canvas.graph.series[0].count == 3u && gscr.u.canvas.graph.series[0].pts[2] == 104u);

  CHECK((pui_apply_patch(zt3, strlen(zt3), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 0u && gscr.u.canvas.graph.live_accum == 3u);
  CHECK(gscr.u.canvas.graph.series[0].count == 3u && gscr.u.canvas.graph.series[0].pts[2] == 108u);
  CHECK(gscr.u.canvas.graph.series[1].count == 3u && gscr.u.canvas.graph.series[1].pts[2] == 120u);

  /* Tick 4 (live_accum reaches stride=4): shifts/appends new point, resets live_accum=0, stays LIVE */
  CHECK((pui_apply_patch(zt4, strlen(zt4), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 0u && gscr.u.canvas.graph.live_accum == 0u);
  CHECK(gscr.u.canvas.graph.series[0].count == 4u && gscr.u.canvas.graph.series[0].pts[2] == 108u && gscr.u.canvas.graph.series[0].pts[3] == 128u);
  CHECK(gscr.u.canvas.graph.series[1].count == 4u && gscr.u.canvas.graph.series[1].pts[2] == 120u && gscr.u.canvas.graph.series[1].pts[3] == 144u);
  CHECK(gscr.u.canvas.graph.total_hist == 204u);

  /* Historical pinning when pan_offset > 0: buf_end_age advances and series points stay frozen */
  gscr.u.canvas.graph.pan_offset = 1u;
  CHECK((pui_apply_patch(zt1, strlen(zt1), &gscr, NULL) & PUI_PATCH_GRAPH) != 0);
  CHECK(gscr.u.canvas.graph.buf_end_age == 1u);
  CHECK(gscr.u.canvas.graph.series[0].count == 4u && gscr.u.canvas.graph.series[0].pts[3] == 128u);
  CHECK(gscr.u.canvas.graph.total_hist == 205u);

  /* Integer btn bindings + focusable Canvas button/toggle element parsing */
  const char *btn_s =
      "{\"kind\":\"canvas\",\"title\":\"Power Demo\",\"btn\":{\"up\":10,\"sel\":11,\"dn\":10,\"lsel\":12},"
      "\"el\":["
      "{\"id\":0,\"type\":\"header\",\"t\":\"Demo\"},"
      "{\"id\":1,\"type\":\"toggle\",\"t\":\"Output\",\"v\":\"OFF\",\"act\":11},"
      "{\"id\":2,\"type\":\"button\",\"t\":\"Boost\",\"v\":\"OFF\",\"act\":12,\"on\":true}]}";
  pui_screen_t bscr;
  CHECK(pui_parse_screen(btn_s, strlen(btn_s), &bscr));
  strncpy(bscr.path, "/demo/bars", sizeof(bscr.path) - 1);
  CHECK(strcmp(bscr.u.canvas.on_up, "10") == 0);
  CHECK(strcmp(bscr.u.canvas.on_select, "11") == 0);
  CHECK(strcmp(bscr.u.canvas.on_down, "10") == 0);
  CHECK(strcmp(bscr.u.canvas.on_long_select, "12") == 0);
  CHECK(bscr.u.canvas.focus_idx == 1u);
  CHECK(bscr.u.canvas.elems[1].type == PUI_EL_BUTTON);
  CHECK((bscr.u.canvas.elems[1].flags & PUI_EL_FLAG_ACT) != 0);
  CHECK(strcmp(bscr.u.canvas.elems[1].to, "11") == 0);
  CHECK((bscr.u.canvas.elems[2].flags & PUI_EL_FLAG_ON) != 0);
  const char *btn_patch = "{\"p\":\"/demo/bars\",\"t\":[[1,\"ON\"]]}";
  CHECK((pui_apply_patch(btn_patch, strlen(btn_patch), &bscr, NULL) & PUI_PATCH_SCREEN) != 0);
  CHECK(strcmp(bscr.u.canvas.elems[1].v, "ON") == 0);
  CHECK((bscr.u.canvas.elems[1].flags & PUI_EL_FLAG_ON) != 0);
  return 0;
}

static int test_home_deck_multi_device_and_heroes(void) {
  /* Multi-device Home Deck with hero_bar, hero_val, 3 simultaneous mini-graphs, and 8 total widgets */
  const char *home_j =
      "{\"title\":\"Home\",\"items\":["
      "{\"mod\":\"bat0\",\"wid\":\"soc\",\"title\":\"Station 1\",\"target\":\"/d/0\",\"icon\":2,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"bar\",\"hero\":1,\"fg\":204}]},"
       "\"v\":{\"t\":[[0,\"82%\",204]],\"b\":[[1,82,204,\"+245W 2h15m\"]]}},"
      "{\"mod\":\"chg0\",\"wid\":\"pwr\",\"title\":\"Charger 1\",\"target\":\"/d/1\",\"icon\":1,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\",\"hero\":1,\"fg\":252},{\"id\":1,\"type\":\"text\",\"fg\":234}]},"
       "\"v\":{\"t\":[[0,\"87.4W\",252],[1,\"C1:65W C2:22W C3:0W\",234]]}},"
      "{\"mod\":\"mtr0\",\"wid\":\"live\",\"title\":\"Meter 1\",\"target\":\"/d/2\",\"icon\":10,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"graph\",\"series\":[{\"st\":2,\"c\":240},{\"st\":3,\"c\":207}]}]},"
       "\"v\":{\"t\":[[0,\"19.96V 1.09A\",207],[1,\"3h38m12s\"],[2,\"42.1Wh\",252]],\"g\":[[1,0,\"gIKD\",1],[1,1,\"PD4/\",1]]}},"
      "{\"mod\":\"mtr1\",\"wid\":\"live\",\"title\":\"Meter 2\",\"target\":\"/d/3\",\"icon\":10,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"graph\",\"series\":[{\"st\":1,\"c\":204}]}]},"
       "\"v\":{\"t\":[[0,\"5.08V 2.40A\",204]],\"g\":[[1,0,\"QEFC\",1]]}},"
      "{\"mod\":\"mtr2\",\"wid\":\"live\",\"title\":\"Meter 3\",\"target\":\"/d/4\",\"icon\":10,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"graph\",\"series\":[{\"st\":7,\"c\":252}]}]},"
       "\"v\":{\"t\":[[0,\"9.01V 1.50A\",252]],\"g\":[[1,0,\"ERE=\",1]]}},"
      "{\"mod\":\"bat1\",\"wid\":\"soc\",\"title\":\"Station 2\",\"target\":\"/d/5\",\"icon\":2,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"bar\",\"hero\":1,\"fg\":244}]},"
       "\"v\":{\"b\":[[0,35,244,\"-90W 4h10m\"]]}},"
      "{\"mod\":\"chg1\",\"wid\":\"pwr\",\"title\":\"Charger 2\",\"target\":\"/d/6\",\"icon\":1,"
       "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\",\"hero\":1,\"fg\":207}]},"
       "\"v\":{\"t\":[[0,\"142.5W\",207],[1,\"C1:100W C2:42W\",234]]}},"
      "{\"mod\":\"sys\",\"wid\":\"hub\",\"title\":\"Hub Info\",\"target\":\"/sys\",\"icon\":16,"
       "\"v\":{\"t\":[[0,\"OK\",204],[1,\"8 devices\"]]}}"
      "]}";

  pui_home_t home;
  CHECK(pui_parse_home(home_j, strlen(home_j), &home));
  CHECK(home.count == PUI_MAX_HOME_WIDGETS);
  CHECK(home.count == 8);

  /* Widget 0: hero_bar with t + b */
  CHECK(home.widgets[0].style == PUI_WSTYLE_HERO_BAR);
  CHECK(home.widgets[0].bar_pct == 82);
  CHECK(home.widgets[0].color == 204);
  CHECK(strcmp(home.widgets[0].val, "82%") == 0);
  CHECK(strcmp(home.widgets[0].sub, "+245W 2h15m") == 0);

  /* Widget 1: hero_val with id:0 val+color and id:1 sub (must preserve val color 252!) */
  CHECK(home.widgets[1].style == PUI_WSTYLE_HERO_VAL);
  CHECK(strcmp(home.widgets[1].val, "87.4W") == 0);
  CHECK(strcmp(home.widgets[1].sub, "C1:65W C2:22W C3:0W") == 0);
  CHECK(home.widgets[1].color == 252);

  /* Widgets 2, 3, 4: 3 simultaneous mini-graphs with independent slots */
  CHECK(home.mini_graph_count == 3);
  CHECK(home.widgets[2].style == PUI_WSTYLE_GRAPH && home.widgets[2].mini_slot == 0);
  CHECK(home.widgets[3].style == PUI_WSTYLE_GRAPH && home.widgets[3].mini_slot == 1);
  CHECK(home.widgets[4].style == PUI_WSTYLE_GRAPH && home.widgets[4].mini_slot == 2);
  CHECK(home.mini_graphs[0].series_count == 2);
  CHECK(home.mini_graphs[0].series[0].count == 3 && home.mini_graphs[0].series[1].count == 3);
  CHECK(strcmp(home.widgets[2].val, "19.96V 1.09A") == 0);
  CHECK(strcmp(home.widgets[2].sub, "3h38m12s") == 0);
  CHECK(strcmp(home.widgets[2].sub2, "42.1Wh") == 0);
  CHECK(home.widgets[2].color == 207);
  CHECK(home.widgets[2].sub2_color == 252);
  CHECK(home.mini_graphs[1].series[0].count == 3 && home.mini_graphs[1].series[0].pts[0] == 0x40);
  CHECK(home.mini_graphs[2].series[0].count == 2 && home.mini_graphs[2].series[0].pts[0] == 0x11);

  /* Widget 5: hero_bar with b-only auto-formatted val ("35%") + sub */
  CHECK(home.widgets[5].style == PUI_WSTYLE_HERO_BAR);
  CHECK(home.widgets[5].bar_pct == 35);
  CHECK(strcmp(home.widgets[5].val, "35%") == 0);
  CHECK(strcmp(home.widgets[5].sub, "-90W 4h10m") == 0);

  /* Widget 6 & 7 */
  CHECK(home.widgets[6].style == PUI_WSTYLE_HERO_VAL);
  CHECK(strcmp(home.widgets[6].val, "142.5W") == 0);
  CHECK(home.widgets[7].style == PUI_WSTYLE_DEFAULT);
  CHECK(strcmp(home.widgets[7].val, "OK") == 0);
  CHECK(strcmp(home.widgets[7].sub, "8 devices") == 0);

  /* Live patch on hero_bar (t + b) */
  const char *p_hbar = "{\"w\":[\"bat0\",\"soc\"],\"t\":[[0,\"85%\",204]],\"b\":[[1,85,204,\"+310W 1h40m\"]]}";
  CHECK((pui_apply_patch(p_hbar, strlen(p_hbar), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(home.widgets[0].bar_pct == 85);
  CHECK(strcmp(home.widgets[0].val, "85%") == 0);
  CHECK(strcmp(home.widgets[0].sub, "+310W 1h40m") == 0);

  /* Live patch on b-only hero_bar updates auto-formatted percentage */
  const char *p_hbar2 = "{\"w\":[\"bat1\",\"soc\"],\"b\":[[0,31,240,\"-110W 3h20m\"]]}";
  CHECK((pui_apply_patch(p_hbar2, strlen(p_hbar2), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(home.widgets[5].bar_pct == 31 && home.widgets[5].color == 240);
  CHECK(strcmp(home.widgets[5].val, "31%") == 0);
  CHECK(strcmp(home.widgets[5].sub, "-110W 3h20m") == 0);

  /* Live patch on hero_val (id:0 + id:1) */
  const char *p_hval = "{\"w\":[\"chg0\",\"pwr\"],\"t\":[[0,\"118.2W\",244],[1,\"C1:96W C2:22W C3:0W\",234]]}";
  CHECK((pui_apply_patch(p_hval, strlen(p_hval), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(strcmp(home.widgets[1].val, "118.2W") == 0);
  CHECK(strcmp(home.widgets[1].sub, "C1:96W C2:22W C3:0W") == 0);
  CHECK(home.widgets[1].color == 244);

  /* Independent live graph patches on mini-graph 0 and mini-graph 1 without cross-talk */
  const char *p_mg0 = "{\"w\":[\"mtr0\",\"live\"],\"t\":[[0,\"20.02V 1.15A\"],[1,\"3h38m13s\"],[2,\"42.2Wh\",252]],\"g\":[[1,0,\"iQ==\"],[1,1,\"RQ==\"]]}";
  const char *p_mg1 = "{\"w\":[\"mtr1\",\"live\"],\"t\":[[0,\"5.12V 2.55A\"]],\"g\":[[1,0,\"R0g=\"]]}";
  CHECK((pui_apply_patch(p_mg0, strlen(p_mg0), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK((pui_apply_patch(p_mg1, strlen(p_mg1), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(strcmp(home.widgets[2].val, "20.02V 1.15A") == 0);
  CHECK(strcmp(home.widgets[2].sub, "3h38m13s") == 0);
  CHECK(strcmp(home.widgets[2].sub2, "42.2Wh") == 0);
  CHECK(home.widgets[2].color == 207);
  CHECK(home.widgets[2].sub2_color == 252);
  CHECK(home.mini_graphs[0].series[0].count == 4 && home.mini_graphs[0].series[0].pts[3] == 0x89);
  CHECK(home.mini_graphs[0].series[1].count == 4 && home.mini_graphs[0].series[1].pts[3] == 0x45);
  CHECK(strcmp(home.widgets[3].val, "5.12V 2.55A") == 0);
  CHECK(home.mini_graphs[1].series[0].count == 5 && home.mini_graphs[1].series[0].pts[4] == 0x48);
  CHECK(home.mini_graphs[2].series[0].count == 2); /* Meter 3 untouched! */

  /* Sliding window clamping at PUI_MINI_PTS (16) when >16 pts replace arrives */
  const char *p_mg2_long = "{\"w\":[\"mtr2\",\"live\"],\"g\":[[1,0,\"AAECAwQFBgcICQoLDA0ODxAREhMU\",1]]}";
  CHECK((pui_apply_patch(p_mg2_long, strlen(p_mg2_long), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(home.mini_graphs[2].series[0].count == PUI_MINI_PTS);
  CHECK(home.mini_graphs[2].series[0].pts[0] == 5 && home.mini_graphs[2].series[0].pts[15] == 20);
  return 0;
}

static int test_nav_stack_and_stale_open_guard(void) {
  pui_nav_t nav;
  pui_nav_reset(&nav);
  CHECK(nav.depth == 0 && nav.want_path[0] == '\0' && nav.open_rpc_id == 0);

  /* 1. Graph -> Opts -> Info -> Graph must UNWIND to depth 1 (zero cycles!) */
  pui_nav_push(&nav, "/meter/m_0");
  pui_nav_push(&nav, "/meter/m_0/opts");
  pui_nav_push(&nav, "/meter/m_0/info");
  CHECK(nav.depth == 3);
  pui_nav_push(&nav, "/meter/m_0");
  CHECK(nav.depth == 1);
  CHECK(strcmp(nav.paths[0], "/meter/m_0") == 0);
  CHECK(strcmp(nav.want_path, "/meter/m_0") == 0);

  /* 2. Opening BTGW Root ("/") from a deep branch must anchor at depth 1 (never stack on top of graph!) */
  pui_nav_push(&nav, "/meter/m_0/opts");
  pui_nav_push(&nav, "/sys");
  CHECK(nav.depth == 3);
  pui_nav_push(&nav, "/");
  CHECK(nav.depth == 1);
  CHECK(strcmp(nav.paths[0], "/") == 0);
  CHECK(strcmp(nav.want_path, "/") == 0);

  /* 3. BTGW Root -> KM003C with stale in-flight pui.open("/") reply must NEVER bounce back to Root! */
  nav.open_rpc_id = 10u;
  pui_nav_push(&nav, "/meter/m_0");
  nav.open_rpc_id = 11u;
  CHECK(nav.depth == 2);
  CHECK(!pui_nav_accept_open(&nav, 10u, "/"));           /* stale rid + wrong path -> REJECT */
  CHECK(!pui_nav_accept_open(&nav, 10u, "/meter/m_0"));  /* stale rid -> REJECT */
  CHECK(!pui_nav_accept_open(&nav, 11u, "/"));           /* wrong path -> REJECT */
  CHECK(pui_nav_accept_open(&nav, 11u, "/meter/m_0"));   /* exact match -> ACCEPT */

  /* 4. Popping from KM003C returns to Root ("/"), then popping Root returns NULL (back to Home) */
  const char *p1 = pui_nav_pop(&nav);
  CHECK(p1 != NULL && strcmp(p1, "/") == 0 && nav.depth == 1);
  CHECK(strcmp(nav.want_path, "/") == 0);
  const char *p2 = pui_nav_pop(&nav);
  CHECK(p2 == NULL && nav.depth == 0 && nav.want_path[0] == '\0' && nav.open_rpc_id == 0u);

  /* 5. Overflow (> PUI_MAX_NAV_DEPTH distinct paths) shifts oldest cleanly without duplicates */
  pui_nav_push(&nav, "/a");
  pui_nav_push(&nav, "/b");
  pui_nav_push(&nav, "/c");
  pui_nav_push(&nav, "/d");
  pui_nav_push(&nav, "/e");
  pui_nav_push(&nav, "/f");
  pui_nav_push(&nav, "/g");
  CHECK(nav.depth == PUI_MAX_NAV_DEPTH);
  CHECK(strcmp(nav.paths[0], "/b") == 0);
  CHECK(strcmp(nav.paths[PUI_MAX_NAV_DEPTH - 1], "/g") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/f") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/e") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/d") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/c") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/b") == 0);
  CHECK(pui_nav_pop(&nav) == NULL);

  /* 6. Deep Graph -> Opts -> Scale -> Back twice restores Normal Graph View cleanly */
  pui_nav_push(&nav, "/meter/m_0");
  pui_nav_push(&nav, "/meter/m_0/opts");
  pui_nav_push(&nav, "/meter/m_0/y0");
  CHECK(nav.depth == 3);
  CHECK(strcmp(pui_nav_pop(&nav), "/meter/m_0/opts") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/meter/m_0") == 0);
  CHECK(pui_nav_pop(&nav) == NULL);
  return 0;
}

static int test_graph_yscale_color_style_and_preview_modal(void) {
  /* 1. Pure integer remapping & fixed-point formatting */
  CHECK(pui_graph_remap_y(0, 0, 280, 0, 280) == 0);
  CHECK(pui_graph_remap_y(255, 0, 280, 0, 280) == 255);
  /* 14.0V (mid of 0..28V => pt~128) mapped onto 0..14V => near 255 */
  CHECK(pui_graph_remap_y(128, 0, 280, 0, 140) >= 253);
  /* 20.0V (pt=182 of 0..28V) mapped onto 18..22V => ~128 */
  uint8_t mid = pui_graph_remap_y(182, 0, 280, 180, 220);
  CHECK(mid >= 120 && mid <= 136);
  /* Clamping below min / above max */
  CHECK(pui_graph_remap_y(10, 0, 280, 100, 280) == 0);
  CHECK(pui_graph_remap_y(250, 0, 280, 0, 100) == 255);

  char fb[16];
  pui_fmt_fixed(280, 1, "V", fb, sizeof(fb));  CHECK(strcmp(fb, "28.0V") == 0);
  pui_fmt_fixed(500, 2, "A", fb, sizeof(fb));  CHECK(strcmp(fb, "5.00A") == 0);
  pui_fmt_fixed(160, 0, "W", fb, sizeof(fb));  CHECK(strcmp(fb, "160W") == 0);
  pui_fmt_fixed(-15, 1, "A", fb, sizeof(fb));  CHECK(strcmp(fb, "-1.5A") == 0);

  /* 2. Menu row long-select (`lo`/`lopen` and `la`/`lact`) parsing */
  const char *opts_json =
      "{\"kind\":\"menu\",\"title\":\"Graph Options\",\"rows\":["
      "{\"id\":0,\"t\":\"VBUS (V)\",\"icon\":1,\"act\":20,\"lo\":\"/meter/m_0/y0\"},"
      "{\"id\":1,\"t\":\"IBUS (A)\",\"icon\":9,\"act\":21,\"lact\":\"scale_1\"},"
      "{\"id\":9,\"t\":\"Separate Y-Axes\",\"icon\":22,\"act\":26,\"toggle\":true}]}";
  pui_screen_t scr;
  CHECK(pui_parse_screen(opts_json, strlen(opts_json), &scr));
  CHECK(scr.kind == PUI_KIND_MENU && scr.u.menu.row_count == 3);
  CHECK(strcmp(scr.u.menu.rows[0].ltarget, "/meter/m_0/y0") == 0);
  CHECK((scr.u.menu.rows[0].flags & PUI_ROW_FLAG_LACT) == 0);
  CHECK(strcmp(scr.u.menu.rows[1].ltarget, "scale_1") == 0);
  CHECK((scr.u.menu.rows[1].flags & PUI_ROW_FLAG_LACT) != 0);
  CHECK((scr.u.menu.rows[2].flags & PUI_ROW_FLAG_TOGGLE) != 0);

  /* 3. Graph schema + gsep/gy/gsy/gss patch parsing */
  const char *g_json =
      "{\"kind\":\"canvas\",\"title\":\"KM003C\",\"el\":["
      "{\"id\":2,\"type\":\"graph\",\"nav\":1,\"view\":32,\"mask\":3,\"dt\":1000,"
      "\"y_dec\":1,\"y\":[0,280],\"series\":["
      "{\"st\":2,\"c\":240,\"u\":\"V\",\"dec\":1,\"tag\":\"V\",\"q\":[0,280]},"
      "{\"st\":3,\"c\":207,\"u\":\"A\",\"dec\":2,\"tag\":\"I\",\"q\":[0,500]}]}]}";
  CHECK(pui_parse_screen(g_json, strlen(g_json), &scr));
  CHECK(scr.kind == PUI_KIND_CANVAS && scr.u.canvas.has_graph);
  pui_graph_t *g = &scr.u.canvas.graph;
  CHECK(!g->sep_y && g->y_dec == 1 && g->y_min == 0 && g->y_max == 280);
  CHECK(g->series_count == 2 && strcmp(g->series[0].unit, "V") == 0 && strcmp(g->series[1].tag, "I") == 0);

  const char *patch_json =
      "{\"p\":\"/meter/m_0\",\"gsep\":1,\"gy\":[0,200],"
      "\"gsy\":[[0,40,220],[1,0,300]],\"gss\":[[0,4,204],[1,5,252]],"
      "\"g\":[[2,0,\"gIAA\",1],[2,1,\"/wAA\",1]]}";
  CHECK(pui_apply_graph_patch(patch_json, strlen(patch_json), g));
  CHECK(g->sep_y == true && g->y_min == 0 && g->y_max == 200);
  CHECK(g->series[0].d_min == 40 && g->series[0].d_max == 220);
  CHECK(g->series[0].q_min == 40 && g->series[0].q_max == 220); /* synced on repl=1 */
  CHECK(g->series[1].d_min == 0 && g->series[1].d_max == 300);
  CHECK(g->series[0].style == 4 && g->series[0].color == 204);
  CHECK(g->series[1].style == 5 && g->series[1].color == 252);

  /* 4. Live commit helper: color/style does NOT alter sep_y; per-ch min/max enables sep_y */
  g->sep_y = false;
  pui_graph_commit_scale(g, 0, false, 2 /*color*/, 244);
  CHECK(g->series[0].color == 244 && g->sep_y == false);
  pui_graph_commit_scale(g, 1, false, 3 /*style*/, 6);
  CHECK(g->series[1].style == 6 && g->sep_y == false);
  pui_graph_commit_scale(g, 0, true, 1 /*max*/, 240);
  CHECK(g->sep_y == true && g->series[0].d_max == 240 && g->series[0].q_max == 240);

  /* 5. graph_adjust modal parsing (min, max, color, style) */
  const char *m_max =
      "{\"kind\":\"graph_adjust\",\"path\":\"/meter/m_0/y0\",\"gpath\":\"/meter/m_0\","
      "\"id\":\"max\",\"t\":\"VBUS Max\",\"ch\":0,\"bound\":\"max\",\"sep\":1,"
      "\"min\":0,\"max\":500,\"step\":5,\"v\":280,\"other\":0,\"dec\":1,\"unit\":\"V\"}";
  pui_modal_t mod;
  CHECK(pui_parse_modal(m_max, strlen(m_max), &mod));
  CHECK(mod.kind == PUI_MODAL_GRAPH_ADJUST && mod.ch == 0 && mod.bound == 1 && mod.sep_y);
  CHECK(mod.cur_val == 280 && mod.other_val == 0 && mod.dec == 1 && strcmp(mod.unit, "V") == 0);

  const char *m_col =
      "{\"kind\":\"graph_adjust\",\"path\":\"/meter/m_0/y1\",\"gpath\":\"/meter/m_0\","
      "\"id\":\"color\",\"t\":\"IBUS Color\",\"ch\":1,\"bound\":\"color\",\"sep\":0,"
      "\"min\":0,\"max\":255,\"step\":1,\"v\":207}";
  CHECK(pui_parse_modal(m_col, strlen(m_col), &mod));
  CHECK(mod.kind == PUI_MODAL_GRAPH_ADJUST && mod.ch == 1 && mod.bound == 2 && !mod.sep_y && mod.cur_val == 207);

  const char *m_sty =
      "{\"kind\":\"graph_adjust\",\"path\":\"/meter/m_0/y1\",\"gpath\":\"/meter/m_0\","
      "\"id\":\"style\",\"t\":\"IBUS Style\",\"ch\":1,\"bound\":\"style\",\"sep\":0,"
      "\"min\":1,\"max\":8,\"step\":1,\"v\":3}";
  CHECK(pui_parse_modal(m_sty, strlen(m_sty), &mod));
  CHECK(mod.kind == PUI_MODAL_GRAPH_ADJUST && mod.ch == 1 && mod.bound == 3 && !mod.sep_y && mod.cur_val == 3);
  return 0;
}

/* ---- Multi-Board Prefixed Paths & Widget IDs ---- */
static int test_multiboard_paths_and_widgets(void) {
  /* Verify 64 KB path cap (28) fits longest multi-board session page path cleanly */
  CHECK(strlen("/0/meter/m_0/sessions/p1") < 28u);

  const char *mb_home =
      "{\"deck\":[[\"0:meter\",\"m_0\"],[\"1:anker\",\"c1000_0\"]],"
      "\"items\":["
      "{\"mod\":\"0:meter\",\"wid\":\"m_0\",\"title\":\"RP2 KM003C\",\"target\":\"/0/meter/m_0\",\"icon\":1,"
      "\"s\":{\"el\":[{\"id\":0,\"type\":\"text\"},{\"id\":1,\"type\":\"graph\",\"series\":[{\"st\":2,\"c\":240}]}]},"
      "\"v\":{\"t\":[[0,\"20.05V 1.50A\"]],\"g\":[[1,0,\"gIKD\",1]]}},"
      "{\"mod\":\"1:anker\",\"wid\":\"c1000_0\",\"title\":\"C5 C1000\",\"target\":\"/1/anker/c1000_0\",\"icon\":2,"
      "\"s\":{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":204}]},"
      "\"v\":{\"b\":[[0,84,204,\"84%\"]]}}"
      "]}";
  pui_home_t home;
  CHECK(pui_parse_home(mb_home, strlen(mb_home), &home));
  CHECK(home.count == 2);
  CHECK(strcmp(home.widgets[0].id, "0:meter/m_0") == 0);
  CHECK(strcmp(home.widgets[0].path, "/0/meter/m_0") == 0);
  CHECK(strcmp(home.widgets[1].id, "1:anker/c1000_0") == 0);
  CHECK(strcmp(home.widgets[1].path, "/1/anker/c1000_0") == 0);
  CHECK(home.widgets[1].bar_pct == 84);

  /* Live patch addressed to ["0:meter","m_0"] updates widget 0 cleanly */
  const char *wpatch = "{\"w\":[\"0:meter\",\"m_0\"],\"t\":[[0,\"20.12V 1.55A\"]],\"g\":[[1,0,\"iA==\"]]}";
  CHECK((pui_apply_patch(wpatch, strlen(wpatch), NULL, &home) & PUI_PATCH_HOME) != 0);
  CHECK(strcmp(home.widgets[0].val, "20.12V 1.55A") == 0);
  CHECK(home.mini_graphs[0].series[0].count == 4);

  /* Multi-board prefixed menu rows & nav stack with /0/meter/m_0/sessions/p1 */
  const char *mb_menu =
      "{\"kind\":\"menu\",\"path\":\"/0/meter/m_0/sessions\",\"title\":\"SD Captures\","
      "\"rows\":[{\"id\":0,\"t\":\"More Captures\",\"to\":\"/0/meter/m_0/sessions/p1\","
      "\"lo\":\"/0/meter/m_0/y0\",\"b\":\"RP2\",\"bc\":207}]}";
  pui_screen_t scr;
  CHECK(pui_parse_screen(mb_menu, strlen(mb_menu), &scr));
  CHECK(scr.kind == PUI_KIND_MENU && scr.u.menu.row_count == 1);
  CHECK(strcmp(scr.u.menu.rows[0].target, "/0/meter/m_0/sessions/p1") == 0);
  CHECK(strcmp(scr.u.menu.rows[0].ltarget, "/0/meter/m_0/y0") == 0);

  pui_nav_t nav;
  pui_nav_reset(&nav);
  pui_nav_push(&nav, "/");
  pui_nav_push(&nav, "/0/meter/m_0");
  pui_nav_push(&nav, "/0/meter/m_0/sessions/p1");
  CHECK(nav.depth == 3);
  CHECK(strcmp(nav.paths[2], "/0/meter/m_0/sessions/p1") == 0);
  CHECK(strcmp(pui_nav_pop(&nav), "/0/meter/m_0") == 0);
  return 0;
}

/* ---- Minimal Pebble SDK + BLE Central Host Mocks for Real pui_transport.c ---- */
typedef struct {
  uint8_t byte0, byte1, byte2, byte3, byte4, byte5, byte6, byte7;
  uint8_t byte8, byte9, byte10, byte11, byte12, byte13, byte14, byte15;
} Uuid;

typedef struct { uint8_t type; uint8_t bytes[6]; } BLECentralAddress;
typedef struct {
  BLECentralAddress address;
  int8_t rssi;
  bool connectable;
  uint8_t length;
  const uint8_t *data;
} BLECentralAdvertisement;
typedef struct { BLECentralAddress address; } BLECentralConnectionInfo;
typedef enum {
  BLECentralStatusOk = 0,
  BLECentralStatusBusy = 1,
  BLECentralStatusNotSupported = 2,
  BLECentralStatusNoConsent = 3,
  BLECentralStatusBluetoothOff = 4,
  BLECentralStatusError = 5,
} BLECentralStatus;
typedef enum {
  BLECentralScanDoneTimeout = 0,
  BLECentralScanDoneBluetoothOff = 1,
} BLECentralScanDoneReason;
typedef enum {
  BLECentralDisconnectReasonLocal = 0,
  BLECentralDisconnectReasonRemote = 1,
} BLECentralDisconnectReason;
typedef enum {
  BLECentralChannelClosedLocal = 0,
  BLECentralChannelClosedRemote = 1,
  BLECentralChannelClosedTooLong = 2,
  BLECentralChannelClosedSendFailed = 3,
} BLECentralChannelClosedReason;
typedef struct {
  void (*scan_report)(const BLECentralAdvertisement *, void *);
  void (*scan_done)(BLECentralScanDoneReason, void *);
  void (*connected)(const BLECentralConnectionInfo *, void *);
  void (*disconnected)(BLECentralDisconnectReason, void *);
  void (*channel_opened)(void *);
  void (*channel_sent)(BLECentralStatus, void *);
  void (*channel_message)(const uint8_t *, size_t, void *);
  void (*channel_closed)(BLECentralChannelClosedReason, BLECentralStatus, void *);
  void (*events_lost)(uint32_t, void *);
  void (*session_free)(void *);
} BLECentralHandlers;

#define BLE_CENTRAL_MESSAGE_MAX_LENGTH 1024
#define PUI_HAS_BLE_CENTRAL 0

enum {
  MESSAGE_KEY_PUI_MSG      = 1,
  MESSAGE_KEY_PUI_STATE    = 2,
  MESSAGE_KEY_PUI_CFG_HOST = 3,
  MESSAGE_KEY_PUI_CTL      = 4,
  MESSAGE_KEY_PUI_CFG_MODE = 5,
};
typedef enum { TUPLE_CSTRING = 1, TUPLE_UINT = 2, TUPLE_INT = 3 } TupleType;
typedef struct {
  uint32_t key;
  TupleType type;
  uint16_t length;
  union { char *cstring; uint32_t uint32; int32_t int32; } *value;
} Tuple;
typedef struct {
  Tuple tuples[4];
  uint8_t count;
} DictionaryIterator;
typedef enum { APP_MSG_OK = 0, APP_MSG_BUSY = 1 } AppMessageResult;
typedef void (*AppTimerCallback)(void *);
typedef struct AppTimer {
  bool active;
  uint32_t ms;
  AppTimerCallback cb;
  void *ctx;
} AppTimer;

static AppTimer g_mock_timers[8];
static AppTimer *app_timer_register(uint32_t ms, AppTimerCallback cb, void *ctx) {
  for (int i = 0; i < 8; i++) {
    if (!g_mock_timers[i].active) {
      g_mock_timers[i].active = true;
      g_mock_timers[i].ms = ms;
      g_mock_timers[i].cb = cb;
      g_mock_timers[i].ctx = ctx;
      return &g_mock_timers[i];
    }
  }
  return NULL;
}
static void app_timer_cancel(AppTimer *t) { if (t) t->active = false; }
static void mock_timers_fire_all(void) {
  for (int pass = 0; pass < 4; pass++) {
    bool fired = false;
    for (int i = 0; i < 8; i++) {
      if (g_mock_timers[i].active) {
        AppTimerCallback cb = g_mock_timers[i].cb;
        void *ctx = g_mock_timers[i].ctx;
        g_mock_timers[i].active = false;
        cb(ctx);
        fired = true;
      }
    }
    if (!fired) break;
  }
}

static const BLECentralHandlers *g_ble_h = NULL;
static bool g_ble_is_open = false;
static uint32_t g_last_scan_ms = 0;
static BLECentralStatus g_ble_open_rc = BLECentralStatusOk;
static BLECentralStatus g_ble_connect_rc = BLECentralStatusOk;
static uint8_t g_last_connect_mac[6];
static int g_connect_count = 0;
static int g_disconnect_count = 0;
static int g_ch_close_count = 0;

static BLECentralStatus ble_central_open(const BLECentralHandlers *h, void *ctx) {
  (void)ctx;
  if (g_ble_open_rc != BLECentralStatusOk) return g_ble_open_rc;
  g_ble_h = h;
  g_ble_is_open = true;
  return BLECentralStatusOk;
}
static void ble_central_close(void) { g_ble_is_open = false; g_ble_h = NULL; }
static BLECentralStatus ble_central_scan_start(uint32_t ms) { g_last_scan_ms = ms; return BLECentralStatusOk; }
static void ble_central_scan_stop(void) {}
static BLECentralStatus ble_central_connect(const BLECentralAddress *a, uint32_t ms) {
  (void)ms;
  if (a) memcpy(g_last_connect_mac, a->bytes, 6);
  g_connect_count++;
  return g_ble_connect_rc;
}
static void ble_central_disconnect(void) { g_disconnect_count++; }
static BLECentralStatus ble_central_channel_close(void) { g_ch_close_count++; return BLECentralStatusOk; }
static BLECentralStatus ble_central_channel_open_with_max_length(const Uuid *s, const Uuid *w, const Uuid *r, size_t m) {
  (void)s; (void)w; (void)r; (void)m; return BLECentralStatusOk;
}
static BLECentralStatus ble_central_channel_send(const uint8_t *d, size_t l) { (void)d; (void)l; return BLECentralStatusOk; }

static void (*g_am_inbox)(DictionaryIterator *, void *);
static void (*g_am_sent)(DictionaryIterator *, void *);
static void (*g_am_failed)(DictionaryIterator *, AppMessageResult, void *);
static void app_message_register_inbox_received(void (*cb)(DictionaryIterator *, void *)) { g_am_inbox = cb; }
static void app_message_register_inbox_dropped(void (*cb)(AppMessageResult, void *)) { (void)cb; }
static void app_message_register_outbox_sent(void (*cb)(DictionaryIterator *, void *)) { g_am_sent = cb; }
static void app_message_register_outbox_failed(void (*cb)(DictionaryIterator *, AppMessageResult, void *)) { g_am_failed = cb; }
static void app_message_deregister_callbacks(void) { g_am_inbox = NULL; g_am_sent = NULL; g_am_failed = NULL; }
static uint32_t app_message_inbox_size_maximum(void) { return 1024; }
static uint32_t app_message_outbox_size_maximum(void) { return 320; }
static void app_message_open(uint32_t in_sz, uint32_t out_sz) { (void)in_sz; (void)out_sz; }

static DictionaryIterator g_out_iter;
static char g_ctl_log[16][16];
static int g_ctl_log_n = 0;
static char g_last_am_msg[256];
static uint32_t g_last_out_key = 0;

static AppMessageResult app_message_outbox_begin(DictionaryIterator **it) {
  memset(&g_out_iter, 0, sizeof(g_out_iter));
  *it = &g_out_iter;
  g_last_out_key = 0;
  return APP_MSG_OK;
}
static void dict_write_cstring(DictionaryIterator *it, uint32_t key, const char *val) {
  (void)it;
  g_last_out_key = key;
  if (key == MESSAGE_KEY_PUI_CTL && g_ctl_log_n < 16) {
    strncpy(g_ctl_log[g_ctl_log_n], val, 15);
    g_ctl_log[g_ctl_log_n][15] = '\0';
    g_ctl_log_n++;
  } else if (key == MESSAGE_KEY_PUI_MSG) {
    strncpy(g_last_am_msg, val, sizeof(g_last_am_msg) - 1);
    g_last_am_msg[sizeof(g_last_am_msg) - 1] = '\0';
  }
}
static AppMessageResult app_message_outbox_send(void) {
  if (g_am_sent) g_am_sent(&g_out_iter, NULL);
  return APP_MSG_OK;
}
static Tuple *dict_find(DictionaryIterator *it, uint32_t key) {
  for (uint8_t i = 0; i < it->count; i++) {
    if (it->tuples[i].key == key) return &it->tuples[i];
  }
  return NULL;
}

#include "../src/c/pui_transport.c"

static char g_tr_rx_buf[256];
static int g_tr_rx_calls = 0;
static void mock_tr_rx(const char *json, size_t len) {
  size_t c = len < sizeof(g_tr_rx_buf) - 1 ? len : sizeof(g_tr_rx_buf) - 1;
  memcpy(g_tr_rx_buf, json, c);
  g_tr_rx_buf[c] = '\0';
  g_tr_rx_calls++;
}
static void mock_tr_state(pui_link_state_t st, pui_xport_kind_t k) { (void)st; (void)k; }

static int test_auto_failover_and_pui_ctl(void) {
  memset(g_mock_timers, 0, sizeof(g_mock_timers));
  g_ctl_log_n = 0;
  g_last_am_msg[0] = '\0';
  g_tr_rx_calls = 0;
  g_ble_open_rc = BLECentralStatusOk;

  pui_cache_init();
  pui_cache_settings_mut()->xport_pref = PUI_XPORT_PREF_AUTO;
  pui_cache_settings_save();

  /* 1. Auto mode starts 4 s BLE scan & sends PUI_CTL: "pause" to keep PKJS silent */
  pui_transport_init(mock_tr_rx, mock_tr_state);
  CHECK(pui_transport_kind() == PUI_XPORT_BLE);
  CHECK(pui_transport_state() == PUI_LINK_SCANNING);
  CHECK(g_last_scan_ms == 4000u);
  CHECK(g_ctl_log_n >= 1 && strcmp(g_ctl_log[0], "pause") == 0);

  /* 2. 4 s scan finishes with no BTGW -> auto-failover to AppMessage & sends PUI_CTL: "resume" */
  CHECK(g_ble_h != NULL);
  g_ble_h->scan_done(BLECentralScanDoneTimeout, NULL);
  CHECK(pui_transport_kind() == PUI_XPORT_APPMESSAGE);
  CHECK(!g_ble_is_open);
  bool saw_resume = false;
  for (int i = 0; i < g_ctl_log_n; i++) {
    if (strcmp(g_ctl_log[i], "resume") == 0) saw_resume = true;
  }
  CHECK(saw_resume);

  /* 3. Pipe v2 handshake omits "sys" and "pex_meta", uses core:[] and burst:4 */
  CHECK(strstr(g_last_am_msg, "\"core\":[]") != NULL);
  CHECK(strstr(g_last_am_msg, "\"pex_meta\"") == NULL);
  CHECK(strstr(g_last_am_msg, "\"pui.patch\"") != NULL);
  CHECK(strstr(g_last_am_msg, "\"burst\":4") != NULL);

  /* 4. Deferred 1 ms AppTimer inbox dispatch (NOT synchronous inside prv_inbox_received!) */
  char msg_str[] = "{\"id\":1,\"ok\":true,\"result\":{\"proto\":2}}";
  union { char *cstring; uint32_t uint32; int32_t int32; } v1;
  v1.cstring = msg_str;
  DictionaryIterator in_it;
  memset(&in_it, 0, sizeof(in_it));
  in_it.count = 1;
  in_it.tuples[0].key = MESSAGE_KEY_PUI_MSG;
  in_it.tuples[0].type = TUPLE_CSTRING;
  in_it.tuples[0].length = (uint16_t)(strlen(msg_str) + 1);
  in_it.tuples[0].value = (void *)&v1;
  g_am_inbox(&in_it, NULL);
  CHECK(g_tr_rx_calls == 0); /* strictly deferred out of inbox callback */
  mock_timers_fire_all();
  CHECK(g_tr_rx_calls == 1);
  CHECK(pui_transport_state() == PUI_LINK_READY);

  /* 5. PUI_CTL idle / wake / retry / bye signaling */
  g_ctl_log_n = 0;
  CHECK(pui_transport_send_ctl("idle"));
  CHECK(pui_transport_send_ctl("wake"));
  CHECK(pui_transport_send_ctl("retry"));
  CHECK(pui_transport_send_ctl("bye"));
  CHECK(g_ctl_log_n == 4);
  CHECK(strcmp(g_ctl_log[0], "idle") == 0);
  CHECK(strcmp(g_ctl_log[1], "wake") == 0);
  CHECK(strcmp(g_ctl_log[2], "retry") == 0);
  CHECK(strcmp(g_ctl_log[3], "bye") == 0);

  /* 6. PUI_CFG_MODE: "ble" from PKJS switches to BLE mode and sends PUI_CTL: "pause" */
  g_ctl_log_n = 0;
  char mode_str[] = "ble";
  v1.cstring = mode_str;
  in_it.count = 1;
  in_it.tuples[0].key = MESSAGE_KEY_PUI_CFG_MODE;
  in_it.tuples[0].type = TUPLE_CSTRING;
  in_it.tuples[0].length = 4;
  in_it.tuples[0].value = (void *)&v1;
  g_am_inbox(&in_it, NULL);
  mock_timers_fire_all();
  CHECK(pui_transport_kind() == PUI_XPORT_BLE);
  CHECK(g_ctl_log_n >= 1 && strcmp(g_ctl_log[0], "pause") == 0);

  pui_transport_deinit();
  return 0;
}

static int test_watch_multiboard_persistence_and_routing(void) {
  /* Reset simulated persist flash cleanly */
  pui_cache_init();
  pui_cache_clear_all();
  while (pui_cache_boards_get()->count > 0) {
    CHECK(pui_cache_board_remove(0));
  }

  /* 1. Legacy target_mac migration on boot */
  pui_settings_t *st = pui_cache_settings_mut();
  const uint8_t mac0[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x03 };
  memcpy(st->target_mac, mac0, 6);
  st->target_addr_type = 0;
  st->has_target_mac = 1;
  strncpy(st->target_name, "BTGW-FJ", sizeof(st->target_name) - 1);
  pui_cache_settings_save();
  /* Re-init should migrate legacy MAC into board 0 with auto-tag "FJ" */
  pui_cache_init();
  CHECK(pui_cache_boards_get()->count == 1);
  CHECK(memcmp(pui_cache_boards_get()->items[0].mac, mac0, 6) == 0);
  CHECK(strcmp(pui_cache_boards_get()->items[0].tag, "FJ") == 0);

  /* 2. Add boards up to PUI_MAX_BOARDS (6), verify auto-tags + collision disambiguation + cap */
  const uint8_t mac1[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x04 };
  const uint8_t mac2[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x05 };
  const uint8_t mac3[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x06 };
  const uint8_t mac4[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x07 };
  const uint8_t mac5[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x08 };
  const uint8_t mac6[6] = { 0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x09 };

  CHECK(pui_cache_board_upsert(mac1, 0, "BTGW_RP2", NULL, PUI_BOARD_FLAG_PUI_SVC, 100u) == 1);
  CHECK(strcmp(pui_cache_boards_get()->items[1].tag, "RP2") == 0);
  /* Duplicate tag "FJ" gets disambiguated */
  CHECK(pui_cache_board_upsert(mac2, 1, "BTGW-FJ", NULL, PUI_BOARD_FLAG_PUI_SVC, 200u) == 2);
  CHECK(strcmp(pui_cache_boards_get()->items[2].tag, "FJ") != 0);
  CHECK(pui_cache_board_upsert(mac3, 0, "BTGW Lab", "C5", PUI_BOARD_FLAG_PUI_SVC, 300u) == 3);
  CHECK(strcmp(pui_cache_boards_get()->items[3].tag, "C5") == 0);
  CHECK(pui_cache_board_upsert(mac4, 0, "BTGW Desk", "C6", PUI_BOARD_FLAG_PUI_SVC, 400u) == 4);
  CHECK(pui_cache_board_upsert(mac5, 0, "BTGW Six", "B6", PUI_BOARD_FLAG_PUI_SVC, 500u) == 5);
  CHECK(pui_cache_boards_get()->count == PUI_MAX_BOARDS);
  /* 7th distinct board rejected cleanly */
  CHECK(pui_cache_board_upsert(mac6, 0, "Overflow", NULL, 0, 600u) == -1);
  /* Updating existing board 1 in place succeeds */
  CHECK(pui_cache_board_upsert(mac1, 0, "RP2 Webapp", NULL, PUI_BOARD_FLAG_PUI_SVC, 700u) == 1);
  CHECK(strcmp(pui_cache_boards_get()->items[1].name, "RP2 Webapp") == 0);

  /* 3. Per-board cached root device list persists across simulated reboot */
  pui_board_root_t r0, r2, got;
  memset(&r0, 0, sizeof(r0));
  r0.count = 2;
  strncpy(r0.devs[0].title, "KM003C", sizeof(r0.devs[0].title) - 1);
  strncpy(r0.devs[0].path, "/meter/m_0", sizeof(r0.devs[0].path) - 1);
  r0.devs[0].icon_id = 10;
  strncpy(r0.devs[1].title, "System", sizeof(r0.devs[1].title) - 1);
  strncpy(r0.devs[1].path, "/sys", sizeof(r0.devs[1].path) - 1);
  pui_cache_board_root_put(0, &r0);

  memset(&r2, 0, sizeof(r2));
  r2.count = 1;
  strncpy(r2.devs[0].title, "SOLIX C1000", sizeof(r2.devs[0].title) - 1);
  strncpy(r2.devs[0].path, "/anker/c1000_0", sizeof(r2.devs[0].path) - 1);
  pui_cache_board_root_put(2, &r2);

  /* Simulate watchapp restart */
  pui_cache_init();
  CHECK(pui_cache_boards_get()->count == PUI_MAX_BOARDS);
  CHECK(pui_cache_board_root_get(0, &got) && got.count == 2);
  CHECK(strcmp(got.devs[0].path, "/meter/m_0") == 0);
  CHECK(pui_cache_board_root_get(2, &got) && got.count == 1);
  CHECK(strcmp(got.devs[0].path, "/anker/c1000_0") == 0);

  /* 4. Remove board 1 -> board 2 shifts to slot 1 along with its cached root! */
  CHECK(pui_cache_board_remove(1));
  CHECK(pui_cache_boards_get()->count == PUI_MAX_BOARDS - 1);
  CHECK(memcmp(pui_cache_boards_get()->items[1].mac, mac2, 6) == 0);
  CHECK(pui_cache_board_root_get(1, &got) && got.count == 1);
  CHECK(strcmp(got.devs[0].path, "/anker/c1000_0") == 0);

  /* 5. Virtual path parser for Direct BLE device-to-board routing */
  int8_t bidx = -1;
  char local[32];
  CHECK(pui_ble_parse_vpath("/0/meter/m_0", &bidx, local, sizeof(local)));
  CHECK(bidx == 0 && strcmp(local, "/meter/m_0") == 0);
  CHECK(pui_ble_parse_vpath("/2", &bidx, local, sizeof(local)));
  CHECK(bidx == 2 && strcmp(local, "/") == 0);
  CHECK(pui_ble_parse_vpath("/12/anker/c1000_0", &bidx, local, sizeof(local)));
  CHECK(bidx == 12 && strcmp(local, "/anker/c1000_0") == 0);
  CHECK(!pui_ble_parse_vpath("/", &bidx, local, sizeof(local)));
  CHECK(bidx == -1 && strcmp(local, "/") == 0);
  CHECK(!pui_ble_parse_vpath("/meter/m_0", &bidx, local, sizeof(local)));
  CHECK(bidx == -1 && strcmp(local, "/meter/m_0") == 0);
  return 0;
}

static int test_ble_multiboard_switch_and_scan_fallback(void) {
  memset(g_mock_timers, 0, sizeof(g_mock_timers));
  g_ctl_log_n = 0;
  g_ble_open_rc = BLECentralStatusOk;
  g_ble_connect_rc = BLECentralStatusOk;
  g_connect_count = 0;
  g_disconnect_count = 0;
  g_ch_close_count = 0;
  memset(g_last_connect_mac, 0, sizeof(g_last_connect_mac));

  pui_cache_init();
  while (pui_cache_boards_get()->count > 0) CHECK(pui_cache_board_remove(0));

  const uint8_t macA[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x0A };
  const uint8_t macB[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x0B };
  const uint8_t macC[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x0C };
  CHECK(pui_cache_board_upsert(macA, 0, "BTGW-FJ", "FJ", PUI_BOARD_FLAG_PUI_SVC, 10u) == 0);
  CHECK(pui_cache_board_upsert(macB, 0, "BTGW-RP2", "RP2", PUI_BOARD_FLAG_PUI_SVC, 20u) == 1);
  CHECK(pui_cache_board_upsert(macC, 0, "BTGW-C5", "C5", PUI_BOARD_FLAG_PUI_SVC, 30u) == 2);
  CHECK(pui_cache_board_set_active(0));

  pui_cache_settings_mut()->xport_pref = PUI_XPORT_PREF_AUTO;
  pui_cache_settings_save();

  /* 1. Startup auto-scan: active board A is missing, but saved boards B (-70) & C (-52) are seen -> connects to C on scan_done! */
  pui_transport_init(mock_tr_rx, mock_tr_state);
  CHECK(pui_transport_kind() == PUI_XPORT_BLE);
  CHECK(pui_transport_state() == PUI_LINK_SCANNING);

  const uint8_t adv_name_b[] = { 9, 0x09, 'B','T','G','W','-','R','P','2' };
  const uint8_t adv_name_c[] = { 8, 0x09, 'B','T','G','W','-','C','5' };
  BLECentralAdvertisement aB = { .address = { 0, {0x11,0x22,0x33,0x44,0x55,0x0B} }, .rssi = -70, .connectable = true, .length = sizeof(adv_name_b), .data = adv_name_b };
  BLECentralAdvertisement aC = { .address = { 0, {0x11,0x22,0x33,0x44,0x55,0x0C} }, .rssi = -52, .connectable = true, .length = sizeof(adv_name_c), .data = adv_name_c };
  g_ble_h->scan_report(&aB, NULL);
  g_ble_h->scan_report(&aC, NULL);
  CHECK(g_connect_count == 0); /* waited for active board A until scan timeout */

  g_ble_h->scan_done(BLECentralScanDoneTimeout, NULL);
  CHECK(pui_transport_kind() == PUI_XPORT_BLE); /* did NOT fail over to PKJS! */
  CHECK(g_connect_count == 1);
  CHECK(memcmp(g_last_connect_mac, macC, 6) == 0);
  CHECK(pui_transport_ble_active_board() == 2);

  /* Finish connect + channel open + sys.sub handshake on Board C */
  BLECentralConnectionInfo ci;
  memcpy(ci.address.bytes, macC, 6);
  g_ble_h->connected(&ci, NULL);
  g_ble_h->channel_opened(NULL);
  char sub_ok[64];
  snprintf(sub_ok, sizeof(sub_ok), "{\"id\":%lu,\"ok\":true,\"result\":{\"proto\":2}}", (unsigned long)s_tr.sub_rpc_id);
  g_ble_h->channel_message((const uint8_t *)sub_ok, strlen(sub_ok), NULL);
  CHECK(pui_transport_state() == PUI_LINK_READY);

  /* 2. Seamless BLE switch from Board C (2) -> Board A (0): closes channel, disconnects, connects to macA! */
  CHECK(pui_transport_ble_connect_board(0));
  CHECK(g_ch_close_count == 1 && g_disconnect_count >= 1);
  g_ble_h->disconnected(BLECentralDisconnectReasonLocal, NULL);
  CHECK(pui_transport_kind() == PUI_XPORT_BLE);
  CHECK(memcmp(g_last_connect_mac, macA, 6) == 0);
  CHECK(pui_transport_ble_active_board() == 0);

  memcpy(ci.address.bytes, macA, 6);
  g_ble_h->connected(&ci, NULL);
  g_ble_h->channel_opened(NULL);
  snprintf(sub_ok, sizeof(sub_ok), "{\"id\":%lu,\"ok\":true,\"result\":{\"proto\":2}}", (unsigned long)s_tr.sub_rpc_id);
  g_ble_h->channel_message((const uint8_t *)sub_ok, strlen(sub_ok), NULL);
  CHECK(pui_transport_state() == PUI_LINK_READY);

  /* 3. Switching to an offline board reports PUI_LINK_ERROR without failing over to PKJS */
  g_ble_connect_rc = BLECentralStatusError;
  CHECK(pui_transport_ble_connect_board(1));
  g_ble_h->disconnected(BLECentralDisconnectReasonLocal, NULL);
  CHECK(pui_transport_kind() == PUI_XPORT_BLE);
  CHECK(pui_transport_state() == PUI_LINK_ERROR);
  g_ble_connect_rc = BLECentralStatusOk;

  /* 4. Removing active board disconnects cleanly and updates saved board list */
  CHECK(pui_transport_ble_remove_board(1));
  CHECK(pui_cache_boards_get()->count == 2);
  CHECK(pui_cache_board_find_mac(macB) == -1);

  pui_transport_deinit();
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
  if (test_home_deck_multi_device_and_heroes()) return 1;
  if (test_nav_stack_and_stale_open_guard()) return 1;
  if (test_graph_yscale_color_style_and_preview_modal()) return 1;
  if (test_multiboard_paths_and_widgets()) return 1;
  if (test_auto_failover_and_pui_ctl()) return 1;
  if (test_watch_multiboard_persistence_and_routing()) return 1;
  if (test_ble_multiboard_switch_and_scan_fallback()) return 1;
  printf("ALL %d PUI HOST TESTS PASSED!\n", g_pass);
  return 0;
}
