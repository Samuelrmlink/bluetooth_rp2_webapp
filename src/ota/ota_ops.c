/*
 * ota.status -- the human-readable side of the OTA machinery, for the web
 * UI and wsapi. Uploads themselves go over SMP (tools/ota_release.py and
 * smpmgr), not through here.
 */
#include <stdio.h>
#include <string.h>
#include "autoconf.h"
#include "api/api.h"
#include "api/ops.h"
#if CONFIG_RADIO_ESP_C6
#include "net/esp_c6_spi.h"
#endif
#include "net/http.h"
#include "net/ws_link.h"
#include "ota/ota_slot.h"
#include "ota/smp.h"

bool img_mgmt_test_armed(void);
bool img_mgmt_upload_active(uint32_t *off, uint32_t *len);
int img_mgmt_slot_check(int which);
bool img_mgmt_slot_file_hash(int which, uint8_t out[32]);

typedef struct {
    api_reply_fn reply;
    void        *ctx;
    long         id;
    uint32_t     ws_epoch;
} smp_call_ctx_t;

static smp_call_ctx_t s_smp_call;
static bool s_smp_call_busy;

static void smp_call_done(void *vctx, const uint8_t *rsp, size_t rsp_len) {
    smp_call_ctx_t *sc = (smp_call_ctx_t *)vctx;
    api_reply_fn reply = sc->reply;
    void *ctx = sc->ctx;
    long id = sc->id;
    uint32_t epoch = sc->ws_epoch;
    s_smp_call_busy = false;

    if (epoch != 0 && !http_conn_live(ctx, epoch)) {
        return;
    }
    if (rsp_len == 0) {
        api_reply_err(reply, ctx, id, "bad_frame", "no smp response");
        return;
    }
    char *out = api_scratch();
    size_t cap = api_scratch_size();
    const char *prefix = "{\"frame\":\"";
    const size_t plen = 10;
    if (cap <= plen + 4) {
        api_reply_err(reply, ctx, id, "overflow", "response buffer too small");
        return;
    }
    memcpy(out, prefix, plen);
    size_t elen = ws_b64_encode(rsp, rsp_len, out + plen, cap - plen - 3);
    if (elen == 0) {
        api_reply_err(reply, ctx, id, "overflow", "response too large");
        return;
    }
    out[plen + elen] = '"';
    out[plen + elen + 1] = '}';
    out[plen + elen + 2] = '\0';
    api_reply_ok(reply, ctx, id, out);
}

static void op_smp_call(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!ctx) {
        api_reply_err(reply, ctx, id, "unsupported", "smp.call requires WebSocket or serial");
        return;
    }
    char *scratch = api_scratch();
    size_t cap = api_scratch_size();
    if (cap <= SMP_BUF + 16u) {
        api_reply_err(reply, ctx, id, "overflow", "scratch too small");
        return;
    }
    size_t b64_cap = cap - SMP_BUF;
    uint8_t *dec_buf = (uint8_t *)(scratch + b64_cap);
    if (!api_json_str(params, "frame", scratch, b64_cap)) {
        api_reply_err(reply, ctx, id, "bad_request", "missing \"frame\"");
        return;
    }
    int dec = ws_b64_decode(scratch, strlen(scratch), dec_buf, SMP_BUF);
    if (dec < 8) {
        api_reply_err(reply, ctx, id, "bad_request", "invalid base64 or short smp frame");
        return;
    }
    if (s_smp_call_busy) {
        api_reply_err(reply, ctx, id, "busy", "smp busy");
        return;
    }
    s_smp_call.reply = reply;
    s_smp_call.ctx = ctx;
    s_smp_call.id = id;
    s_smp_call.ws_epoch = http_conn_epoch(ctx);
    s_smp_call_busy = true;
    if (!smp_submit(dec_buf, (size_t)dec, smp_call_done, &s_smp_call)) {
        s_smp_call_busy = false;
        api_reply_err(reply, ctx, id, "busy", "smp busy");
        return;
    }
}

static void op_ota_status(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    int me = ota_slot_active();
    char va[16], vb[16];
    ota_slot_version_str(0, va, sizeof va);
    ota_slot_version_str(1, vb, sizeof vb);
    uint32_t off = 0, len = 0;
    bool up = img_mgmt_upload_active(&off, &len);
    int other = me < 0 ? -1 : me ^ 1;
    char other_sha[65] = "";
    uint8_t fh[32];
    if (other >= 0 && img_mgmt_slot_file_hash(other, fh)) {
        for (int i = 0; i < 32; i++) snprintf(other_sha + i * 2, 3, "%02x", fh[i]);
    }
    int chk = other < 0 ? -1 : img_mgmt_slot_check(other);
    char *buf = api_scratch();
    snprintf(buf, api_scratch_size(),
             "{\"slot\":%d,\"active\":\"%c\",\"version\":\"%s\",\"other_version\":\"%s\","
             "\"boot_type\":%u,\"buy_pending\":%s,\"bought\":%s,\"test_armed\":%s,"
             "\"upload\":{\"active\":%s,\"off\":%lu,\"len\":%lu},"
             "\"other_image_check\":%d,\"other_matches_signed\":%s,"
             "\"other_file_sha256\":\"%s\",\"smp_port\":1337"
#if CONFIG_RADIO_ESP_C6
             ",\"c6_ok\":%s"
#endif
             "}",
             me, me < 0 ? '-' : "AB"[me], me == 1 ? vb : va, me == 1 ? va : vb,
             ota_boot_type(), ota_buy_pending() ? "true" : "false", ota_bought() ? "true" : "false",
             img_mgmt_test_armed() ? "true" : "false", up ? "true" : "false",
             (unsigned long)off, (unsigned long)len, chk,
             chk == 0 ? "true" : "false", other_sha
#if CONFIG_RADIO_ESP_C6
             , esp_c6_spi_is_healthy() ? "true" : "false"
#endif
             );
    api_reply_ok(reply, ctx, id, buf);
}

static const op_def_t ota_ops[] = {
    { "ota.status", op_ota_status },
    { "smp.call",   op_smp_call },
    { NULL, NULL }
};

const op_module_t op_module_ota = { .ns = "ota", .ops = ota_ops, .topics = NULL, .init = NULL };
