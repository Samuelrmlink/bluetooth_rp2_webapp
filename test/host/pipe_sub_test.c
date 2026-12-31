/*
 * Host unit tests for Pipe Protocol v2:
 *   - 14-bit core topic mask (including classic & gatt_raw; unknown PEX returns 0)
 *   - Strict default-deny (0x0000) across all pipes
 *   - Global 16-slot PEX service catalog (register, declare, auto-observe, rev, full & compact JSON)
 *   - sys.sub / sys.unsub v2, compact, and legacy v1 parsing & formatting
 *   - Per-module and per-message-type firewalling (O(1) bitwise check)
 *   - Reload-safe mod_hashes[] rebinding across module unload/reload in a new slot
 *   - Per-pipe min_interval_ms throttling (med/high/burst throttled, state/rpc NEVER throttled)
 *   - pipe_ref_t 64-bit pack/unpack & JSON evt/rid extraction
 */
#include <stdio.h>
#include <string.h>

#include "api/pipe_sub.h"
#include "api/topic_mask.h"

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond, msg) do {                                   \
    g_checks++;                                                 \
    if (!(cond)) {                                              \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        g_failed++;                                             \
    }                                                           \
} while (0)

static void test_topic_mask_14bit(void) {
    CHECK(TOPIC_MASK_DEFAULT_WS == 0u, "WS default mask is strict 0x0000");
    CHECK(TOPIC_MASK_DEFAULT_SLOW == 0u, "BLE/Serial default mask is strict 0x0000");
    CHECK(TOPIC_MASK_DEFAULT_PEER == 0u, "peer_fwd default mask is strict 0x0000");
    CHECK((TOPIC_MASK_ALL & TOPIC_BIT_CLASSIC) != 0u, "classic bit in TOPIC_MASK_ALL");
    CHECK((TOPIC_MASK_ALL & TOPIC_BIT_GATT_RAW) != 0u, "gatt_raw bit in TOPIC_MASK_ALL");
    CHECK(topic_mask_bit("classic.state") == TOPIC_BIT_CLASSIC, "classic.* maps to TOPIC_BIT_CLASSIC");
    CHECK(topic_mask_bit("gatt_raw") == TOPIC_BIT_GATT_RAW, "gatt_raw maps to TOPIC_BIT_GATT_RAW");
    CHECK(topic_mask_bit("pex.changed") == TOPIC_BIT_PEX, "pex.changed maps to TOPIC_BIT_PEX (pex_meta)");
    CHECK(topic_mask_bit("ui.added") == TOPIC_BIT_PEX, "ui.added maps to TOPIC_BIT_PEX (pex_meta)");
    CHECK(topic_mask_name("pex_meta", 8) == TOPIC_BIT_PEX, "pex_meta canonical name");
    CHECK(topic_mask_name("pex", 3) == TOPIC_BIT_PEX, "pex legacy alias maps to pex_meta");
    /* Unknown PEX module topics MUST NOT fall back to a core catch-all bit! */
    CHECK(topic_mask_bit("usb_meter.readout") == 0u, "usb_meter.readout has no core bit");
    CHECK(topic_mask_bit("anker_sim.frame") == 0u, "anker_sim.frame has no core bit");
    CHECK(topic_mask_bit("swd.rtt.up") == 0u, "swd.rtt.up has no core bit");
    CHECK(topic_mask_bit("mcumgr.progress") == 0u, "mcumgr.progress has no core bit");
    CHECK(topic_mask_bit("rl78.progress") == 0u, "rl78.progress has no core bit");
    CHECK(topic_mask_bit("esp_flasher.progress") == 0u, "esp_flasher.progress has no core bit");
}

static void test_catalog_and_services_json(void) {
    pipe_catalog_reset();
    uint32_t r0 = pipe_catalog_rev();

    int um = pipe_catalog_register_mod("usb_meter");
    CHECK(um >= 0, "register usb_meter slot");
    CHECK(pipe_catalog_rev() > r0, "rev bumped on register");

    int ev_ro  = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_adc = pipe_catalog_declare_event(um, "usb_meter.adc",     PIPE_RATE_BURST);
    int ev_wrn = pipe_catalog_declare_event(um, "usb_meter.warn",    PIPE_RATE_STATE);
    CHECK(ev_ro == 0 && ev_adc == 1 && ev_wrn == 2, "sequential event ids declared");

    int ak = pipe_catalog_register_mod("anker");
    CHECK(ak >= 0 && ak != um, "register anker in distinct slot");
    int ak_tel  = pipe_catalog_declare_event(ak, "profile.anker.telemetry", PIPE_RATE_MED);
    int ak_gone = pipe_catalog_declare_event(ak, "profile.anker.gone",      PIPE_RATE_STATE);
    CHECK(ak_tel == 0 && ak_gone == 1, "anker event ids declared");

    /* Auto-observe undeclared legacy event on resolve */
    pipe_rate_t obs_rate = PIPE_RATE_STATE;
    int ev_obs = pipe_catalog_resolve_event(um, "usb_meter.roster", &obs_rate);
    CHECK(ev_obs == 3 && obs_rate == PIPE_RATE_MED, "auto-observed undeclared event gets next id & med rate");

    /* Lookup by topic across all live modules */
    int found_slot = -1, found_ev = -1;
    pipe_rate_t found_rate = PIPE_RATE_STATE;
    CHECK(pipe_catalog_find_topic("profile.anker.telemetry", strlen("profile.anker.telemetry"),
                                  &found_slot, &found_ev, &found_rate),
          "find_topic finds profile.anker.telemetry");
    CHECK(found_slot == ak && found_ev == ak_tel && found_rate == PIPE_RATE_MED,
          "find_topic returns exact slot, ev_id, rate");

    /* Full sys.services JSON */
    char full[1024];
    size_t flen = pipe_catalog_format_json(false, full, sizeof full);
    CHECK(flen > 20, "full sys.services non-empty");
    CHECK(strstr(full, "\"usb_meter\"") != NULL && strstr(full, "\"usb_meter.readout\"") != NULL,
          "full sys.services lists usb_meter events");
    CHECK(strstr(full, "\"anker\"") != NULL && strstr(full, "\"profile.anker.telemetry\"") != NULL,
          "full sys.services lists anker events");
    CHECK(strstr(full, "\"gatt_raw\"") != NULL && strstr(full, "\"classic\"") != NULL,
          "full sys.services lists 14 core domains");

    /* Compact sys.services JSON for BLE/LoRa */
    char compact[512];
    size_t clen = pipe_catalog_format_json(true, compact, sizeof compact);
    CHECK(clen > 10 && clen < flen, "compact sys.services is smaller than full");
    CHECK(strstr(compact, "[0,\"usb_meter\"") != NULL, "compact lists module tuple");
}

static void test_default_deny_and_per_message_firewall(void) {
    pipe_catalog_reset();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro  = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_adc = pipe_catalog_declare_event(um, "usb_meter.adc",     PIPE_RATE_BURST);
    int ev_wrn = pipe_catalog_declare_event(um, "usb_meter.warn",    PIPE_RATE_STATE);

    int ak = pipe_catalog_register_mod("anker");
    int ak_tel = pipe_catalog_declare_event(ak, "profile.anker.telemetry", PIPE_RATE_MED);

    pipe_sub_t sub;
    pipe_sub_reset(&sub);
    CHECK(pipe_sub_is_empty(&sub), "fresh pipe_sub_t is empty");
    CHECK(!pipe_sub_allows_core(&sub, TOPIC_BIT_SYS, PIPE_RATE_STATE, 1000), "default-deny blocks sys");
    CHECK(!pipe_sub_allows_core(&sub, TOPIC_BIT_TEL, PIPE_RATE_MED, 1000),   "default-deny blocks tel");
    CHECK(!pipe_sub_allows_core(&sub, TOPIC_BIT_GATT_RAW, PIPE_RATE_HIGH, 1000), "default-deny blocks gatt_raw");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1000),       "default-deny blocks usb_meter.readout");
    CHECK(!pipe_sub_allows_pex(&sub, ak, ak_tel, PIPE_RATE_MED, 1000),       "default-deny blocks anker.telemetry");

    /* Subscribe ONLY to core: ["sys"] and usb_meter: ["usb_meter.readout", "usb_meter.warn"] */
    CHECK(pipe_sub_apply_json(&sub,
        "{\"core\":[\"sys\"],\"pex\":{\"usb_meter\":[\"usb_meter.readout\",\"usb_meter.warn\"]}}", false),
        "apply v2 sys.sub");
    CHECK(pipe_sub_allows_core(&sub, TOPIC_BIT_SYS, PIPE_RATE_STATE, 1000), "sys allowed");
    CHECK(!pipe_sub_allows_core(&sub, TOPIC_BIT_TEL, PIPE_RATE_MED, 1000),  "tel still blocked");
    CHECK(!pipe_sub_allows_core(&sub, TOPIC_BIT_LOG, PIPE_RATE_HIGH, 1000), "log still blocked");
    CHECK(pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1000),       "usb_meter.readout allowed");
    CHECK(pipe_sub_allows_pex(&sub, um, ev_wrn, PIPE_RATE_STATE, 1000),     "usb_meter.warn allowed");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_adc, PIPE_RATE_BURST, 1000),    "usb_meter.adc strictly blocked!");
    CHECK(!pipe_sub_allows_pex(&sub, ak, ak_tel, PIPE_RATE_MED, 1000),      "unsubscribed anker strictly blocked!");
    CHECK(pipe_sub_wants_pex(&sub, um, ev_ro) && !pipe_sub_wants_pex(&sub, um, ev_adc),
          "producer short-circuit wants_pex matches per-message allowlist");

    /* Incremental add mode adds anker wildcard without dropping usb_meter */
    CHECK(pipe_sub_apply_json(&sub,
        "{\"mode\":\"add\",\"pex\":{\"anker\":[\"*\"]}}", false),
        "v2 mode:add adds anker:*");
    CHECK(pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1010),  "usb_meter.readout preserved");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_adc, PIPE_RATE_BURST, 1010), "usb_meter.adc still blocked");
    CHECK(pipe_sub_allows_pex(&sub, ak, ak_tel, PIPE_RATE_MED, 1010),  "anker.telemetry now allowed");

    /* Unsub single message type */
    CHECK(pipe_sub_apply_json(&sub,
        "{\"pex\":{\"usb_meter\":[\"usb_meter.readout\"]}}", true),
        "v2 sys.unsub single event");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1020), "usb_meter.readout unsubscribed");
    CHECK(pipe_sub_allows_pex(&sub, um, ev_wrn, PIPE_RATE_STATE, 1020), "usb_meter.warn still subscribed");

    /* Format reply contains core + pex */
    char fmt[512];
    size_t n = pipe_sub_format_json(&sub, fmt, sizeof fmt);
    CHECK(n > 10 && strstr(fmt, "\"core\":[\"sys\"]") != NULL &&
          strstr(fmt, "\"usb_meter\":[\"usb_meter.warn\"]") != NULL &&
          strstr(fmt, "\"anker\":\"*\"") != NULL,
          "pipe_sub_format_json reports active core and pex allowlists");
}

static void test_reload_safe_rebind(void) {
    pipe_catalog_reset();
    /* Client subscribes BEFORE module loads! */
    pipe_sub_t sub;
    pipe_sub_reset(&sub);
    CHECK(pipe_sub_apply_json(&sub, "{\"pex\":{\"usb_meter\":[\"*\"]}}", false),
          "pre-load subscription stored by FNV-1a hash");

    /* Load anker into slot 0, then usb_meter into slot 1 */
    int ak = pipe_catalog_register_mod("anker");
    int um1 = pipe_catalog_register_mod("usb_meter");
    int ev1 = pipe_catalog_declare_event(um1, "usb_meter.readout", PIPE_RATE_HIGH);
    pipe_sub_rebind(&sub);
    CHECK(pipe_sub_allows_pex(&sub, um1, ev1, PIPE_RATE_HIGH, 2000),
          "rebind activates pre-subscribed module on load");
    CHECK(!pipe_sub_allows_pex(&sub, ak, 0, PIPE_RATE_MED, 2000),
          "other module stays blocked");

    /* Unload both, reload usb_meter into slot 0 (different slot index!) */
    pipe_catalog_unregister_mod(ak);
    pipe_catalog_unregister_mod(um1);
    pipe_sub_rebind(&sub);
    CHECK(!pipe_sub_allows_pex(&sub, um1, ev1, PIPE_RATE_HIGH, 2100),
          "unloaded slot cleared on rebind");

    int um2 = pipe_catalog_register_mod("usb_meter");
    int ev2 = pipe_catalog_declare_event(um2, "usb_meter.readout", PIPE_RATE_HIGH);
    pipe_sub_rebind(&sub);
    CHECK(um2 == 0 && um2 != um1, "reloaded into different slot index");
    CHECK(pipe_sub_allows_pex(&sub, um2, ev2, PIPE_RATE_HIGH, 2200),
          "reload-safe mod_hashes[] rebinds automatically to new slot");
}

static void test_min_interval_throttling_and_state_exemption(void) {
    pipe_catalog_reset();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro  = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_wrn = pipe_catalog_declare_event(um, "usb_meter.warn",    PIPE_RATE_STATE);

    pipe_sub_t sub;
    pipe_sub_reset(&sub);
    /* Compact low-MTU subscription with 500 ms min_interval_ms */
    CHECK(pipe_sub_apply_json(&sub, "{\"cm\":1,\"pm\":[[0,255]],\"ms\":500}", false),
          "compact sys.sub with min_interval_ms=500");
    CHECK(sub.min_interval_ms == 500u, "min_interval_ms parsed");

    CHECK(pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1000),  "first high-rate event passes at t=1000");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1200), "throttled at t=1200 (<500 ms)");
    CHECK(!pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1499), "throttled at t=1499 (<500 ms)");
    /* STATE events MUST NEVER be throttled! */
    CHECK(pipe_sub_allows_pex(&sub, um, ev_wrn, PIPE_RATE_STATE, 1250),
          "PEX state event bypasses min_interval_ms throttle");
    CHECK(pipe_sub_allows_core(&sub, TOPIC_BIT_SYS, PIPE_RATE_STATE, 1260),
          "core state event bypasses min_interval_ms throttle");
    CHECK(pipe_sub_allows_pex(&sub, um, ev_ro, PIPE_RATE_HIGH, 1500),  "next high-rate passes at t=1500 (>=500 ms)");
}

static void test_pipe_ref_and_json_helpers(void) {
    pipe_ref_t a = { .kind = PIPE_KIND_BLE, .slot = 2u, .handle = 0x0045u, .epoch = 0x12345678u };
    uint64_t packed = pipe_ref_pack(a);
    pipe_ref_t b = pipe_ref_unpack(packed);
    CHECK(b.kind == a.kind && b.slot == a.slot && b.handle == a.handle && b.epoch == a.epoch,
          "pipe_ref_t 64-bit pack/unpack lossless");

    const char *ev1 = "{\"evt\":\"usb_meter.log_chunk\",\"rid\":42,\"data\":{\"done\":true}}";
    const char *t = NULL;
    size_t tl = 0;
    long rid = 0;
    CHECK(pipe_json_extract_evt(ev1, strlen(ev1), &t, &tl) &&
          tl == strlen("usb_meter.log_chunk") && memcmp(t, "usb_meter.log_chunk", tl) == 0,
          "pipe_json_extract_evt extracts topic");
    CHECK(pipe_json_extract_rid(ev1, strlen(ev1), &rid) && rid == 42,
          "pipe_json_extract_rid extracts rid=42");

    const char *ev2 = "{\"evt\":\"usb_meter.readout\",\"data\":{\"sps\":10}}";
    CHECK(!pipe_json_extract_rid(ev2, strlen(ev2), &rid),
          "pipe_json_extract_rid returns false when absent");
}

static void test_cross_module_emit_attribution_and_10_mod_capacity(void) {
    pipe_catalog_reset();
    int um_slot = pipe_catalog_register_mod("usb_meter");
    int km_slot = pipe_catalog_register_mod("km003c");
    CHECK(um_slot == 0 && km_slot == 1, "usb_meter=0, km003c=1");
    int ev_readout = pipe_catalog_declare_event(um_slot, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_adc     = pipe_catalog_declare_event(um_slot, "usb_meter.adc", PIPE_RATE_BURST);
    CHECK(ev_readout == 0 && ev_adc == 1, "usb_meter declared readout=0 adc=1");

    /* Simulate km003c invoking usb_meter's vtable callback (pex_self() == km003c)
     * and emitting "usb_meter.adc": MUST attribute to usb_meter (slot 0), NOT km003c! */
    int resolved_slot = -1;
    pipe_rate_t resolved_rate = PIPE_RATE_STATE;
    int resolved_ev = pipe_catalog_resolve_emit(km_slot, "usb_meter.adc",
                                                &resolved_slot, &resolved_rate);
    CHECK(resolved_slot == um_slot, "cross-module emit attributes to owning usb_meter slot");
    CHECK(resolved_ev == ev_adc, "cross-module emit resolves to usb_meter.adc ev_id=1");
    CHECK(resolved_rate == PIPE_RATE_BURST, "cross-module emit preserves declared burst rate");
    CHECK(pipe_catalog_event_topic(km_slot, 0, NULL) == NULL,
          "km003c slot NOT polluted with shadow usb_meter.adc event");

    /* Client subscribed ONLY to usb_meter still passes firewall for the callback emit */
    pipe_sub_t sub;
    pipe_sub_reset(&sub);
    CHECK(pipe_sub_apply_json(&sub, "{\"pex\":{\"usb_meter\":\"*\"}}", false),
          "subscribe usb_meter:*");
    CHECK(pipe_sub_allows_pex(&sub, resolved_slot, resolved_ev, resolved_rate, 100u),
          "usb_meter subscriber receives km003c->usb_meter callback adc batch");

    /* 10 concurrent PEX rules on one pipe: alphabetical tail ("usb_meter", "ws2812")
     * MUST NOT be silently evicted! */
    pipe_sub_reset(&sub);
    const char *many =
        "{\"pex\":{\"anker\":\"*\",\"anker_sim\":\"*\",\"km003c\":\"*\","
        "\"mcumgr_ble\":\"*\",\"pebble_ui\":\"*\",\"pinecil\":\"*\","
        "\"rl78_tool0\":\"*\",\"swd_rp2350\":\"*\",\"usb_meter\":\"*\",\"ws2812\":\"*\"}}";
    CHECK(pipe_sub_apply_json(&sub, many, false), "10 PEX module rules applied");
    CHECK(pipe_sub_allows_pex(&sub, um_slot, ev_readout, PIPE_RATE_HIGH, 200u),
          "usb_meter is NOT evicted when 10 PEX rules are active on one pipe");
}

static void test_burst_window_multi_widget_home_deck(void) {
    pipe_catalog_reset();
    int pui = pipe_catalog_register_mod("pebble_ui");
    int ev_patch = pipe_catalog_declare_event(pui, "pui.patch", PIPE_RATE_HIGH);
    int ev_tree  = pipe_catalog_declare_event(pui, "pui.tree",  PIPE_RATE_STATE);
    CHECK(pui >= 0 && ev_patch == 0 && ev_tree == 1, "pebble_ui events declared");

    pipe_sub_t sub;
    pipe_sub_reset(&sub);

    /* Watch/mobile profile: core: [], pebble_ui specific topics, 1000 ms interval, burst: 4 */
    CHECK(pipe_sub_apply_json(&sub,
        "{\"mode\":\"replace\",\"core\":[],"
        "\"pex\":{\"pebble_ui\":[\"pui.patch\",\"pui.tree\"]},"
        "\"min_interval_ms\":1000,\"burst\":4}", false),
        "apply watch sys.sub with burst=4");
    CHECK(sub.core_mask == 0u, "watch profile blocks all core domains");
    CHECK(sub.min_interval_ms == 1000u && sub.burst_max == 4u, "min_interval_ms=1000 & burst=4");

    /* 4 Home Deck widgets emitted in the exact same millisecond tick MUST ALL pass! */
    for (int w = 0; w < 4; w++) {
        CHECK(pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 5000u),
              "Home Deck widget 1..4 passes in same tick without starvation");
    }
    /* 5th throttled patch in same ms or anywhere inside 1000 ms window is strictly blocked */
    CHECK(!pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 5000u),
          "5th patch in same tick blocked by burst cap");
    CHECK(!pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 5500u),
          "mid-window throttled patch blocked");
    CHECK(!pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 5999u),
          "end-of-window throttled patch blocked");

    /* STATE events bypass burst cap and never consume burst budget */
    CHECK(pipe_sub_allows_pex(&sub, pui, ev_tree, PIPE_RATE_STATE, 5500u),
          "pui.tree state event bypasses saturated burst window");

    /* Next window (t=6000 ms) resets burst allowance cleanly for all 4 widgets */
    for (int w = 0; w < 4; w++) {
        CHECK(pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 6000u),
              "next window delivers all 4 Home Deck widgets cleanly");
    }
    CHECK(!pipe_sub_allows_pex(&sub, pui, ev_patch, PIPE_RATE_HIGH, 6001u),
          "next window enforces burst=4 cap strictly");

    /* Format JSON reports burst */
    char fmt[512];
    size_t flen = pipe_sub_format_json(&sub, fmt, sizeof fmt);
    CHECK(flen > 20 && strstr(fmt, "\"burst\":4") != NULL && strstr(fmt, "\"core\":[]") != NULL,
          "pipe_sub_format_json includes burst:4 and core:[]");

    /* Compact "b" key & clamping to 1..8 */
    pipe_sub_t sub2;
    pipe_sub_reset(&sub2);
    CHECK(pipe_sub_apply_json(&sub2, "{\"pm\":[[0,255]],\"ms\":500,\"b\":99}", false),
          "compact b=99 parses");
    CHECK(sub2.burst_max == 8u, "burst clamped to max 8");
    CHECK(pipe_sub_apply_json(&sub2, "{\"b\":0}", false), "compact b=0 parses");
    CHECK(sub2.burst_max == 1u, "burst clamped to min 1");

    /* pipe_sub_equal distinguishes different burst values */
    pipe_sub_t sub3 = sub;
    sub3.burst_max = 2u;
    CHECK(!pipe_sub_equal(&sub, &sub3), "pipe_sub_equal compares burst_max");
}

int main(void) {
    test_topic_mask_14bit();
    test_catalog_and_services_json();
    test_default_deny_and_per_message_firewall();
    test_reload_safe_rebind();
    test_min_interval_throttling_and_state_exemption();
    test_pipe_ref_and_json_helpers();
    test_cross_module_emit_attribution_and_10_mod_capacity();
    test_burst_window_multi_widget_home_deck();

    printf("pipe_sub_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
