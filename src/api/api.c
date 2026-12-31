/*
 * The JSON envelope over the WebSocket, and dispatch into the module registry.
 *
 * Three message shapes, and only three:
 *   {"id":17,"op":"sys.info","params":{...}}      request
 *   {"id":17,"ok":true,"result":{...}}            reply
 *   {"id":17,"ok":false,"error":{"code":..,"message":..}}
 *   {"evt":"scan.device","data":{...}}            unsolicited
 *
 * Errors always take that one shape so a client has a single thing to check,
 * rather than a status code AND a body AND a thrown network error.
 *
 * Parsing is a positional scanner, not a JSON library: the inputs are small,
 * flat and machine-generated. EMITTING is where correctness actually matters,
 * because device names and script errors flow outward -- hence api_json_escape,
 * which everything user-supplied must pass through.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <malloc.h>
#include <unistd.h>

#include "api/api.h"
#include "api/topic_mask.h"
#include "util/crumb.h"
#include "util/stackmark.h"
#include "launch.h"
#include "api/ops.h"
#include "fs/fs.h"
#include "fs/fs_migrate.h"
#include "mem/psram.h"
#include "net/http.h"
#include "net/ws.h"
#include "net/cyw43_wait.h"
#include "pico/time.h"
#include "autoconf.h"
#include "net/sntp_time.h"
#if CONFIG_RADIO_ESP_C6
#include "net/esp_c6_spi.h"
#endif
#if CONFIG_NET_HTTP_CLIENT
#include "net/httpc.h"
#endif
#if CONFIG_PEX
#include "pex/pex_gw.h"
#endif
#if CONFIG_LUA_ENABLE
#include "lua/lbind.h"
#include "lua/lrt.h"
#endif

/* One scratch buffer: every caller runs from the single cooperative loop, one
 * at a time, and each fills and consumes it within the call. Static because
 * core0's stack is small and this is on the deepest path it has.
 *
 * Sized to WS_TX_MAX, because this holds the whole framed reply -- envelope
 * plus result. Undersizing it truncates a large result mid-JSON, which reaches
 * the client as a parse error rather than as anything that points at the
 * cause; a scan listing found the edge immediately. */
static char out_buf[WS_TX_MAX];
static char scratch[WS_TX_MAX - 256];

char  *api_scratch(void)      { return scratch; }
size_t api_scratch_size(void) { return sizeof(scratch); }

/* Results must leave room for the envelope around them. */
_Static_assert(WS_TX_MAX >= 1024, "reply buffer too small for a GATT tree");

/* api_json_escape lives in json_escape.c so test/host can link it without the
 * filesystem, the transports and the pico headers this file needs. */

/* Finds "key" at the top level and returns the first byte of its value. */
static const char *json_find(const char *json, const char *key) {
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) {
        return NULL;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

bool api_json_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = json_find(json, key);
    if (!p || *p != '"') {
        return false;
    }
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p != '\\' || !p[1]) {
            out[n++] = *p++;
            continue;
        }
        /* Escapes must be DECODED, not merely skipped over. Storing the
         * character after the backslash raw turns every \n in a Lua source
         * string into a literal 'n', which produces a syntax error on line 1
         * and nothing that points at the cause. */
        p++;
        switch (*p) {
            case 'n':  out[n++] = '\n'; p++; break;
            case 't':  out[n++] = '\t'; p++; break;
            case 'r':  out[n++] = '\r'; p++; break;
            case 'b':  out[n++] = '\b'; p++; break;
            case 'f':  out[n++] = '\f'; p++; break;
            case '"':  out[n++] = '"';  p++; break;
            case '\\': out[n++] = '\\'; p++; break;
            case '/':  out[n++] = '/';  p++; break;
            case 'u': {
                /* Require 4 valid hex digits before advancing p += 5 so a
                 * truncated escape like "\u1" never jumps past the NUL. */
                unsigned cp = 0;
                int ok = 1;
                for (int k = 1; k <= 4; k++) {
                    char c = p[k];
                    if (c >= '0' && c <= '9') cp = (cp << 4) | (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') cp = (cp << 4) | (unsigned)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') cp = (cp << 4) | (unsigned)(c - 'A' + 10);
                    else { ok = 0; break; }
                }
                if (ok) {
                    p += 5;
                    out[n++] = (cp < 0x80) ? (char)cp : '?';
                } else {
                    out[n++] = *p++;
                }
                break;
            }
            default: out[n++] = *p++; break;
        }
    }
    out[n] = 0;
    return *p == '"';
}

bool api_json_int(const char *json, const char *key, long *out) {
    const char *p = json_find(json, key);
    if (!p) {
        return false;
    }
    char *end;
    long v = strtol(p, &end, 0);
    if (end == p) {
        return false;
    }
    *out = v;
    return true;
}

bool api_json_bool(const char *json, const char *key, bool *out) {
    const char *p = json_find(json, key);
    if (!p) {
        return false;
    }
    if (strncmp(p, "true", 4) == 0)  { *out = true;  return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

/* The params object, or "{}" -- so op handlers never have to null-check. */
const char *api_json_params(const char *json) {
    const char *p = json ? json_find(json, "params") : NULL;
    return (p && *p == '{') ? p : "{}";
}

static const char *params_of(const char *json) {
    return api_json_params(json);
}

bool api_parse_sub_params(const char *params, bool is_unsub, uint16_t cur_mask, uint16_t *out_mask) {
    if (!out_mask) { return false; }
    if (!params) { params = "{}"; }

    long num_mask = 0;
    bool has_mask = api_json_int(params, "mask", &num_mask);

    const char *tp = json_find(params, "topics");
    bool has_topics = false;
    uint16_t topics_mask = 0;
    if (tp && *tp == '[') {
        const char *end = strchr(tp, ']');
        if (!end) { return false; }
        topics_mask = topic_mask_parse_array(tp, (size_t)(end - tp + 1));
        has_topics = true;
    }

    if (is_unsub) {
        if (!has_mask && !has_topics) { return false; }
        uint16_t clr = 0;
        if (has_mask)   { clr |= (uint16_t)((uint32_t)num_mask & TOPIC_MASK_ALL); }
        if (has_topics) { clr |= (uint16_t)(topics_mask & TOPIC_MASK_ALL); }
        *out_mask = (uint16_t)(cur_mask & ~clr & TOPIC_MASK_ALL);
        return true;
    }

    bool add = false;
    (void)api_json_bool(params, "add", &add);
    bool replace = false;
    if (api_json_bool(params, "replace", &replace) && replace) {
        add = false;
    }

    if (!has_mask && !has_topics) {
        *out_mask = (uint16_t)(cur_mask & TOPIC_MASK_ALL);
        return true;
    }

    uint16_t req = 0;
    if (has_mask)   { req |= (uint16_t)((uint32_t)num_mask & TOPIC_MASK_ALL); }
    if (has_topics) { req |= (uint16_t)(topics_mask & TOPIC_MASK_ALL); }
    *out_mask = add ? (uint16_t)((cur_mask | req) & TOPIC_MASK_ALL)
                    : (uint16_t)(req & TOPIC_MASK_ALL);
    return true;
}

void api_reply_ok(api_reply_fn reply, void *ctx, long id, const char *result_json) {
    snprintf(out_buf, sizeof(out_buf), "{\"id\":%ld,\"ok\":true,\"result\":%s}",
             id, result_json && *result_json ? result_json : "null");
    reply(out_buf, ctx);
}

void api_reply_err(api_reply_fn reply, void *ctx, long id, const char *code, const char *msg) {
    char esc[256];
    api_json_escape(esc, sizeof(esc), msg ? msg : "");
    snprintf(out_buf, sizeof(out_buf),
             "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             id, code, esc);
    reply(out_buf, ctx);
}

/* central.c defines this when BLE is linked. A profile telemetry report is
 * the host-visible end of an application handshake. On a build with no LE
 * central the symbol stays null. */
void le_on_profile_telemetry(const char *topic, const char *json) __attribute__((weak));
void gatt_server_ws_emit_masked(uint16_t topic_bit, const char *line) __attribute__((weak));
void gatt_server_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line) __attribute__((weak));
void gatt_server_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line) __attribute__((weak));
uint16_t gatt_server_ws_any_sub_mask(void) __attribute__((weak));
bool gatt_server_ws_any_wants_pex(int mod_slot, int ev_id) __attribute__((weak));
void gatt_server_ws_rebind_all_subs(void) __attribute__((weak));
bool gatt_server_ws_send_to_pipe(pipe_ref_t ref, const char *line) __attribute__((weak));
bool ble_ws_get_sub_mask(api_reply_fn reply, void *ctx, uint16_t *out) __attribute__((weak));
bool ble_ws_set_sub_mask(api_reply_fn reply, void *ctx, uint16_t mask) __attribute__((weak));
pipe_sub_t *ble_ws_pipe_sub(api_reply_fn reply, void *ctx) __attribute__((weak));
pipe_ref_t ble_ws_pipe_ref(api_reply_fn reply, void *ctx) __attribute__((weak));
void serial_ws_emit_masked(uint16_t topic_bit, const char *line) __attribute__((weak));
void serial_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line) __attribute__((weak));
void serial_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line) __attribute__((weak));
uint16_t serial_ws_any_sub_mask(void) __attribute__((weak));
bool serial_ws_any_wants_pex(int mod_slot, int ev_id) __attribute__((weak));
void serial_ws_rebind_all_subs(void) __attribute__((weak));
bool serial_ws_send_to_pipe(pipe_ref_t ref, const char *line) __attribute__((weak));
bool serial_ws_get_sub_mask(void *ctx, uint16_t *out) __attribute__((weak));
bool serial_ws_set_sub_mask(void *ctx, uint16_t mask) __attribute__((weak));
pipe_sub_t *serial_ws_pipe_sub(void *ctx) __attribute__((weak));
pipe_ref_t serial_ws_pipe_ref(void *ctx) __attribute__((weak));
uint16_t lua_pipe_any_sub_mask(void) __attribute__((weak));
bool lua_pipe_any_wants_pex(int mod_slot, int ev_id) __attribute__((weak));
void lua_pipe_rebind_all_subs(void) __attribute__((weak));
void lua_pipe_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *topic, const char *json) __attribute__((weak));
void lua_pipe_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *topic, const char *json) __attribute__((weak));
void lua_pipe_emit_raw_core(uint16_t core_bit, pipe_rate_t rate, const char *line) __attribute__((weak));
bool lua_pipe_send_to_pipe(pipe_ref_t ref, const char *line) __attribute__((weak));
pipe_sub_t *lua_pipe_sub_for_ref(pipe_ref_t ref) __attribute__((weak));

static pipe_ref_t s_cur_pipe;
static long       s_cur_rpc_id;

pipe_ref_t api_current_pipe(void) { return s_cur_pipe; }
long api_current_rpc_id(void) { return s_cur_rpc_id; }

static pipe_ref_t resolve_pipe_ref(api_reply_fn reply, void *ctx) {
    pipe_ref_t r = http_conn_pipe_ref(ctx);
    if (pipe_ref_valid(r)) { return r; }
    if (serial_ws_pipe_ref) {
        r = serial_ws_pipe_ref(ctx);
        if (pipe_ref_valid(r)) { return r; }
    }
    if (ble_ws_pipe_ref) {
        r = ble_ws_pipe_ref(reply, ctx);
        if (pipe_ref_valid(r)) { return r; }
    }
    pipe_ref_t none = {0, 0, 0, 0};
    return none;
}

static pipe_sub_t *client_pipe_sub(api_reply_fn reply, void *ctx) {
    if (s_cur_pipe.kind == PIPE_KIND_LUA && lua_pipe_sub_for_ref) {
        pipe_sub_t *ls = lua_pipe_sub_for_ref(s_cur_pipe);
        if (ls) { return ls; }
    }
    pipe_sub_t *s = http_conn_pipe_sub(ctx);
    if (s) { return s; }
    if (serial_ws_pipe_sub) {
        s = serial_ws_pipe_sub(ctx);
        if (s) { return s; }
    }
    if (ble_ws_pipe_sub) {
        s = ble_ws_pipe_sub(reply, ctx);
        if (s) { return s; }
    }
    return NULL;
}

static uint16_t any_client_sub_mask(void) {
    uint16_t m = http_any_sub_mask();
    if (gatt_server_ws_any_sub_mask) { m |= gatt_server_ws_any_sub_mask(); }
    if (serial_ws_any_sub_mask)      { m |= serial_ws_any_sub_mask(); }
    if (lua_pipe_any_sub_mask)       { m |= lua_pipe_any_sub_mask(); }
    return m;
}

bool api_any_wants_pex(int mod_slot, int ev_id) {
    if (mod_slot < 0) { return false; }
    if (http_any_wants_pex(mod_slot, ev_id)) { return true; }
    if (gatt_server_ws_any_wants_pex && gatt_server_ws_any_wants_pex(mod_slot, ev_id)) { return true; }
    if (serial_ws_any_wants_pex && serial_ws_any_wants_pex(mod_slot, ev_id)) { return true; }
    if (lua_pipe_any_wants_pex && lua_pipe_any_wants_pex(mod_slot, ev_id)) { return true; }
    return false;
}

void api_rebind_all_subs(void) {
    http_rebind_all_subs();
    if (gatt_server_ws_rebind_all_subs) { gatt_server_ws_rebind_all_subs(); }
    if (serial_ws_rebind_all_subs)      { serial_ws_rebind_all_subs(); }
    if (lua_pipe_rebind_all_subs)       { lua_pipe_rebind_all_subs(); }
}

static uint16_t client_get_sub_mask(api_reply_fn reply, void *ctx) {
    pipe_sub_t *s = client_pipe_sub(reply, ctx);
    if (s) { return s->core_mask; }
    uint16_t m = 0;
    if (http_conn_get_sub_mask(ctx, &m)) { return m; }
    if (serial_ws_get_sub_mask && serial_ws_get_sub_mask(ctx, &m)) { return m; }
    if (ble_ws_get_sub_mask && ble_ws_get_sub_mask(reply, ctx, &m)) { return m; }
    return 0;
}

bool api_send_line_to(pipe_ref_t origin, const char *line) {
    if (!pipe_ref_valid(origin) || !line || !line[0]) { return false; }
    switch (origin.kind) {
    case PIPE_KIND_WS:
        return http_send_to_pipe(origin, line);
    case PIPE_KIND_SERIAL:
        return serial_ws_send_to_pipe ? serial_ws_send_to_pipe(origin, line) : false;
    case PIPE_KIND_BLE:
        return gatt_server_ws_send_to_pipe ? gatt_server_ws_send_to_pipe(origin, line) : false;
    case PIPE_KIND_LUA:
        return lua_pipe_send_to_pipe ? lua_pipe_send_to_pipe(origin, line) : false;
    default:
        return false;
    }
}

bool api_emit_to(pipe_ref_t origin, long rid, const char *topic, const char *json) {
    if (!pipe_ref_valid(origin) || !topic || !topic[0]) { return false; }
    int n;
    if (rid != 0) {
        n = snprintf(out_buf, sizeof(out_buf), "{\"evt\":\"%s\",\"rid\":%ld,\"data\":%s}",
                     topic, rid, json ? json : "null");
    } else {
        n = snprintf(out_buf, sizeof(out_buf), "{\"evt\":\"%s\",\"data\":%s}",
                     topic, json ? json : "null");
    }
    if (n < 0 || (size_t)n >= sizeof(out_buf)) {
        return false;
    }
    return api_send_line_to(origin, out_buf);
}

void api_emit_raw_slow(uint16_t topic_bit, const char *line) {
    if (!line || !line[0] || !topic_bit) { return; }
    if (gatt_server_ws_emit_core) {
        gatt_server_ws_emit_core(topic_bit, PIPE_RATE_STATE, line);
    } else if (gatt_server_ws_emit_masked) {
        gatt_server_ws_emit_masked(topic_bit, line);
    }
    if (serial_ws_emit_core) {
        serial_ws_emit_core(topic_bit, PIPE_RATE_STATE, line);
    } else if (serial_ws_emit_masked) {
        serial_ws_emit_masked(topic_bit, line);
    }
    if (lua_pipe_emit_raw_core) {
        lua_pipe_emit_raw_core(topic_bit, PIPE_RATE_STATE, line);
    }
}

void api_emit_raw(const char *line) {
    if (!line || !line[0]) { return; }
    uint16_t bit = topic_mask_from_json(line, strlen(line));
    if (!bit) { return; }
    if ((any_client_sub_mask() & bit) == 0) { return; }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    (void)http_broadcast_core_drops(bit, PIPE_RATE_STATE, now, line);
    api_emit_raw_slow(bit, line);
}

static pipe_rate_t core_bit_default_rate(uint16_t core_bit) {
    for (unsigned i = 0; i < TOPIC_COUNT; i++) {
        if (core_bit & (1u << i)) {
            return topic_mask_idx_is_high_rate(i) ? PIPE_RATE_HIGH : PIPE_RATE_STATE;
        }
    }
    return PIPE_RATE_STATE;
}

int api_emit_core_status(uint16_t core_bit, pipe_rate_t rate, const char *topic, const char *json) {
    if (le_on_profile_telemetry) { le_on_profile_telemetry(topic, json); }
    if (!core_bit || (any_client_sub_mask() & core_bit) == 0) { return 0; }
    int n = snprintf(out_buf, sizeof(out_buf), "{\"evt\":\"%s\",\"data\":%s}",
                     topic, json ? json : "null");
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (n < 0 || (size_t)n >= sizeof(out_buf)) {
        if ((any_client_sub_mask() & TOPIC_BIT_LOG) == 0) { return 1; }
        snprintf(out_buf, sizeof(out_buf),
                 "{\"evt\":\"log\",\"data\":{\"level\":\"error\",\"message\":"
                 "\"event %s dropped: %d bytes exceeds the frame buffer\"}}", topic, n);
        (void)http_broadcast_core_drops(TOPIC_BIT_LOG, PIPE_RATE_STATE, now, out_buf);
        api_emit_raw_slow(TOPIC_BIT_LOG, out_buf);
        return 1;
    }
    int drops = http_broadcast_core_drops(core_bit, rate, now, out_buf);
    if (gatt_server_ws_emit_core) { gatt_server_ws_emit_core(core_bit, rate, out_buf); }
    if (serial_ws_emit_core)      { serial_ws_emit_core(core_bit, rate, out_buf); }
    if (lua_pipe_emit_core)       { lua_pipe_emit_core(core_bit, rate, topic, json); }
    return drops;
}

int api_emit_pex_status(int mod_slot, int ev_id, pipe_rate_t rate, const char *topic, const char *json) {
    if (le_on_profile_telemetry) { le_on_profile_telemetry(topic, json); }
    if (mod_slot < 0 || !api_any_wants_pex(mod_slot, ev_id)) { return 0; }
    int n = snprintf(out_buf, sizeof(out_buf), "{\"evt\":\"%s\",\"data\":%s}",
                     topic, json ? json : "null");
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (n < 0 || (size_t)n >= sizeof(out_buf)) {
        if ((any_client_sub_mask() & TOPIC_BIT_LOG) == 0) { return 1; }
        snprintf(out_buf, sizeof(out_buf),
                 "{\"evt\":\"log\",\"data\":{\"level\":\"error\",\"message\":"
                 "\"event %s dropped: %d bytes exceeds the frame buffer\"}}", topic, n);
        (void)http_broadcast_core_drops(TOPIC_BIT_LOG, PIPE_RATE_STATE, now, out_buf);
        api_emit_raw_slow(TOPIC_BIT_LOG, out_buf);
        return 1;
    }
    int drops = http_broadcast_pex_drops(mod_slot, ev_id, rate, now, out_buf);
    if (gatt_server_ws_emit_pex) { gatt_server_ws_emit_pex(mod_slot, ev_id, rate, out_buf); }
    if (serial_ws_emit_pex)      { serial_ws_emit_pex(mod_slot, ev_id, rate, out_buf); }
    if (lua_pipe_emit_pex)       { lua_pipe_emit_pex(mod_slot, ev_id, rate, topic, json); }
    return drops;
}

int api_emit_status(const char *topic, const char *json) {
    uint16_t bit = topic_mask_bit(topic);
    return api_emit_core_status(bit, core_bit_default_rate(bit), topic, json);
}

void api_emit(const char *topic, const char *json) {
    (void)api_emit_status(topic, json);
}

void api_dispatch_op(pipe_ref_t origin, const char *op, const char *params,
                     api_reply_fn reply, void *ctx, long id) {
    if (!op || !op[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "missing \"op\"");
        return;
    }
    if (!params || !params[0]) { params = "{}"; }

    pipe_ref_t prev_pipe = s_cur_pipe;
    long prev_id = s_cur_rpc_id;
    s_cur_pipe = origin;
    s_cur_rpc_id = id;

    const op_def_t *def = ops_lookup(op);
    if (def) {
        def->fn(params, reply, ctx, id);
        s_cur_pipe = prev_pipe;
        s_cur_rpc_id = prev_id;
        return;
    }
#if CONFIG_PEX
    /* Native modules register ops on the bus. This stays outside the Lua
     * block: a no-Lua image still runs printer_hub and the other PEX apps,
     * and their ops have to answer. */
    if (pex_gw_dispatch(op, params, reply, ctx, id)) {
        s_cur_pipe = prev_pipe;
        s_cur_rpc_id = prev_id;
        return;
    }
#endif
#if CONFIG_LUA_ENABLE
    /* A script may have registered this name. Built-ins are checked first, and
     * ops.register refuses to shadow one, so a client can trust that sys.info
     * always means what the firmware says it means. */
    if (lbind_dispatch(op, params, reply, ctx, id)) {
        s_cur_pipe = prev_pipe;
        s_cur_rpc_id = prev_id;
        return;
    }
#endif
    s_cur_pipe = prev_pipe;
    s_cur_rpc_id = prev_id;
    api_reply_err(reply, ctx, id, "unknown_op", op);
}

void api_handle_text(const char *text, api_reply_fn reply, void *ctx) {
    long id = 0;
    (void)api_json_int(text, "id", &id);

    char op[48];
    if (!api_json_str(text, "op", op, sizeof(op))) {
        api_reply_err(reply, ctx, id, "bad_request", "missing \"op\"");
        return;
    }

    api_dispatch_op(resolve_pipe_ref(reply, ctx), op, params_of(text), reply, ctx, id);
}

/* ---- sys.* : the one module that is always present ---------------------- */

/* sys.reboot: answer first, then reboot from the main loop half a second
 * later (api_reboot_due), so the reply and a sys.rebooting event reach every
 * client before the link goes. The reset itself is ota_reboot's, which
 * powers the radio down first (see ota_slot.c). */
static uint32_t s_reboot_at_ms;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void op_sys_reboot(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    s_reboot_at_ms = now_ms() + 500;
    if (!s_reboot_at_ms) { s_reboot_at_ms = 1; }
    api_reply_ok(reply, ctx, id, "{\"rebooting\":true,\"in_ms\":500}");
    api_emit("sys.rebooting", "{}");
}

void api_reboot_in(uint32_t ms) {
    s_reboot_at_ms = now_ms() + ms;
    if (!s_reboot_at_ms) { s_reboot_at_ms = 1; }
}

bool api_reboot_due(void) {
    return s_reboot_at_ms && (int32_t)(now_ms() - s_reboot_at_ms) >= 0;
}

/* What stopped the previous boot (src/util/crumb.h): the main-loop stage,
 * the last few deep breadcrumbs, and a HardFault's frame and status. */
static void op_sys_fault(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char r[900];
    crumb_report_json(r, sizeof r);
    api_reply_ok(reply, ctx, id, r);
}

static void op_sys_info(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char mods[512];
    ops_modules_json(mods, sizeof(mods));
    char fsj[256];
    fs_migrate_json(fsj, sizeof fsj);
    /* The Lua arena by lifetime (lrt_mem_json): both sides and the gap,
     * the short-term scratches. */
    char memj[400] = "null";
#if CONFIG_LUA_ENABLE
    lrt_mem_json(memj, sizeof memj);
#endif
    /* The HTTP client and the pool its requests and TLS live in. Without Lua
     * this is the only place it is visible (lhttp's stats need a script). */
    char httpcj[240] = "null";
#if CONFIG_NET_HTTP_CLIENT
    {
        httpc_stats_t hs;
        httpc_stats(&hs);
        snprintf(httpcj, sizeof httpcj,
                 "{\"requests\":%lu,\"failures\":%lu,\"tls_now\":%lu,\"pool_size\":%lu,"
                 "\"pool_used\":%lu,\"pool_peak\":%lu,\"pool_largest_free\":%lu,"
                 "\"pool_fails\":%lu,\"tls_waits\":%lu,\"tls_alloc_fails\":%lu}",
                 (unsigned long)hs.requests, (unsigned long)hs.failures, (unsigned long)hs.tls_now,
                 (unsigned long)hs.pool_size, (unsigned long)hs.pool_used, (unsigned long)hs.pool_peak,
                 (unsigned long)hs.pool_largest_free, (unsigned long)hs.pool_fails,
                 (unsigned long)hs.tls_waits, (unsigned long)hs.tls_alloc_fails);
    }
#endif
    /* The wall clock (SNTP): TLS checks certificate dates only once it is set. */
    char timej[128];
    snprintf(timej, sizeof timej, "{\"valid\":%s,\"unix\":%lld,\"server\":\"%s\"}",
             sntp_time_valid() ? "true" : "false", (long long)sntp_time_unix(), sntp_time_server());
    char psramj[256];
    psram_info_json(psramj, sizeof psramj);
#if CONFIG_RADIO_ESP_C6
    char c6j[184];
    esp_c6_spi_health_json(c6j, sizeof c6j);
#endif
    int has_assets = (fs_stat("index.html.gz", NULL) || fs_stat("index.html", NULL)) ? 1 : 0;
#ifndef BTGW_VERSION_STR
#define BTGW_VERSION_STR "dev"
#endif
#ifndef BTGW_ARCH_STR
#if defined(__riscv)
#define BTGW_ARCH_STR "rp2350-riscv"
#elif defined(PICO_RP2350) && PICO_RP2350
#define BTGW_ARCH_STR "rp2350-arm"
#elif defined(PICO_RP2040) && PICO_RP2040
#define BTGW_ARCH_STR "rp2040"
#else
#define BTGW_ARCH_STR "unknown"
#endif
#endif
#ifndef BTGW_CPU_STR
#if defined(__riscv)
#define BTGW_CPU_STR "Hazard3 RV32IMAC"
#elif defined(PICO_RP2350) && PICO_RP2350
#define BTGW_CPU_STR "Cortex-M33"
#elif defined(PICO_RP2040) && PICO_RP2040
#define BTGW_CPU_STR "Cortex-M0+"
#else
#define BTGW_CPU_STR "unknown"
#endif
#endif
#ifndef BTGW_PEX_ARCH_STR
#define BTGW_PEX_ARCH_STR ""
#endif
#ifndef BTGW_BUILD_NUMBER
#define BTGW_BUILD_NUMBER BTGW_VERSION_STR "-" BTGW_ARCH_STR
#endif
#ifndef BTGW_GIT_SHA_STR
#define BTGW_GIT_SHA_STR ""
#endif
#ifndef BTGW_GIT_BRANCH_STR
#define BTGW_GIT_BRANCH_STR ""
#endif
#ifndef BTGW_BUILD_DATE_STR
#define BTGW_BUILD_DATE_STR __DATE__ " " __TIME__
#endif
#ifndef BTGW_COMPILER_STR
#define BTGW_COMPILER_STR ""
#endif
#ifndef BTGW_SDK_STR
#define BTGW_SDK_STR ""
#endif
#ifndef BTGW_BUILD_TYPE_STR
#define BTGW_BUILD_TYPE_STR ""
#endif
    snprintf(scratch, sizeof(scratch),
             "{\"firmware\":\"bluetooth_rp2_webapp\",\"board\":\"%s\",\"arch\":\"%s\",\"version\":\"%s\","
             "\"build_number\":\"%s\",\"build\":{\"number\":\"%s\",\"arch\":\"%s\",\"cpu\":\"%s\","
             "\"pex_arch\":\"%s\",\"git\":\"%s\",\"branch\":\"%s\",\"date\":\"%s\","
             "\"compiler\":\"%s\",\"sdk\":\"%s\",\"type\":\"%s\"},\"uptime_ms\":%lu,"
             "\"assets\":%d,\"watchdog_reboot\":%s,\"safe_mode\":%s,\"radio_wait_max_us\":%lu,"
             "\"radio_wait_max_at_ms\":%lu,\"radio_wait_max_asked_us\":%lu,"
             "\"radio_wait_usb_max_us\":%lu,\"radio_wait_total_ms\":%lu,"
#if CONFIG_OTA || CONFIG_OTA_RP2040
             "\"smp_max\":700,"
#endif
             "\"transports\":[\"le\"%s],\"clients\":%d,\"modules\":%s,"
             "\"events\":[\"fs.changed\",\"sys.sub\",\"sys.ping\""
#if CONFIG_PEX
             ",\"pex.changed\""
#endif
#if CONFIG_LUA_ENABLE
             ",\"script.changed\""
#endif
#if CONFIG_SD
             ",\"sd.state\",\"sd.progress\""
#endif
#if CONFIG_IO_PINS && CONFIG_IO_ADC
             ",\"adc.read_all\""
#endif
             "],"
             "\"last_crumb\":%lu,\"last_fault_pc\":%lu,\"stack_max\":%lu,\"fs\":%s,\"lua_mem\":%s,\"httpc\":%s,\"time\":%s,\"psram\":%s"
#if CONFIG_RADIO_ESP_C6
             ",\"c6\":%s"
#endif
             "}",
             PICO_BOARD,
             BTGW_ARCH_STR,
             BTGW_VERSION_STR,
             BTGW_BUILD_NUMBER,
             BTGW_BUILD_NUMBER,
             BTGW_ARCH_STR,
             BTGW_CPU_STR,
             BTGW_PEX_ARCH_STR,
             BTGW_GIT_SHA_STR,
             BTGW_GIT_BRANCH_STR,
             BTGW_BUILD_DATE_STR,
             BTGW_COMPILER_STR,
             BTGW_SDK_STR,
             BTGW_BUILD_TYPE_STR,
             (unsigned long)to_ms_since_boot(get_absolute_time()),
             has_assets,
             /* The previous boot's loop stopped running. Reported here
              * because a device reached over WireGuard has no RTT, and a
              * wedge that silently reboots is a wedge nobody learns about. */
             boot_after_watchdog ? "true" : "false",
             launch_safe_mode() ? "true" : "false",
             /* The one wedge seen was inside the cyw43 ioctl wait. A single
              * wait of more than a few ms means the radio stopped answering,
              * which is the shape of that failure. */
             (unsigned long)cyw43_wait_max_us(),
             (unsigned long)cyw43_wait_max_at_ms(),
             (unsigned long)cyw43_wait_max_asked_us(),
             (unsigned long)cyw43_wait_usb_max_us(),
             (unsigned long)(cyw43_wait_total_us() / 1000u),
#if CONFIG_BT_CLASSIC_NAP
             ",\"classic\",\"bnep\"",
#elif CONFIG_BT_CLASSIC
             ",\"classic\"",
#else
             "",
#endif
             http_client_count(), mods,
             /* Where the previous boot's loop was when it stopped, and the PC
              * of a HardFault if that is what stopped it (src/util/crumb.h). */
             (unsigned long)crumb_last, (unsigned long)crumb_last_fault_pc,
             /* core0's deepest stack use since boot (util/stackmark.h). */
             (unsigned long)stackmark_max_used(),
             /* The mounted LittleFS, its migration (fs_migrate.h) and the
              * PEX partition it makes room for. */
             fsj, memj, httpcj, timej, psramj
#if CONFIG_RADIO_ESP_C6
             , c6j
#endif
             );
    api_reply_ok(reply, ctx, id, scratch);
}

/* sys.secret_put -- write cfg/<name>.json in one call.
 *
 * A convenience, NOT a security boundary. cfg/ is readable through the
 * ordinary filesystem API, so PUT /api/fs/cfg/<name>.json does the same job;
 * this exists because provisioning from a websocket session that is already
 * open is easier than opening an HTTP connection to do one write, and because
 * it validates the name rather than trusting a path.
 *
 * What protects a credential here is that cfg/ is git-ignored, not that the
 * device withholds it. The device is trusted; the repository is the thing
 * that must never see an account id or a private key.
 *
 * It follows script.stage's precedent in writing flash straight from the
 * WebSocket handler -- that is already how a staged script is persisted, and
 * provisioning happens once, not per frame.
 *
 * The reply reports the length and not the content, because a reply goes to
 * every client on the socket and there is no reason to broadcast it. */
static void op_sys_secret_put(const char *params, api_reply_fn reply, void *ctx,
                              long id) {
    char name[32];
    if (!api_json_str(params, "name", name, sizeof(name))) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"name\"");
        return;
    }
    /* The name becomes a path, so it may be a bare identifier and nothing
     * else -- no separator, no dot, no traversal. */
    for (const char *q = name; *q; q++) {
        bool ok = (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                  (*q >= '0' && *q <= '9') || *q == '_' || *q == '-';
        if (!ok) {
            api_reply_err(reply, ctx, id, "bad_request",
                          "name must be letters, digits, underscore or dash");
            return;
        }
    }
    if (!name[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "empty name");
        return;
    }

    char *body = api_scratch();
    size_t body_cap = api_scratch_size();
    if (body_cap > 1024u) body_cap = 1024u;
    if (!api_json_str(params, "body", body, body_cap)) {
        api_reply_err(reply, ctx, id, "bad_request",
                      "need \"body\" (the file contents, as a JSON string)");
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "cfg/%s.json", name);
    size_t len = strlen(body);
    if (fs_begin_write(path) < 0) {
        api_reply_err(reply, ctx, id, "write_failed", "filesystem busy or unwritable");
        return;
    }
    if (fs_write((const uint8_t *)body, len) < 0 || fs_end_write() < 0) {
        api_reply_err(reply, ctx, id, "write_failed", "write failed");
        return;
    }
    char r[96];
    snprintf(r, sizeof(r), "{\"stored\":\"%s\",\"bytes\":%u,\"readable\":false}",
             path, (unsigned)len);
    api_reply_ok(reply, ctx, id, r);
}

static void op_sys_services(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool compact = false;
    (void)api_json_bool(params, "compact", &compact);
    char *buf = api_scratch();
    size_t cap = api_scratch_size();
    pipe_catalog_format_json(compact, buf, cap);
    api_reply_ok(reply, ctx, id, buf);
}

static void op_sys_sub_common(const char *params, api_reply_fn reply, void *ctx,
                              long id, bool is_unsub) {
    pipe_sub_t *sub = client_pipe_sub(reply, ctx);
    pipe_sub_t tmp;
    if (!sub) {
        pipe_sub_reset(&tmp);
        sub = &tmp;
    }
    if (!pipe_sub_apply_json(sub, params, is_unsub)) {
        api_reply_err(reply, ctx, id, "bad_request", "invalid subscription params");
        return;
    }
    char *r = api_scratch();
    pipe_sub_format_json(sub, r, api_scratch_size());
    api_reply_ok(reply, ctx, id, r);
}

static void op_sys_sub(const char *params, api_reply_fn reply, void *ctx, long id) {
    op_sys_sub_common(params, reply, ctx, id, false);
}

static void op_sys_unsub(const char *params, api_reply_fn reply, void *ctx, long id) {
    op_sys_sub_common(params, reply, ctx, id, true);
}

static void op_sys_ping(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char r[128];
    snprintf(r, sizeof(r), "{\"uptime_ms\":%lu,\"dropped\":%lu,\"sub_mask\":%u,\"rev\":%lu}",
             (unsigned long)to_ms_since_boot(get_absolute_time()),
             (unsigned long)http_conn_dropped(ctx),
             (unsigned)client_get_sub_mask(reply, ctx),
             (unsigned long)pipe_catalog_rev());
    api_reply_ok(reply, ctx, id, r);
}

static void op_sys_mem(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    extern char __StackLimit;
    char *brk = (char *)sbrk(0);
    size_t top = (brk != (char *)-1 && brk < &__StackLimit) ? (size_t)(&__StackLimit - brk) : 0u;
    struct mallinfo mi = mallinfo();
    unsigned long heap_free = (unsigned long)(top + (size_t)mi.fordblks);
    psram_stats_t ps;
    psram_stats(&ps);
    char r[160];
    snprintf(r, sizeof(r),
             "{\"heap_free\":%lu,\"psram_free\":%lu,\"stack_max\":%lu}",
             heap_free,
             (unsigned long)(ps.present ? ps.free : 0u),
             (unsigned long)stackmark_max_used());
    api_reply_ok(reply, ctx, id, r);
}

static const op_def_t sys_ops[] = {
    { "sys.info", op_sys_info },
    { "sys.mem", op_sys_mem },
    { "sys.fault", op_sys_fault },
    { "sys.reboot", op_sys_reboot },
    { "sys.secret_put", op_sys_secret_put },
    { "sys.services", op_sys_services },
    { "sys.sub", op_sys_sub },
    { "sys.unsub", op_sys_unsub },
    { "sys.ping", op_sys_ping },
    { NULL, NULL }
};

static const char *const sys_topics[] = { "hello", "log", "sys.rebooting", NULL };

const op_module_t op_module_sys = {
    .ns = "sys", .ops = sys_ops, .topics = sys_topics, .init = NULL
};
