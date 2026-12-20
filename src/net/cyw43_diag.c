/* See cyw43_diag.h. Linked with -Wl,--wrap=cyw43_ll_{ioctl,wifi_join,wifi_scan,wifi_ap_init}. */
#include "net/cyw43_diag.h"

#if CONFIG_RADIO_CYW43

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cyw43.h"
#include "cyw43_ll.h"
#include "hardware/exception.h"
#include "pico/time.h"
#if CONFIG_SD_CRASHLOG
#include "util/crashlog.h"
#endif

/* Thresholds for flagging a slow radio call (microseconds). */
#define CYW43_IOCTL_SLOW_US 150000u
#define CYW43_OP_SLOW_US    250000u

int __real_cyw43_ll_ioctl(cyw43_ll_t *self, uint32_t cmd, size_t len, uint8_t *buf, uint32_t iface);
int __real_cyw43_ll_wifi_join(cyw43_ll_t *self, size_t ssid_len, const uint8_t *ssid,
                              size_t key_len, const uint8_t *key, uint32_t auth_type,
                              const uint8_t *bssid, uint32_t channel);
int __real_cyw43_ll_wifi_scan(cyw43_ll_t *self, cyw43_wifi_scan_options_t *opts);
int __real_cyw43_ll_wifi_ap_init(cyw43_ll_t *self, size_t ssid_len, const uint8_t *ssid,
                                 uint32_t auth, size_t key_len, const uint8_t *key,
                                 uint32_t channel);

static cyw43_diag_snap_t s_diag;
static uint32_t s_consec_timeouts;
#if CONFIG_SD_CRASHLOG
static bool s_in_diag;
#endif

void cyw43_diag_snap(cyw43_diag_snap_t *out) {
    if (out) { *out = s_diag; }
}

uint32_t cyw43_diag_consec_timeouts(void) {
    return s_consec_timeouts;
}

static void note_op(const char *op, uint32_t cmd, uint32_t iface, int rc, uint32_t dt_us,
                    bool is_ioctl) {
    if (rc == 0) {
        s_consec_timeouts = 0;
    } else if (rc == -CYW43_ETIMEDOUT) {
        s_consec_timeouts++;
    }
    if (rc < 0) { s_diag.ioctl_errs++; }
    if (rc == -CYW43_ETIMEDOUT) { s_diag.ioctl_timeouts++; }
    uint32_t slow_lim = is_ioctl ? CYW43_IOCTL_SLOW_US : CYW43_OP_SLOW_US;
    if (dt_us >= slow_lim) { s_diag.ioctl_slow++; }

    /* Record severe ioctl failures (timeout / I/O error) or slow stalls;
     * for high-level join/scan/ap_init record any error or stall. */
    bool severe = is_ioctl
        ? (rc == -CYW43_ETIMEDOUT || rc == -CYW43_EIO || dt_us >= slow_lim)
        : (rc < 0 || dt_us >= slow_lim);
    if (!severe) { return; }

    s_diag.last_cmd = cmd;
    s_diag.last_iface = iface;
    s_diag.last_rc = (int32_t)rc;
    s_diag.last_us = dt_us;
    snprintf(s_diag.last_op, sizeof s_diag.last_op, "%s", op);

#if CONFIG_SD_CRASHLOG
    if (s_in_diag || __get_current_exception() != 0) { return; }
    s_in_diag = true;
    char detail[CRASHLOG_DETAIL_MAX];
    const char *reason;
    if (rc == -CYW43_ETIMEDOUT) {
        reason = is_ioctl ? "ioctl_timeout" : "radio_op_timeout";
    } else if (rc < 0) {
        reason = is_ioctl ? "ioctl_err" : "radio_op_fail";
    } else {
        reason = is_ioctl ? "ioctl_slow" : "radio_op_slow";
    }
    if (is_ioctl) {
        snprintf(detail, sizeof detail, "cmd=0x%lx itf=%lu rc=%d dt=%luus",
                 (unsigned long)cmd, (unsigned long)iface, rc, (unsigned long)dt_us);
    } else {
        snprintf(detail, sizeof detail, "%s rc=%d dt=%luus", op, rc, (unsigned long)dt_us);
    }
    crashlog_record(CRASHLOG_CAT_RADIO, reason, detail);
    s_in_diag = false;
#endif
}

int __wrap_cyw43_ll_ioctl(cyw43_ll_t *self, uint32_t cmd, size_t len, uint8_t *buf, uint32_t iface) {
    uint64_t t0 = time_us_64();
    int rc = __real_cyw43_ll_ioctl(self, cmd, len, buf, iface);
    uint32_t dt = (uint32_t)(time_us_64() - t0);
    note_op("ioctl", cmd, iface, rc, dt, true);
    return rc;
}

int __wrap_cyw43_ll_wifi_join(cyw43_ll_t *self, size_t ssid_len, const uint8_t *ssid,
                              size_t key_len, const uint8_t *key, uint32_t auth_type,
                              const uint8_t *bssid, uint32_t channel) {
    uint64_t t0 = time_us_64();
    int rc = __real_cyw43_ll_wifi_join(self, ssid_len, ssid, key_len, key, auth_type, bssid, channel);
    uint32_t dt = (uint32_t)(time_us_64() - t0);
    note_op("wifi_join", 0, 0, rc, dt, false);
    return rc;
}

int __wrap_cyw43_ll_wifi_scan(cyw43_ll_t *self, cyw43_wifi_scan_options_t *opts) {
    uint64_t t0 = time_us_64();
    int rc = __real_cyw43_ll_wifi_scan(self, opts);
    uint32_t dt = (uint32_t)(time_us_64() - t0);
    note_op("wifi_scan", 0, 0, rc, dt, false);
    return rc;
}

int __wrap_cyw43_ll_wifi_ap_init(cyw43_ll_t *self, size_t ssid_len, const uint8_t *ssid,
                                 uint32_t auth, size_t key_len, const uint8_t *key,
                                 uint32_t channel) {
    uint64_t t0 = time_us_64();
    int rc = __real_cyw43_ll_wifi_ap_init(self, ssid_len, ssid, auth, key_len, key, channel);
    uint32_t dt = (uint32_t)(time_us_64() - t0);
    note_op("wifi_ap_init", 0, 0, rc, dt, false);
    return rc;
}

#endif /* CONFIG_RADIO_CYW43 */
