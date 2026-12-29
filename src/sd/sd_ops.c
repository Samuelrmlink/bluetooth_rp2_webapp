/*
 * The SD card on the module registry: sd.status (the same JSON as
 * GET /api/sd), plus lightweight push events (`sd.state`, `sd.progress`)
 * emitted from the main loop on mount/unmount/format/bench changes.
 */
#include <stdio.h>
#include <string.h>

#include "api/ops.h"
#include "api/api.h"
#include "autoconf.h"

#if CONFIG_SD
#include "pico/time.h"
#include "sd/sd_api.h"
#include "sd/sd_card.h"
#include "sd/sd_core.h"
#include "sd/sd_status_json.h"
#include "sd/sd_store.h"

static void op_sd_status(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char *buf = api_scratch();
    if (sd_api_status_json(buf, api_scratch_size()) < 0) {
        api_reply_err(reply, ctx, id, "internal", "status too long");
        return;
    }
    api_reply_ok(reply, ctx, id, buf);
}

static void op_sd_remount(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    sd_core_request_remount();
    char *buf = api_scratch();
    if (sd_api_status_json(buf, api_scratch_size()) < 0) {
        api_reply_err(reply, ctx, id, "internal", "status too long");
        return;
    }
    api_reply_ok(reply, ctx, id, buf);
}

static pipe_ref_t s_fmt_origin, s_bench_origin;
static long       s_fmt_rid, s_bench_rid;

static void op_sd_format(const char *params, api_reply_fn reply, void *ctx, long id) {
    char fs[16] = "";
    long cluster = 0;
    if (params) {
        api_json_str(params, "fs", fs, sizeof fs);
        api_json_int(params, "cluster", &cluster);
    }
    struct sd_reply r = {0};
    if (!sd_format_start(fs, cluster > 0 ? (uint32_t)cluster : 0u, &r)) {
        api_reply_err(reply, ctx, id, "sd_error", r.error[0] ? r.error : "format rejected");
        return;
    }
    s_fmt_origin = api_current_pipe();
    s_fmt_rid = id;
    api_reply_ok(reply, ctx, id, "{\"ok\":true}");
}

static void op_sd_bench(const char *params, api_reply_fn reply, void *ctx, long id) {
    long mb = 10;
    if (params) {
        api_json_int(params, "mb", &mb);
    }
    struct sd_reply r = {0};
    if (!sd_bench_start(mb > 0 ? (uint32_t)mb : 10u, &r)) {
        api_reply_err(reply, ctx, id, "sd_error", r.error[0] ? r.error : "bench rejected");
        return;
    }
    s_bench_origin = api_current_pipe();
    s_bench_rid = id;
    api_reply_ok(reply, ctx, id, "{\"ok\":true}");
}

static void op_sd_set_bus(const char *params, api_reply_fn reply, void *ctx, long id) {
    char bus[16] = "";
    bool reboot = false;
    if (params) {
        api_json_str(params, "bus", bus, sizeof bus);
        api_json_bool(params, "reboot", &reboot);
    }
    char err[64] = "";
    if (!sd_card_set_bus_cfg(bus, err, sizeof err)) {
        api_reply_err(reply, ctx, id, "bad_request", err[0] ? err : "cannot set bus");
        return;
    }
    const char *active = sd_card_bus() ? sd_card_bus()->name : "-";
    bool need_reboot = (strcmp(active, bus) != 0);
    if (reboot && need_reboot) {
        api_reboot_in(400);
    }
    char out[160];
    snprintf(out, sizeof out,
             "{\"ok\":true,\"bus\":\"%s\",\"active\":\"%s\",\"reboot_required\":%s,\"rebooting\":%s}",
             bus, active, need_reboot ? "true" : "false", (reboot && need_reboot) ? "true" : "false");
    api_reply_ok(reply, ctx, id, out);
}

static const char *sdf_state_str(int st) {
    static const char *const names[] = { "idle", "running", "done", "error" };
    return names[st & 3];
}

void sd_ops_poll(void) {
    static bool s_init;
    static bool s_present, s_formatting;
    static int s_media, s_fmt_state, s_bench_state;
    static const char *s_fmt_phase;
    static uint32_t s_last_fmt_ms, s_last_bench_ms;

    const struct sd_pub *p = sd_pub();
    struct sd_format_status f;
    struct sd_bench_status b;
    sd_format_get(&f);
    sd_bench_get(&b);

    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (!s_init) {
        s_init = true;
        s_present = p->present;
        s_media = p->media;
        s_formatting = p->formatting;
        s_fmt_state = f.state;
        s_fmt_phase = f.phase;
        s_bench_state = b.state;
        s_last_fmt_ms = now;
        s_last_bench_ms = now;
        return;
    }

    if (p->present != s_present || p->media != s_media || p->formatting != s_formatting) {
        s_present = p->present;
        s_media = p->media;
        s_formatting = p->formatting;
        sd_status_info_t st = {
            .present = p->present,
            .mounted = (p->media == LS_MEDIA_OK),
            .state = sd_card_state(),
            .fs = p->fs ? p->fs : "-",
            .total_bytes = p->total_bytes,
            .free_bytes = p->free_bytes,
        };
        char ev[192];
        if (sd_state_fmt_json(ev, sizeof ev, &st) > 0) {
            api_emit("sd.state", ev);
        }
    }

    bool fmt_changed = (f.state != s_fmt_state) || (f.phase != s_fmt_phase);
    bool fmt_tick = (f.state == SDF_RUNNING) && (uint32_t)(now - s_last_fmt_ms) >= 500u;
    if (fmt_changed || fmt_tick) {
        s_fmt_state = f.state;
        s_fmt_phase = f.phase;
        s_last_fmt_ms = now;
        char err_esc[96];
        api_json_escape(err_esc, sizeof err_esc, f.error);
        char ev[224];
        snprintf(ev, sizeof ev,
                 "{\"kind\":\"format\",\"state\":\"%s\",\"phase\":\"%s\","
                 "\"done\":%lu,\"total\":%lu,\"error\":\"%s\"}",
                 sdf_state_str(f.state), f.phase ? f.phase : "",
                 (unsigned long)f.done, (unsigned long)f.total, err_esc);
        if (pipe_ref_valid(s_fmt_origin)) {
            (void)api_emit_to(s_fmt_origin, s_fmt_rid, "sd.progress", ev);
        } else {
            api_emit("sd.progress", ev);
        }
    }

    bool bench_changed = (b.state != s_bench_state);
    bool bench_tick = (b.state == SDF_RUNNING) && (uint32_t)(now - s_last_bench_ms) >= 500u;
    if (bench_changed || bench_tick) {
        s_bench_state = b.state;
        s_last_bench_ms = now;
        char err_esc[80];
        api_json_escape(err_esc, sizeof err_esc, b.error);
        char ev[224];
        snprintf(ev, sizeof ev,
                 "{\"kind\":\"bench\",\"state\":\"%s\",\"mb\":%lu,\"done_kb\":%lu,"
                 "\"write_kBps\":%lu,\"read_kBps\":%lu,\"error\":\"%s\"}",
                 sdf_state_str(b.state), (unsigned long)b.mb, (unsigned long)b.done_kb,
                 (unsigned long)b.write_kbps, (unsigned long)b.read_kbps, err_esc);
        if (pipe_ref_valid(s_bench_origin)) {
            (void)api_emit_to(s_bench_origin, s_bench_rid, "sd.progress", ev);
        } else {
            api_emit("sd.progress", ev);
        }
    }
}

static const op_def_t sd_ops[] = {
    { "sd.status",  op_sd_status },
    { "sd.remount", op_sd_remount },
    { "sd.format",  op_sd_format },
    { "sd.bench",   op_sd_bench },
    { "sd.set_bus", op_sd_set_bus },
    { NULL, NULL }
};

static const char *const sd_topics[] = { "sd.state", "sd.progress", NULL };

const op_module_t op_module_sd = {
    .ns = "sd", .ops = sd_ops, .topics = sd_topics, .init = NULL
};
#endif
