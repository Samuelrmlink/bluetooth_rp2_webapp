/*
 * System Bus RPC ops for the USB Host subsystem (usb.*):
 *   - usb.info
 *   - usb.devices
 *   - usb.vbus
 *   - usb.reset
 *   - usb.log
 */
#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/ops.h"
#include "autoconf.h"
#include "usb/usb_role.h"
#include "usb/usbh_core.h"
#include "usb/usbh_backend.h"

#if CONFIG_PEX_USB
extern uint32_t pex_gw_usb_dropped(void);
#else
static inline uint32_t pex_gw_usb_dropped(void) { return 0u; }
#endif

static const char *backend_name(uint8_t id) {
    switch (id) {
        case USBH_BACKEND_NATIVE:  return "native";
        case USBH_BACKEND_PIO:     return "pio";
        case USBH_BACKEND_MAX3421: return "max3421";
        default:                   return "none";
    }
}

static const char *role_name(usb_role_t r) {
    switch (r) {
        case USB_ROLE_DEVICE: return "device";
        case USB_ROLE_HOST:   return "host";
        case USB_ROLE_DUAL:   return "dual";
        default:              return "none";
    }
}

static const char *speed_name(uint8_t s) {
    switch (s) {
        case USBH_SPEED_LOW:  return "low";
        case USBH_SPEED_HIGH: return "high";
        default:              return "full";
    }
}

static void op_usb_info(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    usb_host_info_t hi;
    usb_host_info(&hi);
    usbh_core_stats_t st;
    usbh_core_stats(&st);
    uint32_t sof_frames = 0, sof_max_gap_us = 0;
    usbh_backend_sof_stats(&sof_frames, &sof_max_gap_us);
    uint32_t pex_drops = pex_gw_usb_dropped();

    char *b = api_scratch();
    snprintf(b, api_scratch_size(),
             "{\"role\":\"%s\",\"backend\":\"%s\",\"dual_role\":%s,"
             "\"max_devices\":%u,\"max_hubs\":%u,\"vbus_ctrl\":%s,\"vbus_on\":%s,"
             "\"active\":%s,\"sof_frames\":%lu,\"sof_max_gap_us\":%lu,"
             "\"pex_event_drops\":%lu,"
             "\"last_err\":{\"code\":%d,\"handle\":%lu,\"ep\":%u,\"ms\":%lu},"
             "\"stats\":{\"mounts\":%lu,\"umounts\":%lu,\"over_limit\":%lu,"
             "\"aborts\":%lu,\"timeouts\":%lu,\"dead_cutoffs\":%lu,"
             "\"ctrl_ok\":%lu,\"ctrl_err\":%lu,\"xfer_ok\":%lu,\"xfer_err\":%lu,"
             "\"stalls\":%lu,\"resets\":%lu,\"vbus_cycles\":%lu,\"event_drops\":%lu}}",
             role_name(usb_role_get()), backend_name(hi.backend),
             hi.dual_role ? "true" : "false",
             (unsigned)hi.max_devices, (unsigned)hi.max_hubs,
             hi.vbus_ctrl ? "true" : "false", hi.vbus_on ? "true" : "false",
             hi.flags ? "true" : "false",
             (unsigned long)sof_frames, (unsigned long)sof_max_gap_us,
             (unsigned long)pex_drops,
             (int)st.last_err_code, (unsigned long)st.last_err_handle,
             (unsigned)st.last_err_ep, (unsigned long)st.last_err_ms,
             (unsigned long)st.mounts, (unsigned long)st.umounts,
             (unsigned long)st.over_limit, (unsigned long)st.aborts,
             (unsigned long)st.timeouts, (unsigned long)st.dead_cutoffs,
             (unsigned long)st.ctrl_ok, (unsigned long)st.ctrl_err,
             (unsigned long)st.xfer_ok, (unsigned long)st.xfer_err,
             (unsigned long)st.stalls, (unsigned long)st.resets,
             (unsigned long)st.vbus_cycles, (unsigned long)st.event_drops);
    api_reply_ok(reply, ctx, id, b);
}

static void op_usb_devices(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    usbh_dev_info_t devs[CONFIG_USBH_MAX_DEVICES];
    int n = usbh_core_list(devs, CONFIG_USBH_MAX_DEVICES);
    uint32_t now_ms = (uint32_t)(usbh_ll_now_us() / 1000ull);
    char *b = api_scratch();
    size_t cap = api_scratch_size();
    size_t w = (size_t)snprintf(b, cap, "{\"devices\":[");
    for (int i = 0; i < n && w + 460 < cap; i++) {
        uint16_t claimed = usbh_core_claimed_mask(devs[i].handle);
        usbh_dev_stats_t ds;
        memset(&ds, 0, sizeof(ds));
        (void)usbh_core_dev_stats(devs[i].handle, &ds);
        long ok_age = ds.has_ok ? (long)(now_ms - ds.last_ok_ms) : -1L;
        long err_age = (ds.last_err_code != 0 || ds.last_err_ms != 0)
                       ? (long)(now_ms - ds.last_err_ms) : -1L;
        w += (size_t)snprintf(b + w, cap - w,
            "%s{\"handle\":%lu,\"vid\":%u,\"pid\":%u,\"bcd_device\":%u,"
            "\"class\":%u,\"subclass\":%u,\"protocol\":%u,\"speed\":\"%s\","
            "\"num_itf\":%u,\"hub_addr\":%u,\"hub_port\":%u,\"claimed_mask\":%u,"
            "\"tx_ok\":%lu,\"tx_err\":%lu,\"rx_ok\":%lu,\"rx_err\":%lu,"
            "\"timeouts\":%lu,\"stalls\":%lu,\"in_flight_ep_mask\":%lu,"
            "\"consecutive_timeouts\":%lu,\"ep_dead\":%s,"
            "\"last_ok_age_ms\":%ld,\"last_err_code\":%d,\"last_err_ep\":%u,\"last_err_age_ms\":%ld}",
            i ? "," : "", (unsigned long)devs[i].handle,
            (unsigned)devs[i].vid, (unsigned)devs[i].pid, (unsigned)devs[i].bcd_device,
            (unsigned)devs[i].dev_class, (unsigned)devs[i].dev_subclass, (unsigned)devs[i].dev_proto,
            speed_name(devs[i].speed), (unsigned)devs[i].num_itf,
            (unsigned)devs[i].hub_addr, (unsigned)devs[i].hub_port, (unsigned)claimed,
            (unsigned long)ds.tx_ok, (unsigned long)ds.tx_err,
            (unsigned long)ds.rx_ok, (unsigned long)ds.rx_err,
            (unsigned long)ds.timeouts, (unsigned long)ds.stalls,
            (unsigned long)ds.in_flight_ep_mask,
            (unsigned long)ds.consecutive_timeouts,
            ds.ep_dead ? "true" : "false",
            ok_age, (int)ds.last_err_code, (unsigned)ds.last_err_ep, err_age);
    }
    snprintf(b + w, cap - w, "]}");
    api_reply_ok(reply, ctx, id, b);
}

static void op_usb_log(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool clear = false;
    if (params) {
        (void)api_json_bool(params, "clear", &clear);
    }
    usbh_log_entry_t entries[USBH_LOG_CAP];
    uint32_t total_seq = 0;
    size_t cnt = usbh_core_log_read(entries, USBH_LOG_CAP, &total_seq, clear);
    usbh_core_stats_t st;
    usbh_core_stats(&st);
    uint32_t now_ms = (uint32_t)(usbh_ll_now_us() / 1000ull);

    char *b = api_scratch();
    size_t cap = api_scratch_size();
    size_t w = (size_t)snprintf(b, cap,
        "{\"total\":%lu,\"count\":%u,\"cleared\":%s,\"uptime_ms\":%lu,"
        "\"stats\":{\"mounts\":%lu,\"umounts\":%lu,\"timeouts\":%lu,\"aborts\":%lu,"
        "\"stalls\":%lu,\"dead_cutoffs\":%lu,\"resets\":%lu,\"vbus_cycles\":%lu,"
        "\"ctrl_err\":%lu,\"xfer_err\":%lu,\"event_drops\":%lu},\"entries\":[",
        (unsigned long)total_seq, (unsigned)cnt, clear ? "true" : "false",
        (unsigned long)now_ms,
        (unsigned long)st.mounts, (unsigned long)st.umounts,
        (unsigned long)st.timeouts, (unsigned long)st.aborts,
        (unsigned long)st.stalls, (unsigned long)st.dead_cutoffs,
        (unsigned long)st.resets, (unsigned long)st.vbus_cycles,
        (unsigned long)st.ctrl_err, (unsigned long)st.xfer_err,
        (unsigned long)st.event_drops);

    for (size_t i = 0; i < cnt && w + 110 < cap; i++) {
        const usbh_log_entry_t *e = &entries[i];
        w += (size_t)snprintf(b + w, cap - w,
            "%s{\"ms\":%lu,\"kind\":\"%s\",\"handle\":%lu,\"ep\":%u,\"status\":%d,\"len\":%u,\"tag\":%u}",
            i ? "," : "",
            (unsigned long)e->uptime_ms, usbh_log_kind_name(e->kind),
            (unsigned long)e->handle, (unsigned)e->ep, (int)e->status,
            (unsigned)e->actual_len, (unsigned)e->tag_lo);
    }
    snprintf(b + w, cap - w, "]}");
    api_reply_ok(reply, ctx, id, b);
}

static void op_usb_vbus(const char *params, api_reply_fn reply, void *ctx, long id) {
    long cycle_ms = 0;
    bool on = false;
    if (api_json_int(params, "cycle_ms", &cycle_ms)) {
        if (cycle_ms <= 0 || cycle_ms > 30000) {
            api_reply_err(reply, ctx, id, "bad_request", "cycle_ms must be 1..30000");
            return;
        }
        int rc = usbh_core_vbus_cycle((uint32_t)cycle_ms);
        if (rc != USBH_OK) {
            api_reply_err(reply, ctx, id, "not_supported", "board has no VBUS switch");
            return;
        }
        char r[64];
        snprintf(r, sizeof(r), "{\"cycling\":true,\"off_ms\":%ld}", cycle_ms);
        api_reply_ok(reply, ctx, id, r);
        return;
    }
    if (api_json_bool(params, "on", &on)) {
        int rc = usbh_core_vbus_set(on);
        if (rc != USBH_OK) {
            api_reply_err(reply, ctx, id, "not_supported", "board has no VBUS switch");
            return;
        }
        char r[48];
        snprintf(r, sizeof(r), "{\"vbus_on\":%s}", on ? "true" : "false");
        api_reply_ok(reply, ctx, id, r);
        return;
    }
    api_reply_err(reply, ctx, id, "bad_request", "need \"on\" (bool) or \"cycle_ms\" (int)");
}

static void op_usb_reset(const char *params, api_reply_fn reply, void *ctx, long id) {
    long handle = 0;
    if (!api_json_int(params, "handle", &handle) || handle <= 0) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"handle\"");
        return;
    }
    int rc = usbh_core_reset_device((uint32_t)handle);
    if (rc == USBH_ENODEV) {
        api_reply_err(reply, ctx, id, "not_found", "unknown usb handle");
        return;
    }
    if (rc != USBH_OK) {
        api_reply_err(reply, ctx, id, "io_error", "usb reset failed");
        return;
    }
    api_reply_ok(reply, ctx, id, "{\"reset\":true}");
}

static const op_def_t usb_ops[] = {
    { "usb.info",    op_usb_info },
    { "usb.devices", op_usb_devices },
    { "usb.vbus",    op_usb_vbus },
    { "usb.reset",   op_usb_reset },
    { "usb.log",     op_usb_log },
    { NULL, NULL }
};

static const char *const usb_topics[] = { NULL };

const op_module_t op_module_usb = {
    .ns     = "usb",
    .ops    = usb_ops,
    .topics = usb_topics,
    .init   = NULL,
};
