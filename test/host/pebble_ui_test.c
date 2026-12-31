/*
 * Host unit tests for BTGW Dynamic Pebble UI Protocol (PUI v1):
 *   - ble_central_channel uint16_be chunked RX reassembly & TX indication slicing
 *   - Strict attached-only empty boot (sys-only Root "/", sys/status-only Home Deck, no demo)
 *   - 24x24 1-bit icon registry, pui.icons, Root tree mount/unmount & cache invalidation
 *   - Portable USB meter parsers incl. multi-meter pui_meter_parse_status_all()
 *   - Multi-USB-meter (/meter/m_0..3) mounting, duplicate model disambiguation,
 *     strict channel-filtered wire transmission, on-enable backfill, v1/v2 multi-hour
 *     act 91 strides (1..300s), slot-aware hist_req & deliver_hist_window,
 *     /meter/m_0/sessions Live<->Archive switching, and clean slot unmount
 *   - Multi-Anker (SOLIX C1000 slot 0 + Prime 160W slot 1) simultaneous mounting,
 *     73-record 12-byte 6-hour history ingestion (incl. 0xFFFF disconnected port),
 *     strict channel-mask filtering, act 91 v1/v2 zoom/pan, per-slot setters,
 *     and clean per-slot unmount returning Home Deck to 0-device state
 *   - 4-device simultaneous wire budget (C1000 + Prime 160W + KM003C + KM001):
 *     cold pui.home < 950 B (valid JSON), warm cache-hit pui.home < 920 B,
 *     and EVERY screen & act 91 reply < 920 B (valid JSON)
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pui_chan.h"
#include "pui_core.h"
#include "pui_meter.c"
#include "anker_pui.h"

static int g_checks = 0;
#define CHK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void wr_u16_le_t(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_u32_le_t(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_u64_le_t(uint8_t *p, uint64_t v) {
    wr_u32_le_t(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32_le_t(p + 4, (uint32_t)(v >> 32));
}

/* ---- Strict Recursive-Descent JSON Validator ---- */

static const char *jv_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *jv_str(const char *p) {
    if (*p != '"') return NULL;
    p++;
    while (*p && *p != '"') {
        if ((unsigned char)*p < 0x20u) return NULL;
        if (*p == '\\') {
            p++;
            if (!*p) return NULL;
            if (*p == '"' || *p == '\\' || *p == '/' || *p == 'b' ||
                *p == 'f' || *p == 'n' || *p == 'r' || *p == 't') {
                p++;
            } else if (*p == 'u') {
                p++;
                for (int i = 0; i < 4; i++) {
                    char c = p[i];
                    bool hex = (c >= '0' && c <= '9') ||
                               (c >= 'a' && c <= 'f') ||
                               (c >= 'A' && c <= 'F');
                    if (!hex) return NULL;
                }
                p += 4;
            } else {
                return NULL;
            }
        } else {
            p++;
        }
    }
    return (*p == '"') ? (p + 1) : NULL;
}

static const char *jv_val(const char *p, int depth);

static const char *jv_obj(const char *p, int depth) {
    if (*p != '{' || depth > 32) return NULL;
    p = jv_ws(p + 1);
    if (*p == '}') return p + 1;
    for (;;) {
        p = jv_str(p);
        if (!p) return NULL;
        p = jv_ws(p);
        if (*p != ':') return NULL;
        p = jv_val(jv_ws(p + 1), depth + 1);
        if (!p) return NULL;
        p = jv_ws(p);
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        p = jv_ws(p + 1);
    }
}

static const char *jv_arr(const char *p, int depth) {
    if (*p != '[' || depth > 32) return NULL;
    p = jv_ws(p + 1);
    if (*p == ']') return p + 1;
    for (;;) {
        p = jv_val(p, depth + 1);
        if (!p) return NULL;
        p = jv_ws(p);
        if (*p == ']') return p + 1;
        if (*p != ',') return NULL;
        p = jv_ws(p + 1);
    }
}

static const char *jv_num(const char *p) {
    if (*p == '-') p++;
    if (*p == '0') {
        p++;
    } else if (*p >= '1' && *p <= '9') {
        while (*p >= '0' && *p <= '9') p++;
    } else {
        return NULL;
    }
    if (*p == '.') {
        p++;
        if (*p < '0' || *p > '9') return NULL;
        while (*p >= '0' && *p <= '9') p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        if (*p < '0' || *p > '9') return NULL;
        while (*p >= '0' && *p <= '9') p++;
    }
    return p;
}

static const char *jv_val(const char *p, int depth) {
    p = jv_ws(p);
    if (*p == '{') return jv_obj(p, depth);
    if (*p == '[') return jv_arr(p, depth);
    if (*p == '"') return jv_str(p);
    if (*p == '-' || (*p >= '0' && *p <= '9')) return jv_num(p);
    if (strncmp(p, "true", 4) == 0)  return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0)  return p + 4;
    return NULL;
}

static bool is_valid_json(const char *s) {
    if (!s || !*s) return false;
    const char *end = jv_val(s, 0);
    if (!end) return false;
    end = jv_ws(end);
    return *end == '\0';
}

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
    CHK(pui_chan_feed_rx(&ch, wire, 1) == 0);
    CHK(g_rx_count == 0);
    CHK(pui_chan_feed_rx(&ch, wire + 1, 10) == 0);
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

/* ---- Core engine shared mocks & helpers ---- */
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

static uint32_t extract_widget_hash(const char *widgets_json, const char *mod, const char *wid) {
    char pat[80];
    snprintf(pat, sizeof pat, "\"mod\":\"%s\",\"wid\":\"%s\"", mod, wid);
    const char *p = strstr(widgets_json, pat);
    CHK(p != NULL);
    const char *hp = strstr(p, "\"hash\":");
    CHK(hp != NULL);
    return (uint32_t)strtoul(hp + 7, NULL, 10);
}

/* ---- 1. Attached-Only Empty Boot, Root Cache, Icons & RPC Round-Trip ---- */

static size_t g_empty_home_len;

static void test_attached_only_empty_boot(void) {
    static pui_core_t st;
    g_evt_count = 0;
    g_saved_deck[0] = '\0';
    pui_core_init(&st, mock_emit, mock_save_deck, NULL);

    /* 0. Zero meters & zero synthetic data on init */
    for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
        CHK(!st.meters[k].mounted);
        CHK(!st.meters[k].ext_feed);
        CHK(st.meters[k].hist_n == 0u);
        CHK(st.meters[k].hist_head == 0u);
        CHK(st.meters[k].vbus_mv == 0u && st.meters[k].ibus_ma == 0u);
        CHK(st.meters[k].gmask == 0x03u);
    }

    char reply[2048], pbuf[160];

    /* 1. pui.home with 0 devices -> ONLY sys/status fallback (~220 B), no demo/anker/meter */
    int hn = pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply);
    CHK(hn > 0 && hn < 300);
    CHK(is_valid_json(reply));
    g_empty_home_len = (size_t)hn;
    CHK(strstr(reply, "\"deck\":[[\"sys\",\"status\"]]") != NULL);
    CHK(strstr(reply, "\"mod\":\"sys\",\"wid\":\"status\"") != NULL);
    CHK(strstr(reply, "No devices") != NULL);
    CHK(strstr(reply, "demo") == NULL);
    CHK(strstr(reply, "anker") == NULL);
    CHK(strstr(reply, "meter") == NULL);

    /* 2. Root "/" mounts ONLY sys (no demo, no phantom devices) */
    int rn = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply);
    CHK(rn > 0 && rn < 920);
    CHK(is_valid_json(reply));
    CHK(strstr(reply, "\"hit\":false") != NULL);
    CHK(strstr(reply, "\"icon_mode\":\"left\"") != NULL);
    CHK(strstr(reply, "\"title\":\"System\"") != NULL);
    CHK(strstr(reply, "\"open\":\"/sys\"") != NULL);
    CHK(strstr(reply, "demo") == NULL && strstr(reply, "Showcase") == NULL);
    CHK(strstr(reply, "anker") == NULL && strstr(reply, "meter") == NULL);
    uint32_t root_hash = extract_u32(reply, "\"hash\":");
    CHK(root_hash >= 256u);

    /* 3. Root "/" cache HIT omits schema */
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/\",\"have\":%lu}", (unsigned long)root_hash);
    CHK(pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply) > 0);
    CHK(is_valid_json(reply));
    CHK(strstr(reply, "\"hit\":true") != NULL);
    CHK(strstr(reply, "\"s\":") == NULL);
    CHK(st.cache_hits == 1u);

    /* 4. Unmounted legacy / demo / device paths MUST NOT exist */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/demo/graph\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/c1000_0\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_0\"}", reply, sizeof reply) == -11);

    /* 5. Tick with 0 devices MUST NOT synthesize waveforms or emit meter patches */
    g_evt_count = 0;
    pui_core_tick(&st, 2000u, 45u, "WiFi", true);
    for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
        CHK(st.meters[k].hist_n == 0u);
    }
    CHK(g_evt_count == 0);

    /* 6. /sys opens cleanly, has SEL -> "/", and receives live tick patch when active */
    int sn = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/sys\",\"have\":0}", reply, sizeof reply);
    CHK(sn > 0 && sn < 920);
    CHK(is_valid_json(reply));
    CHK(strstr(reply, "\"btn\":{\"sel\":\"/\"}") != NULL);
    g_evt_count = 0;
    pui_core_tick(&st, 65000u, 52u, "WiFi", true);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"p\":\"/sys\"") != NULL);
    CHK(strstr(g_last_evt, "\"52%\"") != NULL);

    /* 7. Dynamic mount/unmount invalidates root hash & emits pui.tree */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.mount",
        "{\"id\":\"sensor\",\"title\":\"Temp Sensor\",\"sub\":\"BME280\",\"icon\":6,\"path\":\"/sensor\",\"badge\":\"24C\",\"bc\":204}",
        reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.tree") == 0);
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/\",\"have\":%lu}", (unsigned long)root_hash);
    CHK(pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"hit\":false") != NULL);
    CHK(strstr(reply, "\"Temp Sensor\"") != NULL);

    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.unmount", "{\"id\":\"sensor\"}", reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.tree") == 0);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "Temp Sensor") == NULL);

    /* 8. Custom 24x24 icon registration & batch pui.icons fetch */
    uint8_t raw_ico[72];
    memset(raw_ico, 0xAA, sizeof raw_ico);
    uint32_t ih = pui_core_reg_icon_raw(&st, raw_ico);
    CHK(ih >= 256u);
    snprintf(pbuf, sizeof pbuf, "{\"hashes\":[%lu]}", (unsigned long)ih);
    CHK(pui_core_dispatch(&st, "pui.icons", pbuf, reply, sizeof reply) > 0);
    CHK(is_valid_json(reply));
    CHK(strstr(reply, "\"w\":24,\"h_px\":24,\"fmt\":\"1b\"") != NULL);

    /* 9. Real-time UI hot-replacement via pui.replace emits pui.replace event */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.replace",
        "{\"path\":\"/sys\",\"s\":{\"kind\":\"canvas\",\"title\":\"Live Hot\",\"el\":[{\"id\":0,\"type\":\"header\",\"bg\":204,\"fg\":255}]},\"v\":{\"t\":[[0,\"HOT REPLACED\",255]]}}",
        reply, sizeof reply) > 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.replace") == 0);
    CHK(strstr(g_last_evt, "\"HOT REPLACED\"") != NULL);

    /* 10. Complete RPC frame round-trip (BLE PUI channel envelope) */
    char frame[1024];
    CHK(pui_core_handle_rpc_frame(&st, "{\"id\":7,\"op\":\"pui.status\",\"params\":{}}", frame, sizeof frame) > 0);
    CHK(is_valid_json(frame));
    CHK(strstr(frame, "\"id\":7,\"ok\":true") != NULL);
    CHK(strstr(frame, "\"proto\":1") != NULL);
    CHK(pui_core_handle_rpc_frame(&st, "{\"id\":8,\"op\":\"sys.ping\",\"params\":{}}", frame, sizeof frame) > 0);
    CHK(strstr(frame, "\"id\":8,\"ok\":true") != NULL && strstr(frame, "\"rev\":") != NULL);
}

/* ---- 2. USB Meter Parser Tests (Single + Multi-Meter) ---- */

typedef struct {
    uint32_t v[8];
    uint32_t i[8];
    uint32_t c1[8];
    uint32_t c2[8];
    uint32_t p[8];
    int      n;
} ram_cap_t;

static void mock_ram_cb(uint32_t vbus_mv, uint32_t ibus_ma,
                        uint32_t cc1_mv, uint32_t cc2_mv,
                        uint32_t pwr_mw, void *ctx) {
    ram_cap_t *rc = (ram_cap_t *)ctx;
    if (rc->n < 8) {
        rc->v[rc->n]  = vbus_mv;
        rc->i[rc->n]  = ibus_ma;
        rc->c1[rc->n] = cc1_mv;
        rc->c2[rc->n] = cc2_mv;
        rc->p[rc->n]  = pwr_mw;
        rc->n++;
    }
}

static void test_pui_meter_parsers(void) {
    /* 1. Multi-meter pui_meter_parse_status_all() with 2 simultaneous USB meters (KM003C + KM001) */
    const char *dual_meter_status =
        "{\"meters\":["
          "{\"dev_id\":1,\"serial\":\"003C-FJ9981\",\"model\":\"KM003C\","
          "\"driver\":\"km003c\",\"streaming\":true,\"sps\":10,"
          "\"energy_nwh\":14500000000,\"charge_nah\":720000000,"
          "\"channels\":["
            "{\"id\":\"vbus\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"ibus\",\"unit\":\"A\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"dp\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"dm\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"cc1\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"cc2\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000}"
          "],"
          "\"latest\":{\"ts_us\":9200000000,\"seq\":91234,"
          "\"values\":[20150000,-1500000,610000,605000,1720000,3100000]},"
          "\"log_session_id\":\"20261229_101500\",\"log_t_start_us\":100000000,"
          "\"log_t_end_us\":9200000000,\"tiers_mask\":29},"
          "{\"dev_id\":2,\"serial\":\"KM001-AB42\",\"model\":\"KM001\","
          "\"driver\":\"km001\",\"streaming\":true,\"sps\":5,"
          "\"energy_nwh\":3200000000,\"charge_nah\":640000000,"
          "\"channels\":["
            "{\"id\":\"vbus\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"ibus\",\"unit\":\"A\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"dp\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000},"
            "{\"id\":\"dm\",\"unit\":\"V\",\"scale_num\":1,\"scale_den\":1000000}"
          "],"
          "\"latest\":{\"ts_us\":4500000000,\"seq\":1200,"
          "\"values\":[5120000,2100000,2700000,2700000]},"
          "\"log_session_id\":\"20261229_104500\",\"log_t_start_us\":500000000,"
          "\"log_t_end_us\":4500000000,\"tiers_mask\":13}"
        "],"
        "\"log\":{\"dir\":\"sd:/meter_logs\",\"enabled\":true}}";

    pui_meter_status_t all_ms[PUI_MAX_METERS];
    uint8_t nm = pui_meter_parse_status_all(dual_meter_status, all_ms, PUI_MAX_METERS);
    CHK(nm == 2u);

    /* Meter 0: KM003C */
    CHK(all_ms[0].attached);
    CHK(strcmp(all_ms[0].serial, "003C-FJ9981") == 0);
    CHK(strcmp(all_ms[0].model, "KM003C") == 0);
    CHK(strcmp(all_ms[0].log_session_id, "20261229_101500") == 0);
    CHK(strcmp(all_ms[0].log_dir, "sd:/meter_logs") == 0);
    CHK(all_ms[0].sps == 10u && all_ms[0].streaming);
    CHK(all_ms[0].energy_nwh == 14500000000ll && all_ms[0].charge_nah == 720000000ll);
    CHK(all_ms[0].log_t_start_us == 100000000ull && all_ms[0].log_t_end_us == 9200000000ull);
    CHK(all_ms[0].tiers_mask == 29u);
    CHK(all_ms[0].chmap.n_ch == 6u);
    CHK(all_ms[0].chmap.vbus_idx == 0 && all_ms[0].chmap.ibus_idx == 1);
    CHK(all_ms[0].chmap.cc1_idx == 4 && all_ms[0].chmap.cc2_idx == 5);
    CHK(all_ms[0].have_latest);
    CHK(all_ms[0].vbus_mv == 20150u);
    CHK(all_ms[0].ibus_ma == 1500u); /* negative current -> magnitude */
    CHK(all_ms[0].cc1_mv == 1720u && all_ms[0].cc2_mv == 3100u);
    CHK(all_ms[0].pwr_mw == 30225u); /* 20.15V * 1.50A */

    /* Meter 1: KM001 */
    CHK(all_ms[1].attached);
    CHK(strcmp(all_ms[1].serial, "KM001-AB42") == 0);
    CHK(strcmp(all_ms[1].model, "KM001") == 0);
    CHK(strcmp(all_ms[1].log_session_id, "20261229_104500") == 0);
    CHK(strcmp(all_ms[1].log_dir, "sd:/meter_logs") == 0);
    CHK(all_ms[1].sps == 5u && all_ms[1].streaming);
    CHK(all_ms[1].tiers_mask == 13u);
    CHK(all_ms[1].chmap.n_ch == 4u);
    CHK(all_ms[1].chmap.vbus_idx == 0 && all_ms[1].chmap.ibus_idx == 1);
    CHK(all_ms[1].chmap.cc1_idx == -1 && all_ms[1].chmap.cc2_idx == -1);
    CHK(all_ms[1].have_latest);
    CHK(all_ms[1].vbus_mv == 5120u && all_ms[1].ibus_ma == 2100u);
    CHK(all_ms[1].cc1_mv == 0u && all_ms[1].cc2_mv == 0u);
    CHK(all_ms[1].pwr_mw == 10752u); /* 5.12V * 2.10A */

    /* Single-meter wrapper + empty meters array */
    pui_meter_status_t ms;
    CHK(pui_meter_parse_status(dual_meter_status, &ms) && strcmp(ms.model, "KM003C") == 0);
    CHK(pui_meter_parse_status_all("{\"meters\":[],\"log\":{\"dir\":\"sd:/meter_logs\"}}", all_ms, PUI_MAX_METERS) == 0u);
    CHK(!pui_meter_parse_status("{\"meters\":[]}", &ms) && !ms.attached);

    /* 2. pui_meter_parse_ram_raw with fmt-1 base64 records (6 ch, 3 sec x 2 pts/sec) */
    uint8_t raw_recs[6 * 36];
    for (int k = 0; k < 6; k++) {
        uint8_t *p = raw_recs + (size_t)k * 36u;
        uint64_t ts = (uint64_t)(100 + k / 2) * 1000000ull + (uint64_t)(k % 2) * 500000ull;
        wr_u64_le_t(p + 0, ts);
        wr_u32_le_t(p + 8, (uint32_t)(1000 + k));
        int32_t vbus_uv = (5000 + (k / 2) * 5000) * 1000; /* 5V, 10V, 15V */
        int32_t ibus_ua = (1000 + (k % 2) * 1000) * 1000; /* avg = 1.5A each sec */
        int32_t cc1_uv  = 1600000;
        int32_t cc2_uv  = 2800000;
        wr_u32_le_t(p + 12, (uint32_t)vbus_uv);
        wr_u32_le_t(p + 16, (uint32_t)ibus_ua);
        wr_u32_le_t(p + 20, 0u);
        wr_u32_le_t(p + 24, 0u);
        wr_u32_le_t(p + 28, (uint32_t)cc1_uv);
        wr_u32_le_t(p + 32, (uint32_t)cc2_uv);
    }
    char b64[512];
    pui_b64_encode(raw_recs, sizeof raw_recs, b64, sizeof b64);
    char qjson[768];
    snprintf(qjson, sizeof qjson,
             "{\"source\":\"ram\",\"tier\":\"raw\",\"fmt\":1,\"n_ch\":6,\"stride\":36,\"n\":6,\"b64\":\"%s\"}",
             b64);
    pui_meter_chmap_t cm;
    pui_meter_chmap_default(&cm, 6u);
    ram_cap_t rcap;
    memset(&rcap, 0, sizeof rcap);
    int nb = pui_meter_parse_ram_raw(qjson, &cm, mock_ram_cb, &rcap);
    CHK(nb == 3 && rcap.n == 3);
    CHK(rcap.v[0] == 5000u  && rcap.i[0] == 1500u && rcap.c1[0] == 1600u && rcap.c2[0] == 2800u && rcap.p[0] == 7500u);
    CHK(rcap.v[1] == 10000u && rcap.i[1] == 1500u && rcap.p[1] == 15000u);
    CHK(rcap.v[2] == 15000u && rcap.i[2] == 1500u && rcap.p[2] == 22500u);

    /* 3. pui_meter_parse_sessions (incl. closed post-reboot SD session with 0 timestamps + bytes) */
    const char *sess_json =
        "{\"sessions\":["
        "{\"session_id\":\"20261229_101500\",\"serial\":\"003C-FJ9981\",\"model\":\"KM003C\","
        "\"source\":\"sd\",\"active\":true,\"tiers_mask\":29,\"samples\":91000,"
        "\"mlog_bytes\":3276000,\"rollup_bytes\":440000,"
        "\"t_start_us\":100000000,\"t_end_us\":9200000000},"
        "{\"session_id\":\"20261228_220000\",\"serial\":\"003C-FJ9981\",\"model\":\"KM003C\","
        "\"source\":\"sd\",\"active\":false,\"tiers_mask\":29,\"samples\":36000,"
        "\"mlog_bytes\":1296000,\"rollup_bytes\":172864,"
        "\"t_start_us\":1000000,\"t_end_us\":3601000000},"
        "{\"session_id\":\"20261228_180000\",\"serial\":\"003C-FJ9981\",\"model\":\"KM003C\","
        "\"source\":\"sd\",\"active\":false,\"tiers_mask\":13,\"samples\":0,"
        "\"mlog_bytes\":4718592,\"rollup_bytes\":215040,"
        "\"t_start_us\":0,\"t_end_us\":0}]}";
    pui_meter_sess_t slist[6];
    int ns = pui_meter_parse_sessions(sess_json, slist, 6u);
    CHK(ns == 3);
    CHK(slist[0].active && slist[0].on_sd && strcmp(slist[0].session_id, "20261229_101500") == 0);
    CHK(slist[0].mlog_bytes == 3276000u && slist[0].rollup_bytes == 440000u);
    CHK(pui_meter_est_dur_s(&slist[0]) == 9100u);
    CHK(!slist[1].active && slist[1].on_sd && slist[1].samples == 36000u && slist[1].tiers_mask == 29u);
    CHK(slist[1].mlog_bytes == 1296000u && slist[1].rollup_bytes == 172864u);
    CHK(pui_meter_est_dur_s(&slist[1]) == 3600u);
    CHK(!slist[2].active && slist[2].tiers_mask == 13u && slist[2].samples == 0u);
    CHK(slist[2].mlog_bytes == 4718592u && slist[2].rollup_bytes == 215040u);
    CHK(pui_meter_est_dur_s(&slist[2]) == 0u);

    /* 4. MROL header, exact duration calculation & record unpack */
    uint8_t hdr_buf[64];
    memset(hdr_buf, 0, sizeof hdr_buf);
    wr_u32_le_t(hdr_buf + 0, PUI_MROL_MAGIC);
    wr_u16_le_t(hdr_buf + 4, 1u);
    wr_u16_le_t(hdr_buf + 6, 64u);
    wr_u16_le_t(hdr_buf + 8, 48u);
    hdr_buf[10] = 2u;
    hdr_buf[11] = 6u;
    hdr_buf[12] = 2u;
    wr_u32_le_t(hdr_buf + 16, 1000000u);
    wr_u64_le_t(hdr_buf + 24, 5000000ull);
    memcpy(hdr_buf + 32, "20261228_220000", 15u);

    pui_mrol_hdr_t mh;
    CHK(pui_meter_parse_mrol_hdr(hdr_buf, &mh));
    CHK(mh.rec_size == 48u && mh.n_channels == 6u && mh.bucket_us == 1000000u);
    CHK(mh.t0_us == 5000000ull && strcmp(mh.session_id, "20261228_220000") == 0);
    /* Exact MROL duration calculation: 64B header + 8070 * 48B @ 1s = 8070s (2h14m30s) */
    CHK(pui_meter_calc_mrol_dur_s(&mh, 64u + 8070u * 48u) == 8070u);
    CHK(pui_meter_calc_mrol_dur_s(&mh, 64u) == 0u);
    CHK(pui_meter_calc_mrol_dur_s(&mh, 32u) == 0u);
    {
        pui_mrol_hdr_t mh10 = mh;
        mh10.bucket_us = 10000000u; /* 10s bucket */
        CHK(pui_meter_calc_mrol_dur_s(&mh10, 64u + 360u * 48u) == 3600u);
        mh10.bucket_us = 60000000u; /* 60s bucket */
        CHK(pui_meter_calc_mrol_dur_s(&mh10, 64u + 1500u * 48u) == 90000u);
    }
    hdr_buf[0] ^= 0xFFu;
    CHK(!pui_meter_parse_mrol_hdr(hdr_buf, &mh));

    uint8_t mrec[48];
    memset(mrec, 0, sizeof mrec);
    wr_u32_le_t(mrec + 0, 42u);
    wr_u16_le_t(mrec + 4, 10u);
    wr_u32_le_t(mrec + 8,  14000000u);
    wr_u32_le_t(mrec + 12, 2500000u);
    wr_u32_le_t(mrec + 16, 500000u);
    wr_u32_le_t(mrec + 20, 500000u);
    wr_u32_le_t(mrec + 24, 2500000u);
    wr_u32_le_t(mrec + 28, 1250000u);

    uint32_t bidx = 0u;
    uint8_t q5[5] = {0};
    CHK(pui_meter_unpack_mrol_rec(mrec, 6u, &cm, &bidx, q5));
    CHK(bidx == 42u);
    CHK(q5[0] == pui_core_quant_meter_ch(0u, 14000u));
    CHK(q5[1] == pui_core_quant_meter_ch(1u, 2500u));
    CHK(q5[2] == pui_core_quant_meter_ch(2u, 2500u));
    CHK(q5[3] == pui_core_quant_meter_ch(3u, 1250u));
    CHK(q5[4] == pui_core_quant_meter_ch(4u, 35000u));

    /* 5. Tier selection & fallback */
    const char *ext = NULL;
    uint32_t bs = 0u;
    uint8_t all_t = PUI_TIER_BIT_RAW | PUI_TIER_BIT_1S | PUI_TIER_BIT_10S | PUI_TIER_BIT_1M;
    CHK(pui_meter_pick_tier(1u,   all_t, &ext, &bs) && strcmp(ext, ".m1s") == 0 && bs == 1u);
    CHK(pui_meter_pick_tier(10u,  all_t, &ext, &bs) && strcmp(ext, ".m10s") == 0 && bs == 10u);
    CHK(pui_meter_pick_tier(30u,  all_t, &ext, &bs) && strcmp(ext, ".m10s") == 0 && bs == 10u);
    CHK(pui_meter_pick_tier(60u,  all_t, &ext, &bs) && strcmp(ext, ".m1m") == 0 && bs == 60u);
    CHK(pui_meter_pick_tier(300u, all_t, &ext, &bs) && strcmp(ext, ".m1m") == 0 && bs == 60u);
    CHK(pui_meter_pick_tier(60u, PUI_TIER_BIT_1S | PUI_TIER_BIT_10S, &ext, &bs) &&
        strcmp(ext, ".m10s") == 0 && bs == 10u);

    /* 6. Sanitize ID & slot prepend chronological ordering */
    char safe[32];
    pui_meter_sanitize_id("003C/A:B-1", safe, sizeof safe);
    CHK(strcmp(safe, "003C_A_B-1") == 0);

    static pui_core_t bf_st;
    pui_core_init(&bf_st, NULL, NULL, NULL);
    pui_core_push_meter_hist_slot(&bf_st, 1u, 20000u, 1000u, 1000u, 2000u, 20000u);
    pui_core_push_meter_hist_slot(&bf_st, 1u, 21000u, 1100u, 1100u, 2100u, 23100u);
    CHK(bf_st.meters[1].hist_n == 2u);
    uint8_t old0[3] = { 10u, 20u, 30u };
    uint8_t old1[3] = { 40u, 50u, 60u };
    uint8_t old2[3] = { 70u, 80u, 90u };
    uint8_t old3[3] = { 100u, 110u, 120u };
    uint8_t old4[3] = { 130u, 140u, 150u };
    pui_core_prepend_meter_hist_slot(&bf_st, 1u, old0, old1, old2, old3, old4, 3u);
    CHK(bf_st.meters[1].hist_n == 5u);
    uint16_t idx_newest = (uint16_t)((bf_st.meters[1].hist_head + PUI_DEMO_HIST_MAX - 1u) % PUI_DEMO_HIST_MAX);
    uint16_t idx_oldest = (uint16_t)((bf_st.meters[1].hist_head + PUI_DEMO_HIST_MAX - 5u) % PUI_DEMO_HIST_MAX);
    CHK(bf_st.meters[1].hist[0][idx_newest] == pui_core_quant_meter_ch(0u, 21000u));
    CHK(bf_st.meters[1].hist[0][idx_oldest] == 10u);
    CHK(bf_st.meters[1].hist[2][idx_oldest] == 70u);
    CHK(bf_st.meters[1].hist[4][idx_oldest] == 130u);

    /* 7. Elapsed d/h/m/s & prominent Wh formatters */
    {
        char fbuf[24];
        pui_core_fmt_elapsed_dhms(0u, fbuf, sizeof fbuf);     CHK(strcmp(fbuf, "0s") == 0);
        pui_core_fmt_elapsed_dhms(45u, fbuf, sizeof fbuf);    CHK(strcmp(fbuf, "45s") == 0);
        pui_core_fmt_elapsed_dhms(848u, fbuf, sizeof fbuf);   CHK(strcmp(fbuf, "14m08s") == 0);
        pui_core_fmt_elapsed_dhms(13092u, fbuf, sizeof fbuf); CHK(strcmp(fbuf, "3h38m12s") == 0);
        pui_core_fmt_elapsed_dhms(90065u, fbuf, sizeof fbuf); CHK(strcmp(fbuf, "1d 01:01:05") == 0);
        pui_core_fmt_elapsed_dhms(94445u, fbuf, sizeof fbuf); CHK(strcmp(fbuf, "1d 02:14:05") == 0);

        pui_core_fmt_wh(0u, fbuf, sizeof fbuf);       CHK(strcmp(fbuf, "0.00Wh") == 0);
        pui_core_fmt_wh(5420u, fbuf, sizeof fbuf);    CHK(strcmp(fbuf, "5.42Wh") == 0);
        pui_core_fmt_wh(55800u, fbuf, sizeof fbuf);   CHK(strcmp(fbuf, "55.8Wh") == 0);
        pui_core_fmt_wh(123400u, fbuf, sizeof fbuf);  CHK(strcmp(fbuf, "123.4Wh") == 0);
        pui_core_fmt_wh(1250000u, fbuf, sizeof fbuf); CHK(strcmp(fbuf, "1250Wh") == 0);
    }
}

/* ---- 3. Multi-Meter Mounting, Disambiguation, Channels, Multi-Hour & Sessions ---- */

static int      g_hist_req_calls;
static uint8_t  g_hist_req_slot;
static uint32_t g_hist_req_end;
static uint16_t g_hist_req_stride;
static uint8_t  g_hist_req_npts;
static uint8_t  g_hist_req_mask;

static int mock_hist_req_slot(uint8_t slot, uint32_t end_age_s, uint16_t stride_s,
                              uint8_t n_pts, uint8_t mask, void *ctx) {
    (void)ctx;
    g_hist_req_calls++;
    g_hist_req_slot = slot;
    g_hist_req_end = end_age_s;
    g_hist_req_stride = stride_s;
    g_hist_req_npts = n_pts;
    g_hist_req_mask = mask;
    return 1; /* async SD fetch queued */
}

static int     g_sess_req_calls;
static uint8_t g_sess_req_slot;

static void mock_sessions_req_slot(pui_core_t *st, uint8_t slot, void *ctx) {
    (void)ctx;
    g_sess_req_calls++;
    g_sess_req_slot = slot;
    pui_sess_row_t rows[3];
    memset(rows, 0, sizeof rows);
    snprintf(rows[0].title, sizeof rows[0].title, "Live Capture");
    snprintf(rows[0].sub,   sizeof rows[0].sub,   "2h33m %s", st->meters[slot].model);
    snprintf(rows[0].badge, sizeof rows[0].badge, "%s", st->meters[slot].archive_mode ? "LIVE" : "ON");
    rows[0].badge_col = 204u;
    rows[0].act_id = 30;

    snprintf(rows[1].title, sizeof rows[1].title, "12-28 22:00");
    snprintf(rows[1].sub,   sizeof rows[1].sub,   "1h00m 36k");
    snprintf(rows[1].badge, sizeof rows[1].badge, "%s", st->meters[slot].archive_mode ? "ON" : "SD");
    rows[1].badge_col = 207u;
    rows[1].act_id = 31;

    snprintf(rows[2].title, sizeof rows[2].title, "12-28 18:00");
    snprintf(rows[2].sub,   sizeof rows[2].sub,   "20m00s 12k");
    snprintf(rows[2].badge, sizeof rows[2].badge, "SD");
    rows[2].badge_col = 207u;
    rows[2].act_id = 32;

    CHK(pui_core_set_sessions_menu_slot(st, slot, rows, 3u) == 0);
}

static int mock_session_sel_slot(pui_core_t *st, uint8_t slot, int32_t act_id,
                                 char *reply, size_t cap, void *ctx) {
    (void)ctx;
    if (act_id == 30) {
        pui_core_set_archive_mode_slot(st, slot, false, NULL, 9200u);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live Capture\"}");
    }
    if (act_id == 31) {
        pui_core_reset_meter_hist_slot(st, slot);
        pui_core_set_archive_mode_slot(st, slot, true, "ARCHIVE 12-28", 3600u);
        for (uint32_t i = 0; i < 64u; i++) {
            pui_core_push_meter_hist_slot(st, slot, 9000u, 2000u, 1500u, 0u, 18000u);
        }
        pui_core_refresh_graph_slot(st, slot, true);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Archive 12-28\"}");
    }
    return -1;
}

static void feed_synth_meter(pui_core_t *st, uint8_t slot, uint32_t n_pts,
                             uint32_t base_mv, uint32_t base_ma) {
    for (uint32_t i = 0; i < n_pts; i++) {
        uint32_t v  = base_mv + (i % 10u) * 50u;
        uint32_t a  = base_ma + (i % 15u) * 40u;
        uint32_t c1 = 1650u + (i % 5u) * 20u;
        uint32_t c2 = 2950u + (i % 4u) * 15u;
        uint32_t w  = (v * a) / 1000u;
        pui_core_push_meter_hist_slot(st, slot, v, a, c1, c2, w);
    }
}

static void test_multi_meter_and_sessions(void) {
    static pui_core_t st;
    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_hist_req_slot_handler(&st, mock_hist_req_slot, NULL);
    pui_core_set_sessions_req_slot_handler(&st, mock_sessions_req_slot, mock_session_sel_slot, NULL);

    char reply[2048], pbuf[160];

    /* 1. Mount 2 simultaneous USB meters: KM003C on slot 0, KM001 on slot 1 */
    feed_synth_meter(&st, 0u, 240u, 19800u, 1200u);
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "003C-FJ9981", 14400u, 10u, true, 12500u, 620u);

    feed_synth_meter(&st, 1u, 192u, 5050u, 2000u);
    pui_core_set_meter_meta_slot(&st, 1u, "KM001", "KM001-AB42", 7200u, 5u, true, 3200u, 640u);

    CHK(st.meters[0].mounted && st.meters[1].mounted);
    CHK(strcmp(st.meters[0].title, "KM003C") == 0);
    CHK(strcmp(st.meters[1].title, "KM001") == 0);

    /* Root "/" lists both meters with canonical /meter/m_0 & /meter/m_1 paths */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(is_valid_json(reply) && strlen(reply) < 920u);
    CHK(strstr(reply, "\"title\":\"KM003C\"") != NULL && strstr(reply, "\"open\":\"/meter/m_0\"") != NULL);
    CHK(strstr(reply, "\"title\":\"KM001\"") != NULL && strstr(reply, "\"open\":\"/meter/m_1\"") != NULL);

    /* Home Deck auto-includes meter/m_0 & meter/m_1 (replaces sys/status fallback) */
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(is_valid_json(reply) && strlen(reply) < 920u);
    CHK(strstr(reply, "\"mod\":\"meter\",\"wid\":\"m_0\"") != NULL);
    CHK(strstr(reply, "\"mod\":\"meter\",\"wid\":\"m_1\"") != NULL);
    CHK(strstr(reply, "\"mod\":\"sys\"") == NULL);

    /* 2. Duplicate model disambiguation: attach second KM003C on slot 2 -> "KM003C" & "KM003C #2" */
    feed_synth_meter(&st, 2u, 64u, 12000u, 1000u);
    pui_core_set_meter_meta_slot(&st, 2u, "KM003C", "003C-SECOND", 64u, 10u, true, 1000u, 80u);
    CHK(strcmp(st.meters[0].title, "KM003C") == 0);
    CHK(strcmp(st.meters[2].title, "KM003C #2") == 0);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"title\":\"KM003C\"") != NULL);
    CHK(strstr(reply, "\"title\":\"KM003C #2\"") != NULL);
    /* Cleanly unmount slot 2 before proceeding */
    pui_core_unmount_meter_slot(&st, 2u);
    CHK(!st.meters[2].mounted);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_2\"}", reply, sizeof reply) == -11);

    /* 3. Verify all 4 canonical screens per slot open cleanly & < 920 B */
    static const char *const k_mpaths[] = {
        "/meter/m_0", "/meter/m_0/opts", "/meter/m_0/info", "/meter/m_0/sessions",
        "/meter/m_1", "/meter/m_1/opts", "/meter/m_1/info", "/meter/m_1/sessions",
    };
    for (size_t i = 0; i < sizeof(k_mpaths) / sizeof(k_mpaths[0]); i++) {
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"%s\",\"have\":0}", k_mpaths[i]);
        int n = pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply);
        CHK(n > 0 && n < 920 && is_valid_json(reply));
    }

    /* /meter/m_0/info links back to /meter/m_0 & /meter/m_0/sessions and highlights Wh hero */
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "003C-FJ9981", 13092u, 10u, true, 55800u, 2790u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/info\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"sel\":\"/meter/m_0\"") != NULL);
    CHK(strstr(reply, "\"up\":\"/meter/m_0/sessions\"") != NULL);
    CHK(strstr(reply, "[1,\"55.8 Wh\",252]") != NULL);
    CHK(strstr(reply, "[6,\"3h38m12s\",252]") != NULL);

    /* /meter/m_0/opts uses "Follow Live" (act 25) and emits immediate live-sync patch + toast */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/opts\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"Follow Live\"") != NULL);
    CHK(strstr(reply, "\"Reset Live\"") == NULL);
    CHK(strstr(reply, "\"Resume live scroll\"") != NULL);
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/opts\",\"id\":25}", reply, sizeof reply) > 0);
    CHK(is_valid_json(reply) && strstr(reply, "\"Following LIVE\"") != NULL);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"gage\":0,\"gstr\":1,\"gpan\":0,\"gview\":32") != NULL);

    /* meter/m_0 root widget values & 1 Hz live patch contain t[1] ticking time + t[2] prominent Wh */
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "[1,\"3h38m12s\"],[2,\"55.8Wh\",252]") != NULL);
    g_evt_count = 0;
    pui_core_feed_meter_slot(&st, 0u, 19940u, 1420u, 1700u, 2990u, 28314u);
    pui_core_tick(&st, 4000u, 50u, "WiFi", true);
    CHK(g_evt_count >= 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(reply, "\"wid\":\"m_0\"") != NULL);
    /* Verify live home patch for m_0 ticked 3h38m12s -> 3h38m13s and includes 55.8Wh */
    CHK(pui_core_dispatch(&st, "pui.home_set", "{\"deck\":[[\"meter\",\"m_0\"]]}", reply, sizeof reply) > 0);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    g_evt_count = 0;
    pui_core_tick(&st, 4500u, 50u, "WiFi", true);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(is_valid_json(g_last_evt));
    CHK(strstr(g_last_evt, "\"w\":[\"meter\",\"m_0\"]") != NULL);
    CHK(strstr(g_last_evt, "[1,\"3h38m14s\"],[2,\"55.8Wh\",252]") != NULL);
    CHK(pui_core_dispatch(&st, "pui.home_set", "{\"deck\":[]}", reply, sizeof reply) > 0);
    /* Restore total_hist_s=14400 for subsequent multi-hour act 91 tests */
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "003C-FJ9981", 14400u, 10u, true, 12500u, 620u);

    /* 4. Strict channel filtering on /meter/m_0: default gmask=0x03 (VBUS+IBUS ONLY) */
    CHK(st.meters[0].gmask == 0x03u && st.meters[1].gmask == 0x03u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"h_pct\":54") != NULL && strstr(reply, "\"d\":[4,3]") != NULL);
    CHK(strstr(reply, "\"opt\":\"/meter/m_0/opts\"") != NULL);
    CHK(strstr(reply, "[2,0,") != NULL && strstr(reply, "[2,1,") != NULL);
    CHK(strstr(reply, "[2,2,") == NULL && strstr(reply, "[2,3,") == NULL && strstr(reply, "[2,4,") == NULL);

    /* Live 1 Hz tick emits graph append patch ONLY with enabled channels (0 & 1) */
    g_evt_count = 0;
    pui_core_feed_meter_slot(&st, 0u, 20120u, 1450u, 1700u, 2990u, 29174u);
    pui_core_tick(&st, 5000u, 55u, "WiFi", true);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"p\":\"/meter/m_0\"") != NULL);
    CHK(strstr(g_last_evt, "[2,0,") != NULL && strstr(g_last_evt, "[2,1,") != NULL);
    CHK(strstr(g_last_evt, "[2,2,") == NULL && strstr(g_last_evt, "[2,3,") == NULL && strstr(g_last_evt, "[2,4,") == NULL);

    /* 5. Toggle CC1 (act 22) & PWR (act 24) on /meter/m_0/opts -> inline patch + historical backfill */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/opts\",\"id\":22}", reply, sizeof reply) > 0);
    CHK(st.meters[0].gmask == 0x07u && st.meters[1].gmask == 0x03u); /* independent slots! */
    CHK(g_evt_count == 0); /* inline patch in reply, single BLE frame */
    CHK(strstr(reply, "\"patch\":{\"p\":\"/meter/m_0/opts\"") != NULL);
    CHK(strlen(reply) < 512u && is_valid_json(reply));

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/opts\",\"id\":24}", reply, sizeof reply) > 0);
    CHK(st.meters[0].gmask == 0x17u); /* VBUS+IBUS+CC1+PWR */

    /* Re-opening /meter/m_0 immediately backfills logged CC1 & PWR history, CC2 still absent */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "[2,0,") != NULL && strstr(reply, "[2,1,") != NULL);
    CHK(strstr(reply, "[2,2,") != NULL && strstr(reply, "[2,4,") != NULL);
    CHK(strstr(reply, "[2,3,") == NULL);

    /* Worst case: all 5 channels ON (0x1F) cold-open still strictly < 920 B */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/opts\",\"id\":23}", reply, sizeof reply) > 0);
    CHK(st.meters[0].gmask == 0x1Fu);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "[2,3,") != NULL && strstr(reply, "[2,4,") != NULL);

    /* Reset back to default 0x03 for clean stride tests below */
    st.meters[0].gmask = 0x03u;
    pui_core_refresh_graph_slot(&st, 0u, false);

    /* 6. v1 legacy act 91 in-RAM slice with hold lookahead bias */
    int32_t packed_v1 = (40 & 0x3FFF) | (1 << 14) | (1 << 16) | (1 << 18); /* end=40, stride=2, dir=1, hold=1 */
    snprintf(pbuf, sizeof pbuf, "{\"path\":\"/meter/m_0\",\"id\":91,\"val\":%ld}", (long)packed_v1);
    CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"gstr\":2") != NULL);
    CHK(strstr(reply, "\"gage\":72") != NULL); /* 40 + 16*2 hold lookahead bias */

    /* 7. v2 multi-hour act 91 strides (1, 2, 4, 10, 30, 60, 300) + slot-aware hist_req */
    static const uint16_t k_exp_str[7] = { 1u, 2u, 4u, 10u, 30u, 60u, 300u };
    for (uint8_t sc = 0; sc < 7u; sc++) {
        g_hist_req_calls = 0;
        uint32_t uval = (3600u & 0x1FFFFu) | ((uint32_t)sc << 17) | (1u << 23);
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"/meter/m_0\",\"id\":91,\"val\":%lu}", (unsigned long)uval);
        CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
        CHK(is_valid_json(reply) && strstr(reply, "\"loading\":true") != NULL);
        CHK(g_hist_req_calls == 1 && g_hist_req_slot == 0u);
        CHK(g_hist_req_stride == k_exp_str[sc] && g_hist_req_end == 3600u && g_hist_req_mask == 0x03u);
    }
    /* Verify slot 1 routes to hist_req_slot with slot == 1 */
    g_hist_req_calls = 0;
    {
        uint32_t uval = (1800u & 0x1FFFFu) | (5u << 17) | (1u << 23); /* stride 60s */
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"/meter/m_1\",\"id\":91,\"val\":%lu}", (unsigned long)uval);
        CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
        CHK(g_hist_req_calls == 1 && g_hist_req_slot == 1u && g_hist_req_stride == 60u && g_hist_req_end == 1800u);
    }

    /* 8. pui_core_deliver_hist_window_slot for slot 0 & slot 1 -> < 920 B & strict mask */
    uint8_t ch[5][80];
    for (int c = 0; c < 5; c++) {
        for (int i = 0; i < 80; i++) ch[c][i] = (uint8_t)(40 + c * 30 + (i & 15));
    }
    g_evt_count = 0;
    pui_core_deliver_hist_window_slot(&st, 0u, 3600u, 300u, 0x17u, 80u, ch[0], ch[1], ch[2], ch[3], ch[4]);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strlen(g_last_evt) < 920u && is_valid_json(g_last_evt));
    CHK(strstr(g_last_evt, "\"p\":\"/meter/m_0\"") != NULL);
    CHK(strstr(g_last_evt, "\"gstr\":300") != NULL && strstr(g_last_evt, "\"gage\":3600") != NULL);
    CHK(strstr(g_last_evt, "[2,0,") != NULL && strstr(g_last_evt, "[2,2,") != NULL && strstr(g_last_evt, "[2,4,") != NULL);
    CHK(strstr(g_last_evt, "[2,3,") == NULL);

    g_evt_count = 0;
    pui_core_deliver_hist_window_slot(&st, 1u, 1800u, 60u, 0x1Fu, 80u, ch[0], ch[1], ch[2], ch[3], ch[4]);
    CHK(g_evt_count == 1 && strlen(g_last_evt) < 920u && is_valid_json(g_last_evt));
    CHK(strstr(g_last_evt, "\"p\":\"/meter/m_1\"") != NULL);
    CHK(strstr(g_last_evt, "[2,3,") != NULL && strstr(g_last_evt, "[2,4,") != NULL);

    /* 9. /meter/m_0/sessions Live<->Archive switching */
    g_sess_req_calls = 0;
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/sessions\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(g_sess_req_calls == 1 && g_sess_req_slot == 0u);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "Live Capture") != NULL && strstr(reply, "12-28 22:00") != NULL);

    /* Select archived SD capture (act 31) */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/sessions\",\"id\":31}", reply, sizeof reply) > 0);
    CHK(st.meters[0].archive_mode == true);
    CHK(strcmp(st.meters[0].hdr_label, "ARCHIVE 12-28") == 0);
    CHK(st.meters[0].total_hist_s == 3600u && st.meters[0].hist_n == 64u);
    CHK(g_evt_count == 1 && strstr(g_last_evt, "ARCHIVE 12-28") != NULL);

    /* While slot 0 is in archive mode, live ticks DO NOT append to slot 0 (but slot 1 still ticks!) */
    uint16_t m1_before = st.meters[1].hist_n;
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "ARCHIVE 12-28") != NULL);
    g_evt_count = 0;
    pui_core_tick(&st, 10000u, 50u, "WiFi", true);
    CHK(st.meters[0].hist_n == 64u);
    CHK(st.meters[1].hist_n == (uint16_t)(m1_before + 1u));
    CHK(g_evt_count == 0);

    /* Switch slot 0 back to Live Capture (act 30) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/sessions\",\"id\":30}", reply, sizeof reply) > 0);
    CHK(st.meters[0].archive_mode == false && st.meters[0].total_hist_s == 9200u);
    g_evt_count = 0;
    pui_core_tick(&st, 11000u, 50u, "WiFi", true);
    CHK(st.meters[0].hist_n == 65u);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);

    /* 10. Relocatable Home Deck reorder, cache hit & auto restore */
    CHK(pui_core_dispatch(&st, "pui.home_set",
        "{\"deck\":[[\"meter\",\"m_1\"],[\"meter\",\"m_0\"]]}", reply, sizeof reply) > 0);
    CHK(strcmp(g_saved_deck, "[[\"meter\",\"m_1\"],[\"meter\",\"m_0\"]]") == 0);
    CHK(pui_core_dispatch(&st, "pui.widgets", "{}", reply, sizeof reply) > 0);
    uint32_t m1_h = extract_widget_hash(reply, "meter", "m_1");
    snprintf(pbuf, sizeof pbuf, "{\"have\":[[\"meter\",\"m_1\",%lu]]}", (unsigned long)m1_h);
    CHK(pui_core_dispatch(&st, "pui.home", pbuf, reply, sizeof reply) > 0);
    CHK(is_valid_json(reply) && strstr(reply, "\"wid\":\"m_1\"") != NULL && strstr(reply, "\"hit\":true") != NULL);
    CHK(pui_core_dispatch(&st, "pui.home_set", "{\"deck\":[]}", reply, sizeof reply) > 0);
    CHK(strcmp(g_saved_deck, "[]") == 0 && !st.deck_custom);

    /* 11. Clean pui_core_unmount_meter_slot for both slots -> returns to 0-device fallback */
    g_evt_count = 0;
    pui_core_unmount_meter_slot(&st, 1u);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.tree") == 0);
    CHK(!st.meters[1].mounted && st.meters[0].mounted);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_1\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"wid\":\"m_0\"") != NULL && strstr(reply, "\"wid\":\"m_1\"") == NULL);

    pui_core_unmount_meter_slot(&st, 0u);
    CHK(!st.meters[0].mounted);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"deck\":[[\"sys\",\"status\"]]") != NULL);
    CHK(strstr(reply, "meter") == NULL);
}

/* ---- 4. Multi-Anker (C1000 + Prime 160W) & 6-Hour History Tests ---- */

static pui_core_t  *g_ak_core;
static anker_pui_t *g_ak_pui;
static char         g_ak_last_field[32];
static int32_t      g_ak_last_val;
static uint8_t      g_ak_last_slot;
static int          g_ak_set_calls;
static int          g_ak_hist_req_calls;
static uint8_t      g_ak_hist_req_slot;

static int test_ak_bus(const char *op, const char *params, char *reply, size_t cap, void *ctx) {
    (void)ctx;
    return pui_core_dispatch(g_ak_core, op, params, reply, cap);
}

static int test_ak_set(const char *field, int32_t val, char *err, size_t cap, void *ctx) {
    (void)err; (void)cap; (void)ctx;
    snprintf(g_ak_last_field, sizeof g_ak_last_field, "%s", field);
    g_ak_last_val = val;
    g_ak_last_slot = 0u;
    g_ak_set_calls++;
    return 0;
}

static int test_ak_set_dev(uint8_t slot, const char *field, int32_t val,
                           char *err, size_t cap, void *ctx) {
    (void)err; (void)cap; (void)ctx;
    g_ak_last_slot = slot;
    snprintf(g_ak_last_field, sizeof g_ak_last_field, "%s", field);
    g_ak_last_val = val;
    g_ak_set_calls++;
    return 0;
}

static int test_ak_hist_req(uint8_t slot, void *ctx) {
    (void)ctx;
    g_ak_hist_req_slot = slot;
    g_ak_hist_req_calls++;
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

/* Build 73 synthetic 12-byte Prime 160W history records (including 0xFFFF disconnected ports) */
static void build_p160_73_recs(uint8_t recs[73u * 12u]) {
    for (uint16_t i = 0; i < 73u; i++) {
        uint8_t *r = recs + (size_t)i * 12u;
        uint16_t c1_mv = 20000u;
        uint16_t c1_ma = (uint16_t)(2000u + (i % 12u) * 200u);        /* 40..84W */
        uint16_t c2_mv = (i >= 18u) ? 9000u : 0xFFFFu;                /* disconnected for i < 18 */
        uint16_t c2_ma = (i >= 18u) ? (uint16_t)(1800u + (i % 7u) * 200u) : 0xFFFFu;
        uint16_t c3_mv = (i >= 40u && i < 64u) ? 5000u : 0xFFFFu;     /* connected only for 40..63 */
        uint16_t c3_ma = (i >= 40u && i < 64u) ? 2000u : 0xFFFFu;     /* 10W */
        wr_u16_le_t(r + 0,  c1_mv);
        wr_u16_le_t(r + 2,  c1_ma);
        wr_u16_le_t(r + 4,  c2_mv);
        wr_u16_le_t(r + 6,  c2_ma);
        wr_u16_le_t(r + 8,  c3_mv);
        wr_u16_le_t(r + 10, c3_ma);
    }
}

static void configure_p160_slot1(anker_pui_t *ap) {
    anker_pui_slot_configure(ap, 1u, ANKER_PUI_KIND_P160, "AA:BB:CC:DD:EE:60", "Prime 160W");
    anker_p160_state_t *ps = &ap->devs[1].p160;
    ps->connected = true;
    ps->streaming = true;
    snprintf(ps->state_label, sizeof ps->state_label, "LIVE");
    snprintf(ps->serial, sizeof ps->serial, "A2687-TEST-001");
    ps->c1_mv = 20000u; ps->c1_ma = 3250u; ps->c1_mw = 65000u; ps->c1_on = true;
    ps->c2_mv = 9000u;  ps->c2_ma = 2490u; ps->c2_mw = 22400u; ps->c2_on = true;
    ps->c3_mv = 0u;     ps->c3_ma = 0u;    ps->c3_mw = 0u;     ps->c3_on = true;
    ps->total_mw = ps->c1_mw + ps->c2_mw + ps->c3_mw;
    ps->total_w_tenths = (uint16_t)((ps->total_mw + 50u) / 100u); /* 87.4W */
    ps->temp_c = 36;
    ps->mode = 0u; /* AI */
    ps->backlight_pct = 80u;
    ps->screen_off = 2u; /* 5m */
    ps->gyroscope = true;
    ps->screensaver_enabled = false;
    ps->error_code = 0u;
}

static void test_multi_anker_and_p160_6h(void) {
    static pui_core_t st;
    static anker_pui_t ap;
    char reply[2048], pbuf[160];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);
    g_ak_core = &st;
    g_ak_pui = &ap;
    g_ak_set_calls = 0;
    g_ak_hist_req_calls = 0;

    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_set_dev_callbacks(&ap, test_ak_set_dev, test_ak_hist_req, NULL);

    /* 1. Mount C1000 on slot 0 (anker/c1000_0) AND Prime 160W on slot 1 (anker/p160_1) */
    anker_pui_seed_demo(&ap);
    CHK(anker_pui_slot_mount(&ap, 0u) == 0);

    configure_p160_slot1(&ap);
    CHK(anker_pui_slot_mount(&ap, 1u) == 0);

    /* 2. Feed 73 synthetic 12-byte Prime 160W history records in two chunks (incl. 0xFFFF) */
    uint8_t recs[73u * 12u];
    build_p160_73_recs(recs);
    anker_pui_feed_p160_hist(&ap, 1u, recs, 40u, true, false);
    CHK(ap.devs[1].p160_hist_n == 40u && ap.devs[1].p160.hist_loading == true);
    anker_pui_feed_p160_hist(&ap, 1u, recs + 40u * 12u, 33u, false, true);
    CHK(ap.devs[1].p160_hist_n == 73u && ap.devs[1].p160.hist_count == 73u);
    CHK(ap.devs[1].p160.hist_loading == false);
    /* Verify 0xFFFF disconnected ports decoded strictly to 0, connected ports > 0 */
    CHK(ap.devs[1].p160_hist[1][0] > 0u);  /* C1 = 40W */
    CHK(ap.devs[1].p160_hist[2][0] == 0u); /* C2 = 0xFFFF at i=0 */
    CHK(ap.devs[1].p160_hist[3][0] == 0u); /* C3 = 0xFFFF at i=0 */
    CHK(ap.devs[1].p160_hist[2][18] > 0u); /* C2 connected at i=18 */
    CHK(ap.devs[1].p160_hist[3][40] > 0u); /* C3 connected at i=40 (10W) */
    CHK(ap.devs[1].p160_hist[3][64] == 0u);/* C3 = 0xFFFF at i=64 */

    /* 3. Verify Home Deck shows BOTH C1000 hero bar & Prime 160W big-wattage hero + C1/C2/C3 subline */
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"mod\":\"anker\",\"wid\":\"c1000_0\"") != NULL);
    CHK(strstr(reply, "\"82%\"") != NULL);
    CHK(strstr(reply, "\"mod\":\"anker\",\"wid\":\"p160_1\"") != NULL);
    CHK(strstr(reply, "\"hero\":1") != NULL);
    CHK(strstr(reply, "\"87.4W\"") != NULL);
    CHK(strstr(reply, "\"C1:65W C2:22W C3:0W\"") != NULL);

    /* Root "/" shows both mounted Anker devices */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"open\":\"/anker/c1000_0\"") != NULL);
    CHK(strstr(reply, "\"open\":\"/anker/p160_1\"") != NULL);

    /* 4. Every C1000 & Prime 160W screen opens cleanly & strictly < 920 B */
    static const char *const k_anker_paths[] = {
        "/anker/c1000_0",
        "/anker/c1000_0/menu",
        "/anker/c1000_0/usb",
        "/anker/c1000_0/inverter",
        "/anker/c1000_0/charging",
        "/anker/c1000_0/display",
        "/anker/c1000_0/system",
        "/anker/c1000_0/graph",
        "/anker/c1000_0/graph/opts",
        "/anker/p160_1",
        "/anker/p160_1/menu",
        "/anker/p160_1/graph",
        "/anker/p160_1/graph/opts",
    };
    for (size_t i = 0; i < sizeof(k_anker_paths) / sizeof(k_anker_paths[0]); i++) {
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"%s\",\"have\":0}", k_anker_paths[i]);
        int n = pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply);
        if (n <= 0 || n >= 920 || !is_valid_json(reply)) {
            fprintf(stderr, "FAIL: %s len=%d valid=%d\n", k_anker_paths[i], n, is_valid_json(reply));
        }
        CHK(n > 0 && n < 920 && is_valid_json(reply));
    }

    /* 5. Prime 160W /graph: dt:300000, strict channel-mask filtering (default Total+C1 = 0x03) */
    CHK(ap.devs[1].p160_gmask == 0x03u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1/graph\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "\"dt\":300000") != NULL);
    CHK(strstr(reply, "\"gtot\":73") != NULL);
    CHK(strstr(reply, "\"opt\":\"/anker/p160_1/graph/opts\"") != NULL);
    CHK(strstr(reply, "[2,0,") != NULL && strstr(reply, "[2,1,") != NULL);
    CHK(strstr(reply, "[2,2,") == NULL && strstr(reply, "[2,3,") == NULL);

    /* Toggle C2 ON (act 522) -> inline patch, re-open serves Total+C1+C2 (C3 still OFF) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/opts\",\"id\":522}", reply, sizeof reply) > 0);
    CHK(ap.devs[1].p160_gmask == 0x07u);
    CHK(is_valid_json(reply) && strstr(reply, "\"patch\":{\"p\":\"/anker/p160_1/graph/opts\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1/graph\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "[2,2,") != NULL && strstr(reply, "[2,3,") == NULL);

    /* Toggle C3 ON (act 523) -> all 4 channels ON (0x0F), cold-open still < 920 B */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/opts\",\"id\":523}", reply, sizeof reply) > 0);
    CHK(ap.devs[1].p160_gmask == 0x0Fu);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1/graph\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strlen(reply) < 920u && is_valid_json(reply));
    CHK(strstr(reply, "[2,0,") != NULL && strstr(reply, "[2,1,") != NULL);
    CHK(strstr(reply, "[2,2,") != NULL && strstr(reply, "[2,3,") != NULL);

    /* Prime 160W act 91 v1 (pan + stride 2x + hold lookahead) & v2 (stride 4x) both < 920 B */
    {
        int32_t v1 = (10 & 0x3FFF) | (1 << 14) | (1 << 16) | (1 << 18); /* end=10, str=2, dir=1, hold=1 -> +24 = 34 */
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"/anker/p160_1/graph\",\"id\":91,\"val\":%ld}", (long)v1);
        CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
        CHK(strlen(reply) < 920u && is_valid_json(reply));
        CHK(strstr(reply, "\"gstr\":2") != NULL && strstr(reply, "\"gage\":34") != NULL);
        CHK(strstr(reply, "[2,3,") != NULL);
    }
    {
        uint32_t v2 = (12u & 0x1FFFFu) | (2u << 17) | (1u << 23); /* v2 stride=4, end=12 */
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"/anker/p160_1/graph\",\"id\":91,\"val\":%lu}", (unsigned long)v2);
        CHK(pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply) > 0);
        CHK(strlen(reply) < 920u && is_valid_json(reply));
        CHK(strstr(reply, "\"gstr\":4") != NULL && strstr(reply, "\"gage\":12") != NULL);
    }

    /* Prime 160W graph refresh (act 525) triggers req_p160_hist(slot=1) & reset (act 524) emits patch */
    g_ak_hist_req_calls = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/opts\",\"id\":525}", reply, sizeof reply) > 0);
    CHK(g_ak_hist_req_calls == 1 && g_ak_hist_req_slot == 1u && ap.devs[1].p160.hist_loading == true);
    ap.devs[1].p160.hist_loading = false;
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/opts\",\"id\":524}", reply, sizeof reply) > 0);
    CHK(g_evt_count >= 1 && strcmp(g_last_topic, "pui.patch") == 0);
    CHK(strstr(g_last_evt, "\"p\":\"/anker/p160_1/graph\"") != NULL);

    /* 6. Prime 160W setters fire set_dev_fn with exact slot=1 & field names */
    g_ak_set_calls = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":501}", reply, sizeof reply) > 0);
    CHK(g_ak_set_calls == 1 && g_ak_last_slot == 1u && strcmp(g_ak_last_field, "c1_on") == 0 && g_ak_last_val == 0);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":502}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "c2_on") == 0 && g_ak_last_val == 0);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":503}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "c3_on") == 0 && g_ak_last_val == 0);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":504}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "charging_protocol") == 0 && g_ak_last_val == 1);

    /* Brightness modal (act 505) -> commit 65% */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":505}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"adjust\"") != NULL && strstr(reply, "\"step\":5") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":505,\"val\":65}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "backlight_pct") == 0 && g_ak_last_val == 65);

    /* Screen Off presets modal (act 506) -> commit 1800s (enum 3 = 30m) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":506}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"mode\":\"presets\"") != NULL && strstr(reply, "\"fmt\":\"dur_s\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":506,\"val\":1800}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "screen_off") == 0 && g_ak_last_val == 3);

    /* Gyroscope (act 507) & Screensaver (act 508) */
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":507}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "gyroscope") == 0 && g_ak_last_val == 0);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/menu\",\"id\":508}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 1u && strcmp(g_ak_last_field, "screensaver_enabled") == 0 && g_ak_last_val == 1);

    /* 7. C1000 slot-0 setters & modals fire set_dev_fn with slot=0 */
    g_ak_set_calls = 0;
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/inverter\",\"id\":101}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"confirm\"") != NULL && strstr(reply, "Turn AC OFF?") != NULL);
    CHK(g_ak_set_calls == 0);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/inverter\",\"id\":101,\"ok\":true}", reply, sizeof reply) > 0);
    CHK(g_ak_set_calls == 1 && g_ak_last_slot == 0u &&
        strcmp(g_ak_last_field, "ac_output_enabled") == 0 && g_ak_last_val == 0);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/charging\",\"id\":201}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"kind\":\"adjust\"") != NULL && strstr(reply, "\"step\":50") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/charging\",\"id\":201,\"val\":750}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 0u && strcmp(g_ak_last_field, "ac_charge_power_w") == 0 && g_ak_last_val == 750);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/inverter\",\"id\":103}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"mode\":\"timer\"") != NULL && strstr(reply, "\"fmt\":\"dur_s\"") != NULL);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/inverter\",\"id\":103,\"val\":5400}", reply, sizeof reply) > 0);
    CHK(g_ak_last_slot == 0u && strcmp(g_ak_last_field, "ac_countdown_s") == 0 && g_ak_last_val == 5400);

    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/c1000_0/display\",\"id\":306}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"mode\":\"presets\"") != NULL && strstr(reply, "\"fmt\":\"dur_min\"") != NULL);

    /* Live values-only push emits pui.patch ONLY when target screen is active */
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/c1000_0\"}", reply, sizeof reply) > 0);
    g_evt_count = 0;
    ap.devs[0].c1000.battery_pct = 84u;
    CHK(anker_pui_slot_push_values(&ap, 0u) == 0);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0 && strstr(g_last_evt, "\"84%\"") != NULL);

    /* 8. Clean anker_pui_slot_unmount: remove Prime 160W while keeping C1000, then remove C1000 */
    anker_pui_slot_unmount(&ap, 1u);
    CHK(!ap.devs[1].mounted && ap.devs[0].mounted && ap.any_mounted);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1/graph\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"wid\":\"c1000_0\"") != NULL && strstr(reply, "\"wid\":\"p160_1\"") == NULL);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "/anker/c1000_0") != NULL && strstr(reply, "/anker/p160_1") == NULL);

    anker_pui_slot_unmount(&ap, 0u);
    CHK(!ap.devs[0].mounted && !ap.any_mounted);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/c1000_0\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(is_valid_json(reply));
    CHK(strstr(reply, "\"deck\":[[\"sys\",\"status\"]]") != NULL);
    CHK(strstr(reply, "anker") == NULL);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/\",\"have\":0}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "anker") == NULL && strstr(reply, "\"title\":\"System\"") != NULL);
}

/* ---- 5. 4-Device Simultaneous Wire Budget (C1000 + Prime 160W + KM003C + KM001) ---- */

static size_t g_4dev_home_cold;
static size_t g_4dev_home_warm;
static size_t g_4dev_max_screen;
static size_t g_4dev_max_act91;

static void test_four_device_wire_budget(void) {
    static pui_core_t st;
    static anker_pui_t ap;
    char reply[2048], pbuf[320];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);
    g_ak_core = &st;
    g_ak_pui = &ap;

    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_set_dev_callbacks(&ap, test_ak_set_dev, test_ak_hist_req, NULL);

    /* Mount all 4 devices simultaneously: C1000 + Prime 160W + KM003C + KM001 */
    anker_pui_seed_demo(&ap);
    CHK(anker_pui_slot_mount(&ap, 0u) == 0);

    configure_p160_slot1(&ap);
    CHK(anker_pui_slot_mount(&ap, 1u) == 0);
    uint8_t recs[73u * 12u];
    build_p160_73_recs(recs);
    anker_pui_feed_p160_hist(&ap, 1u, recs, 73u, true, true);

    feed_synth_meter(&st, 0u, 192u, 20000u, 1500u);
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "003C-LIVE-0", 192u, 10u, true, 12500u, 620u);

    feed_synth_meter(&st, 1u, 192u, 5100u, 2100u);
    pui_core_set_meter_meta_slot(&st, 1u, "KM001", "KM001-LIVE-1", 192u, 5u, true, 3200u, 640u);

    /* 1. Cold pui.home with ALL 4 devices (< 920 B, valid JSON, all 4 in deck & items) */
    int hc = pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply);
    CHK(hc > 0 && hc < 920 && is_valid_json(reply));
    g_4dev_home_cold = (size_t)hc;
    CHK(strstr(reply, "[\"anker\",\"c1000_0\"]") != NULL);
    CHK(strstr(reply, "[\"anker\",\"p160_1\"]") != NULL);
    CHK(strstr(reply, "[\"meter\",\"m_0\"]") != NULL);
    CHK(strstr(reply, "[\"meter\",\"m_1\"]") != NULL);
    CHK(strstr(reply, "\"wid\":\"c1000_0\"") != NULL);
    CHK(strstr(reply, "\"wid\":\"p160_1\"") != NULL);
    CHK(strstr(reply, "\"wid\":\"m_0\"") != NULL);
    CHK(strstr(reply, "\"wid\":\"m_1\"") != NULL);

    /* 2. Warm cache-hit pui.home (< 920 B, valid JSON, all 4 hit:true) */
    int wn = pui_core_dispatch(&st, "pui.widgets", "{}", reply, sizeof reply);
    CHK(wn > 0 && wn < 920 && is_valid_json(reply));
    uint32_t h_c1 = extract_widget_hash(reply, "anker", "c1000_0");
    uint32_t h_p1 = extract_widget_hash(reply, "anker", "p160_1");
    uint32_t h_m0 = extract_widget_hash(reply, "meter", "m_0");
    uint32_t h_m1 = extract_widget_hash(reply, "meter", "m_1");

    snprintf(pbuf, sizeof pbuf,
             "{\"have\":[[\"anker\",\"c1000_0\",%lu],[\"anker\",\"p160_1\",%lu],"
             "[\"meter\",\"m_0\",%lu],[\"meter\",\"m_1\",%lu]]}",
             (unsigned long)h_c1, (unsigned long)h_p1,
             (unsigned long)h_m0, (unsigned long)h_m1);
    int hw = pui_core_dispatch(&st, "pui.home", pbuf, reply, sizeof reply);
    CHK(hw > 0 && hw < 920 && is_valid_json(reply));
    g_4dev_home_warm = (size_t)hw;
    /* Count 4 cache hits in reply */
    {
        int hits = 0;
        const char *q = reply;
        while ((q = strstr(q, "\"hit\":true")) != NULL) { hits++; q += 10; }
        CHK(hits == 4);
    }

    /* 3. Enable ALL channels on all 4 graphs (worst-case cold open) & check EVERY mounted screen < 920 B */
    ap.devs[0].graph_mask = 0x07u;
    ap.devs[1].p160_gmask = 0x0Fu;
    CHK(anker_pui_slot_push_values(&ap, 0u) == 0);
    CHK(anker_pui_slot_push_values(&ap, 1u) == 0);
    st.meters[0].gmask = 0x1Fu;
    st.meters[1].gmask = 0x1Fu;
    pui_core_refresh_graph_slot(&st, 0u, false);
    pui_core_refresh_graph_slot(&st, 1u, false);

    static const char *const k_all_screens[] = {
        "/",
        "/sys",
        "/anker/c1000_0",
        "/anker/c1000_0/menu",
        "/anker/c1000_0/usb",
        "/anker/c1000_0/inverter",
        "/anker/c1000_0/charging",
        "/anker/c1000_0/display",
        "/anker/c1000_0/system",
        "/anker/c1000_0/graph",
        "/anker/c1000_0/graph/opts",
        "/anker/p160_1",
        "/anker/p160_1/menu",
        "/anker/p160_1/graph",
        "/anker/p160_1/graph/opts",
        "/meter/m_0",
        "/meter/m_0/opts",
        "/meter/m_0/info",
        "/meter/m_0/sessions",
        "/meter/m_1",
        "/meter/m_1/opts",
        "/meter/m_1/info",
        "/meter/m_1/sessions",
    };
    g_4dev_max_screen = 0u;
    for (size_t i = 0; i < sizeof(k_all_screens) / sizeof(k_all_screens[0]); i++) {
        snprintf(pbuf, sizeof pbuf, "{\"path\":\"%s\",\"have\":0}", k_all_screens[i]);
        int n = pui_core_dispatch(&st, "pui.open", pbuf, reply, sizeof reply);
        if (n <= 0 || n >= 920 || !is_valid_json(reply)) {
            fprintf(stderr, "FAIL 4-dev screen %s: len=%d valid=%d\n",
                    k_all_screens[i], n, is_valid_json(reply));
        }
        CHK(n > 0 && n < 920 && is_valid_json(reply));
        if ((size_t)n > g_4dev_max_screen) g_4dev_max_screen = (size_t)n;
    }

    /* 4. Every act 91 reply across all 4 graphs (with all channels ON) strictly < 920 B & valid JSON */
    static const char *const k_graphs[] = {
        "/anker/c1000_0/graph",
        "/anker/p160_1/graph",
        "/meter/m_0",
        "/meter/m_1",
    };
    static const uint32_t k_act91_vals[] = {
        0u,                                     /* v1: live end=0, stride=1 */
        (16u & 0x3FFFu) | (1u << 14),           /* v1: end=16, stride=2 */
        (1u << 23) | (24u & 0x1FFFFu) | (1u << 17), /* v2: end=24, stride=2 */
        (1u << 23) | (12u & 0x1FFFFu) | (2u << 17), /* v2: end=12, stride=4 */
    };
    g_4dev_max_act91 = 0u;
    for (size_t g = 0; g < sizeof(k_graphs) / sizeof(k_graphs[0]); g++) {
        for (size_t v = 0; v < sizeof(k_act91_vals) / sizeof(k_act91_vals[0]); v++) {
            snprintf(pbuf, sizeof pbuf, "{\"path\":\"%s\",\"id\":91,\"val\":%lu}",
                     k_graphs[g], (unsigned long)k_act91_vals[v]);
            int n = pui_core_dispatch(&st, "pui.act", pbuf, reply, sizeof reply);
            if (n <= 0 || n >= 920 || !is_valid_json(reply)) {
                fprintf(stderr, "FAIL 4-dev act91 %s val=%lu: len=%d valid=%d\n",
                        k_graphs[g], (unsigned long)k_act91_vals[v], n, is_valid_json(reply));
            }
            CHK(n > 0 && n < 920 && is_valid_json(reply));
            if ((size_t)n > g_4dev_max_act91) g_4dev_max_act91 = (size_t)n;
        }
    }
}

/* ---- 6. Watch Latency & Error Telemetry Ingestion (/sys, id=99) ---- */

typedef struct {
    int              calls;
    pui_watch_diag_t last;
} watch_diag_cap_t;

static void mock_watch_diag(const pui_watch_diag_t *diag, void *ctx) {
    watch_diag_cap_t *cap = (watch_diag_cap_t *)ctx;
    cap->calls++;
    cap->last = *diag;
}

static void test_watch_diag_telemetry(void) {
    static pui_core_t st;
    watch_diag_cap_t dcap;
    memset(&dcap, 0, sizeof dcap);
    g_evt_count = 0;

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_watch_diag_handler(&st, mock_watch_diag, &dcap);

    char reply[1024], frame[1024];

    /* 1. Initial pui.status exposes zeroed "watch" object (valid JSON) */
    int sn = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(sn > 0 && sn < 920 && is_valid_json(reply));
    CHK(strstr(reply, "\"watch\":{\"reports\":0,\"tr\":\"\",\"rtt_avg_ms\":0,\"rtt_max_ms\":0,"
                      "\"rtt_n\":0,\"draw_max_ms\":0,\"heap_free\":0,"
                      "\"err_parse\":0,\"err_tx\":0,\"err_timeout\":0,\"last_err\":\"\"}") != NULL);

    /* 2. Healthy BLE report via pui.act /sys id=99 */
    g_evt_count = 0;
    int an = pui_core_dispatch(&st, "pui.act",
        "{\"path\":\"/sys\",\"id\":99,\"tr\":\"ble\",\"ra\":42,\"rx\":128,\"rn\":16,"
        "\"dm\":14,\"hf\":28672,\"ep\":0,\"et\":0,\"eto\":0}",
        reply, sizeof reply);
    CHK(an > 0 && strcmp(reply, "{\"ok\":true}") == 0 && is_valid_json(reply));
    CHK(g_evt_count == 0); /* zero chatter back to watch */
    CHK(dcap.calls == 1);
    CHK(st.watch_diag.reports == 1u && dcap.last.reports == 1u);
    CHK(strcmp(st.watch_diag.tr, "ble") == 0);
    CHK(st.watch_diag.rtt_avg_ms == 42u && st.watch_diag.rtt_max_ms == 128u);
    CHK(st.watch_diag.rtt_n == 16u && st.watch_diag.draw_max_ms == 14u);
    CHK(st.watch_diag.heap_free == 28672u);
    CHK(st.watch_diag.err_parse == 0u && st.watch_diag.err_tx == 0u && st.watch_diag.err_timeout == 0u);
    CHK(st.watch_diag.last_err[0] == '\0');

    sn = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(sn > 0 && sn < 920 && is_valid_json(reply));
    CHK(strstr(reply, "\"watch\":{\"reports\":1,\"tr\":\"ble\",\"rtt_avg_ms\":42,\"rtt_max_ms\":128,"
                      "\"rtt_n\":16,\"draw_max_ms\":14,\"heap_free\":28672,"
                      "\"err_parse\":0,\"err_tx\":0,\"err_timeout\":0,\"last_err\":\"\"}") != NULL);

    /* 3. Error + high-latency AppMessage report with special chars in err */
    g_evt_count = 0;
    an = pui_core_dispatch(&st, "pui.act",
        "{\"path\":\"/sys\",\"id\":99,\"tr\":\"am\",\"ra\":210,\"rx\":950,\"rn\":9,"
        "\"dm\":31,\"hf\":19456,\"ep\":2,\"et\":1,\"eto\":3,\"err\":\"tx \\\"busy\\\"\\\\to\"}",
        reply, sizeof reply);
    CHK(an > 0 && strcmp(reply, "{\"ok\":true}") == 0);
    CHK(g_evt_count == 0);
    CHK(dcap.calls == 2 && dcap.last.reports == 2u);
    CHK(strcmp(st.watch_diag.tr, "am") == 0);
    CHK(st.watch_diag.rtt_avg_ms == 210u && st.watch_diag.rtt_max_ms == 950u);
    CHK(st.watch_diag.err_parse == 2u && st.watch_diag.err_tx == 1u && st.watch_diag.err_timeout == 3u);
    CHK(strcmp(st.watch_diag.last_err, "tx \"busy\"\\to") == 0);

    sn = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(sn > 0 && sn < 920 && is_valid_json(reply));
    CHK(strstr(reply, "\"reports\":2,\"tr\":\"am\"") != NULL);
    CHK(strstr(reply, "\"err_parse\":2,\"err_tx\":1,\"err_timeout\":3") != NULL);
    CHK(strstr(reply, "\"last_err\":\"tx \\\"busy\\\"\\\\to\"") != NULL);

    /* 4. RPC frame round-trip clears last_err when omitted & keeps pui.status < 920 B */
    int fn = pui_core_handle_rpc_frame(&st,
        "{\"id\":55,\"op\":\"pui.act\",\"params\":{\"path\":\"/sys\",\"id\":99,"
        "\"tr\":\"ble\",\"ra\":30,\"rx\":60,\"rn\":8,\"dm\":9,\"hf\":30000,"
        "\"ep\":0,\"et\":0,\"eto\":0}}",
        frame, sizeof frame);
    CHK(fn > 0 && is_valid_json(frame));
    CHK(strcmp(frame, "{\"id\":55,\"ok\":true,\"result\":{\"ok\":true}}") == 0);
    CHK(dcap.calls == 3 && st.watch_diag.reports == 3u);
    CHK(st.watch_diag.last_err[0] == '\0' && strcmp(st.watch_diag.tr, "ble") == 0);

    fn = pui_core_handle_rpc_frame(&st, "{\"id\":56,\"op\":\"pui.status\",\"params\":{}}",
                                   frame, sizeof frame);
    CHK(fn > 0 && fn < 920 && is_valid_json(frame));
    CHK(strstr(frame, "\"watch\":{\"reports\":3,\"tr\":\"ble\"") != NULL);
}

/* ---- 8. BLE Channel TX Backpressure Retry & Watchdog Recovery ---- */
typedef struct {
    int  next_rc;
    int  sent_chunks;
    uint8_t last_chunk[256];
    size_t  last_len;
} mock_tx_t;

static int mock_tx_chunk_cb(const uint8_t *chunk, size_t len, void *ctx) {
    mock_tx_t *m = (mock_tx_t *)ctx;
    if (m->next_rc < 0) return m->next_rc;
    m->sent_chunks++;
    size_t cp = len < sizeof(m->last_chunk) ? len : sizeof(m->last_chunk);
    memcpy(m->last_chunk, chunk, cp);
    m->last_len = len;
    return m->next_rc;
}

static void test_chan_tx_retry_and_watchdog(void) {
    pui_chan_t ch;
    mock_tx_t mx;
    memset(&mx, 0, sizeof mx);
    pui_chan_init(&ch, NULL, mock_tx_chunk_cb, &mx);
    pui_chan_set_mtu(&ch, 247u);

    /* 1. Returning negative (e.g. PEX_EAGAIN / unsubscribed PEX_ESTATE) must NOT wedge tx_in_flight */
    mx.next_rc = -5;
    const char *m1 = "{\"id\":1,\"ok\":true}";
    CHK(pui_chan_send(&ch, (const uint8_t *)m1, strlen(m1)));
    CHK(!ch.tx_in_flight && ch.tx_count == 1u && mx.sent_chunks == 0);

    /* 2. Retry succeeds once link is ready */
    mx.next_rc = 1;
    pui_chan_kick(&ch);
    CHK(ch.tx_in_flight && mx.sent_chunks == 1 && ch.tx_off == strlen(m1) + 2u);
    pui_chan_on_tx_done(&ch, 0);
    CHK(!ch.tx_in_flight && ch.tx_count == 0u && ch.tx_msgs == 1u);

    /* 3. Watchdog recovery (on_tx_done(-1)) clears wedged tx_in_flight and delivers next queued msg */
    const char *m2 = "{\"id\":2,\"ok\":true}";
    const char *m3 = "{\"id\":3,\"ok\":true}";
    CHK(pui_chan_send(&ch, (const uint8_t *)m2, strlen(m2)));
    CHK(pui_chan_send(&ch, (const uint8_t *)m3, strlen(m3)));
    CHK(ch.tx_in_flight && ch.tx_count == 2u);
    pui_chan_on_tx_done(&ch, -1); /* simulated 5s watchdog drop of m2 -> immediately kicks m3 */
    CHK(ch.tx_drops == 1u && ch.tx_in_flight && ch.tx_count == 1u);
    pui_chan_on_tx_done(&ch, 0);
    CHK(!ch.tx_in_flight && ch.tx_count == 0u && ch.tx_msgs == 2u);
    CHK(mx.last_len == strlen(m3) + 2u && memcmp(mx.last_chunk + 2, m3, strlen(m3)) == 0);
}

/* ---- 9. Anker Re-Mount After pebble_ui Restart & pui.status Buffer Size ---- */
static void test_anker_remount_after_pui_restart(void) {
    static pui_core_t st;
    static anker_pui_t ap;
    char reply[1024];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);
    g_ak_core = &st;
    g_ak_pui = &ap;

    /* pui.status reply is > 128 B (guard against small caller buffers in sibling PEX drivers) */
    int st_n = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(st_n > 128 && st_n < (int)sizeof(reply) && is_valid_json(reply));
    /* Caller with a 128-byte buffer fails (negative rc) */
    char tiny[128];
    CHK(pui_core_dispatch(&st, "pui.status", "{}", tiny, sizeof tiny) < 0);

    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_set_dev_callbacks(&ap, test_ak_set_dev, test_ak_hist_req, NULL);
    anker_pui_seed_demo(&ap);
    CHK(anker_pui_slot_mount(&ap, 0u) == 0);
    CHK(anker_pui_slot_push_values(&ap, 0u) == 0);

    /* Simulate pebble_ui stop/start (clears all mounts/screens/widgets) */
    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);

    /* Push now fails because pebble_ui no longer has /anker/c1000_0 registered */
    CHK(anker_pui_slot_push_values(&ap, 0u) < 0);

    /* Clearing mounted flag (as anker_pui_tick does) and re-mounting restores C1000 cleanly */
    ap.devs[0].mounted = false;
    ap.any_mounted = false;
    CHK(anker_pui_slot_mount(&ap, 0u) == 0);
    CHK(anker_pui_slot_push_values(&ap, 0u) == 0);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    CHK(strstr(reply, "\"wid\":\"c1000_0\"") != NULL && strstr(reply, "\"title\":\"SOLIX C1000\"") != NULL);
}

/* ---- 10. Graph Y-Axis Scaling, Separate Y-Axes, Line Color/Style & Live Preview Modal ---- */
static void test_graph_yscale_and_line_style(void) {
    static pui_core_t st;
    static anker_pui_t ap;
    char reply[1024];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);
    pui_core_set_act_handler(&st, test_ak_act, NULL);
    g_ak_core = &st;
    g_ak_pui = &ap;

    /* Mount USB Meter slot 0 with live samples */
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "SN001", 60u, 1u, true, 12500u, 2500u);
    for (int i = 0; i < 20; i++) {
        pui_core_push_meter_hist_slot(&st, 0u, 20000u, 1850u, 1600u, 0u, 37000u);
    }
    pui_core_refresh_graph_slot(&st, 0u, false);

    /* 1. Graph Options has long-select lo:/meter/m_0/y0..y4, Y-Axis Scale, and Separate Y-Axes at bottom (< 950B) */
    int n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/opts\"}", reply, sizeof reply);
    CHK(n > 0 && n < 960 && is_valid_json(reply));
    CHK(strstr(reply, "\"lo\":\"/meter/m_0/y0\"") != NULL);
    CHK(strstr(reply, "\"open\":\"/meter/m_0/y\"") != NULL);
    CHK(strstr(reply, "Separate Y-Axes") != NULL && strstr(reply, "\"act\":26") != NULL);

    /* 2. Shared Y-Axis Settings (/meter/m_0/y) shows Y Max, Y Min, AND channel Line links even when sep_y==false */
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/y\"}", reply, sizeof reply);
    CHK(n > 0 && n < 960 && is_valid_json(reply));
    CHK(strstr(reply, "\"act\":\"max\"") != NULL && strstr(reply, "\"act\":\"min\"") != NULL);
    CHK(strstr(reply, "\"open\":\"/meter/m_0/y0\"") != NULL && strstr(reply, "\"open\":\"/meter/m_0/y1\"") != NULL);

    /* 3. Adjust shared Y Max -> returns graph_adjust modal with ch:-1, bound:"max", sep:0 */
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y\",\"id\":\"max\",\"act\":\"tap\"}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));
    CHK(strstr(reply, "\"kind\":\"graph_adjust\"") != NULL && strstr(reply, "\"ch\":-1") != NULL &&
        strstr(reply, "\"bound\":\"max\"") != NULL && strstr(reply, "\"sep\":0") != NULL);

    /* Commit shared Y Max = 24.0 (240) -> stays shared (sep_y == false) */
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y\",\"id\":\"max\",\"act\":\"set\",\"val\":240}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && !st.meters[0].sep_y && st.meters[0].y_max == 240);

    /* 4. Per-channel Line Color & Line Style in shared mode (sep_y == false) NEVER forces sep_y ON */
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/y1\"}", reply, sizeof reply);
    CHK(n > 0 && n < 960 && is_valid_json(reply));
    CHK(strstr(reply, "\"act\":\"color\"") != NULL && strstr(reply, "\"act\":\"style\"") != NULL);

    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y1\",\"id\":\"color\",\"act\":\"tap\"}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && strstr(reply, "\"bound\":\"color\"") != NULL && strstr(reply, "\"sep\":0") != NULL);
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y1\",\"id\":\"color\",\"act\":\"set\",\"val\":204}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && !st.meters[0].sep_y && st.meters[0].ch_color[1] == 204u);

    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y1\",\"id\":\"style\",\"act\":\"tap\"}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && strstr(reply, "\"bound\":\"style\"") != NULL && strstr(reply, "\"sep\":0") != NULL);
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y1\",\"id\":\"style\",\"act\":\"set\",\"val\":4}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && !st.meters[0].sep_y && st.meters[0].ch_style[1] == 4u);

    /* 5. Saving per-channel Y Max auto-enables Separate Y-Axes and emits gsep:1 + gsy + gss */
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/y0\",\"id\":\"max\",\"act\":\"set\",\"val\":220}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && st.meters[0].sep_y && st.meters[0].ch_ymax[0] == 220);

    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\"}", reply, sizeof reply);
    CHK(n > 0 && n < 960 && is_valid_json(reply));
    CHK(strstr(reply, "\"gsep\":1") != NULL && strstr(reply, "\"gsy\":") != NULL && strstr(reply, "\"gss\":") != NULL);

    /* 6. Live 1 Hz ticks emit /meter/m_0 graph patches even while active_path is /meter/m_0/y1 (live preview!) */
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/y1\"}", reply, sizeof reply);
    CHK(n > 0);
    g_evt_count = 0;
    pui_core_tick(&st, 5000u, 40u, "OK", true);
    CHK(g_evt_count >= 1 && strcmp(g_last_topic, "pui.patch") == 0 && strstr(g_last_evt, "\"p\":\"/meter/m_0\"") != NULL);

    /* 7. Toggle Separate Y-Axes back OFF via act:26 */
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0/opts\",\"id\":26}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && !st.meters[0].sep_y);

    /* 8. Anker Prime 160W & C1000 support the exact same Y-axis scale + color/style spec */
    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_set_dev_callbacks(&ap, test_ak_set_dev, test_ak_hist_req, NULL);
    anker_pui_seed_p160_demo(&ap, 1u);
    CHK(anker_pui_slot_mount(&ap, 1u) == 0);
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/anker/p160_1/graph/opts\"}", reply, sizeof reply);
    CHK(n > 0 && n < 960 && is_valid_json(reply));
    CHK(strstr(reply, "\"lo\":\"/anker/p160_1/graph/y0\"") != NULL && strstr(reply, "Separate Y-Axes") != NULL);
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/y2\",\"id\":\"style\",\"act\":\"set\",\"val\":5}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && !ap.devs[1].sep_y && ap.devs[1].ch_style[2] == 5u);
    n = pui_core_dispatch(&st, "pui.act", "{\"path\":\"/anker/p160_1/graph/y2\",\"id\":\"max\",\"act\":\"set\",\"val\":20}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && ap.devs[1].sep_y && ap.devs[1].ch_ymax[2] == 20);
}

/* ---- 11. Battery Fixes: stream:false, 60 s Focus Lease, pui.close, Hash Dedup & Meter Deadband ---- */
static void test_focus_lease_stream_dedup_and_deadband(void) {
    static pui_core_t st;
    char reply[1024], frame[1024];

    pui_core_init(&st, mock_emit, mock_save_deck, NULL);

    /* 1. One-shot pull (stream:false) on pui.open and pui.home MUST NOT arm push streaming */
    int n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/sys\",\"stream\":false}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && strstr(reply, "\"path\":\"/sys\"") != NULL);
    CHK(!st.stream_armed && st.active_path[0] == '\0');
    g_evt_count = 0;
    pui_core_tick(&st, 2000u, 45u, "WiFi", true);
    CHK(g_evt_count == 0);

    n = pui_core_dispatch(&st, "pui.home", "{\"stream\":false}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && strstr(reply, "\"sys\"") != NULL);
    CHK(!st.stream_armed && !st.home_active);
    g_evt_count = 0;
    pui_core_tick(&st, 3000u, 50u, "WiFi", true);
    CHK(g_evt_count == 0);

    /* 2. Default 60 s focus lease on pui.open("/sys"): emits while valid, stops at +60 s */
    pui_core_set_now_ms(&st, 10000u);
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/sys\"}", reply, sizeof reply);
    CHK(n > 0 && st.stream_armed && st.focus_expire_ms == 70000u);

    g_evt_count = 0;
    pui_core_tick(&st, 11000u, 45u, "WiFi", true);
    CHK(g_evt_count == 1 && strcmp(g_last_topic, "pui.patch") == 0);

    /* Identical tick at same ms & heap_pct suppressed by last_patch_hash! */
    g_evt_count = 0;
    pui_core_tick(&st, 11000u, 45u, "WiFi", true);
    CHK(g_evt_count == 0);

    /* Refresh via sys.ping at t=60000 extends lease to t=120000 */
    pui_core_set_now_ms(&st, 60000u);
    CHK(pui_core_handle_rpc_frame(&st, "{\"id\":9,\"op\":\"sys.ping\",\"params\":{}}",
                                  frame, sizeof frame) > 0);
    CHK(st.focus_expire_ms == 120000u);
    g_evt_count = 0;
    pui_core_tick(&st, 119000u, 46u, "WiFi", true);
    CHK(g_evt_count == 1);

    /* At t=120000 (>= focus_expire_ms) with no BLE peer: lease expires -> 0 frames */
    g_evt_count = 0;
    pui_core_tick(&st, 120000u, 47u, "WiFi", true);
    CHK(g_evt_count == 0 && !st.stream_armed);

    /* 3. Custom ttl_s=10 & BLE peer exemption */
    pui_core_set_now_ms(&st, 200000u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/sys\",\"ttl_s\":10}", reply, sizeof reply) > 0);
    CHK(st.focus_expire_ms == 210000u);
    snprintf(st.ble_peer, sizeof st.ble_peer, "AA:BB:CC:DD:EE:FF");
    g_evt_count = 0;
    pui_core_tick(&st, 250000u, 48u, "WiFi", true); /* past 10 s lease, but BLE peer connected */
    CHK(g_evt_count == 1);

    /* 4. pui.close immediately stops push streaming even when BLE peer is connected */
    CHK(pui_core_dispatch(&st, "pui.close", "{}", reply, sizeof reply) > 0);
    CHK(!st.stream_armed && st.active_path[0] == '\0' && !st.home_active);
    g_evt_count = 0;
    pui_core_tick(&st, 251000u, 49u, "WiFi", true);
    CHK(g_evt_count == 0);
    st.ble_peer[0] = '\0';

    /* 5. Unchanged-patch hash suppression on Home Deck sys/status & sibling pui.screen/pui.widget */
    pui_core_set_now_ms(&st, 300000u);
    CHK(pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply) > 0);
    g_evt_count = 0;
    pui_core_tick(&st, 301000u, 42u, "WiFi", true); /* first tick emits */
    CHK(g_evt_count == 1);
    g_evt_count = 0;
    pui_core_tick(&st, 302000u, 42u, "WiFi", true); /* identical RAM% + wifi -> suppressed! */
    CHK(g_evt_count == 0);
    g_evt_count = 0;
    pui_core_tick(&st, 303000u, 43u, "WiFi", true); /* changed RAM% -> emits! */
    CHK(g_evt_count == 1);

    /* Values-only sibling pui.screen dedup */
    CHK(pui_core_set_screen(&st, "/custom", "{\"kind\":\"canvas\",\"el\":[{\"id\":0,\"type\":\"text\"}]}", "{}") == 0);
    pui_core_set_now_ms(&st, 304000u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/custom\"}", reply, sizeof reply) > 0);
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.screen", "{\"path\":\"/custom\",\"v\":{\"t\":[[0,\"VAL1\"]]}}", reply, sizeof reply) > 0);
    CHK(g_evt_count == 1);
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.screen", "{\"path\":\"/custom\",\"v\":{\"t\":[[0,\"VAL1\"]]}}", reply, sizeof reply) > 0);
    CHK(g_evt_count == 0); /* unchanged values suppressed */
    g_evt_count = 0;
    CHK(pui_core_dispatch(&st, "pui.screen", "{\"path\":\"/custom\",\"v\":{\"t\":[[0,\"VAL2\"]]}}", reply, sizeof reply) > 0);
    CHK(g_evt_count == 1);

    /* 6. Meter deadband (20 mV / 10 mA / 5 s heartbeat) */
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "SN-DB", 100u, 10u, true, 5000u, 250u);
    pui_core_feed_meter_slot(&st, 0u, 20000u, 1500u, 1600u, 0u, 30000u);
    pui_core_set_now_ms(&st, 400000u);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\"}", reply, sizeof reply) > 0);

    /* First tick emits immediately */
    g_evt_count = 0;
    pui_core_tick(&st, 401000u, 40u, "WiFi", true);
    CHK(g_evt_count == 1);

    /* Tiny jitter (+5 mV, +4 mA) within deadband (<20 mV, <10 mA) and < 5 s -> suppressed! */
    pui_core_feed_meter_slot(&st, 0u, 20005u, 1504u, 1600u, 0u, 30087u);
    g_evt_count = 0;
    pui_core_tick(&st, 402000u, 40u, "WiFi", true);
    pui_core_tick(&st, 403000u, 40u, "WiFi", true);
    pui_core_tick(&st, 404000u, 40u, "WiFi", true);
    pui_core_tick(&st, 405000u, 40u, "WiFi", true);
    CHK(g_evt_count == 0);

    /* 5 s heartbeat at t=406000 (406000 - 401000 >= 5000) -> emits! */
    g_evt_count = 0;
    pui_core_tick(&st, 406000u, 40u, "WiFi", true);
    CHK(g_evt_count == 1);

    /* Step >= 20 mV at t=407000 -> emits immediately without waiting 5 s! */
    pui_core_feed_meter_slot(&st, 0u, 20025u, 1504u, 1600u, 0u, 30117u);
    g_evt_count = 0;
    pui_core_tick(&st, 407000u, 40u, "WiFi", true);
    CHK(g_evt_count == 1);

    /* Step >= 10 mA at t=408000 -> emits immediately without waiting 5 s! */
    pui_core_feed_meter_slot(&st, 0u, 20025u, 1514u, 1600u, 0u, 30317u);
    g_evt_count = 0;
    pui_core_tick(&st, 408000u, 40u, "WiFi", true);
    CHK(g_evt_count == 1);
}

/* ---- 12. Compact Non-PSRAM Low-RAM Mode (28 screens, 6 widgets, 0 meters, right-sized strings) ---- */

typedef struct {
    size_t live_bytes;
    size_t peak_bytes;
    size_t live_allocs;
} track_alloc_t;

static void *track_alloc_fn(size_t sz, void *ctx) {
    track_alloc_t *ta = (track_alloc_t *)ctx;
    size_t *raw = (size_t *)malloc(sizeof(size_t) + sz);
    if (!raw) return NULL;
    raw[0] = sz;
    ta->live_bytes += sz;
    ta->live_allocs++;
    if (ta->live_bytes > ta->peak_bytes) ta->peak_bytes = ta->live_bytes;
    return (void *)(raw + 1);
}

static void track_free_fn(void *p, void *ctx) {
    if (!p) return;
    track_alloc_t *ta = (track_alloc_t *)ctx;
    size_t *raw = ((size_t *)p) - 1;
    ta->live_bytes -= raw[0];
    ta->live_allocs--;
    free(raw);
}

static void test_compact_low_ram_mode(void) {
    static pui_core_t st;
    static pui_screen_t screens[PUI_COMPACT_SCREENS];
    static pui_widget_t widgets[PUI_COMPACT_WIDGETS];
    track_alloc_t ta = { 0u, 0u, 0u };
    pui_core_bufs_t bufs = {
        .screens     = screens,
        .max_screens = PUI_COMPACT_SCREENS,
        .widgets     = widgets,
        .max_widgets = PUI_COMPACT_WIDGETS,
        .meters      = NULL,
        .max_meters  = PUI_COMPACT_METERS,
        .alloc_fn    = track_alloc_fn,
        .free_fn     = track_free_fn,
        .alloc_ctx   = &ta,
    };

    pui_core_init_ext(&st, &bufs, mock_emit, NULL, NULL);
    CHK(st.max_screens == PUI_COMPACT_SCREENS);
    CHK(st.max_widgets == PUI_COMPACT_WIDGETS);
    CHK(st.max_meters == 0u && st.meters == NULL);

    char reply[1024];
    /* Boot state: /sys screen + sys/status widget work cleanly */
    int n = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));
    CHK(strstr(reply, "\"screens\":1") != NULL);
    CHK(strstr(reply, "\"widgets\":1") != NULL);
    CHK(strstr(reply, "\"mounts\":1") != NULL);

    /* Home deck & /sys open work */
    n = pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/sys\"}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));

    /* All meter APIs and RPCs are safe no-ops / ENOENT when meters == NULL */
    pui_core_set_meter_meta_slot(&st, 0u, "KM003C", "SN-0", 100u, 10u, true, 100u, 10u);
    pui_core_feed_meter_slot(&st, 0u, 5000u, 1000u, 0u, 0u, 5000u);
    pui_core_push_meter_hist_slot(&st, 0u, 5000u, 1000u, 0u, 0u, 5000u);
    pui_core_reset_meter_hist_slot(&st, 0u);
    pui_core_set_archive_mode_slot(&st, 0u, true, "ARCH", 60u);
    pui_core_refresh_graph_slot(&st, 0u, true);
    pui_core_unmount_meter_slot(&st, 0u);
    pui_core_tick(&st, 5000u, 45u, "OK", true);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.open", "{\"path\":\"/meter/m_0/y\"}", reply, sizeof reply) == -11);
    CHK(pui_core_dispatch(&st, "pui.act", "{\"path\":\"/meter/m_0\",\"id\":20}", reply, sizeof reply) == -11);

    /* Mount BOTH Anker SOLIX C1000 (13 screens) AND Prime 160W (9 screens) alongside /sys = 23 screens! */
    g_ak_core = &st;
    static anker_pui_t ap;
    g_ak_pui = &ap;
    anker_pui_init(&ap, test_ak_bus, test_ak_set, NULL);
    anker_pui_seed_demo(&ap);
    CHK(anker_pui_slot_mount(&ap, 0u) == 0);
    configure_p160_slot1(&ap);
    CHK(anker_pui_slot_mount(&ap, 1u) == 0);

    n = pui_core_dispatch(&st, "pui.status", "{}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));
    CHK(strstr(reply, "\"screens\":23") != NULL);
    CHK(strstr(reply, "\"widgets\":3") != NULL);
    CHK(strstr(reply, "\"mounts\":3") != NULL);

    /* Verify screens from BOTH devices open cleanly */
    const char *check_paths[] = {
        "/sys",
        "/anker/c1000_0", "/anker/c1000_0/menu", "/anker/c1000_0/inverter",
        "/anker/c1000_0/graph", "/anker/c1000_0/graph/y0",
        "/anker/p160_1", "/anker/p160_1/menu",
        "/anker/p160_1/graph", "/anker/p160_1/graph/y3"
    };
    for (size_t i = 0; i < sizeof(check_paths) / sizeof(check_paths[0]); i++) {
        char req[96];
        snprintf(req, sizeof req, "{\"path\":\"%s\"}", check_paths[i]);
        n = pui_core_dispatch(&st, "pui.open", req, reply, sizeof reply);
        CHK(n > 0 && is_valid_json(reply));
    }

    /* Right-sized dynamic strings + compact headers for 23 screens + 3 widgets stay well under 28 KB! */
    size_t hdr_bytes = sizeof(pui_core_t) + sizeof(screens) + sizeof(widgets);
    CHK(ta.live_bytes > 4000u && ta.live_bytes < 20000u);
    CHK(hdr_bytes + ta.live_bytes < 28000u);

    /* Empty-vals screen allocates 0 bytes for vals (vals == NULL, renders as {}) */
    CHK(pui_core_set_screen(&st, "/empty_v", "{\"kind\":\"menu\",\"rows\":[]}", "{}") == 0);
    n = pui_core_dispatch(&st, "pui.open", "{\"path\":\"/empty_v\"}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply) && strstr(reply, "\"v\":{}") != NULL);

    /* Fill remaining spare slots up to PUI_COMPACT_SCREENS (28), 29th fails gracefully (-2) */
    for (uint8_t i = 24u; i < PUI_COMPACT_SCREENS; i++) {
        char sp[24];
        snprintf(sp, sizeof sp, "/spare_%u", (unsigned)i);
        CHK(pui_core_set_screen(&st, sp, "{\"kind\":\"canvas\",\"el\":[]}", "{}") == 0);
    }
    CHK(pui_core_set_screen(&st, "/overflow", "{\"kind\":\"canvas\",\"el\":[]}", "{}") == -2);
    /* Updating an existing screen still succeeds (0) */
    CHK(pui_core_set_screen(&st, "/anker/p160_1", "{\"kind\":\"canvas\",\"el\":[]}", "{}") == 0);

    /* Widgets fill cleanly up to PUI_COMPACT_WIDGETS (6), 7th fails gracefully (-2) */
    for (uint8_t i = 0; i < PUI_COMPACT_WIDGETS - 3u; i++) {
        char wid[16];
        snprintf(wid, sizeof wid, "w%u", (unsigned)i);
        CHK(pui_core_set_widget(&st, "test", wid, wid, "compact", 1u, "/sys", "{\"el\":[]}", "{}") == 0);
    }
    CHK(pui_core_set_widget(&st, "test", "overflow", "ovf", "compact", 1u, "/sys", "{\"el\":[]}", "{}") == -2);

    /* Verify live home & close work cleanly in compact mode */
    pui_core_set_now_ms(&st, 10000u);
    n = pui_core_dispatch(&st, "pui.home", "{}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));
    n = pui_core_dispatch(&st, "pui.close", "{}", reply, sizeof reply);
    CHK(n > 0 && is_valid_json(reply));

    /* Verify deinit frees 100% of dynamic string buffers (zero leaks) */
    pui_core_deinit(&st);
    CHK(ta.live_bytes == 0u && ta.live_allocs == 0u);
    g_ak_core = NULL;
}

int main(void) {
    test_chan_framing();
    test_attached_only_empty_boot();
    test_pui_meter_parsers();
    test_multi_meter_and_sessions();
    test_multi_anker_and_p160_6h();
    test_four_device_wire_budget();
    test_watch_diag_telemetry();
    test_chan_tx_retry_and_watchdog();
    test_anker_remount_after_pui_restart();
    test_graph_yscale_and_line_style();
    test_focus_lease_stream_dedup_and_deadband();
    test_compact_low_ram_mode();
    printf("pebble_ui_test: %d checks, 0 failed "
           "(empty_home=%zuB, 4dev_cold=%zuB, 4dev_warm=%zuB, max_screen=%zuB, max_act91=%zuB)\n",
           g_checks, g_empty_home_len, g_4dev_home_cold, g_4dev_home_warm,
           g_4dev_max_screen, g_4dev_max_act91);
    return 0;
}
