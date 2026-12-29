/*
 * Host unit tests for BTGW Dynamic Pebble UI Protocol (PUI v1):
 *   - ble_central_channel uint16_be chunked RX reassembly & TX indication slicing
 *   - Root UI tree dynamic mount/unmount & schema hash invalidation
 *   - 24x24 1-bit icon registry & batch pui.icons lookup
 *   - pui.open & pui.home two-tier schema cache hit vs miss
 *   - Relocatable Main-Page widget deck persistence (pui.home_set)
 *   - ForecasWatch2/WarnWeather graph live patches, dynamic colored/dashed Y-lines,
 *     and pebble_ble_anker-style adjuster & confirm modal actions
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pui_chan.h"
#include "pui_core.h"
#include "anker_pui.h"

static int g_checks = 0;
#define CHK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* ---- Channel framing mocks ---- */
static char g_rx_msg[PUI_CHAN_MAX_MSG + 1];
static size_t g_rx_len;
static int g_rx_count;

static void mock_rx(const uint8_t *msg, size_t len, void *ctx) {
    (void)ctx;
    memcpy(g_rx_msg, msg, len);
    g_rx_msg[len] = '\0';
    g_rx_len = len;
    g_rx_count++;
}

static uint8_t g_tx_stream[2048];
static size_t g_tx_stream_len;
static int g_tx_chunks;

static int mock_tx_chunk(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    CHK(g_tx_stream_len + len <= sizeof g_tx_stream);
    memcpy(g_tx_stream + g_tx_stream_len, chunk, len);
    g_tx_stream_len += len;
    g_tx_chunks++;
    return 0;
}

static void test_chan_framing(void) {
    pui_chan_t ch;
    pui_chan_init(&ch, mock_rx, mock_tx_chunk, NULL);
    pui_chan_set_mtu(&ch, 23u); /* 20 B per chunk */

    /* Fragmented RX: split 2B header across chunks + 30B payload */
    const char *payload = "{\"id\":1,\"op\":\"pui.status\"}";
    uint16_t plen = (uint16_t)strlen(payload);
    uint8_t wire[64];
    wire[0] = (uint8_t)(plen >> 8);
    wire[1] = (uint8_t)(plen & 0xFFu);
    memcpy(wire + 2, payload, plen);

    g_rx_count = 0;
    CHK(pui_chan_feed_rx(&ch, wire, 1) == 0); /* 1st byte of header */
    CHK(g_rx_count == 0);
    CHK(pui_chan_feed_rx(&ch, wire + 1, 10) == 0); /* 2nd header byte + 9B payload */
    CHK(g_rx_count == 0);
    CHK(pui_chan_feed_rx(&ch, wire + 11, (size_t)(plen + 2 - 11)) == 0);
    CHK(g_rx_count == 1);
    CHK(g_rx_len == plen);
    CHK(strcmp(g_rx_msg, payload) == 0);

    /* Oversize length rejected cleanly */
    uint8_t bad[4] = { 0x05, 0x00, 'a', 'b' }; /* 1280 > 1024 */
    CHK(pui_chan_feed_rx(&ch, bad, 4) == -1);
    CHK(ch.rx_errors == 1u);

    /* TX slicing into 20B indication chunks + on_tx_done progression */
    g_tx_stream_len = 0;
    g_tx_chunks = 0;
    const char *out_msg = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    size_t olen = strlen(out_msg);
    CHK(pui_chan_send(&ch, (const uint8_t *)out_msg, olen));
    while (ch.tx_in_flight) {
        pui_chan_on_tx_done(&ch, 0);
    }
    CHK(ch.tx_msgs == 1u);
    CHK(g_tx_chunks == 4); /* (2 + 62) = 64 B -> 20+20+20+4 */
    CHK(g_tx_stream_len == olen + 2u);
    CHK((size_t)(((uint16_t)g_tx_stream[0] << 8) | g_tx_stream[1]) == olen);
    CHK(memcmp(g_tx_stream + 2, out_msg, olen) == 0);
}

/* ---- Core engine tests ---- */
static char g_last_topic[32];
static char g_last_evt[1024];
static int g_evt_count;
static char g_saved_deck[256];

static void mock_emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    snprintf(g_last_topic, sizeof g_last_topic, "%s", topic);
    snprintf(g_last_evt, sizeof g_last_evt, "%s", json);
    g_evt_count++;
}

static void mock_save_deck(const char *deck_json, void *ctx) {
    (void)ctx;
    snprintf(g_saved_deck, sizeof g_saved_deck, "%s", deck_json);
}

static uint32_t extract_u32(const char *json, const char *needle) {
    const char *p = strstr(json, needle);
    CHK(p != NULL);
    p += strlen(needle);
    return (uint32_t)strtoul(p, NULL, 10);
}

static void test_core_tree_cache_and_widgets(void) {
    pui_core_t st;
    g_evt_count = 0;
    g_saved_deck[0] = '\0';
    pui_core_init(&st, mock_emit, mock_save_deck, NULL);

    char reply[2048];
    /* 0. Verify all default cold-miss frames fit comfortably inside 950B watch ceiling */
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 950u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo/graph\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 950u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo/bars\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 950u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 950u);

    /* 1. Root menu miss -> returns full schema + hash */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"hit\":false") != NULL);
    CHK(strstr(reply, "\"icon_mode\":\"left\"") != NULL);
    CHK(strstr(reply, "\"PUI Showcase\"") != NULL);
    uint32_t root_hash = extract_u32(reply, "\"hash\":");
    CHK(root_hash >= 256u);

    /* 2. Root menu cache HIT -> omits schema */
    char pbuf[128];
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/\",\"have\":%lu}", (unsigned long)root_hash);
    CHK(pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"hit\":true") != NULL);
    CHK(strstr(reply, "\"s\":") == NULL);
    CHK(st.cache_hits == 1u);

    /* 3. Dynamic PEX module mounts into root tree -> invalidates root hash & emits pui.tree */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.mount",
        "{\"id\":\"usb_meter\",\"title\":\"USB Meter\",\"sub\":\"KM003C\",\"icon\":3,\"path\":\"/usb_meter\",\"badge\":\"20.1V\",\"bc\":204}",
        reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.tree") == 0);

    /* Opening "/" with old hash MUST miss and include USB Meter! */
    CHK(pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"hit\":false") != NULL);
    CHK(strstr(reply, "\"USB Meter\"") != NULL);

    /* 4. Custom 24x24 icon registration & batch pui.icons fetch */
    uint8_t raw_ico[72];
    memset(raw_ico, 0xAA, sizeof raw_ico);
    uint32_t ih = pui_core_reg_icon_raw(&st, raw_ico);
    CHK(ih >= 256u);
    snprintf(pbuf, sizeof pbuf, "{\"hashes\":[%lu]}", (unsigned long)ih);
    CHK(pui_core_dispatch(&st, "pui.icons", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"w\":24,\"h_px\":24,\"fmt\":\"1b\"") != NULL);

    /* 5. ForecasWatch2/WarnWeather graph screen: open, verify h_pct + dash interval + y_lines + live action */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo/graph\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"h_pct\":54") != NULL);
    CHK(strstr(reply, "\"d\":[4,3]") != NULL);
    CHK(strstr(reply, "\"y_lines\"") != NULL);
    uint32_t ghash = extract_u32(reply, "\"hash\":");
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/demo/graph\",\"have\":%lu}", (unsigned long)ghash);
    CHK(pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"hit\":true") != NULL);

    /* Trigger dynamic Y-line cycle action -> emits pui.patch with new y, dash interval & color */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/graph\",\"id\":1}", reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"y\":[[2,0,128,3,207,\"REF\",0,[1,4]]]") != NULL);

    /* 6. Live 1 Hz tick emits differential graph append patch ONLY when viewing /demo/graph */
    g_evt_count = 0;
    pui_core_tick(&st, 5000u, 55u, "WiFi", true);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"g\":[[2,0,") != NULL);

    /* 7. Relocatable Main-Page widget deck reorder & cache hit */
    CHK(pui_core_dispatch(&st, "pui.home_set",
        "{\"deck\":[[\"demo\",\"power_bar\"],[\"sys\",\"status\"]]}", reply, sizeof reply) > 0);
    CHK(strcmp(g_saved_deck, "[[\"demo\",\"power_bar\"],[\"sys\",\"status\"]]") == 0);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    uint32_t pb_hash = extract_u32(reply, "\"hash\":");
    snprintf(pbuf, sizeof pbuf, "{\"have\":[[\"demo\",\"power_bar\",%lu]]}", (unsigned long)pb_hash);
    CHK(pui_core_dispatch(&st, "pui.home", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"wid\":\"power_bar\"") != NULL);
    CHK(strstr(reply, "\"hit\":true") != NULL);

    /* 8. pebble_ble_anker-style adjuster & confirm modals */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/bars\",\"id\":10}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"adjust\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/bars\",\"id\":10,\"val\":950}", reply, sizeof reply) > 0);
    CHK(st.demo_limit_w == 950);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/bars\",\"id\":11}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"confirm\"") != NULL);

    /* 9. Real-time UI hot-replacement via pui.replace emits pui.replace event */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.replace",
        "{\"path\":\"/demo/bars\",\"s\":{\"kind\":\"canvas\",\"title\":\"Live Hot\",\"el\":[{\"id\":0,\"type\":\"header\",\"bg\":204,\"fg\":255}]},\"v\":{\"t\":[[0,\"HOT REPLACED\",255]]}}",
        reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.replace") == 0);
    CHK(strstr(g_last_evt, "\"HOT REPLACED\"") != NULL);

    /* 10. Complete RPC frame round-trip (as received over BLE PUI channel) */
    char frame[1024];
    CHK(pui_core_handle_rpc_frame(&st, "{\"id\":7,\"op\":\"pui.status\",\"params\":{}}", frame, sizeof frame) > 0);
    CHK(strstr(frame, "\"id\":7,\"ok\":true") != NULL);
    CHK(strstr(frame, "\"proto\":1") != NULL);

    /* 11. Interactive 5-channel graph (VBUS+IBUS default, CC1/CC2/PWR toggle, preemptive lookahead) */
    CHK(st.demo_gmask == 0x03u); /* VBUS + IBUS ON by default */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo/graph/opts\"}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u);
    CHK(strstr(reply, "\"VBUS (V)\"") != NULL && strstr(reply, "\"CC1 (V)\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/graph/opts\",\"id\":22}", reply, sizeof reply) > 0);
    CHK(st.demo_gmask == 0x07u); /* CC1 enabled */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/demo/graph/opts\",\"id\":23}", reply, sizeof reply) > 0);
    CHK(st.demo_gmask == 0x0Fu); /* CC2 enabled */
    /* Preemptive lookahead slice: end_age=40, stride=2x (code 1), dir=1 (older), hold=1 */
    int32_t packed = (40 & 0x3FFF) | (1 << 14) | (1 << 16) | (1 << 18);
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/demo/graph\",\"id\":91,\"val\":%ld}", (long)packed);
    CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u);
    CHK(strstr(reply, "\"gstr\":2") != NULL);
    CHK(strstr(reply, "\"gage\":72") != NULL); /* 40 + 16*2 hold lookahead bias! */
}

static pui_core_t  *g_ak_core;
static anker_pui_t *g_ak_pui;
static char         g_ak_last_field[32];
static int32_t      g_ak_last_val;
static int          g_ak_set_calls;

static int test_ak_bus(const char *op, const char *params, char *reply, size_t cap, void *ctx) {
    (void)ctx;
    return pui_core_dispatch(g_ak_core, op, params, reply, cap);
}

static int test_ak_set(const char *field, int32_t val, char *err, size_t cap, void *ctx) {
    (void)err; (void)cap; (void)ctx;
    snprintf(g_ak_last_field, sizeof g_ak_last_field, "%s", field);
    g_ak_last_val = val;
    g_ak_set_calls++;
    return 0;
}

static int test_ak_act(const char *mod, const char *path, const char *params,
                       char *reply, size_t cap, void *ctx) {
    (void)path; (void)ctx;
    if (strcmp(mod, "anker") == 0 && g_ak_pui) {
        return anker_pui_handle_act(g_ak_pui, params, reply, cap);
    }
    return -1;
}

static void test_anker_c1000_widgets_and_screens(void) {
    static pui_core_t st;
    static anker_pui_t ap;
    char reply[2048];
    char pbuf[160];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);
    g_ak_core = &st;
    g_ak_pui = &ap;
    g_ak_set_calls = 0;

    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_seed_demo(&ap);
    CHK(anker_pui_mount_all(&ap) == 0);

    /* Root page Home Deck includes Battery SoC gauge (anker/soc) and fits < 950 B */
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u);
    CHK(strstr(reply, "\"mod\":\"anker\",\"wid\":\"soc\"") != NULL);
    CHK(strstr(reply, "82%") != NULL);

    /* Every single Anker C1000 screen opens cleanly and stays strictly < 950 B (wire frame) */
    static const char *const k_paths[] = {
        "/",
        "/anker",
        "/anker/menu",
        "/anker/usb",
        "/anker/inverter",
        "/anker/charging",
        "/anker/display",
        "/anker/system",
        "/anker/graph",
        "/anker/graph/opts",
    };
    for (size_t i = 0; i < sizeof(k_paths) / sizeof(k_paths[0]); i++) {
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"%s\"}", k_paths[i]);
        int n = pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply);
        if (n <= 0 || n >= 920) {
            fprintf(stderr, "FAIL: %s len=%d\n", k_paths[i], n);
        }
        CHK(n > 0 && n < 920);
    }

    /* Widget catalog includes all 3 C1000 widgets and fits < 950 B */
    int wn = pui_core_dispatch(&st, "pui.widgets", "{}", reply, sizeof reply);
    CHK(wn > 0 && wn < 920);
    CHK(strstr(reply, "\"wid\":\"soc\"") != NULL);
    CHK(strstr(reply, "\"wid\":\"power\"") != NULL);
    CHK(strstr(reply, "\"wid\":\"outputs\"") != NULL);

    /* AC Inverter OFF triggers red Confirm modal first, then invokes anker.set on confirm */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/inverter\",\"id\":101}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"confirm\"") != NULL);
    CHK(strstr(reply, "Turn AC OFF?") != NULL);
    CHK(g_ak_set_calls == 0);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/inverter\",\"id\":101,\"ok\":true}", reply, sizeof reply) > 0);
    CHK(g_ak_set_calls == 1 && strcmp(g_ak_last_field, "ac_output_enabled") == 0 && g_ak_last_val == 0);

    /* AC Charge Limit returns Linear Adjuster (100-1300W), commits 750W */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/charging\",\"id\":201}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"adjust\"") != NULL && strstr(reply, "\"step\":50") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/charging\",\"id\":201,\"val\":750}", reply, sizeof reply) > 0);
    CHK(strcmp(g_ak_last_field, "ac_charge_power_w") == 0 && g_ak_last_val == 750);

    /* AC Shutoff Timer returns Timer Adjuster, commits 5400s (1h30m) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/inverter\",\"id\":103}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"mode\":\"timer\"") != NULL && strstr(reply, "\"fmt\":\"dur_s\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/inverter\",\"id\":103,\"val\":5400}", reply, sizeof reply) > 0);
    CHK(strcmp(g_ak_last_field, "ac_countdown_s") == 0 && g_ak_last_val == 5400);

    /* Device Auto-Off returns Preset Adjuster (dur_min) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/display\",\"id\":306}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"mode\":\"presets\"") != NULL && strstr(reply, "\"fmt\":\"dur_min\"") != NULL);

    /* Values-only live push emits pui.patch ONLY when /anker is active */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker\"}", reply, sizeof reply) > 0);
    g_evt_count = 0;
    ap.st.battery_pct = 84u;
    CHK(anker_pui_push_values(&ap) == 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"84%\"") != NULL);
}

int main(void) {
    test_chan_framing();
    test_core_tree_cache_and_widgets();
    test_anker_c1000_widgets_and_screens();
    printf("pebble_ui_test: %d checks, 0 failed\n", g_checks);
    return 0;
}
