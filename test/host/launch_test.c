/*
 * Host unit tests for src/launch.c:
 *   - Per-entry startup triggers ("boot", "wifi", "wireguard", "meshtastic", "none")
 *   - Backward-compatible cfg/launch.json loading
 *   - Concurrent multi-trigger scheduling & BLE vs non-BLE settle timing
 *   - launch_radio_hold() rules
 *   - launch.now & launch.set validation + 16 worst-case entry capacity
 *   - stop_on_loss auto stop+unload, launch.stopped event, anti-flap cooldown
 *   - Configurable gates_cfg hysteresis (up_ms / down_ms / cooldown_ms)
 *   - Configurable Wi-Fi & WireGuard ICMP echo probing (only when link active,
 *     RTT tracking, timeout, WG fallback when no target IP, detect modes)
 *
 * Build & run:
 *   gcc -Wall -Wextra -Werror -DLAUNCH_HOST_TEST -DFS_FLASH_OFF=0 \
 *       -Isrc -Ipex/runtime -Ipex/sdk/include \
 *       test/host/launch_test.c pex/runtime/groups/pex_json.c src/api/json_escape.c \
 *       -o /tmp/launch_test && /tmp/launch_test
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- host autoconf overrides (before including src/launch.c) -------------- */
#define BTGW_HOST_AUTOCONF_H
#define CONFIG_PEX 1
#define CONFIG_LUA_ENABLE 1
#define CONFIG_NET_WIFI 1
#define CONFIG_NET_WIREGUARD 1
#define CONFIG_NET_UPLINK 1
#define CONFIG_BT_LE 1
#define CONFIG_GATT_MAX_SVCS 8
#define CONFIG_GATT_MAX_CHRS 16
#define CONFIG_GATT_MAX_DSCS 8
#define CONFIG_GATT_MAX_UUID128 8

/* Fake watchdog_hw and Pico clock for LAUNCH_HOST_TEST. */
typedef struct {
    uint32_t scratch[8];
} fake_watchdog_hw_t;
static fake_watchdog_hw_t g_wd;
static fake_watchdog_hw_t *const watchdog_hw = &g_wd;

typedef uint64_t absolute_time_t;
static uint64_t g_now_us;
static absolute_time_t get_absolute_time(void) { return g_now_us; }
static uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)(t / 1000u); }
static void at_ms(uint32_t ms) { g_now_us = (uint64_t)ms * 1000u; }

/* ---- stubs for gateway subsystems referenced by src/launch.c -------------- */
#include "api/api.h"
#include "api/ops.h"
#include "config/config.h"
#include "fs/fs.h"
#include "pex/pex_gw.h"
#include "lua/lrt.h"
#include "net/wifi.h"
#include "net/wg.h"
#include "net/uplink.h"
#include "bt/le/central.h"

bool boot_after_watchdog = false;

static char g_scratch[4096 - 256]; /* matches api.c: WS_TX_MAX - 256 = 3840 */
char *api_scratch(void) { return g_scratch; }
size_t api_scratch_size(void) { return sizeof g_scratch; }

static char g_last_reply[4096];
static bool g_last_ok;
static char g_last_err_code[64];
static char g_last_err_msg[128];

#define EVT_MAX 16
static struct {
    char topic[32];
    char json[256];
} g_evts[EVT_MAX];
static int g_evt_n;

void api_reply_ok(api_reply_fn reply, void *ctx, long id, const char *data_json) {
    (void)reply; (void)ctx; (void)id;
    g_last_ok = true;
    snprintf(g_last_reply, sizeof g_last_reply, "%s", data_json ? data_json : "");
}

void api_reply_err(api_reply_fn reply, void *ctx, long id, const char *code, const char *msg) {
    (void)reply; (void)ctx; (void)id;
    g_last_ok = false;
    snprintf(g_last_err_code, sizeof g_last_err_code, "%s", code ? code : "");
    snprintf(g_last_err_msg, sizeof g_last_err_msg, "%s", msg ? msg : "");
}

void api_emit(const char *topic, const char *json) {
    if (g_evt_n < EVT_MAX) {
        snprintf(g_evts[g_evt_n].topic, sizeof g_evts[g_evt_n].topic, "%s", topic ? topic : "");
        snprintf(g_evts[g_evt_n].json, sizeof g_evts[g_evt_n].json, "%s", json ? json : "");
        g_evt_n++;
    }
}

/* Fake virtual config files. */
static char g_launch_json[4096];
static bool g_has_launch;
static char g_pex_auto_json[4096];
static bool g_has_pex_auto;
static char g_lua_auto_json[4096];
static bool g_has_lua_auto;

bool fs_stat(const char *path, size_t *out_size) {
    if (strcmp(path, "cfg/launch.json") == 0 && g_has_launch) {
        if (out_size) *out_size = strlen(g_launch_json);
        return true;
    }
    if (strcmp(path, "cfg/pex_autostart.json") == 0 && g_has_pex_auto) {
        if (out_size) *out_size = strlen(g_pex_auto_json);
        return true;
    }
    if (strcmp(path, "cfg/autostart.json") == 0 && g_has_lua_auto) {
        if (out_size) *out_size = strlen(g_lua_auto_json);
        return true;
    }
    return false;
}

bool cfg_file_read(const char *path, char *out, size_t cap) {
    const char *src = NULL;
    if (strcmp(path, "cfg/launch.json") == 0 && g_has_launch) src = g_launch_json;
    else if (strcmp(path, "cfg/pex_autostart.json") == 0 && g_has_pex_auto) src = g_pex_auto_json;
    else if (strcmp(path, "cfg/autostart.json") == 0 && g_has_lua_auto) src = g_lua_auto_json;
    if (!src) return false;
    snprintf(out, cap, "%s", src);
    return true;
}

bool cfg_file_write(const char *path, const char *json) {
    if (strcmp(path, "cfg/launch.json") == 0) {
        snprintf(g_launch_json, sizeof g_launch_json, "%s", json);
        g_has_launch = true;
        return true;
    }
    return false;
}

/* Fake network & BLE state. */
static bool g_wifi_is_up = false;
static bool g_wifi_hold_base = true;
static bool g_wg_confirmed = false;
static bool g_wg_connected = false;
static bool g_wg_has_netif = false;
static bool g_wg_has_default_probe = true;
static bool g_wifi_has_default_gw = true;
static bool g_uplink_recent = false;
static bool g_ble_scanning = false;
static bool g_ble_bringup = false;
static bool g_ble_neg = false;
static int g_dummy_netif;

bool wifi_is_up(void) { return g_wifi_is_up; }
bool wifi_bt_hold_base(void) { return g_wifi_hold_base; }
bool wg_is_confirmed(void) { return g_wg_confirmed; }
bool wg_is_connected(void) { return g_wg_connected || g_wg_confirmed; }
struct netif *wg_netif_get(void) { return g_wg_has_netif ? (struct netif *)&g_dummy_netif : NULL; }
bool uplink_ping_recent(void) { return g_uplink_recent; }
bool le_scanning(void) { return g_ble_scanning; }
bool le_bringup_busy(void) { return g_ble_bringup; }
bool le_negotiation_pending(void) { return g_ble_neg; }

/* Launch / stop recorder. */
#define REC_MAX 64
static struct {
    char op; /* 'S' start, 'X' stop */
    char kind;
    char name[33];
    uint32_t at_ms;
} g_rec[REC_MAX];
static int g_rec_n;
static const char *g_fail_name;
static char g_lua_running[16][33];
static int g_lua_running_n;

void pex_gw_record_boot_fault(void) {}

int pex_gw_launch_one(const char *name, const char *path_or_null, const char *cfg_or_null) {
    (void)path_or_null; (void)cfg_or_null;
    if (g_fail_name && strcmp(g_fail_name, name) == 0) return -1;
    if (g_rec_n < REC_MAX) {
        g_rec[g_rec_n].op = 'S';
        g_rec[g_rec_n].kind = 'p';
        snprintf(g_rec[g_rec_n].name, sizeof g_rec[g_rec_n].name, "%s", name);
        g_rec[g_rec_n].at_ms = to_ms_since_boot(get_absolute_time());
        g_rec_n++;
    }
    return 0;
}

int pex_gw_stop_unload(const char *name) {
    if (g_rec_n < REC_MAX) {
        g_rec[g_rec_n].op = 'X';
        g_rec[g_rec_n].kind = 'p';
        snprintf(g_rec[g_rec_n].name, sizeof g_rec[g_rec_n].name, "%s", name);
        g_rec[g_rec_n].at_ms = to_ms_since_boot(get_absolute_time());
        g_rec_n++;
    }
    return 0;
}

bool lrt_script_running(const char *name) {
    for (int i = 0; i < g_lua_running_n; i++) {
        if (strcmp(g_lua_running[i], name) == 0) return true;
    }
    return false;
}

bool lrt_start(const char *name, const char **err) {
    if (g_fail_name && strcmp(g_fail_name, name) == 0) {
        if (err) *err = "boom";
        return false;
    }
    if (g_lua_running_n < 16) {
        snprintf(g_lua_running[g_lua_running_n++], 33, "%s", name);
    }
    if (g_rec_n < REC_MAX) {
        g_rec[g_rec_n].op = 'S';
        g_rec[g_rec_n].kind = 'l';
        snprintf(g_rec[g_rec_n].name, sizeof g_rec[g_rec_n].name, "%s", name);
        g_rec[g_rec_n].at_ms = to_ms_since_boot(get_absolute_time());
        g_rec_n++;
    }
    return true;
}

bool lrt_stop(const char *name) {
    for (int i = 0; i < g_lua_running_n; i++) {
        if (strcmp(g_lua_running[i], name) == 0) {
            g_lua_running[i][0] = '\0';
        }
    }
    if (g_rec_n < REC_MAX) {
        g_rec[g_rec_n].op = 'X';
        g_rec[g_rec_n].kind = 'l';
        snprintf(g_rec[g_rec_n].name, sizeof g_rec[g_rec_n].name, "%s", name);
        g_rec[g_rec_n].at_ms = to_ms_since_boot(get_absolute_time());
        g_rec_n++;
    }
    return true;
}

/* Fake ICMP transport recorder. */
static int g_icmp_sent[2];
static uint16_t g_icmp_last_seq[2];
static char g_icmp_last_ip[2][16];

static bool launch_test_icmp_send(int which, const char *probe_ip, uint16_t seq, bool *has_target) {
    bool def_ok = (which == 0) ? g_wifi_has_default_gw : g_wg_has_default_probe;
    if ((!probe_ip || !probe_ip[0]) && !def_ok) {
        *has_target = false;
        return false;
    }
    *has_target = true;
    g_icmp_sent[which]++;
    g_icmp_last_seq[which] = seq;
    snprintf(g_icmp_last_ip[which], sizeof g_icmp_last_ip[which], "%s", probe_ip ? probe_ip : "");
    return true;
}

/* Include implementation directly so we can reset static state cleanly between tests. */
#include "../../src/launch.c"

static int g_checks, g_failed;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failed++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

static void reset_all(void) {
    memset(&g_wd, 0, sizeof g_wd);
    boot_after_watchdog = false;
    g_now_us = 0;
    g_has_launch = g_has_pex_auto = g_has_lua_auto = false;
    g_launch_json[0] = g_pex_auto_json[0] = g_lua_auto_json[0] = 0;
    g_wifi_is_up = false;
    g_wifi_hold_base = true;
    g_wg_confirmed = false;
    g_wg_connected = false;
    g_wg_has_netif = false;
    g_wg_has_default_probe = true;
    g_wifi_has_default_gw = true;
    g_uplink_recent = false;
    g_ble_scanning = g_ble_bringup = g_ble_neg = false;
    g_rec_n = 0;
    g_evt_n = 0;
    g_lua_running_n = 0;
    g_fail_name = NULL;
    g_last_reply[0] = g_last_err_code[0] = g_last_err_msg[0] = 0;
    g_last_ok = false;
    memset(g_icmp_sent, 0, sizeof g_icmp_sent);
    memset(g_icmp_last_seq, 0, sizeof g_icmp_last_seq);
    memset(g_icmp_last_ip, 0, sizeof g_icmp_last_ip);

    s_armed = false;
    s_safe = false;
    s_skip = NULL;
    s_skip_emitted = false;
    s_now = false;
    s_loaded = false;
    s_fallback = false;
    s_when[0] = 0;
    s_loop_ms = 0;
    s_started_ms = 0;
    s_busy_ms = 0;
    s_idle_ms = 0;
    s_saw_ble = false;
    s_phase = PH_WAIT;
    s_last_started = -1;
    s_n = 0;
    memset(s_ent, 0, sizeof s_ent);
    gates_cfg_defaults(&s_gates_cfg);
    memset(&s_wifi_deb, 0, sizeof s_wifi_deb);
    memset(&s_wg_deb, 0, sizeof s_wg_deb);
    probe_reset(&s_wifi_probe);
    probe_reset(&s_wg_probe);
}

static void set_file(const char *json) {
    snprintf(g_launch_json, sizeof g_launch_json, "%s", json);
    g_has_launch = true;
}

static void call_op(const char *name, const char *params) {
    for (int i = 0; launch_ops[i].name; i++) {
        if (strcmp(launch_ops[i].name, name) == 0) {
            launch_ops[i].fn(params, NULL, NULL, 1);
            return;
        }
    }
    CHECK(false, "op not found");
}

static int count_rec(char op, const char *name) {
    int c = 0;
    for (int i = 0; i < g_rec_n; i++) {
        if (g_rec[i].op == op && strcmp(g_rec[i].name, name) == 0) c++;
    }
    return c;
}

/* ---- tests ---------------------------------------------------------------- */

static void test_backward_compat_load(void) {
    reset_all();
    set_file("{\"when\":\"wireguard\",\"entries\":["
             "{\"kind\":\"pex\",\"name\":\"anker\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"rl78\",\"enabled\":false},"
             "{\"kind\":\"lua\",\"name\":\"helper\"}"
             "]}");
    launch_boot();
    at_ms(10);
    launch_poll();

    CHECK(strcmp(s_when, "wireguard") == 0, "top-level when preserved");
    CHECK(s_n == 3, "loaded 3 entries");
    CHECK(strcmp(s_ent[0].when, "wireguard") == 0 && s_ent[0].enabled && !s_ent[0].stop_on_loss,
          "anker inherits wireguard, stop_on_loss defaults false");
    CHECK(strcmp(s_ent[1].when, "none") == 0 && !s_ent[1].enabled, "disabled rl78 becomes none");
    CHECK(strcmp(s_ent[2].when, "wireguard") == 0 && s_ent[2].enabled, "helper defaults enabled and inherits wireguard");
    CHECK(g_rec_n == 0, "nothing starts while WG down");
    CHECK(launch_radio_hold(), "radio held for wireguard-only list");

    /* Normalization & clamping on load. */
    reset_all();
    set_file("{\"gates_cfg\":{\"wifi\":{\"detect\":\"link\",\"up_ms\":999999,\"down_ms\":10,\"cooldown_ms\":0},"
             "\"wireguard\":{\"require_ping\":false}},"
             "\"entries\":["
             "{\"kind\":\"pex\",\"name\":\"a\",\"when\":\"none\",\"enabled\":true,\"stop_on_loss\":true},"
             "{\"kind\":\"pex\",\"name\":\"b\",\"when\":\"boot\",\"enabled\":true,\"stop_on_loss\":true},"
             "{\"kind\":\"pex\",\"name\":\"c\",\"when\":\"wifi\",\"enabled\":false,\"stop_on_loss\":true},"
             "{\"kind\":\"pex\",\"name\":\"d\"}"
             "]}");
    launch_boot();
    at_ms(10);
    launch_poll();

    CHECK(strcmp(s_when, "wifi") == 0, "omitted top-level when defaults to wifi");
    CHECK(strcmp(s_gates_cfg.wifi.detect, "link") == 0, "wifi detect=link loaded");
    CHECK(s_gates_cfg.wifi.up_ms == GATE_UP_MAX_MS, "out-of-range up_ms clamped to max");
    CHECK(s_gates_cfg.wifi.down_ms == GATE_DOWN_MIN_MS, "out-of-range down_ms clamped to min");
    CHECK(strcmp(s_gates_cfg.wg.detect, "handshake") == 0, "legacy require_ping:false maps to handshake");
    CHECK(!s_ent[0].enabled && !s_ent[0].stop_on_loss, "none forces enabled=false and stop_on_loss=false");
    CHECK(s_ent[1].enabled && !s_ent[1].stop_on_loss, "boot forces stop_on_loss=false");
    CHECK(strcmp(s_ent[2].when, "none") == 0 && !s_ent[2].stop_on_loss, "enabled=false forces none & stop_on_loss=false");
    CHECK(strcmp(s_ent[3].when, "wifi") == 0 && s_ent[3].enabled, "omitted entry when inherits wifi");
}

static void test_concurrent_triggers_and_ble_settle(void) {
    reset_all();
    set_file("{\"when\":\"wifi\","
             "\"gates_cfg\":{\"wifi\":{\"detect\":\"link\",\"up_ms\":0},\"wireguard\":{\"detect\":\"uplink\",\"up_ms\":0}},"
             "\"entries\":["
             "{\"kind\":\"pex\",\"name\":\"pinecil\",\"when\":\"wireguard\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"anker\",\"when\":\"wifi\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"swd_efr32mg21\",\"when\":\"boot\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"ws2812\",\"when\":\"boot\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"rl78_tool0\",\"when\":\"none\",\"enabled\":false}"
             "]}");
    launch_boot();

    /* t=100ms: boot starts swd immediately; non-BLE settles in 1s (NOT 60s). */
    at_ms(100);
    launch_poll();
    CHECK(g_rec_n == 1 && strcmp(g_rec[0].name, "swd_efr32mg21") == 0, "swd starts immediately at boot");
    CHECK(!launch_radio_hold(), "radio NOT held because active boot/wifi entries exist");

    at_ms(600);
    launch_poll();
    CHECK(g_rec_n == 1, "ws2812 waits for 1s gap");

    at_ms(1100);
    launch_poll();
    CHECK(g_rec_n == 2 && strcmp(g_rec[1].name, "ws2812") == 0, "ws2812 starts 1s after non-BLE swd");

    at_ms(2200);
    launch_poll();
    CHECK(g_rec_n == 2 && s_phase == PH_WAIT, "phase returns to waiting when wifi/wg gates closed");

    /* Wi-Fi connects (link mode, up_ms=0). */
    g_wifi_is_up = true;
    g_wifi_hold_base = false;
    at_ms(5000);
    launch_poll();
    CHECK(g_rec_n == 3 && strcmp(g_rec[2].name, "anker") == 0, "anker starts on Wi-Fi connect");
    CHECK(!launch_radio_hold(), "radio NOT held after anker starts while pinecil waits on WG");

    /* Anker scans + connects + multi-slot 2s settle while WG opens mid-flight. */
    g_ble_scanning = true;
    at_ms(5050);
    launch_poll();
    g_wg_confirmed = true;
    g_uplink_recent = true;
    at_ms(6000);
    launch_poll();
    CHECK(g_rec_n == 3, "pinecil waits while anker is scanning");

    g_ble_bringup = true;
    at_ms(7000);
    launch_poll();
    g_ble_bringup = false;
    g_ble_neg = true;
    at_ms(10000);
    launch_poll();
    g_ble_neg = false;
    at_ms(12000);
    launch_poll();
    CHECK(g_rec_n == 3, "pinecil waits for 2s settle window");

    /* Slot 1 connects inside 2s settle window. */
    at_ms(13500);
    g_ble_bringup = true;
    launch_poll();
    g_ble_bringup = false;
    at_ms(16000);
    launch_poll();
    at_ms(17999);
    launch_poll();
    CHECK(g_rec_n == 3, "1ms before 2s settle");

    at_ms(18000);
    launch_poll();
    CHECK(g_rec_n == 4 && strcmp(g_rec[3].name, "pinecil") == 0, "pinecil starts once anker settles");
    CHECK(s_phase == PH_DONE, "phase done");

    at_ms(100000);
    launch_poll();
    CHECK(g_rec_n == 4, "none entry never starts");
}

static void test_icmp_probing_wifi_and_wg(void) {
    reset_all();
    set_file("{\"when\":\"wifi\","
             "\"gates_cfg\":{"
               "\"wifi\":{\"detect\":\"icmp\",\"probe_ip\":\"1.1.1.1\",\"probe_interval_ms\":5000,\"probe_timeout_ms\":2000,\"up_ms\":5000,\"down_ms\":30000,\"cooldown_ms\":60000},"
               "\"wireguard\":{\"detect\":\"icmp\",\"probe_ip\":\"\",\"probe_interval_ms\":5000,\"probe_timeout_ms\":2000,\"up_ms\":5000,\"down_ms\":45000,\"cooldown_ms\":60000}"
             "},"
             "\"entries\":["
               "{\"kind\":\"pex\",\"name\":\"anker\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":true},"
               "{\"kind\":\"pex\",\"name\":\"pinecil\",\"when\":\"wireguard\",\"enabled\":true,\"stop_on_loss\":true}"
             "]}");
    launch_boot();

    /* Underlying Wi-Fi and WG are DOWN -> ZERO ICMP probes sent! */
    at_ms(1000);
    launch_poll();
    at_ms(10000);
    launch_poll();
    CHECK(g_icmp_sent[0] == 0, "no Wi-Fi ICMP probes while Wi-Fi is down");
    CHECK(g_icmp_sent[1] == 0, "no WG ICMP probes while WG tunnel is down");
    CHECK(s_wifi_probe.rtt_ms == -1 && s_wg_probe.rtt_ms == -1, "RTT is -1 when not probed");

    /* Wi-Fi comes up -> immediate ICMP probe sent to 1.1.1.1! */
    g_wifi_is_up = true;
    g_wifi_hold_base = false;
    at_ms(11000);
    launch_poll();
    CHECK(g_icmp_sent[0] == 1 && strcmp(g_icmp_last_ip[0], "1.1.1.1") == 0, "Wi-Fi ICMP sent immediately when link up");
    CHECK(!wifi_link_raw(), "Wi-Fi raw still false before ICMP reply");
    CHECK(g_rec_n == 0, "anker does NOT start before ICMP reply + up_ms");

    /* Reply arrives after 25ms -> raw=true, rtt=25ms, debounce up_ms=5000ms begins. */
    launch_icmp_on_reply(PROBE_WIFI, g_icmp_last_seq[0], 11025);
    at_ms(11025);
    launch_poll();
    CHECK(wifi_link_raw() && s_wifi_probe.rtt_ms == 25, "Wi-Fi ICMP reply sets raw=true and rtt=25ms");
    CHECK(!s_wifi_deb.up, "Wi-Fi debounced gate waits for up_ms=5000ms");

    /* Next probe at t=16000ms (interval=5000ms), reply at t=16020ms -> at t=16025ms up_ms satisfied! */
    at_ms(16000);
    launch_poll();
    CHECK(g_icmp_sent[0] == 2, "second Wi-Fi ICMP probe sent after 5000ms interval");
    launch_icmp_on_reply(PROBE_WIFI, g_icmp_last_seq[0], 16020);
    at_ms(16025);
    launch_poll();
    CHECK(s_wifi_deb.up, "Wi-Fi debounced gate opens after 5000ms continuous ICMP OK");
    CHECK(count_rec('S', "anker") == 1, "anker starts once Wi-Fi debounced gate opens");

    /* Probe timeout test on Wi-Fi: probe #3 at 21000ms gets NO reply -> times out at 23000ms. */
    at_ms(21000);
    launch_poll();
    CHECK(g_icmp_sent[0] == 3, "third Wi-Fi probe sent");
    at_ms(22999);
    launch_poll();
    CHECK(wifi_link_raw(), "still ok 1ms before probe_timeout_ms");
    at_ms(23000);
    launch_poll();
    CHECK(!wifi_link_raw() && s_wifi_probe.rtt_ms == -1, "probe timeout drops raw=false and rtt=-1");
    CHECK(s_wifi_deb.up, "debounced Wi-Fi holds during brief probe failure (< down_ms)");

    /* Recovery before down_ms (30s): probe #4 at 26000ms succeeds at 26030ms -> anker NEVER unloads! */
    at_ms(26000);
    launch_poll();
    launch_icmp_on_reply(PROBE_WIFI, g_icmp_last_seq[0], 26030);
    at_ms(26030);
    launch_poll();
    CHECK(wifi_link_raw() && s_wifi_probe.rtt_ms == 30, "Wi-Fi ICMP recovered");
    CHECK(s_wifi_deb.up && count_rec('X', "anker") == 0, "brief ICMP outage < down_ms does NOT unload anker");

    /* Now test WireGuard ICMP with NO target IP -> falls back cleanly to wg_is_confirmed && uplink_ping_recent! */
    g_wg_has_default_probe = false;
    g_wg_confirmed = true;
    g_wg_has_netif = true;
    g_uplink_recent = true;
    at_ms(30000);
    launch_poll();
    CHECK(g_icmp_sent[1] == 0, "no WG ICMP sent when neither probe_ip nor wg_probe_ip is set");
    CHECK(wg_link_raw() && s_wg_probe.rtt_ms == -1, "WG falls back cleanly to confirmed && uplink_ping_recent");
    at_ms(35000);
    launch_poll();
    CHECK(s_wg_deb.up && count_rec('S', "pinecil") == 1, "pinecil starts after fallback up_ms");

    /* Check status JSON exposes gates_raw with wifi_rtt_ms and wireguard_rtt_ms. */
    char st[3840];
    launch_status_json(st, sizeof st);
    int64_t wrtt = -99, wgrtt = -99;
    CHECK(pex_json_int(st, "gates_raw.wifi_rtt_ms", &wrtt) && wrtt == 30, "status gates_raw.wifi_rtt_ms == 30");
    CHECK(pex_json_int(st, "gates_raw.wireguard_rtt_ms", &wgrtt) && wgrtt == -1, "status gates_raw.wireguard_rtt_ms == -1");
}

static void test_stop_on_loss_hysteresis_and_cooldown(void) {
    reset_all();
    set_file("{\"when\":\"wifi\","
             "\"gates_cfg\":{"
               "\"wifi\":{\"detect\":\"link\",\"up_ms\":5000,\"down_ms\":30000,\"cooldown_ms\":60000},"
               "\"wireguard\":{\"detect\":\"icmp\",\"probe_ip\":\"10.9.0.1\",\"probe_interval_ms\":5000,\"probe_timeout_ms\":2000,\"up_ms\":5000,\"down_ms\":45000,\"cooldown_ms\":60000}"
             "},"
             "\"entries\":["
               "{\"kind\":\"pex\",\"name\":\"keep_wifi\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":false},"
               "{\"kind\":\"pex\",\"name\":\"drop_wifi\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":true},"
               "{\"kind\":\"lua\",\"name\":\"drop_wg_lua\",\"when\":\"wireguard\",\"enabled\":true,\"stop_on_loss\":true}"
             "]}");
    launch_boot();

    /* Bring Wi-Fi up at t=1000ms. Needs 5000ms continuous up. */
    g_wifi_is_up = true;
    g_wifi_hold_base = false;
    at_ms(1000);
    launch_poll();
    at_ms(4000);
    g_wifi_is_up = false; /* brief blip before 60s grace resets up_ms timer! */
    g_wifi_hold_base = true;
    launch_poll();
    at_ms(5000);
    g_wifi_is_up = true;
    g_wifi_hold_base = false;
    launch_poll();
    at_ms(9999);
    launch_poll();
    CHECK(g_rec_n == 0, "up_ms timer reset by blip -> nothing started at 9999ms");

    at_ms(10000);
    launch_poll();
    CHECK(count_rec('S', "keep_wifi") == 1, "keep_wifi starts at 10000ms");
    at_ms(11000);
    launch_poll();
    CHECK(count_rec('S', "drop_wifi") == 1, "drop_wifi starts 1s later");

    /* Bring WG up with ICMP replies at t=12000ms -> starts drop_wg_lua at t=17020ms. */
    g_wg_confirmed = true;
    g_wg_has_netif = true;
    at_ms(12000);
    launch_poll();
    launch_icmp_on_reply(PROBE_WG, g_icmp_last_seq[1], 12020);
    at_ms(12020);
    launch_poll();
    at_ms(17000);
    launch_poll();
    launch_icmp_on_reply(PROBE_WG, g_icmp_last_seq[1], 17020);
    at_ms(17020);
    launch_poll();
    CHECK(count_rec('S', "drop_wg_lua") == 1 && s_phase == PH_DONE, "drop_wg_lua starts & phase becomes done");

    /* Flaky Wi-Fi oscillation: drops for 20s (< down_ms=30s), recovers -> MUST NOT unload!
     * Keep WG ICMP healthy during the Wi-Fi test by using handshake mode for WG or replying. */
    snprintf(s_gates_cfg.wg.detect, sizeof s_gates_cfg.wg.detect, "handshake");
    g_wifi_is_up = false;
    at_ms(20000);
    launch_poll();
    at_ms(39999);
    launch_poll();
    CHECK(count_rec('X', "drop_wifi") == 0, "flaky 20s drop (< 30s down_ms) does NOT unload drop_wifi");
    g_wifi_is_up = true;
    at_ms(40000);
    launch_poll();
    CHECK(s_wifi_deb.up && count_rec('X', "drop_wifi") == 0, "recovery cancels down_ms timer");

    /* Sustained Wi-Fi drop >= 30s: unloads drop_wifi ONLY (leaves keep_wifi untouched!), emits launch.stopped! */
    g_wifi_is_up = false;
    at_ms(50000);
    launch_poll();
    at_ms(79999);
    launch_poll();
    CHECK(count_rec('X', "drop_wifi") == 0, "1ms before down_ms -> still running");

    at_ms(80000);
    launch_poll();
    CHECK(!s_wifi_deb.up, "debounced Wi-Fi transitions down at 80000ms");
    CHECK(count_rec('X', "drop_wifi") == 1, "drop_wifi stopped & unloaded");
    CHECK(count_rec('X', "keep_wifi") == 0, "stop_on_loss:false keep_wifi left untouched");
    CHECK(g_evt_n == 1 && strcmp(g_evts[0].topic, "launch.stopped") == 0, "emitted launch.stopped event");
    {
        char nm[32] = "", rsn[32] = "";
        CHECK(pex_json_str(g_evts[0].json, "name", nm, sizeof nm) && strcmp(nm, "drop_wifi") == 0,
              "launch.stopped names drop_wifi");
        CHECK(pex_json_str(g_evts[0].json, "reason", rsn, sizeof rsn) && strcmp(rsn, "condition_lost") == 0,
              "launch.stopped reason is condition_lost");
    }

    /* Wi-Fi reconnects immediately at t=81000ms -> debounced up at t=86000ms,
     * BUT cooldown_ms=60000ms from stopped_ms=80000ms holds restart until t=140000ms! */
    g_wifi_is_up = true;
    at_ms(81000);
    launch_poll();
    at_ms(86000);
    launch_poll();
    CHECK(s_wifi_deb.up, "Wi-Fi debounced back UP after 5s up_ms");
    CHECK(count_rec('S', "drop_wifi") == 1, "cooldown_ms=60s prevents immediate flap restart");

    at_ms(139999);
    launch_poll();
    CHECK(count_rec('S', "drop_wifi") == 1, "still blocked 1ms before cooldown expires");

    at_ms(140000);
    launch_poll();
    CHECK(count_rec('S', "drop_wifi") == 2, "drop_wifi restarts once cooldown_ms elapses");

    /* Sustained WireGuard drop stops Lua script drop_wg_lua too! */
    g_wg_confirmed = false;
    g_wg_has_netif = false;
    at_ms(150000);
    launch_poll();
    at_ms(194999);
    launch_poll();
    CHECK(count_rec('X', "drop_wg_lua") == 0, "WG Lua waits full 45s down_ms");
    at_ms(195000);
    launch_poll();
    CHECK(count_rec('X', "drop_wg_lua") == 1, "WG Lua script stopped on sustained WG loss");
    CHECK(g_evt_n == 2 && strcmp(g_evts[1].topic, "launch.stopped") == 0, "second launch.stopped emitted");

    /* Verify WG ICMP timeout unloads stop_on_loss even if wg_is_confirmed() stays true! */
    snprintf(s_gates_cfg.wg.detect, sizeof s_gates_cfg.wg.detect, "icmp");
    g_wg_confirmed = true;
    g_wg_has_netif = true;
    /* Wait past 60s cooldown (195000 + 60000 = 255000) and reply to WG ICMP for 5s up_ms. */
    at_ms(260000);
    launch_poll();
    launch_icmp_on_reply(PROBE_WG, g_icmp_last_seq[1], 260015);
    at_ms(260015);
    launch_poll();
    at_ms(265000);
    launch_poll();
    launch_icmp_on_reply(PROBE_WG, g_icmp_last_seq[1], 265015);
    at_ms(265015);
    launch_poll();
    CHECK(count_rec('S', "drop_wg_lua") == 2, "drop_wg_lua restarted via WG ICMP after cooldown");
    /* Now stop replying to WG ICMP while wg_is_confirmed() remains true:
     * probe sent at 270000 -> times out at 272000 -> down_ms=45000 -> unloads at 317000! */
    at_ms(270000);
    launch_poll();
    at_ms(272000);
    launch_poll();
    CHECK(!wg_link_raw() && s_wg_probe.rtt_ms == -1, "WG ICMP timeout sets raw=false even while wg_is_confirmed=true");
    at_ms(316999);
    launch_poll();
    CHECK(count_rec('X', "drop_wg_lua") == 1, "WG ICMP timeout waits full 45s down_ms");
    at_ms(317000);
    launch_poll();
    CHECK(count_rec('X', "drop_wg_lua") == 2, "WG ICMP timeout unloads drop_wg_lua after 45s down_ms");
}

static void test_launch_set_gates_cfg_and_capacity(void) {
    reset_all();
    launch_boot();

    /* Live gates_cfg update + probe_ip validation + stop_on_loss normalization. */
    call_op("launch.set",
            "{\"gates_cfg\":{"
              "\"wifi\":{\"detect\":\"icmp\",\"probe_ip\":\"8.8.8.8\",\"probe_interval_ms\":3000,\"probe_timeout_ms\":1500,\"up_ms\":2000,\"down_ms\":15000,\"cooldown_ms\":30000},"
              "\"wireguard\":{\"detect\":\"handshake\",\"probe_ip\":\"10.9.0.1\",\"probe_interval_ms\":4000,\"probe_timeout_ms\":1000,\"up_ms\":1000,\"down_ms\":20000,\"cooldown_ms\":40000}"
            "},\"entries\":["
              "{\"kind\":\"pex\",\"name\":\"swd\",\"when\":\"boot\",\"enabled\":true,\"stop_on_loss\":true},"
              "{\"kind\":\"pex\",\"name\":\"anker\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":true},"
              "{\"kind\":\"pex\",\"name\":\"pinecil\",\"when\":\"wireguard\",\"enabled\":true,\"stop_on_loss\":false}"
            "]}");
    CHECK(g_last_ok, "launch.set with full gates_cfg succeeds");
    CHECK(strcmp(s_gates_cfg.wifi.probe_ip, "8.8.8.8") == 0 && s_gates_cfg.wifi.down_ms == 15000,
          "live s_gates_cfg.wifi updated immediately");
    CHECK(strcmp(s_gates_cfg.wg.detect, "handshake") == 0 && s_gates_cfg.wg.down_ms == 20000,
          "live s_gates_cfg.wg updated immediately");
    int sol = -1;
    CHECK(pex_json_bool(g_launch_json, "entries.0.stop_on_loss", &sol) && sol == 0,
          "stop_on_loss forced false on boot entry");
    CHECK(pex_json_bool(g_launch_json, "entries.1.stop_on_loss", &sol) && sol == 1,
          "stop_on_loss preserved true on wifi entry");

    /* Invalid probe_ip / detect / bounds rejected with bad_request. */
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"probe_ip\":\"999.1.2.3\"}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects invalid IPv4 octet >255");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"probe_ip\":\"0.0.0.0\"}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects 0.0.0.0 probe_ip");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"probe_ip\":\"not-an-ip\"}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects garbage probe_ip");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"detect\":\"handshake\"}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects handshake on wifi");
    call_op("launch.set", "{\"gates_cfg\":{\"wireguard\":{\"detect\":\"link\"}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects link on wireguard");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"down_ms\":500}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects down_ms < 1000");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"probe_interval_ms\":500}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects probe_interval_ms < 1000");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"probe_timeout_ms\":100}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects probe_timeout_ms < 200");
    call_op("launch.set", "{\"gates_cfg\":{\"wifi\":{\"up_ms\":999999}},\"entries\":[]}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "bad_request") == 0, "rejects up_ms > 300000");

    /* 16 worst-case 32-char entries + full worst-case gates_cfg fit in api_scratch_size() (3840 B)! */
    char big[3500];
    size_t pos = (size_t)snprintf(big, sizeof big,
        "{\"when\":\"meshtastic\",\"gates_cfg\":{"
        "\"wifi\":{\"detect\":\"icmp\",\"probe_ip\":\"255.255.255.255\",\"probe_interval_ms\":300000,\"probe_timeout_ms\":30000,\"up_ms\":300000,\"down_ms\":3600000,\"cooldown_ms\":3600000},"
        "\"wireguard\":{\"detect\":\"handshake\",\"probe_ip\":\"255.255.255.255\",\"probe_interval_ms\":300000,\"probe_timeout_ms\":30000,\"up_ms\":300000,\"down_ms\":3600000,\"cooldown_ms\":3600000}"
        "},\"entries\":[");
    for (int i = 0; i < 16; i++) {
        pos += (size_t)snprintf(big + pos, sizeof big - pos,
            "%s{\"kind\":\"pex\",\"name\":\"mod_%02d_abcdefghijklmnopqrstuvwxy\",\"when\":\"wireguard\",\"enabled\":true,\"stop_on_loss\":true}",
            i ? "," : "", i);
    }
    snprintf(big + pos, sizeof big - pos, "]}");

    call_op("launch.set", big);
    CHECK(g_last_ok, "launch.set accepts 16 worst-case entries + full gates_cfg");
    CHECK(pex_json_len(g_launch_json, "entries") == 16, "saved file has all 16 entries");
    CHECK(pex_json_len(g_last_reply, "file.entries") == 16, "launch.set reply has all 16 entries without truncation");

    s_loaded = false;
    call_op("launch.status", "{}");
    CHECK(g_last_ok, "launch.status ok");
    CHECK(strlen(g_last_reply) < api_scratch_size(), "launch.status fits in api_scratch (3840 B)");
    CHECK(pex_json_len(g_last_reply, "entries") == 16, "launch.status contains all 16 entries");
    char det[16] = "";
    CHECK(pex_json_str(g_last_reply, "gates_cfg.wireguard.detect", det, sizeof det) && strcmp(det, "handshake") == 0,
          "launch.status preserves gates_cfg.wireguard.detect");
}

static void test_launch_now_and_usb_only_fallback(void) {
    /* USB-only / Wi-Fi off board: start-once wifi entry starts when !wifi_bt_hold_base(),
     * while stop_on_loss:true wifi entry strictly requires real wifi_is_up(). */
    reset_all();
    set_file("{\"when\":\"wifi\",\"entries\":["
             "{\"kind\":\"pex\",\"name\":\"once_wifi\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":false},"
             "{\"kind\":\"pex\",\"name\":\"strict_wifi\",\"when\":\"wifi\",\"enabled\":true,\"stop_on_loss\":true},"
             "{\"kind\":\"pex\",\"name\":\"mesh_app\",\"when\":\"meshtastic\",\"enabled\":true},"
             "{\"kind\":\"pex\",\"name\":\"off_app\",\"when\":\"none\",\"enabled\":false}"
             "]}");
    g_wifi_is_up = false;
    g_wifi_hold_base = false; /* Wi-Fi off / grace expired */
    launch_boot();
    at_ms(100);
    launch_poll();
    CHECK(count_rec('S', "once_wifi") == 1, "start-once wifi entry honors legacy boot fallback when wifi off");
    at_ms(2000);
    launch_poll();
    CHECK(count_rec('S', "strict_wifi") == 0, "stop_on_loss wifi entry does NOT start without real Wi-Fi link");

    /* launch.now starts strict_wifi + mesh_app, NEVER off_app, and does NOT immediately self-kill strict_wifi! */
    call_op("launch.now", "{}");
    CHECK(g_last_ok, "launch.now ok");
    at_ms(2100);
    launch_poll();
    CHECK(count_rec('S', "strict_wifi") == 1, "launch.now starts strict_wifi");
    at_ms(3200);
    launch_poll();
    CHECK(count_rec('S', "mesh_app") == 1, "launch.now starts mesh_app");
    CHECK(count_rec('X', "strict_wifi") == 0, "launch.now-started stop_on_loss entry not immediately self-killed");
    CHECK(count_rec('S', "off_app") == 0, "launch.now NEVER starts none entry");
}

int main(void) {
    test_backward_compat_load();
    test_concurrent_triggers_and_ble_settle();
    test_icmp_probing_wifi_and_wg();
    test_stop_on_loss_hysteresis_and_cooldown();
    test_launch_set_gates_cfg_and_capacity();
    test_launch_now_and_usb_only_fallback();

    printf("launch_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
