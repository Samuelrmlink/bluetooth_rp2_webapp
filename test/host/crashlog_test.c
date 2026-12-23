/*
 * Host unit tests for src/util/crashlog.c:
 * - Config JSON parse / serialize / partial update / bounds validation
 * - Cooldown deduplication, fault exemption, suppressed_since_last tracking
 * - UTC YYYYMMDD-HHMMSS.json + 000001.json monotonic fallback + collision suffixes
 * - Fixed 6-slot queue overflow / drop counting / written stats
 */
#include <stdio.h>
#include <string.h>

#include "util/crashlog.h"

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

static void test_config(void) {
    crashlog_cfg_t c;
    const char *why = NULL;

    crashlog_cfg_defaults(&c);
    CHECK(c.enabled == true, "default enabled=true");
    CHECK(c.cat[CRASHLOG_CAT_FAULT] && c.cat[CRASHLOG_CAT_WIFI] && c.cat[CRASHLOG_CAT_RADIO]
          && c.cat[CRASHLOG_CAT_WG] && c.cat[CRASHLOG_CAT_ETH] && !c.cat[CRASHLOG_CAT_BT]
          && c.cat[CRASHLOG_CAT_USB],
          "default categories (bt off, usb on)");
    CHECK(strcmp(crashlog_cat_name(CRASHLOG_CAT_USB), "usb") == 0, "usb category name");
    CHECK(crashlog_cat_from_name("usb") == CRASHLOG_CAT_USB, "usb category lookup");
    CHECK(c.max_per_cat == 50, "default max_per_cat=50");
    CHECK(c.cooldown_s == 30, "default cooldown_s=30");

    /* Serialize & round-trip */
    char js[256];
    size_t n = crashlog_cfg_json(&c, js, sizeof js);
    CHECK(n > 40 && strstr(js, "\"bt\":false") && strstr(js, "\"usb\":true") && strstr(js, "\"max_per_cat\":50"),
          "default json serialization");

    crashlog_cfg_t c2;
    memset(&c2, 0, sizeof c2);
    CHECK(crashlog_cfg_parse(js, &c2, &why), "round-trip parse");
    CHECK(memcmp(&c, &c2, sizeof c) == 0, "round-trip matches");

    /* Partial update preserves untouched fields */
    CHECK(crashlog_cfg_parse("{\"categories\":{\"bt\":true,\"wifi\":false,\"usb\":false},\"max_per_cat\":120}", &c2, &why),
          "partial update succeeds");
    CHECK(c2.enabled == true && c2.cat[CRASHLOG_CAT_BT] == true && c2.cat[CRASHLOG_CAT_WIFI] == false
          && c2.cat[CRASHLOG_CAT_USB] == false && c2.cat[CRASHLOG_CAT_FAULT] == true
          && c2.max_per_cat == 120 && c2.cooldown_s == 30,
          "partial update preserves other fields");

    /* Bounds & type validation leave config untouched on failure */
    crashlog_cfg_t keep = c2;
    CHECK(!crashlog_cfg_parse("{\"max_per_cat\":4}", &c2, &why), "max_per_cat < 5 rejected");
    CHECK(!crashlog_cfg_parse("{\"max_per_cat\":501}", &c2, &why), "max_per_cat > 500 rejected");
    CHECK(!crashlog_cfg_parse("{\"cooldown_s\":-1}", &c2, &why), "cooldown_s < 0 rejected");
    CHECK(!crashlog_cfg_parse("{\"cooldown_s\":3601}", &c2, &why), "cooldown_s > 3600 rejected");
    CHECK(!crashlog_cfg_parse("{\"enabled\":\"yes\"}", &c2, &why), "non-bool enabled rejected");
    CHECK(!crashlog_cfg_parse("{\"categories\":{\"bogus\":true}}", &c2, &why), "unknown category rejected");
    CHECK(!crashlog_cfg_parse("{\"categories\":{\"wifi\":1}}", &c2, &why), "non-bool category rejected");
    CHECK(!crashlog_cfg_parse("{not json", &c2, &why), "corrupt json rejected");
    CHECK(memcmp(&c2, &keep, sizeof c2) == 0, "failed parses leave config untouched");

    /* Boundary values accepted */
    CHECK(crashlog_cfg_parse("{\"max_per_cat\":5,\"cooldown_s\":0,\"enabled\":false}", &c2, &why),
          "lower bounds accepted");
    CHECK(c2.max_per_cat == 5 && c2.cooldown_s == 0 && !c2.enabled, "lower bounds applied");
    CHECK(crashlog_cfg_parse("{\"max_per_cat\":500,\"cooldown_s\":3600,\"enabled\":true}", &c2, &why),
          "upper bounds accepted");
    CHECK(c2.max_per_cat == 500 && c2.cooldown_s == 3600 && c2.enabled, "upper bounds applied");
}

static void test_filenames(void) {
    char fn[48];
    int y, mo, d, h, mi, s;

    /* 2026-12-20 00:21:10 UTC = 1797726070 */
    crashlog_unix_to_utc(1797726070LL, &y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 12 && d == 20 && h == 0 && mi == 21 && s == 10, "utc 2026-12-20T00:21:10Z");

    /* Leap day: 2024-02-29 23:59:59 UTC = 1709251199 */
    crashlog_unix_to_utc(1709251199LL, &y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2024 && mo == 2 && d == 29 && h == 23 && mi == 59 && s == 59, "utc leap day 2024-02-29");

    /* UTC filename + collision suffix */
    crashlog_format_filename(1797726070LL, 0, 0, fn, sizeof fn);
    CHECK(strcmp(fn, "20261220-002110.json") == 0, "utc filename");
    crashlog_format_filename(1797726070LL, 0, 1, fn, sizeof fn);
    CHECK(strcmp(fn, "20261220-002110-01.json") == 0, "utc collision -01");
    crashlog_format_filename(1797726070LL, 0, 99, fn, sizeof fn);
    CHECK(strcmp(fn, "20261220-002110-99.json") == 0, "utc collision -99");

    /* Monotonic fallback when SNTP not valid (unix_sec == 0) */
    char seq1[48], seq2[48], utc1[48];
    crashlog_format_filename(0, 1, 0, seq1, sizeof seq1);
    CHECK(strcmp(seq1, "000001.json") == 0, "seq fallback 000001.json");
    crashlog_format_filename(0, 42, 3, seq2, sizeof seq2);
    CHECK(strcmp(seq2, "000042-03.json") == 0, "seq fallback collision");
    crashlog_format_filename(1797726070LL, 0, 0, utc1, sizeof utc1);
    CHECK(strcmp(seq1, utc1) < 0, "seq sorts before 2026 UTC timestamps");
}

static void test_cooldown_and_queue(void) {
    crashlog_reset_for_test();

    /* Default bt is disabled: ignored without suppressed/dropped */
    CHECK(!crashlog_record_at(CRASHLOG_CAT_BT, "supervision_timeout", "d", 1000, 0, false, NULL, 0x08, 0),
          "disabled bt category ignored");
    CHECK(crashlog_stats()->suppressed == 0 && crashlog_stats()->dropped == 0 && crashlog_pending_count() == 0,
          "disabled category does not count as suppressed or dropped");

    /* Test bypass works even on disabled category */
    CHECK(crashlog_record_at(CRASHLOG_CAT_BT, "test_report", "manual", 1000, 0, true, NULL, 0, 0),
          "bypass_cooldown enqueues even when category disabled");
    const crashlog_rec_t *r = crashlog_peek();
    CHECK(r && r->cat == CRASHLOG_CAT_BT && (r->flags & CRASHLOG_FLAG_TEST), "test record flagged");
    crashlog_on_written(true);
    CHECK(crashlog_stats()->written == 1 && crashlog_stats()->per_cat[CRASHLOG_CAT_BT] == 1, "written counted");

    /* Wi-Fi cooldown (default 30s): first passes, next 2 within 30s suppressed, 4th at +30s carries suppressed=2 */
    CHECK(crashlog_record_at(CRASHLOG_CAT_WIFI, "link_lost", "e1", 10000, 1797726070LL, false, NULL, 0, 0),
          "first wifi event queued");
    CHECK(!crashlog_record_at(CRASHLOG_CAT_WIFI, "link_lost", "e2", 15000, 1797726075LL, false, NULL, 0, 0),
          "wifi within cooldown suppressed (1)");
    CHECK(!crashlog_record_at(CRASHLOG_CAT_WIFI, "link_lost", "e3", 39999, 1797726099LL, false, NULL, 0, 0),
          "wifi just before cooldown suppressed (2)");
    CHECK(crashlog_stats()->suppressed == 2, "2 suppressed counted");

    /* Independent category (radio) is NOT blocked by wifi cooldown */
    CHECK(crashlog_record_at(CRASHLOG_CAT_RADIO, "ioctl_timeout", "cmd", 16000, 0, false, NULL, 0, 0),
          "radio unaffected by wifi cooldown");

    /* Pop both so queue is empty */
    crashlog_on_written(true);
    crashlog_on_written(true);
    CHECK(crashlog_pending_count() == 0, "queue drained");

    /* After 30s, wifi accepted with suppressed_since_last == 2 */
    CHECK(crashlog_record_at(CRASHLOG_CAT_WIFI, "link_lost", "e4", 40000, 1797726100LL, false, NULL, 0, 0),
          "wifi after 30s cooldown accepted");
    r = crashlog_peek();
    CHECK(r && r->suppressed_since_last == 2 && r->unix_sec == 1797726100LL,
          "suppressed_since_last == 2 carried in next report");
    crashlog_on_written(true);

    /* Next wifi after another 30s has suppressed_since_last == 0 */
    CHECK(crashlog_record_at(CRASHLOG_CAT_WIFI, "link_lost", "e5", 70000, 0, false, NULL, 0, 0),
          "subsequent wifi accepted");
    r = crashlog_peek();
    CHECK(r && r->suppressed_since_last == 0, "suppressed_since_last reset to 0");
    crashlog_on_written(true);

    /* Fault category is exempt from cooldown, and queue fills to 6 then drops 7th */
    for (int i = 0; i < CRASHLOG_QUEUE_LEN; i++) {
        CHECK(crashlog_record_at(CRASHLOG_CAT_FAULT, "hardfault", "f", 80000 + (uint32_t)i, 0, false, NULL, 0, 0),
              "fault exempt from cooldown & fills queue");
    }
    CHECK(crashlog_pending_count() == CRASHLOG_QUEUE_LEN, "queue at capacity 6");
    CHECK(!crashlog_record_at(CRASHLOG_CAT_FAULT, "hardfault", "overflow", 80010, 0, false, NULL, 0, 0),
          "7th event dropped when queue full");
    CHECK(crashlog_stats()->dropped == 1, "dropped count incremented to 1");

    /* Failed write pops & counts as dropped, freeing a slot */
    crashlog_on_written(false);
    CHECK(crashlog_pending_count() == CRASHLOG_QUEUE_LEN - 1 && crashlog_stats()->dropped == 2,
          "failed write increments dropped and frees slot");
    CHECK(crashlog_record_at(CRASHLOG_CAT_FAULT, "watchdog_reboot", "after_pop", 80020, 0, false, NULL, 0, 0),
          "new record fits after pop");
}

static void test_usb_category(void) {
    crashlog_reset_for_test();
    crashlog_set_usb_snap_for_test(3, 1, 7, 4, 2, 1, 2, 1, 5, 1420u, -2, 0x81u);

    CHECK(crashlog_record_at(CRASHLOG_CAT_USB, "dead_cutoff", "h=257 ep=0x81", 100000, 1797726200LL, false, NULL, 0, 0),
          "usb event queued by default");
    /* Second USB event within 30s cooldown is suppressed */
    CHECK(!crashlog_record_at(CRASHLOG_CAT_USB, "usb_reset", "h=257", 110000, 1797726210LL, false, NULL, 0, 0),
          "usb event within cooldown suppressed");
    CHECK(crashlog_stats()->suppressed == 1, "usb suppression counted");

    const crashlog_rec_t *r = crashlog_peek();
    CHECK(r != NULL && r->cat == CRASHLOG_CAT_USB && (r->flags & CRASHLOG_FLAG_USB),
          "usb record flagged with CRASHLOG_FLAG_USB");
    CHECK(r->u.usb.mounts == 3 && r->u.usb.umounts == 1 && r->u.usb.timeouts == 7
          && r->u.usb.aborts == 4 && r->u.usb.stalls == 2 && r->u.usb.dead_cutoffs == 1
          && r->u.usb.resets == 2 && r->u.usb.vbus_cycles == 1 && r->u.usb.event_drops == 5
          && r->u.usb.sof_max_gap_us == 1420u && r->u.usb.last_err_code == -2
          && r->u.usb.last_err_ep == 0x81u,
          "usb snapshot fields preserved");

    char usbj[256];
    size_t n = crashlog_usb_snap_json(r, usbj, sizeof usbj);
    CHECK(n > 50 && strstr(usbj, "\"mounts\":3") && strstr(usbj, "\"timeouts\":7")
          && strstr(usbj, "\"dead_cutoffs\":1") && strstr(usbj, "\"resets\":2")
          && strstr(usbj, "\"sof_max_gap_us\":1420") && strstr(usbj, "\"last_err_code\":-2")
          && strstr(usbj, "\"last_err_ep\":129"),
          "usb snapshot json rendering");

    crashlog_on_written(true);
    CHECK(crashlog_stats()->per_cat[CRASHLOG_CAT_USB] == 1, "usb written per_cat incremented");

    /* After 30s cooldown, next usb event accepted with suppressed_since_last == 1 */
    CHECK(crashlog_record_at(CRASHLOG_CAT_USB, "timeout_burst", "consec=3", 130000, 0, false, NULL, 0, 0),
          "usb event after cooldown accepted");
    r = crashlog_peek();
    CHECK(r && r->suppressed_since_last == 1, "usb suppressed_since_last carried");
    crashlog_on_written(true);
}

int main(void) {
    test_config();
    test_filenames();
    test_cooldown_and_queue();
    test_usb_category();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
