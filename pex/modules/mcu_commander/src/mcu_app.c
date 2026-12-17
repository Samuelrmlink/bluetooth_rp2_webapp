/*
 * mcu_commander: Centralized MCU control, flashing, memory, peripheral, and
 * RTT orchestrator PEX module.
 *
 * - Discovers and launches installed backend PEX modules (swd_rp2040,
 *   swd_rp2350, swd_efr32mg21, swd_efr32mg24, swd_samd21, mcumgr_ble).
 * - Bridges capability and hardware-register gaps across target MCUs.
 * - Exposes standardized WebSocket bus ops (mcu.backends, mcu.target,
 *   mcu.flash, mcu.mem, mcu.io, mcu.rtt) and a C PEX_EXPORT ABI so apps on
 *   the main BTGW MCU can treat a target MCU as a GPIO/SPI/I2C/RTT extension.
 * - Registers its hierarchical UI entry ("js/pexui/mcu_commander/index.js")
 *   via PEX Group ui when running.
 */
#include "mcu_commander.h"
#include "mcu_hal.h"
#include "pex.h"

#include <stdint.h>
#include <string.h>

PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_cache_stat);
PEX_WEAK_IMPORT(pex_psram_cache_list);
PEX_WEAK_IMPORT(pex_psram_cache_delete);
PEX_WEAK_IMPORT(pex_psram_cache_pin);
PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);

static void sha256_to_hex(const uint8_t sha[32], char out[65]) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = hx[(sha[i] >> 4) & 0xFu];
        out[i * 2 + 1] = hx[sha[i] & 0xFu];
    }
    out[64] = '\0';
}

#define MCU_UI_ID    "mcu_commander"
#define MCU_UI_TITLE "MCU Commander"
#define MCU_UI_ENTRY "js/pexui/mcu_commander/index.js"

typedef struct {
    const mcu_backend_desc_t *active;
    pex_mod_t *mod;
    uint32_t   sym_rd32;
    uint32_t   sym_wr32;
    uint32_t   sym_halt;
    uint32_t   sym_resume;
    uint32_t   sym_reset;
    uint32_t   sym_rtt_wr;
    uint32_t   sym_rtt_rd;
    int        ui_registered;
    char       last_conn_json[256];
} mcu_state_t;

static mcu_state_t s_mcu;

/* ---- Helpers -------------------------------------------------------------- */
static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    if (reply && cap > 0u) {
        pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    }
    return rc;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

static int hex_decode(const char *hex, uint8_t *out, size_t max_out) {
    if (!hex) { return 0; }
    size_t n = 0;
    while (hex[0] && hex[1]) {
        if (n >= max_out) { return PEX_ENOSPC; }
        int hi = hex_val(hex[0]);
        int lo = hex_val(hex[1]);
        if (hi < 0 || lo < 0) { return PEX_EINVAL; }
        out[n++] = (uint8_t)((hi << 4) | lo);
        hex += 2;
    }
    if (hex[0]) { return PEX_EINVAL; }
    return (int)n;
}

static int parse_u32_field(const char *params, const char *key, uint32_t *out) {
    int64_t iv = 0;
    if (pex_json_int(params, key, &iv)) {
        *out = (uint32_t)iv;
        return 1;
    }
    char buf[32] = "";
    if (!pex_json_str(params, key, buf, sizeof buf) || !buf[0]) { return 0; }
    const char *p = buf;
    uint32_t v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) { return 0; }
        for (; *p; p++) {
            int d = hex_val(*p);
            if (d < 0) { return 0; }
            v = (v << 4) | (uint32_t)d;
        }
    } else {
        for (; *p; p++) {
            if (*p < '0' || *p > '9') { return 0; }
            v = v * 10u + (uint32_t)(*p - '0');
        }
    }
    *out = v;
    return 1;
}

static int parse_pin_field(const char *params, const char *key, mcu_family_t fam) {
    int64_t iv = -1;
    if (pex_json_int(params, key, &iv)) {
        const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
        if (!d || iv < 0 || (uint32_t)iv >= d->gpio_count) { return PEX_EINVAL; }
        return (int)iv;
    }
    char spec[16] = "";
    if (pex_json_str(params, key, spec, sizeof spec) && spec[0]) {
        return mcu_hal_parse_pin(fam, spec);
    }
    return PEX_EINVAL;
}

static int ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

static void release_mod_ref(void) {
    if (s_mcu.mod) {
        pex_unref(s_mcu.mod);
        s_mcu.mod = NULL;
    }
    s_mcu.sym_rd32 = 0u;
    s_mcu.sym_wr32 = 0u;
    s_mcu.sym_halt = 0u;
    s_mcu.sym_resume = 0u;
    s_mcu.sym_reset = 0u;
    s_mcu.sym_rtt_wr = 0u;
    s_mcu.sym_rtt_rd = 0u;
}

static int bind_active_mod(const mcu_backend_desc_t *desc) {
    release_mod_ref();
    s_mcu.active = desc;
    if (!desc) { return PEX_OK; }
    pex_mod_t *m = pex_find(desc->module_name);
    if (!m) { return PEX_ENOENT; }
    pex_ref(m);
    s_mcu.mod = m;
    if (desc->caps & MCU_CAP_SWD) {
        s_mcu.sym_rd32   = pex_sym(m, "swd_mem_read32");
        s_mcu.sym_wr32   = pex_sym(m, "swd_mem_write32");
        s_mcu.sym_halt   = pex_sym(m, "swd_ctl_halt");
        s_mcu.sym_resume = pex_sym(m, "swd_ctl_resume");
        s_mcu.sym_reset  = pex_sym(m, "swd_ctl_reset");
        s_mcu.sym_rtt_wr = pex_sym(m, "swd_rtt_write");
        s_mcu.sym_rtt_rd = pex_sym(m, "swd_rtt_read");
    }
    return PEX_OK;
}

/* Bus-op PEX apps that spawn no background task when idle transition to
 * "exited" right after PEX_APP_RUN returns while their bus ops and exports
 * remain live. Treat both "running" and "exited" as active. */
static int is_mod_active_state(const char *st) {
    return strcmp(st, "running") == 0 || strcmp(st, "exited") == 0;
}

/* Auto-detect an already-running backend if none is selected yet. */
static const mcu_backend_desc_t *ensure_active_backend(void) {
    if (s_mcu.active && s_mcu.mod) {
        char st[16] = "";
        if (pex_bus_mod_state(s_mcu.active->module_name, st, sizeof st) == PEX_OK &&
            is_mod_active_state(st)) {
            return s_mcu.active;
        }
        release_mod_ref();
    }
    size_t n = 0;
    const mcu_backend_desc_t *tbl = mcu_backend_table(&n);
    for (size_t i = 0; i < n; i++) {
        char st[16] = "";
        if (pex_bus_mod_state(tbl[i].module_name, st, sizeof st) == PEX_OK &&
            is_mod_active_state(st)) {
            if (bind_active_mod(&tbl[i]) == PEX_OK) { return &tbl[i]; }
        }
    }
    return NULL;
}

static void stop_other_swd_backends(const char *keep_name) {
    size_t n = 0;
    const mcu_backend_desc_t *tbl = mcu_backend_table(&n);
    for (size_t i = 0; i < n; i++) {
        if (!(tbl[i].caps & (MCU_CAP_SWD | MCU_CAP_TOOL0))) { continue; }
        if (keep_name && strcmp(tbl[i].module_name, keep_name) == 0) { continue; }
        char st[16] = "";
        if (pex_bus_mod_state(tbl[i].module_name, st, sizeof st) == PEX_OK &&
            (is_mod_active_state(st) || strcmp(st, "loaded") == 0 || strcmp(st, "stopped") == 0)) {
            if (s_mcu.active == &tbl[i]) { release_mod_ref(); s_mcu.active = NULL; }
            (void)pex_bus_mod_stop(tbl[i].module_name, 1);
        }
    }
}

static int select_backend(const char *name, int auto_start, int stop_others) {
    const mcu_backend_desc_t *d = mcu_backend_find(name);
    if (!d) { return PEX_ENOENT; }
    if (stop_others && (d->caps & (MCU_CAP_SWD | MCU_CAP_TOOL0))) {
        stop_other_swd_backends(d->module_name);
    }
    char st[16] = "";
    int src = pex_bus_mod_state(d->module_name, st, sizeof st);
    if (src < 0) { return PEX_ENOENT; }
    if (!is_mod_active_state(st)) {
        if (!auto_start) { return PEX_ESTATE; }
        int lrc = pex_bus_mod_launch(d->module_name, NULL);
        if (lrc < 0) { return lrc; }
    }
    return bind_active_mod(d);
}

/* ---- Direct mem_ops bridged to active SWD backend ------------------------- */
static int swd_rd32_cb(void *ctx, uint32_t addr, uint32_t *out) {
    (void)ctx;
    if (!s_mcu.mod || !s_mcu.sym_rd32 || !out) { return PEX_ESTATE; }
    static uint32_t s_rd_tmp;
    int rc = (int)(int32_t)(uint32_t)pex_call(s_mcu.mod, s_mcu.sym_rd32,
                                              addr, (uint32_t)(uintptr_t)&s_rd_tmp, 0u, 0u);
    if (rc == PEX_OK) { *out = s_rd_tmp; }
    return rc;
}

static int swd_wr32_cb(void *ctx, uint32_t addr, uint32_t val) {
    (void)ctx;
    if (!s_mcu.mod || !s_mcu.sym_wr32) { return PEX_ESTATE; }
    return (int)(int32_t)(uint32_t)pex_call(s_mcu.mod, s_mcu.sym_wr32, addr, val, 0u, 0u);
}

static const mcu_mem_ops_t k_swd_mem_ops = {
    .rd32 = swd_rd32_cb,
    .wr32 = swd_wr32_cb,
    .ctx  = NULL,
};

static void write_caps_json(pex_jw_t *w, uint32_t c) {
    static const struct { uint32_t bit; const char *name; } k_caps[] = {
        { MCU_CAP_SWD,       "swd" },
        { MCU_CAP_FLASH_TAR, "flash_tar" },
        { MCU_CAP_FLASH_BIN, "flash_bin" },
        { MCU_CAP_LFS,       "lfs" },
        { MCU_CAP_RTT,       "rtt" },
        { MCU_CAP_DCI,       "dci" },
        { MCU_CAP_BLE_OTA,   "ble_ota" },
        { MCU_CAP_MEM,       "mem" },
        { MCU_CAP_GPIO,      "gpio" },
        { MCU_CAP_SPI,       "spi" },
        { MCU_CAP_I2C,       "i2c" },
        { MCU_CAP_RISCV,     "riscv" },
        { MCU_CAP_TOOL0,     "tool0" },
    };
    pex_jw_arr(w, "caps");
    for (size_t i = 0; i < sizeof(k_caps) / sizeof(k_caps[0]); i++) {
        if (c & k_caps[i].bit) { pex_jw_str(w, NULL, k_caps[i].name); }
    }
    pex_jw_end(w);
}

/* ---- Bus Op: mcu.backends ------------------------------------------------- */
static int op_backends(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    const mcu_backend_desc_t *cur = ensure_active_backend();
    size_t n = 0;
    const mcu_backend_desc_t *tbl = mcu_backend_table(&n);

    pex_fs_media_t med;
    memset(&med, 0, sizeof med);
    (void)pex_fs_media(&med);

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    if (cur) {
        pex_jw_str(&w, "active", cur->module_name);
        pex_jw_str(&w, "active_family", cur->family_name);
    } else {
        pex_jw_null(&w, "active");
        pex_jw_null(&w, "active_family");
    }
    pex_jw_obj(&w, "media");
    pex_jw_bool(&w, "lfs_ok", med.lfs_ok);
    pex_jw_int(&w, "lfs_free", (int64_t)med.lfs_free);
    pex_jw_str(&w, "sd_state", med.sd_state[0] ? med.sd_state : "none");
    pex_jw_bool(&w, "sd_ready", strcmp(med.sd_state, "ready") == 0);
    pex_jw_end(&w);

    pex_jw_arr(&w, "backends");
    for (size_t i = 0; i < n; i++) {
        char st[16] = "absent";
        if (pex_bus_mod_state(tbl[i].module_name, st, sizeof st) < 0) {
            pex_snprintf(st, sizeof st, "absent");
        }
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "module", tbl[i].module_name);
        pex_jw_str(&w, "family", tbl[i].family_name);
        pex_jw_str(&w, "transport", tbl[i].transport);
        pex_jw_str(&w, "state", st);
        pex_jw_bool(&w, "active", cur == &tbl[i]);
        pex_jw_int(&w, "flash_base", (int64_t)tbl[i].flash_base);
        pex_jw_int(&w, "flash_size", (int64_t)tbl[i].flash_size);
        pex_jw_int(&w, "ram_base", (int64_t)tbl[i].ram_base);
        pex_jw_int(&w, "ram_size", (int64_t)tbl[i].ram_size);
        pex_jw_int(&w, "gpio_count", (int64_t)tbl[i].gpio_count);
        write_caps_json(&w, tbl[i].caps);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

/* ---- Bus Op: mcu.target --------------------------------------------------- */
static int op_target(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "select") == 0) {
        char bk[32] = "";
        if (!pex_json_str(params, "backend", bk, sizeof bk) || !bk[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need backend (e.g. swd_efr32mg24)");
        }
        int auto_start = 1, stop_others = 1;
        pex_json_bool(params, "auto_start", &auto_start);
        pex_json_bool(params, "stop_others", &stop_others);
        int rc = select_backend(bk, auto_start, stop_others);
        if (rc < 0) {
            return reply_err(reply, cap, rc, "failed to select/launch backend module");
        }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "selected", 1);
        pex_jw_str(&w, "module", s_mcu.active->module_name);
        pex_jw_str(&w, "family", s_mcu.active->family_name);
        pex_jw_str(&w, "transport", s_mcu.active->transport);
        write_caps_json(&w, s_mcu.active->caps);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "stop") == 0) {
        char bk[32] = "";
        int unload = 0;
        pex_json_str(params, "backend", bk, sizeof bk);
        pex_json_bool(params, "unload", &unload);
        const char *nm = bk[0] ? bk : (s_mcu.active ? s_mcu.active->module_name : NULL);
        if (!nm) { return reply_err(reply, cap, PEX_ENOENT, "no active backend"); }
        if (s_mcu.active && strcmp(s_mcu.active->module_name, nm) == 0) {
            release_mod_ref();
            s_mcu.active = NULL;
        }
        int rc = pex_bus_mod_stop(nm, unload);
        if (rc < 0) { return reply_err(reply, cap, rc, "failed to stop backend"); }
        pex_snprintf(reply, cap, "{\"stopped\":true,\"module\":\"%s\"}", nm);
        return (int)strlen(reply);
    }

    if (strcmp(act, "connect") == 0) {
        char bk[32] = "";
        if (pex_json_str(params, "backend", bk, sizeof bk) && bk[0]) {
            int rc = select_backend(bk, 1, 1);
            if (rc < 0) { return reply_err(reply, cap, rc, "backend launch failed"); }
        }
        const mcu_backend_desc_t *cur = ensure_active_backend();
        if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no backend running; pass backend"); }
        const char *op = (cur->caps & MCU_CAP_BLE_OTA) ? "mcumgr.ctl"
                       : (cur->caps & MCU_CAP_TOOL0)   ? "rl78.ctl"
                                                       : "swd.ctl";
        int r = pex_bus_call(op, params, reply, cap);
        if (r < 0) { return r; }
        pex_snprintf(s_mcu.last_conn_json, sizeof s_mcu.last_conn_json, "%s", params ? params : "{}");
        return r;
    }

    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (strcmp(act, "status") == 0 || strcmp(act, "caps") == 0) {
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        if (!cur) {
            pex_jw_bool(&w, "connected", 0);
            pex_jw_null(&w, "module");
            pex_jw_null(&w, "family");
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
        pex_jw_str(&w, "module", cur->module_name);
        pex_jw_str(&w, "family", cur->family_name);
        pex_jw_str(&w, "transport", cur->transport);
        pex_jw_int(&w, "flash_base", (int64_t)cur->flash_base);
        pex_jw_int(&w, "flash_size", (int64_t)cur->flash_size);
        pex_jw_int(&w, "ram_base", (int64_t)cur->ram_base);
        pex_jw_int(&w, "ram_size", (int64_t)cur->ram_size);
        pex_jw_int(&w, "gpio_count", (int64_t)cur->gpio_count);
        write_caps_json(&w, cur->caps);
        static char sub[512];
        const char *op = (cur->caps & MCU_CAP_BLE_OTA) ? "mcumgr.ctl"
                       : (cur->caps & MCU_CAP_TOOL0)   ? "rl78.ctl"
                                                       : "swd.ctl";
        int sr = pex_bus_call(op, "{\"action\":\"status\"}", sub, sizeof sub);
        if (sr > 0) {
            int conn = 0;
            if (!pex_json_bool(sub, "connected", &conn)) {
                pex_json_bool(sub, "ready", &conn);
            }
            pex_jw_bool(&w, "connected", conn);
            pex_jw_raw(&w, "backend_status", sub);
        } else {
            pex_jw_bool(&w, "connected", 0);
        }
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no active backend"); }
    if (cur->caps & MCU_CAP_BLE_OTA) {
        if (strcmp(act, "disconnect") == 0) {
            return pex_bus_call("mcumgr.ctl", "{\"action\":\"disconnect\"}", reply, cap);
        }
        if (strcmp(act, "reset") == 0) {
            return pex_bus_call("mcumgr.cmd", "{\"op\":\"reset\"}", reply, cap);
        }
        return reply_err(reply, cap, PEX_ENOTSUP, "action unsupported on ble_mcumgr backend");
    }

    if (cur->caps & MCU_CAP_TOOL0) {
        if (strcmp(act, "disconnect") == 0 || strcmp(act, "reset") == 0) {
            return pex_bus_call("rl78.ctl", params, reply, cap);
        }
        return reply_err(reply, cap, PEX_ENOTSUP, "action unsupported on rl78_tool0 backend");
    }

    if (strcmp(act, "disconnect") == 0 || strcmp(act, "halt") == 0 ||
        strcmp(act, "resume") == 0 || strcmp(act, "reset") == 0) {
        return pex_bus_call("swd.ctl", params, reply, cap);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown target action");
}

/* ---- Bus Op: mcu.flash ---------------------------------------------------- */
static int op_flash(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "media") == 0) {
        pex_fs_media_t med;
        memset(&med, 0, sizeof med);
        int rc = pex_fs_media(&med);
        if (rc < 0) { return reply_err(reply, cap, rc, "media query failed"); }
        pex_psram_info_t pi;
        memset(&pi, 0, sizeof pi);
        if (pex_avail(pex_psram_info)) { (void)pex_psram_info(&pi); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "lfs_ok", med.lfs_ok);
        pex_jw_int(&w, "lfs_free", (int64_t)med.lfs_free);
        pex_jw_int(&w, "lfs_total", (int64_t)med.lfs_total);
        pex_jw_str(&w, "sd_state", med.sd_state[0] ? med.sd_state : "none");
        pex_jw_bool(&w, "sd_ready", strcmp(med.sd_state, "ready") == 0);
        pex_jw_int(&w, "sd_free", (int64_t)med.sd_free);
        pex_jw_int(&w, "sd_total", (int64_t)med.sd_total);
        pex_jw_bool(&w, "psram_ok", pi.present != 0u);
        pex_jw_int(&w, "psram_free", (int64_t)pi.free);
        pex_jw_int(&w, "psram_total", (int64_t)pi.size);
        pex_jw_int(&w, "psram_cache_count", (int64_t)pi.cache_count);
        pex_jw_int(&w, "psram_cache_bytes", (int64_t)pi.cache_bytes);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "cache_list") == 0) {
        pex_psram_info_t pi;
        memset(&pi, 0, sizeof pi);
        if (pex_avail(pex_psram_info)) { (void)pex_psram_info(&pi); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "present", pi.present != 0u);
        pex_jw_int(&w, "size", (int64_t)pi.size);
        pex_jw_int(&w, "free", (int64_t)pi.free);
        pex_jw_arr(&w, "entries");
        if (pi.present && pex_avail(pex_psram_cache_list)) {
            pex_psram_cache_info_t ci;
            char pbuf[80], sha[65], crcs[16];
            for (uint32_t i = 0; i < 16u; i++) {
                if (pex_psram_cache_list(i, &ci) != PEX_OK) { break; }
                pex_snprintf(pbuf, sizeof pbuf, "psram:/%s", ci.name);
                sha256_to_hex(ci.sha256, sha);
                pex_snprintf(crcs, sizeof crcs, "0x%08x", (unsigned)ci.crc32);
                pex_jw_obj(&w, NULL);
                pex_jw_str(&w, "name", ci.name);
                pex_jw_str(&w, "path", pbuf);
                pex_jw_str(&w, "target", ci.target);
                pex_jw_int(&w, "size", (int64_t)ci.size);
                pex_jw_str(&w, "sha256", sha);
                pex_jw_str(&w, "crc32", crcs);
                pex_jw_bool(&w, "pinned", (ci.flags & PEX_PSRAM_CACHE_PINNED) != 0u);
                pex_jw_int(&w, "use_count", (int64_t)ci.use_count);
                pex_jw_end(&w);
            }
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "cache_delete") == 0) {
        if (!pex_avail(pex_psram_cache_delete)) {
            return reply_err(reply, cap, PEX_ENOTSUP, "PSRAM cache API unavailable");
        }
        char cname[64] = "";
        if (!pex_json_str(params, "name", cname, sizeof cname) || !cname[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need name");
        }
        int rc = pex_psram_cache_delete(cname);
        if (rc < 0) { return reply_err(reply, cap, rc, "cache delete failed"); }
        pex_snprintf(reply, cap, "{\"deleted\":true,\"name\":\"%s\"}", cname);
        return (int)strlen(reply);
    }

    if (strcmp(act, "cache_pin") == 0) {
        if (!pex_avail(pex_psram_cache_pin)) {
            return reply_err(reply, cap, PEX_ENOTSUP, "PSRAM cache API unavailable");
        }
        char cname[64] = "";
        int pinned = 1;
        if (!pex_json_str(params, "name", cname, sizeof cname) || !cname[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need name");
        }
        pex_json_bool(params, "pinned", &pinned);
        int rc = pex_psram_cache_pin(cname, pinned);
        if (rc < 0) { return reply_err(reply, cap, rc, "cache pin failed"); }
        pex_snprintf(reply, cap, "{\"pinned\":%s,\"name\":\"%s\"}", pinned ? "true" : "false", cname);
        return (int)strlen(reply);
    }

    char cache_name[64] = "";
    int is_cache_flash = (strcmp(act, "cache_flash") == 0);
    if (is_cache_flash) {
        if (!pex_avail(pex_psram_cache_stat)) {
            return reply_err(reply, cap, PEX_ENOTSUP, "PSRAM cache API unavailable");
        }
        if (!pex_json_str(params, "name", cache_name, sizeof cache_name) || !cache_name[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need cached image name");
        }
        pex_psram_cache_info_t ci;
        int rc = pex_psram_cache_stat(cache_name, &ci);
        if (rc < 0) { return reply_err(reply, cap, rc, "cached image not found in PSRAM"); }
        char bk_hint[32] = "";
        if ((!pex_json_str(params, "backend", bk_hint, sizeof bk_hint) || !bk_hint[0]) && ci.target[0]) {
            (void)select_backend(ci.target, 1, 1);
        }
    }

    char bk[32] = "";
    if (pex_json_str(params, "backend", bk, sizeof bk) && bk[0]) {
        int rc = select_backend(bk, 1, 1);
        if (rc < 0) { return reply_err(reply, cap, rc, "backend launch failed"); }
    }
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no active backend"); }

    if (cur->caps & MCU_CAP_BLE_OTA) {
        return pex_bus_call("mcumgr.upload", params, reply, cap);
    }
    if (cur->caps & MCU_CAP_TOOL0) {
        return pex_bus_call("rl78.flash", params, reply, cap);
    }

    if (strcmp(act, "start") == 0 || is_cache_flash) {
        char path[128] = "";
        if (is_cache_flash) {
            pex_snprintf(path, sizeof path, "psram:/%s", cache_name);
        } else if (pex_json_str(params, "cache", cache_name, sizeof cache_name) && cache_name[0]) {
            pex_snprintf(path, sizeof path, "psram:/%s", cache_name);
        } else if (!pex_json_str(params, "path", path, sizeof path) || !path[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need path (psram:/..., sd:/..., or lfs:/...)");
        }
        if (ends_with(path, ".tar")) {
            char jp[256];
            pex_jw_t w;
            pex_jw_init(&w, jp, sizeof jp);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "action", "start");
            pex_jw_str(&w, "path", path);
            int verify = 1, reset = 1;
            if (pex_json_bool(params, "verify", &verify)) { pex_jw_bool(&w, "verify", verify); }
            if (pex_json_bool(params, "reset", &reset)) { pex_jw_bool(&w, "reset", reset); }
            pex_jw_end(&w);
            if (pex_jw_finish(&w) < 0) { return reply_err(reply, cap, PEX_ENOSPC, "params too large"); }
            return pex_bus_call("swd.job", jp, reply, cap);
        }
        /* Raw binary flash: default address to target's flash_base if omitted */
        uint32_t addr = cur->flash_base;
        (void)parse_u32_field(params, "addr", &addr);
        int verify = 1, reset = 1;
        pex_json_bool(params, "verify", &verify);
        pex_json_bool(params, "reset", &reset);
        char jp[288];
        pex_jw_t w;
        pex_jw_init(&w, jp, sizeof jp);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "action", "flash_bin");
        pex_jw_str(&w, "path", path);
        pex_jw_int(&w, "addr", (int64_t)addr);
        pex_jw_bool(&w, "verify", verify);
        pex_jw_bool(&w, "reset", reset);
        pex_jw_end(&w);
        if (pex_jw_finish(&w) < 0) { return reply_err(reply, cap, PEX_ENOSPC, "params too large"); }
        return pex_bus_call("swd.job", jp, reply, cap);
    }

    if (strcmp(act, "status") == 0 || strcmp(act, "abort") == 0) {
        return pex_bus_call("swd.job", params, reply, cap);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown flash action");
}

/* ---- Bus Op: mcu.mem ------------------------------------------------------ */
static int op_mem(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no active backend"); }
    if (!(cur->caps & MCU_CAP_MEM)) {
        return reply_err(reply, cap, PEX_ENOTSUP, "active backend does not support raw memory access");
    }

    char act[16] = "read32";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "read32") == 0) {
        uint32_t addr = 0, val = 0;
        if (!parse_u32_field(params, "addr", &addr)) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr");
        }
        int rc = swd_rd32_cb(NULL, addr, &val);
        if (rc < 0) { return reply_err(reply, cap, rc, "read32 failed"); }
        pex_snprintf(reply, cap, "{\"addr\":%u,\"val\":%u,\"hex\":\"0x%08x\"}",
                     (unsigned)addr, (unsigned)val, (unsigned)val);
        return (int)strlen(reply);
    }
    if (strcmp(act, "write32") == 0) {
        uint32_t addr = 0, val = 0;
        if (!parse_u32_field(params, "addr", &addr) || !parse_u32_field(params, "val", &val)) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr and val");
        }
        int rc = swd_wr32_cb(NULL, addr, val);
        if (rc < 0) { return reply_err(reply, cap, rc, "write32 failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"addr\":%u,\"val\":%u}", (unsigned)addr, (unsigned)val);
        return (int)strlen(reply);
    }
    return pex_bus_call("swd.mem", params, reply, cap);
}

/* ---- Bus Op: mcu.io (GPIO / SPI / I2C target-MCU extension) --------------- */
static int op_io(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char tgt[32] = "";
    if (pex_json_str(params, "target", tgt, sizeof tgt) && tgt[0] &&
        strcmp(tgt, "mcu") != 0 && strcmp(tgt, "swd") != 0 && strcmp(tgt, "local") != 0) {
        /* Target names a specific family/backend: select if not already active */
        const mcu_backend_desc_t *want = mcu_backend_find(tgt);
        if (want && (!s_mcu.active || s_mcu.active != want)) {
            int rc = select_backend(want->module_name, 1, 1);
            if (rc < 0) { return reply_err(reply, cap, rc, "target backend unavailable"); }
        }
    }

    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no active target backend"); }
    if (!(cur->caps & MCU_CAP_GPIO)) {
        return reply_err(reply, cap, PEX_ENOTSUP, "active backend does not support peripheral I/O");
    }

    char kind[16] = "", op[16] = "";
    if (!pex_json_str(params, "kind", kind, sizeof kind) || !kind[0]) {
        return reply_err(reply, cap, PEX_EINVAL, "need kind (gpio|spi|i2c)");
    }
    pex_json_str(params, "op", op, sizeof op);

    if (strcmp(kind, "gpio") == 0) {
        int pin = parse_pin_field(params, "pin", cur->family);
        if (pin < 0) { return reply_err(reply, cap, PEX_EINVAL, "invalid target pin"); }

        if (strcmp(op, "set") == 0) {
            int level = 0;
            int64_t lv = 0;
            if (!pex_json_bool(params, "value", &level)) {
                if (!pex_json_int(params, "value", &lv)) {
                    return reply_err(reply, cap, PEX_EINVAL, "need value");
                }
                level = (lv != 0);
            }
            int rc = mcu_hal_gpio_dir(&k_swd_mem_ops, cur->family, (uint32_t)pin, 1);
            if (rc == PEX_OK) { rc = mcu_hal_gpio_put(&k_swd_mem_ops, cur->family, (uint32_t)pin, level); }
            if (rc < 0) { return reply_err(reply, cap, rc, "target gpio set failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true,\"target\":\"%s\",\"pin\":%d,\"value\":%s}",
                         cur->family_name, pin, level ? "true" : "false");
            return (int)strlen(reply);
        }
        if (strcmp(op, "get") == 0) {
            char pull[8] = "none";
            pex_json_str(params, "pull", pull, sizeof pull);
            int rc = mcu_hal_gpio_dir(&k_swd_mem_ops, cur->family, (uint32_t)pin, 0);
            if (rc == PEX_OK) {
                rc = mcu_hal_gpio_pulls(&k_swd_mem_ops, cur->family, (uint32_t)pin,
                                        strcmp(pull, "up") == 0, strcmp(pull, "down") == 0);
            }
            if (rc < 0) { return reply_err(reply, cap, rc, "target gpio dir/pull failed"); }
            int v = mcu_hal_gpio_get(&k_swd_mem_ops, cur->family, (uint32_t)pin);
            if (v < 0) { return reply_err(reply, cap, v, "target gpio get failed"); }
            pex_snprintf(reply, cap, "{\"value\":%s,\"target\":\"%s\",\"pin\":%d}",
                         v ? "true" : "false", cur->family_name, pin);
            return (int)strlen(reply);
        }
        if (strcmp(op, "dir") == 0) {
            int out = 0;
            if (!pex_json_bool(params, "out", &out)) {
                return reply_err(reply, cap, PEX_EINVAL, "need out bool");
            }
            int rc = mcu_hal_gpio_dir(&k_swd_mem_ops, cur->family, (uint32_t)pin, out);
            if (rc < 0) { return reply_err(reply, cap, rc, "target gpio dir failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true,\"target\":\"%s\",\"pin\":%d,\"out\":%s}",
                         cur->family_name, pin, out ? "true" : "false");
            return (int)strlen(reply);
        }
        if (strcmp(op, "pulls") == 0) {
            int up = 0, down = 0;
            pex_json_bool(params, "up", &up);
            pex_json_bool(params, "down", &down);
            int rc = mcu_hal_gpio_pulls(&k_swd_mem_ops, cur->family, (uint32_t)pin, up, down);
            if (rc < 0) { return reply_err(reply, cap, rc, "target gpio pulls failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true,\"target\":\"%s\",\"pin\":%d}", cur->family_name, pin);
            return (int)strlen(reply);
        }
        return reply_err(reply, cap, PEX_EINVAL, "unknown gpio op");
    }

    if (strcmp(kind, "spi") == 0) {
        int sck  = parse_pin_field(params, "sck",  cur->family);
        int mosi = parse_pin_field(params, "mosi", cur->family);
        int miso = parse_pin_field(params, "miso", cur->family);
        int cs   = parse_pin_field(params, "cs",   cur->family);
        if (sck < 0 || mosi < 0 || miso < 0) {
            return reply_err(reply, cap, PEX_EINVAL, "need sck, mosi, miso pins");
        }
        uint8_t cs_u = (cs >= 0) ? (uint8_t)cs : 0xFFu;
        int64_t mode = 0;
        pex_json_int(params, "mode", &mode);

        char hex[258] = "";
        if (!pex_json_str(params, "value", hex, sizeof hex)) {
            pex_json_str(params, "tx", hex, sizeof hex);
        }
        uint8_t tx[128], rx[128];
        int n = hex_decode(hex, tx, sizeof tx);
        if (n < 0) { return reply_err(reply, cap, n, "bad hex payload"); }

        int rc = mcu_hal_spi_xfer(&k_swd_mem_ops, cur->family,
                                  (uint8_t)sck, (uint8_t)mosi, (uint8_t)miso, cs_u,
                                  (uint8_t)(mode & 3), tx, rx, (size_t)n);
        if (rc < 0) { return reply_err(reply, cap, rc, "target spi xfer failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "target", cur->family_name);
        pex_jw_hex(&w, "rx", rx, (size_t)n);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(kind, "i2c") == 0) {
        int sda = parse_pin_field(params, "sda", cur->family);
        int scl = parse_pin_field(params, "scl", cur->family);
        if (sda < 0 || scl < 0 || sda == scl) {
            return reply_err(reply, cap, PEX_EINVAL, "need distinct sda and scl pins");
        }
        if (strcmp(op, "scan") == 0) {
            uint8_t found[32];
            int cnt = mcu_hal_i2c_scan(&k_swd_mem_ops, cur->family,
                                       (uint8_t)sda, (uint8_t)scl, found, sizeof found);
            if (cnt < 0) { return reply_err(reply, cap, cnt, "target i2c scan failed"); }
            pex_jw_t w;
            pex_jw_init(&w, reply, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "target", cur->family_name);
            pex_jw_int(&w, "sda", sda);
            pex_jw_int(&w, "scl", scl);
            pex_jw_arr(&w, "found");
            for (int i = 0; i < cnt; i++) {
                char ahex[8];
                pex_snprintf(ahex, sizeof ahex, "0x%02x", (unsigned)found[i]);
                pex_jw_str(&w, NULL, ahex);
            }
            pex_jw_end(&w);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
        if (strcmp(op, "xfer") == 0) {
            uint32_t addr = 0;
            if (!parse_u32_field(params, "addr", &addr) || addr < 0x08u || addr > 0x77u) {
                return reply_err(reply, cap, PEX_EINVAL, "need 7-bit addr (0x08..0x77)");
            }
            char hex[258] = "";
            pex_json_str(params, "tx", hex, sizeof hex);
            uint8_t tx[128], rx[128];
            int tx_len = hex_decode(hex, tx, sizeof tx);
            if (tx_len < 0) { return reply_err(reply, cap, tx_len, "bad tx hex"); }
            int64_t rx_len = 0;
            pex_json_int(params, "rx_len", &rx_len);
            if (rx_len < 0) { rx_len = 0; }
            if (rx_len > (int64_t)sizeof rx) { rx_len = (int64_t)sizeof rx; }

            int rc = mcu_hal_i2c_xfer(&k_swd_mem_ops, cur->family,
                                      (uint8_t)sda, (uint8_t)scl, (uint8_t)addr,
                                      tx, (size_t)tx_len, rx, (size_t)rx_len);
            if (rc < 0) { return reply_err(reply, cap, rc, "target i2c xfer failed/NACK"); }
            pex_jw_t w;
            pex_jw_init(&w, reply, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "target", cur->family_name);
            pex_jw_int(&w, "addr", (int64_t)addr);
            pex_jw_hex(&w, "rx", rx, (size_t)rx_len);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
        return reply_err(reply, cap, PEX_EINVAL, "unknown i2c op (scan|xfer)");
    }

    return reply_err(reply, cap, PEX_EINVAL, "unknown io kind (gpio|spi|i2c)");
}

/* ---- Bus Op: mcu.rtt ------------------------------------------------------ */
static int op_rtt(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return reply_err(reply, cap, PEX_ESTATE, "no active backend"); }
    if (!(cur->caps & MCU_CAP_RTT)) {
        return reply_err(reply, cap, PEX_ENOTSUP, "active backend does not support RTT");
    }

    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "start") == 0) {
        /* Fill in standardized RAM scan bounds from active backend descriptor */
        uint32_t scan_start = cur->ram_base;
        uint32_t scan_len   = cur->ram_size;
        (void)parse_u32_field(params, "scan_start", &scan_start);
        (void)parse_u32_field(params, "scan_len", &scan_len);
        int64_t ch_mask = 3, poll_ms = 5;
        int ws_emit = 1;
        pex_json_int(params, "ch_mask", &ch_mask);
        pex_json_int(params, "poll_ms", &poll_ms);
        pex_json_bool(params, "ws_emit", &ws_emit);
        char rp[224];
        pex_snprintf(rp, sizeof rp,
                     "{\"action\":\"start\",\"scan_start\":%u,\"scan_len\":%u,"
                     "\"ch_mask\":%d,\"poll_ms\":%d,\"ws_emit\":%s}",
                     (unsigned)scan_start, (unsigned)scan_len,
                     (int)ch_mask, (int)poll_ms, ws_emit ? "true" : "false");
        return pex_bus_call("swd.rtt", rp, reply, cap);
    }

    return pex_bus_call("swd.rtt", params, reply, cap);
}

/* ---- Exported C ABI (PEX_EXPORT) for BTGW sibling modules / Lua ----------- */
int mcu_cmd_select(const char *backend, int auto_start) {
    return select_backend(backend, auto_start, 1);
}
PEX_EXPORT(mcu_cmd_select);

int mcu_cmd_mem_read32(uint32_t addr, uint32_t *out) {
    if (!ensure_active_backend()) { return PEX_ESTATE; }
    return swd_rd32_cb(NULL, addr, out);
}
PEX_EXPORT(mcu_cmd_mem_read32);

int mcu_cmd_mem_write32(uint32_t addr, uint32_t val) {
    if (!ensure_active_backend()) { return PEX_ESTATE; }
    return swd_wr32_cb(NULL, addr, val);
}
PEX_EXPORT(mcu_cmd_mem_write32);

int mcu_cmd_gpio_dir(uint32_t pin, int out) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    return mcu_hal_gpio_dir(&k_swd_mem_ops, cur->family, pin, out);
}
PEX_EXPORT(mcu_cmd_gpio_dir);

int mcu_cmd_gpio_pulls(uint32_t pin, int up, int down) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    return mcu_hal_gpio_pulls(&k_swd_mem_ops, cur->family, pin, up, down);
}
PEX_EXPORT(mcu_cmd_gpio_pulls);

int mcu_cmd_gpio_put(uint32_t pin, int val) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    return mcu_hal_gpio_put(&k_swd_mem_ops, cur->family, pin, val);
}
PEX_EXPORT(mcu_cmd_gpio_put);

int mcu_cmd_gpio_get(uint32_t pin) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    return mcu_hal_gpio_get(&k_swd_mem_ops, cur->family, pin);
}
PEX_EXPORT(mcu_cmd_gpio_get);

int mcu_cmd_spi_xfer(uint32_t pins_packed, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    uint8_t sck  = (uint8_t)(pins_packed & 0xFFu);
    uint8_t mosi = (uint8_t)((pins_packed >> 8) & 0xFFu);
    uint8_t miso = (uint8_t)((pins_packed >> 16) & 0xFFu);
    uint8_t cs   = (uint8_t)((pins_packed >> 24) & 0xFFu);
    return mcu_hal_spi_xfer(&k_swd_mem_ops, cur->family, sck, mosi, miso, cs, 0u, tx, rx, len);
}
PEX_EXPORT(mcu_cmd_spi_xfer);

int mcu_cmd_i2c_xfer(uint32_t sda_scl_addr, const uint8_t *tx, uint32_t tx_len,
                     uint8_t *rx, uint32_t rx_len) {
    const mcu_backend_desc_t *cur = ensure_active_backend();
    if (!cur) { return PEX_ESTATE; }
    uint8_t sda   = (uint8_t)(sda_scl_addr & 0xFFu);
    uint8_t scl   = (uint8_t)((sda_scl_addr >> 8) & 0xFFu);
    uint8_t addr7 = (uint8_t)((sda_scl_addr >> 16) & 0x7Fu);
    return mcu_hal_i2c_xfer(&k_swd_mem_ops, cur->family, sda, scl, addr7, tx, tx_len, rx, rx_len);
}
PEX_EXPORT(mcu_cmd_i2c_xfer);

int mcu_cmd_rtt_write(uint32_t ch, const void *data, uint32_t len) {
    if (!ensure_active_backend() || !s_mcu.mod || !s_mcu.sym_rtt_wr) { return PEX_ESTATE; }
    return (int)(int32_t)(uint32_t)pex_call(s_mcu.mod, s_mcu.sym_rtt_wr,
                                            ch, (uint32_t)(uintptr_t)data, len, 0u);
}
PEX_EXPORT(mcu_cmd_rtt_write);

int mcu_cmd_rtt_read(uint32_t ch, void *out, uint32_t cap) {
    if (!ensure_active_backend() || !s_mcu.mod || !s_mcu.sym_rtt_rd) { return PEX_ESTATE; }
    return (int)(int32_t)(uint32_t)pex_call(s_mcu.mod, s_mcu.sym_rtt_rd,
                                            ch, (uint32_t)(uintptr_t)out, cap, 0u);
}
PEX_EXPORT(mcu_cmd_rtt_read);

int mcu_cmd_flash_cached(const char *cache_name, const char *backend) {
    if (!cache_name || !cache_name[0]) { return PEX_EINVAL; }
    char jp[256];
    char rbuf[256];
    pex_jw_t w;
    pex_jw_init(&w, jp, sizeof jp);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "action", "cache_flash");
    pex_jw_str(&w, "name", cache_name);
    if (backend && backend[0]) { pex_jw_str(&w, "backend", backend); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) < 0) { return PEX_ENOSPC; }
    int rc = op_flash(NULL, jp, rbuf, sizeof rbuf);
    return (rc < 0) ? rc : PEX_OK;
}
PEX_EXPORT(mcu_cmd_flash_cached);

/* ---- PEX Lifecycle -------------------------------------------------------- */
static void stop_all(void) {
    pex_bus_op_remove("mcu.backends");
    pex_bus_op_remove("mcu.target");
    pex_bus_op_remove("mcu.flash");
    pex_bus_op_remove("mcu.mem");
    pex_bus_op_remove("mcu.io");
    pex_bus_op_remove("mcu.rtt");
    if (s_mcu.ui_registered && pex_has(17u) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
        (void)pex_ui_unregister(MCU_UI_ID);
    }
    s_mcu.ui_registered = 0;
    release_mod_ref();
    s_mcu.active = NULL;
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host;
    switch (reason) {
    case PEX_INIT:
        memset(&s_mcu, 0, sizeof s_mcu);
        return PEX_OK;
    case PEX_APP_RUN: {
        int rc;
        if ((rc = pex_bus_op("mcu.backends", op_backends, NULL)) < 0 ||
            (rc = pex_bus_op("mcu.target",   op_target,   NULL)) < 0 ||
            (rc = pex_bus_op("mcu.flash",    op_flash,    NULL)) < 0 ||
            (rc = pex_bus_op("mcu.mem",      op_mem,      NULL)) < 0 ||
            (rc = pex_bus_op("mcu.io",       op_io,       NULL)) < 0 ||
            (rc = pex_bus_op("mcu.rtt",      op_rtt,      NULL)) < 0) {
            stop_all();
            return rc;
        }
        if (pex_has(17u) >= 0x00010000u && pex_avail(pex_ui_register)) {
            if (pex_ui_register(MCU_UI_ID, MCU_UI_TITLE, MCU_UI_ENTRY) == PEX_OK) {
                s_mcu.ui_registered = 1;
            }
        }
        const char *cfg = (const char *)arg;
        if (cfg && cfg[0]) {
            char bk[32] = "";
            if (pex_json_str(cfg, "backend", bk, sizeof bk) && bk[0]) {
                (void)select_backend(bk, 1, 1);
            }
        } else {
            (void)ensure_active_backend();
        }
        return PEX_OK;
    }
    case PEX_APP_STOP:
    case PEX_DEINIT:
        stop_all();
        return PEX_OK;
    default:
        return PEX_OK;
    }
}
