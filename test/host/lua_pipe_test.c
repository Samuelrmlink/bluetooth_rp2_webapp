/*
 * Host unit tests for Lua Pipe Protocol v2 subscriber support (src/lua/lpipe.c):
 *   1. Default-deny: unsubscribed Lua slot receives 0 events & lua_pipe_any_wants_pex == false.
 *   2. Subscribing to PEX event ("usb_meter.readout") enables lua_pipe_any_wants_pex,
 *      delivers matching events in FIFO order, blocks non-matching ("usb_meter.pd"),
 *      and wakes lwait via LPIPE_WAIT_TOKEN(slot).
 *   3. Multiple scripts have independent pipe_sub_t allowlists and queues.
 *   4. min_interval_ms throttling throttles HIGH/BURST while letting STATE through.
 *   5. Reload rebinding (lua_pipe_rebind_all_subs) preserves subscription across PEX unload/reload.
 *   6. Script teardown (lpipe_release_owner) resets subscription to default-deny, bumps epoch,
 *      flushes queue, and drops lua_pipe_any_wants_pex back to false.
 *   7. Queue overflow drops oldest to keep freshest telemetry and increments dropped without corruption.
 *   8. Class 2 originating-pipe replies (lua_pipe_send_to_pipe) bypass Class 3 filters while
 *      enforcing epoch checks, plus shorthand subscriptions & raw core event framing.
 */
#include <stdio.h>
#include <string.h>

#include "api/pipe_sub.h"
#include "api/topic_mask.h"
#include "lua/lpipe.h"
#include "lua/lwait.h"

static int g_checks = 0;
static int g_failed = 0;
static uint32_t g_now_ms = 1000u;

static uint32_t test_clock(void) { return g_now_ms; }

#define CHECK(cond, msg) do {                                        \
    g_checks++;                                                      \
    if (!(cond)) {                                                   \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__);    \
        g_failed++;                                                  \
    }                                                                \
} while (0)

static void setup_all(void) {
    pipe_catalog_reset();
    lwait_reset();
    lpipe_reset();
    g_now_ms = 1000u;
    lpipe_set_clock(test_clock);
}

static void test_default_deny(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_pd = pipe_catalog_declare_event(um, "usb_meter.pd",      PIPE_RATE_STATE);

    CHECK(lua_pipe_any_sub_mask() == 0u, "default-deny core mask is 0");
    CHECK(!lua_pipe_any_wants_pex(um, ev_ro), "default-deny wants_pex(readout) is false");
    CHECK(!lua_pipe_any_wants_pex(um, ev_pd), "default-deny wants_pex(pd) is false");

    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"v\":5000}");
    lua_pipe_emit_core(TOPIC_BIT_FS, PIPE_RATE_STATE, "sd.state", "{\"mounted\":true}");

    char topic[LPIPE_TOPIC_MAX], json[256];
    for (int s = 0; s < LWAIT_MAX_OWNERS; s++) {
        CHECK(!lpipe_pop(s, topic, sizeof topic, json, sizeof json, NULL),
              "unsubscribed slot receives 0 events");
        CHECK(lpipe_dropped(s) == 0u, "unsubscribed slot has 0 drops");
    }
}

static void test_pex_sub_filter_and_lwait_wake(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_pd = pipe_catalog_declare_event(um, "usb_meter.pd",      PIPE_RATE_STATE);

    /* Shorthand subscribe to exact PEX topic */
    CHECK(lpipe_sub_shorthand(0, "usb_meter.readout", strlen("usb_meter.readout"), false),
          "shorthand sub usb_meter.readout");
    CHECK(lua_pipe_any_wants_pex(um, ev_ro), "lua_pipe_any_wants_pex true for readout");
    CHECK(!lua_pipe_any_wants_pex(um, ev_pd), "lua_pipe_any_wants_pex false for pd");

    /* Arm lwait on slot 0 using LPIPE_WAIT_TOKEN(0) */
    CHECK(lwait_arm(0, LPIPE_WAIT_TOKEN(0), LWAIT_NO_LINK, 5000, g_now_ms) == LWAIT_PENDING,
          "lwait_arm pending for slot 0");

    /* Non-matching event must NOT enqueue or wake */
    lua_pipe_emit_pex(um, ev_pd, PIPE_RATE_STATE, "usb_meter.pd", "{\"pdo\":1}");
    CHECK(lwait_state(0) == LWAIT_PENDING, "non-matching pd does not wake waiter");
    CHECK(!lpipe_has_pending(0), "non-matching pd not queued");

    /* Matching event MUST enqueue and wake slot 0 */
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"v\":5120,\"i\":450}");
    CHECK(lwait_state(0) == LWAIT_DELIVERED, "matching readout wakes lwait via LPIPE_WAIT_TOKEN(0)");
    lwait_reason_t reason = LWAIT_PENDING;
    CHECK(lwait_take(0, &reason) && reason == LWAIT_DELIVERED, "lwait_take consumes LWAIT_DELIVERED");

    /* Second matching event stays FIFO-ordered */
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"v\":5130,\"i\":460}");

    char topic[LPIPE_TOPIC_MAX], json[256];
    size_t jlen = 0;
    CHECK(lpipe_pop(0, topic, sizeof topic, json, sizeof json, &jlen), "pop first event");
    CHECK(strcmp(topic, "usb_meter.readout") == 0, "first topic matches");
    CHECK(strcmp(json, "{\"v\":5120,\"i\":450}") == 0 && jlen == strlen(json), "first json matches");

    CHECK(lpipe_pop(0, topic, sizeof topic, json, sizeof json, &jlen), "pop second event");
    CHECK(strcmp(json, "{\"v\":5130,\"i\":460}") == 0, "second json matches in FIFO order");
    CHECK(!lpipe_pop(0, topic, sizeof topic, json, sizeof json, NULL), "queue empty after draining");
}

static void test_multiple_scripts_independent(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_pd = pipe_catalog_declare_event(um, "usb_meter.pd",      PIPE_RATE_STATE);

    CHECK(lpipe_apply_sub(0, "{\"pex\":{\"usb_meter\":[\"usb_meter.readout\"]}}", false),
          "slot 0 subscribes to readout");
    CHECK(lpipe_apply_sub(1, "{\"pex\":{\"usb_meter\":[\"usb_meter.pd\"]},\"core\":[\"sd\"]}", false),
          "slot 1 subscribes to pd + core sd");
    CHECK(lua_pipe_any_sub_mask() == TOPIC_BIT_FS, "any_sub_mask reflects slot 1 core sd");
    CHECK(lua_pipe_any_wants_pex(um, ev_ro), "wants_pex readout");
    CHECK(lua_pipe_any_wants_pex(um, ev_pd), "wants_pex pd");

    /* Arm waiters on both slots */
    CHECK(lwait_arm(0, LPIPE_WAIT_TOKEN(0), LWAIT_NO_LINK, 5000, g_now_ms) == LWAIT_PENDING, "arm slot 0");
    CHECK(lwait_arm(1, LPIPE_WAIT_TOKEN(1), LWAIT_NO_LINK, 5000, g_now_ms) == LWAIT_PENDING, "arm slot 1");

    /* Emit pd: wakes ONLY slot 1 */
    lua_pipe_emit_pex(um, ev_pd, PIPE_RATE_STATE, "usb_meter.pd", "{\"src\":20}");
    CHECK(lwait_state(0) == LWAIT_PENDING,   "slot 0 not woken by pd");
    CHECK(lwait_state(1) == LWAIT_DELIVERED, "slot 1 woken by pd");

    /* Emit readout: wakes ONLY slot 0 */
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"v\":19950}");
    CHECK(lwait_state(0) == LWAIT_DELIVERED, "slot 0 woken by readout");

    /* Emit core sd.state: queued ONLY for slot 1 */
    lua_pipe_emit_core(TOPIC_BIT_FS, PIPE_RATE_STATE, "sd.state", "{\"mounted\":true}");

    char topic[LPIPE_TOPIC_MAX], json[256];
    CHECK(lpipe_pop(0, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.readout") == 0, "slot 0 gets readout");
    CHECK(!lpipe_pop(0, topic, sizeof topic, json, sizeof json, NULL), "slot 0 has no extra events");

    CHECK(lpipe_pop(1, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.pd") == 0, "slot 1 gets pd first");
    CHECK(lpipe_pop(1, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "sd.state") == 0, "slot 1 gets sd.state second");
    CHECK(!lpipe_pop(1, topic, sizeof topic, json, sizeof json, NULL), "slot 1 drained");
}

static void test_throttling_and_state_exemption(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro  = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);
    int ev_adc = pipe_catalog_declare_event(um, "usb_meter.adc",     PIPE_RATE_BURST);
    int ev_wrn = pipe_catalog_declare_event(um, "usb_meter.warn",    PIPE_RATE_STATE);

    CHECK(lpipe_apply_sub(2, "{\"pex\":{\"usb_meter\":\"*\"},\"min_interval_ms\":200}", false),
          "slot 2 subscribes with min_interval_ms=200");

    g_now_ms = 1000u;
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"n\":1}");
    g_now_ms = 1050u;
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"n\":2}");  /* throttled */
    g_now_ms = 1100u;
    lua_pipe_emit_pex(um, ev_adc, PIPE_RATE_BURST, "usb_meter.adc", "{\"n\":3}");   /* throttled */
    g_now_ms = 1120u;
    lua_pipe_emit_pex(um, ev_wrn, PIPE_RATE_STATE, "usb_meter.warn", "{\"ovp\":1}"); /* STATE bypasses! */
    g_now_ms = 1200u;
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"n\":4}");  /* >=200 ms -> passes */

    char topic[LPIPE_TOPIC_MAX], json[256];
    CHECK(lpipe_pop(2, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.readout") == 0 && strcmp(json, "{\"n\":1}") == 0,
          "first HIGH event passed at t=1000");
    CHECK(lpipe_pop(2, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.warn") == 0 && strcmp(json, "{\"ovp\":1}") == 0,
          "STATE event bypassed min_interval_ms throttle at t=1120");
    CHECK(lpipe_pop(2, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.readout") == 0 && strcmp(json, "{\"n\":4}") == 0,
          "HIGH event passed again at t=1200");
    CHECK(!lpipe_pop(2, topic, sizeof topic, json, sizeof json, NULL),
          "throttled HIGH/BURST events were suppressed");
}

static void test_reload_rebind(void) {
    setup_all();
    /* Subscribe BEFORE module loads (shorthand pre-load) */
    CHECK(lpipe_sub_shorthand(3, "usb_meter", strlen("usb_meter"), false),
          "pre-load shorthand sub usb_meter");

    int ak = pipe_catalog_register_mod("anker");
    int um1 = pipe_catalog_register_mod("usb_meter");
    int ev1 = pipe_catalog_declare_event(um1, "usb_meter.readout", PIPE_RATE_HIGH);
    lua_pipe_rebind_all_subs();

    CHECK(lua_pipe_any_wants_pex(um1, ev1), "rebind activates pre-subscribed module");
    CHECK(!lua_pipe_any_wants_pex(ak, 0), "unrelated module still blocked");

    /* Unload both, then reload usb_meter in a DIFFERENT catalog slot */
    pipe_catalog_unregister_mod(ak);
    pipe_catalog_unregister_mod(um1);
    lua_pipe_rebind_all_subs();
    CHECK(!lua_pipe_any_wants_pex(um1, ev1), "unloaded module returns wants_pex=false");

    int um2 = pipe_catalog_register_mod("usb_meter");
    int ev2 = pipe_catalog_declare_event(um2, "usb_meter.readout", PIPE_RATE_HIGH);
    lua_pipe_rebind_all_subs();
    CHECK(um2 != um1, "reloaded into different catalog slot");
    CHECK(lua_pipe_any_wants_pex(um2, ev2), "rebind restores subscription on new slot");

    lua_pipe_emit_pex(um2, ev2, PIPE_RATE_HIGH, "usb_meter.readout", "{\"reloaded\":true}");
    char topic[LPIPE_TOPIC_MAX], json[256];
    CHECK(lpipe_pop(3, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(json, "{\"reloaded\":true}") == 0,
          "reloaded module delivers event to slot 3");
}

static void test_teardown_release_owner(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);

    CHECK(lpipe_apply_sub(4, "{\"core\":[\"sys\"],\"pex\":{\"usb_meter\":[\"usb_meter.readout\"]}}", false),
          "slot 4 subscribes to sys + usb_meter.readout");
    pipe_ref_t old_ref = lpipe_pipe_ref(4);
    CHECK(old_ref.kind == PIPE_KIND_LUA && old_ref.slot == 4u && old_ref.epoch != 0u,
          "valid PIPE_KIND_LUA ref");
    CHECK(lua_pipe_any_wants_pex(um, ev_ro), "wants_pex true before teardown");
    CHECK(lua_pipe_any_sub_mask() == TOPIC_BIT_SYS, "core mask set before teardown");

    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"stale\":1}");
    CHECK(lpipe_has_pending(4), "event queued before teardown");

    /* Teardown script slot 4 */
    lpipe_release_owner(4);
    CHECK(!lua_pipe_any_wants_pex(um, ev_ro), "wants_pex false after teardown");
    CHECK(lua_pipe_any_sub_mask() == 0u, "core mask 0 after teardown");
    CHECK(!lpipe_has_pending(4), "queue flushed on teardown");

    /* Stale Class 2 reply with pre-teardown epoch MUST be rejected */
    CHECK(!lua_pipe_send_to_pipe(old_ref, "{\"evt\":\"usb_meter.done\",\"rid\":7,\"data\":{\"ok\":true}}"),
          "stale pipe_ref_t rejected after teardown epoch bump");
    CHECK(!lpipe_has_pending(4), "stale reply did not enqueue");

    /* New ref with bumped epoch succeeds */
    pipe_ref_t new_ref = lpipe_pipe_ref(4);
    CHECK(new_ref.epoch != old_ref.epoch, "epoch bumped on release_owner");
    CHECK(lua_pipe_send_to_pipe(new_ref, "{\"evt\":\"usb_meter.done\",\"rid\":8,\"data\":{\"ok\":true}}"),
          "fresh pipe_ref_t accepted for Class 2 reply even while default-deny");
    char topic[LPIPE_TOPIC_MAX], json[256];
    CHECK(lpipe_pop(4, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "usb_meter.done") == 0 && strcmp(json, "{\"ok\":true}") == 0,
          "Class 2 reply extracted topic and data cleanly");
}

static void test_overflow_drops_oldest(void) {
    setup_all();
    int um = pipe_catalog_register_mod("usb_meter");
    int ev_ro = pipe_catalog_declare_event(um, "usb_meter.readout", PIPE_RATE_HIGH);

    CHECK(lpipe_sub_shorthand(5, "usb_meter.readout", strlen("usb_meter.readout"), false),
          "slot 5 subscribes to readout");

    /* Push 12 events (exceeds both 4-entry non-PSRAM and 8-entry PSRAM per-slot caps) */
    for (int i = 1; i <= 12; i++) {
        char payload[32];
        snprintf(payload, sizeof payload, "{\"seq\":%d}", i);
        lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", payload);
    }

    uint32_t dropped = lpipe_dropped(5);
    CHECK(dropped > 0u, "overflow incremented dropped counter");

    /* Drain all remaining events: must be contiguous tail ending at seq=12 */
    int kept = 0;
    int first_seq = -1;
    int last_seq = -1;
    char topic[LPIPE_TOPIC_MAX], json[256];
    while (lpipe_pop(5, topic, sizeof topic, json, sizeof json, NULL)) {
        int s = 0;
        CHECK(sscanf(json, "{\"seq\":%d}", &s) == 1, "uncorrupted JSON payload");
        if (first_seq < 0) { first_seq = s; }
        else { CHECK(s == last_seq + 1, "strict FIFO order preserved across overflow"); }
        last_seq = s;
        kept++;
    }
    CHECK(kept + (int)dropped == 12, "kept + dropped == total emitted (12)");
    CHECK(last_seq == 12, "newest reading (seq=12) retained by drop-oldest policy");
    CHECK(first_seq == 12 - kept + 1, "exact oldest entries were evicted");

    /* Flush clears pending without affecting unrelated slots */
    lua_pipe_emit_pex(um, ev_ro, PIPE_RATE_HIGH, "usb_meter.readout", "{\"seq\":99}");
    CHECK(lpipe_has_pending(5), "queued before flush");
    lpipe_flush(5);
    CHECK(!lpipe_has_pending(5), "empty after flush");
}

static void test_raw_core_and_unsub_shorthand(void) {
    setup_all();
    CHECK(lpipe_sub_shorthand(6, "log", strlen("log"), false), "shorthand sub core domain log");
    CHECK((lua_pipe_any_sub_mask() & TOPIC_BIT_LOG) != 0u, "TOPIC_BIT_LOG active");

    lua_pipe_emit_raw_core(TOPIC_BIT_LOG, PIPE_RATE_STATE,
                           "{\"evt\":\"log\",\"data\":{\"level\":\"warn\",\"msg\":\"hello } world\"}}");
    char topic[LPIPE_TOPIC_MAX], json[256];
    CHECK(lpipe_pop(6, topic, sizeof topic, json, sizeof json, NULL) &&
          strcmp(topic, "log") == 0 &&
          strcmp(json, "{\"level\":\"warn\",\"msg\":\"hello } world\"}") == 0,
          "raw core extract handles brace inside JSON string");

    CHECK(lpipe_sub_shorthand(6, "log", strlen("log"), true), "shorthand unsub core domain log");
    CHECK(lua_pipe_any_sub_mask() == 0u, "core mask back to 0 after unsub");
}

int main(void) {
    test_default_deny();
    test_pex_sub_filter_and_lwait_wake();
    test_multiple_scripts_independent();
    test_throttling_and_state_exemption();
    test_reload_rebind();
    test_teardown_release_owner();
    test_overflow_drops_oldest();
    test_raw_core_and_unsub_shorthand();

    printf("lua_pipe_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
