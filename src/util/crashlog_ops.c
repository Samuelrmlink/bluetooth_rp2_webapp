/*
 * API module "crashlog": crashlog.get, crashlog.set, crashlog.test,
 * crashlog.clear. Registered in src/api/ops.c when CONFIG_SD_CRASHLOG is on.
 */
#include "autoconf.h"

#if CONFIG_SD_CRASHLOG

#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/ops.h"
#include "sd/sd_core.h"
#include "sd/sd_store.h"
#include "util/crashlog.h"

static void format_state_json(char *dst, size_t cap) {
    char cfgj[224];
    crashlog_cfg_json(crashlog_cfg(), cfgj, sizeof cfgj);
    const crashlog_stats_t *st = crashlog_stats();
    const struct sd_pub *pub = sd_pub();
    bool sd_ready = pub && pub->media == LS_MEDIA_OK && !pub->formatting;
    uint64_t free_b = sd_ready ? pub->free_bytes : 0;

    snprintf(dst, cap,
        "{\"config\":%s,\"dir\":\"sd/crash_reports\",\"sd_ready\":%s,"
        "\"sd_free_bytes\":%llu,\"clearing\":%s,\"stats\":{"
        "\"queued\":%lu,\"pending\":%u,\"written\":%lu,\"dropped\":%lu,\"suppressed\":%lu,"
        "\"per_cat\":{\"fault\":%lu,\"wifi\":%lu,\"radio\":%lu,\"wg\":%lu,\"eth\":%lu,\"bt\":%lu,\"usb\":%lu}}}",
        cfgj,
        sd_ready ? "true" : "false",
        (unsigned long long)free_b,
        crashlog_is_clearing() ? "true" : "false",
        (unsigned long)st->queued,
        (unsigned)crashlog_pending_count(),
        (unsigned long)st->written,
        (unsigned long)st->dropped,
        (unsigned long)st->suppressed,
        (unsigned long)st->per_cat[CRASHLOG_CAT_FAULT],
        (unsigned long)st->per_cat[CRASHLOG_CAT_WIFI],
        (unsigned long)st->per_cat[CRASHLOG_CAT_RADIO],
        (unsigned long)st->per_cat[CRASHLOG_CAT_WG],
        (unsigned long)st->per_cat[CRASHLOG_CAT_ETH],
        (unsigned long)st->per_cat[CRASHLOG_CAT_BT],
        (unsigned long)st->per_cat[CRASHLOG_CAT_USB]);
}

static void op_crashlog_get(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char *buf = api_scratch();
    format_state_json(buf, api_scratch_size());
    api_reply_ok(reply, ctx, id, buf);
}

static void op_crashlog_set(const char *params, api_reply_fn reply, void *ctx, long id) {
    const char *why = NULL;
    if (!crashlog_set_from_json(params, &why)) {
        api_reply_err(reply, ctx, id, "bad_request", why ? why : "invalid config");
        return;
    }
    char *buf = api_scratch();
    format_state_json(buf, api_scratch_size());
    api_reply_ok(reply, ctx, id, buf);
}

static void op_crashlog_test(const char *params, api_reply_fn reply, void *ctx, long id) {
    char cat_str[16] = "wifi";
    (void)api_json_str(params, "category", cat_str, sizeof cat_str);
    int cat = crashlog_cat_from_name(cat_str);
    if (cat < 0) {
        api_reply_err(reply, ctx, id, "bad_request",
                      "category must be fault, wifi, radio, wg, eth, bt, or usb");
        return;
    }
    if (!crashlog_test((crashlog_cat_t)cat)) {
        api_reply_err(reply, ctx, id, "busy", "crashlog queue full");
        return;
    }
    const struct sd_pub *pub = sd_pub();
    bool sd_ready = pub && pub->media == LS_MEDIA_OK && !pub->formatting;
    char out[128];
    snprintf(out, sizeof out, "{\"queued\":true,\"category\":\"%s\",\"sd_ready\":%s}",
             crashlog_cat_name((crashlog_cat_t)cat), sd_ready ? "true" : "false");
    api_reply_ok(reply, ctx, id, out);
}

static void op_crashlog_clear(const char *params, api_reply_fn reply, void *ctx, long id) {
    char cat_str[16] = "all";
    (void)api_json_str(params, "category", cat_str, sizeof cat_str);
    int cat = -1;
    if (strcmp(cat_str, "all") != 0) {
        cat = crashlog_cat_from_name(cat_str);
        if (cat < 0) {
            api_reply_err(reply, ctx, id, "bad_request",
                          "category must be all, fault, wifi, radio, wg, eth, bt, or usb");
            return;
        }
    }
    const struct sd_pub *pub = sd_pub();
    if (!pub || pub->media != LS_MEDIA_OK || pub->formatting) {
        api_reply_err(reply, ctx, id, "unavailable", "SD card not ready");
        return;
    }
    crashlog_request_clear(cat);
    char out[96];
    snprintf(out, sizeof out, "{\"clearing\":\"%s\",\"sd_ready\":true}",
             cat < 0 ? "all" : crashlog_cat_name((crashlog_cat_t)cat));
    api_reply_ok(reply, ctx, id, out);
}

static const op_def_t crashlog_ops[] = {
    { "crashlog.get",   op_crashlog_get },
    { "crashlog.set",   op_crashlog_set },
    { "crashlog.test",  op_crashlog_test },
    { "crashlog.clear", op_crashlog_clear },
    { NULL, NULL }
};

const op_module_t op_module_crashlog = {
    .ns = "crashlog", .ops = crashlog_ops, .topics = NULL, .init = NULL
};

#endif /* CONFIG_SD_CRASHLOG */
