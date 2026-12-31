#include "pex.h"
#include "adiv5.h"
#include "cm_debug.h"
#include "rtt.h"
#include "rtt_log.h"
#include "swd_job.h"
#include "swd_lfs.h"
#include "swd_pex.h"
#include "swd_phy.h"
#include "swd_target.h"
#if defined(CONFIG_SWD_TARGET_EFR32MG21) || defined(CONFIG_SWD_TARGET_EFR32MG24)
#define SWD_HAS_EFR32_DCI 1
#include "targets/efr32s2_dci.h"
#endif

#ifdef CONFIG_SWD_RTT
PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_bus_declare_events);
#define SWD_RTT_UI_ID    "swd_rtt"
#define SWD_RTT_UI_TITLE "RTT Viewer"
#define SWD_RTT_UI_ENTRY "js/pexui/swd_rtt/index.js"
static int s_ui_registered;
#endif

#ifndef CONFIG_SWD_DEFAULT_CLK_PIN
#define CONFIG_SWD_DEFAULT_CLK_PIN 20
#endif
#ifndef CONFIG_SWD_DEFAULT_DIO_PIN
#define CONFIG_SWD_DEFAULT_DIO_PIN 21
#endif
#ifndef CONFIG_SWD_DEFAULT_NRESET_PIN
#define CONFIG_SWD_DEFAULT_NRESET_PIN -1
#endif

static adiv5_ctx_t s_dap;
static const swd_phy_ops_t *s_phy;
static swd_phy_cfg_t s_phy_cfg;
static swd_target_info_t s_tinfo;
static const swd_target_ops_t *s_tgt;

static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    return rc < 0 ? rc : PEX_EINVAL;
}

static const char *host_arch_str(void) {
    switch (pex_target()) {
    case PEX_TARGET_ARMV8M_MAIN: return "m33";
    case PEX_TARGET_ARMV6M:      return "m0p";
    case PEX_TARGET_RV32IMAC_C5: return "c5";
    case PEX_TARGET_RV32IMAC_C6: return "c6";
    default:                     return "unknown";
    }
}

static int parse_u32_field(const char *json, const char *path, uint32_t *out) {
    int64_t iv = 0;
    if (pex_json_int(json, path, &iv)) {
        *out = (uint32_t)iv;
        return 1;
    }
    char buf[24];
    if (!pex_json_str(json, path, buf, sizeof buf)) { return 0; }
    const char *p = buf;
    uint32_t v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) { return 0; }
        while (*p) {
            char c = *p++;
            uint32_t d;
            if (c >= '0' && c <= '9') { d = (uint32_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint32_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint32_t)(c - 'A' + 10); }
            else { return 0; }
            v = (v << 4) | d;
        }
    } else {
        if (!*p) { return 0; }
        while (*p) {
            if (*p < '0' || *p > '9') { return 0; }
            v = v * 10u + (uint32_t)(*p++ - '0');
        }
    }
    *out = v;
    return 1;
}

static int hex_decode(const char *hex, uint8_t *out, uint32_t cap) {
    size_t n = strlen(hex);
    if ((n & 1u) != 0 || n / 2u > cap) { return PEX_EINVAL; }
    for (size_t i = 0; i < n / 2u; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2u + (size_t)j];
            uint8_t d;
            if (c >= '0' && c <= '9') { d = (uint8_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint8_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint8_t)(c - 'A' + 10); }
            else { return PEX_EINVAL; }
            b = (uint8_t)((b << 4) | d);
        }
        out[i] = b;
    }
    return (int)(n / 2u);
}

static void default_pins_for_host(int64_t *swclk, int64_t *swdio, int64_t *swdio_in, int64_t *nreset) {
    uint32_t t = pex_target();
    if (t == PEX_TARGET_RV32IMAC_C6) {
        /* XIAO ESP32-C6 SPI header: D8=SCK(19), D10=MOSI(18), D9=MISO(20), D2=RESET(2) */
        *swclk    = 19;
        *swdio    = 18;
        *swdio_in = 20;
        *nreset   = 2;
    } else if (t == PEX_TARGET_RV32IMAC_C5) {
        /* XIAO ESP32-C5 SPI header: D8=SCK(8), D10=MOSI(10), D9=MISO(9), D2=RESET(25) */
        *swclk    = 8;
        *swdio    = 10;
        *swdio_in = 9;
        *nreset   = 25;
    } else {
        *swclk    = CONFIG_SWD_DEFAULT_CLK_PIN;
        *swdio    = CONFIG_SWD_DEFAULT_DIO_PIN;
        *swdio_in = -1;
        *nreset   = CONFIG_SWD_DEFAULT_NRESET_PIN;
    }
}

static int build_caps_json(char *dst, size_t cap) {
    const char *drvs[4];
    int ndrv = swd_phy_list_drivers(drvs, 4);

    pex_jw_t w;
    pex_jw_init(&w, dst, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "target", s_tgt ? s_tgt->name : "unknown");
    pex_jw_str(&w, "arch", host_arch_str());
    pex_jw_int(&w, "max_inflight", swd_job_max_inflight());
    pex_jw_int(&w, "inflight", swd_job_inflight());
    pex_jw_int(&w, "max_inline_steps", CONFIG_SWD_MAX_INLINE_STEPS);
    pex_jw_int(&w, "max_inline_bytes", CONFIG_SWD_MAX_INLINE_BYTES);

    pex_jw_arr(&w, "drivers");
    for (int i = 0; i < ndrv; i++) { pex_jw_str(&w, NULL, drvs[i]); }
    pex_jw_end(&w);

    pex_jw_obj(&w, "features");
#ifdef CONFIG_SWD_MEM_ACCESS
    pex_jw_bool(&w, "mem", 1);
#else
    pex_jw_bool(&w, "mem", 0);
#endif
#ifdef CONFIG_SWD_FLASHER
    pex_jw_bool(&w, "flash", 1);
#else
    pex_jw_bool(&w, "flash", 0);
#endif
#ifdef CONFIG_SWD_JOB_TAR
    pex_jw_bool(&w, "tar", 1);
#else
    pex_jw_bool(&w, "tar", 0);
#endif
#ifdef CONFIG_SWD_RTT
    pex_jw_bool(&w, "rtt", 1);
#else
    pex_jw_bool(&w, "rtt", 0);
#endif
#ifdef CONFIG_SWD_TARGET_LFS
    pex_jw_bool(&w, "lfs", 1);
#else
    pex_jw_bool(&w, "lfs", 0);
#endif
    pex_jw_bool(&w, "nreset_optional", 1);
    pex_jw_bool(&w, "http_stream", swd_stream_available());
#ifdef CONFIG_SWD_FLASHER_STUB
    pex_jw_bool(&w, "flasher_stub", 1);
#else
    pex_jw_bool(&w, "flasher_stub", 0);
#endif
#ifdef CONFIG_SWD_TARGET_RP2350
    pex_jw_bool(&w, "hazard3", 1);
#endif
#ifdef SWD_HAS_EFR32_DCI
    pex_jw_bool(&w, "dci", 1);
#endif
    pex_jw_end(&w);

    int64_t d_clk = 0, d_dio = 0, d_din = -1, d_rst = -1;
    default_pins_for_host(&d_clk, &d_dio, &d_din, &d_rst);
    pex_jw_obj(&w, "default_pins");
    pex_jw_int(&w, "swclk", d_clk);
    pex_jw_int(&w, "swdio", d_dio);
    if (d_din >= 0) { pex_jw_int(&w, "swdio_in", d_din); }
    pex_jw_int(&w, "nreset", d_rst);
    pex_jw_end(&w);

    pex_jw_bool(&w, "flasher_stub", SWD_FLASHER_STUB_ENABLED(&s_dap));
    pex_jw_bool(&w, "connected", s_dap.connected);
    if (s_dap.connected && s_phy) {
        pex_jw_str(&w, "driver", s_phy->name);
        pex_jw_int(&w, "khz", (int64_t)s_phy_cfg.freq_khz);
        pex_jw_int(&w, "dpidr", (int64_t)s_dap.dpidr);
        pex_jw_int(&w, "id_reg", (int64_t)s_tinfo.id_reg);
        pex_jw_int(&w, "flash_size", (int64_t)s_tinfo.flash_size);
        pex_jw_int(&w, "ram_base", (int64_t)s_tinfo.ram_base);
        pex_jw_int(&w, "ram_size", (int64_t)s_tinfo.ram_size);
        pex_jw_int(&w, "page_size", (int64_t)s_tinfo.page_size);
        pex_jw_int(&w, "sector_size", (int64_t)s_tinfo.sector_size);
        pex_jw_bool(&w, "locked", s_tinfo.locked);
        if (s_tgt && s_tgt->core_arch) {
            pex_jw_str(&w, "core", s_tgt->core_arch(&s_dap));
        }
    }
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static void disconnect_all(void) {
#ifdef CONFIG_SWD_TARGET_LFS
    swd_lfs_unmount();
#endif
#ifdef CONFIG_SWD_RTT
    swd_rtt_stop();
#endif
    swd_job_abort(NULL);
    adiv5_disconnect(&s_dap);
    if (s_phy && s_phy->deinit) { s_phy->deinit(); }
    s_phy = NULL;
    memset(&s_tinfo, 0, sizeof s_tinfo);
}

static int connect_with_json(const char *json, char *err_buf, size_t err_cap) {
    int64_t swclk = 0, swdio = 0, swdio_in = -1, nreset = -1;
    default_pins_for_host(&swclk, &swdio, &swdio_in, &nreset);
    int64_t khz = CONFIG_SWD_DEFAULT_CLK_KHZ;
    int use_stub = 1;
    if (json && json[0]) {
        int had_clk = pex_json_int(json, "swclk", &swclk);
        int had_dio = pex_json_int(json, "swdio", &swdio);
        int had_din = pex_json_int(json, "swdio_in", &swdio_in);
        if (!had_din) { had_din = pex_json_int(json, "miso", &swdio_in); }
        /* If caller specified custom 2-pin swclk/swdio without swdio_in/miso,
         * do not inherit default swdio_in so auto mode cleanly selects gpio. */
        if ((had_clk || had_dio) && !had_din) { swdio_in = -1; }
        pex_json_int(json, "nreset", &nreset);
        if (!pex_json_int(json, "khz", &khz)) {
            pex_json_int(json, "freq_khz", &khz);
        }
        pex_json_bool(json, "flasher_stub", &use_stub);
    }
    if (swclk < 0 || swclk > 47 || swdio < 0 || swdio > 47) {
        return reply_err(err_buf, err_cap, PEX_EINVAL, "invalid swclk or swdio pin");
    }

    char drv[16] = "auto";
    pex_json_str(json, "driver", drv, sizeof drv);
    int is_auto = (!drv[0] || strcmp(drv, "auto") == 0);
    const swd_phy_ops_t *phy = swd_phy_select(drv);
    if (!phy) { return reply_err(err_buf, err_cap, PEX_ENOTSUP, "no matching SWD PHY driver"); }

    disconnect_all();
    s_phy_cfg.swclk_pin    = (uint8_t)swclk;
    s_phy_cfg.swdio_pin    = (uint8_t)swdio;
    s_phy_cfg.swdio_in_pin = (int16_t)swdio_in;
    s_phy_cfg.nreset_pin   = (int16_t)nreset;
    s_phy_cfg.freq_khz     = (uint32_t)khz;

    int rc = phy->init(&s_phy_cfg);
    if (rc < 0 && is_auto && strcmp(phy->name, "spi") == 0) {
        const swd_phy_ops_t *fb = swd_phy_select("gpio");
        if (fb) {
            phy = fb;
            rc = phy->init(&s_phy_cfg);
        }
    }
    if (rc < 0) {
        return reply_err(err_buf, err_cap, rc,
                         rc == PEX_EBUSY ? "pin or SPI peripheral busy" :
                         rc == PEX_EINVAL ? "invalid or reserved pin" : "PHY init failed");
    }
    s_phy = phy;

    rc = adiv5_connect_target(&s_dap, s_phy,
                              s_tgt ? s_tgt->targetsel : 0u,
                              s_tgt ? s_tgt->dormant : 0u,
                              s_tgt ? s_tgt->ap_base : 0u);
    if (rc < 0) {
        uint32_t dpidr = s_dap.dpidr, apidr = s_dap.ap_idr;
        disconnect_all();
        static char dmsg[96];
        pex_snprintf(dmsg, sizeof dmsg, "SWD connect failed (rc=%d dpidr=0x%08x apidr=0x%08x)",
                     rc, (unsigned)dpidr, (unsigned)apidr);
        return reply_err(err_buf, err_cap, rc, dmsg);
    }
    s_dap.no_flasher_stub = (uint8_t)(!use_stub);
    if (s_tgt && s_tgt->probe) {
        rc = s_tgt->probe(&s_dap, &s_tinfo);
        if (rc < 0) {
            uint32_t dpidr = s_dap.dpidr, apidr = s_dap.ap_idr;
            uint8_t rv = s_dap.rv_active, sba = s_dap.use_sba;
            disconnect_all();
            static char pmsg[96];
            pex_snprintf(pmsg, sizeof pmsg,
                         "target probe failed (rc=%d rv=%u sba=%u dpidr=0x%08x apidr=0x%08x)",
                         rc, (unsigned)rv, (unsigned)sba, (unsigned)dpidr, (unsigned)apidr);
            return reply_err(err_buf, err_cap, rc, pmsg);
        }
    }
    return PEX_OK;
}

/* ---- WebSocket bus ops ---------------------------------------------------- */
static int op_swd_ctl(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[24] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "caps") == 0 || strcmp(act, "status") == 0) {
        return build_caps_json(reply, cap);
    }
    if (strcmp(act, "connect") == 0) {
        int rc = connect_with_json(params, reply, cap);
        if (rc < 0) { return rc; }
        return build_caps_json(reply, cap);
    }
    if (strcmp(act, "disconnect") == 0) {
        disconnect_all();
        pex_snprintf(reply, cap, "{\"connected\":false}");
        return (int)strlen(reply);
    }
    if (!s_dap.connected) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }

    if (strcmp(act, "halt") == 0) {
        int rc = (s_tgt && s_tgt->halt) ? s_tgt->halt(&s_dap) : cm_halt(&s_dap);
        if (rc < 0) { return reply_err(reply, cap, rc, "halt failed"); }
        pex_snprintf(reply, cap, "{\"halted\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "resume") == 0) {
        int detach = 0;
        pex_json_bool(params, "detach", &detach);
        int rc = (s_tgt && s_tgt->resume) ? s_tgt->resume(&s_dap, detach) : cm_resume(&s_dap, detach);
        if (rc < 0) { return reply_err(reply, cap, rc, "resume failed"); }
        pex_snprintf(reply, cap, "{\"halted\":false}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "step") == 0) {
        int rc = (s_tgt && s_tgt->step) ? s_tgt->step(&s_dap) : cm_step(&s_dap);
        if (rc < 0) { return reply_err(reply, cap, rc, "step failed"); }
        pex_snprintf(reply, cap, "{\"halted\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "set_arch") == 0) {
        if (!s_tgt || !s_tgt->set_arch) { return reply_err(reply, cap, PEX_ENOTSUP, "arch switch unsupported"); }
        char arch[16] = "arm";
        int halt = 1;
        pex_json_str(params, "arch", arch, sizeof arch);
        pex_json_bool(params, "halt", &halt);
        int rc = s_tgt->set_arch(&s_dap, arch, halt);
        if (rc < 0) { return reply_err(reply, cap, rc, "set_arch failed"); }
        return build_caps_json(reply, cap);
    }
    if (strcmp(act, "reset") == 0) {
        int halt = 0, nreset = 0;
        pex_json_bool(params, "halt", &halt);
        pex_json_bool(params, "nreset", &nreset);
        int rc = (s_tgt && s_tgt->reset) ? s_tgt->reset(&s_dap, halt, nreset)
                                         : cm_reset(&s_dap, halt, nreset);
        if (rc < 0) { return reply_err(reply, cap, rc, "reset failed"); }
        pex_snprintf(reply, cap, "{\"reset\":true,\"halted\":%s}", halt ? "true" : "false");
        return (int)strlen(reply);
    }
    if (strcmp(act, "chip_erase") == 0) {
        if (!s_tgt || !s_tgt->chip_erase) { return reply_err(reply, cap, PEX_ENOTSUP, "unsupported"); }
        int rc = s_tgt->chip_erase(&s_dap);
        if (rc < 0) { return reply_err(reply, cap, rc, "chip erase failed"); }
        if (s_tgt->probe) { s_tgt->probe(&s_dap, &s_tinfo); }
        pex_snprintf(reply, cap, "{\"erased\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "regs") == 0) {
        if (s_tgt && s_tgt->read_regs) {
            int rc = s_tgt->read_regs(&s_dap, reply, cap);
            if (rc < 0) { return reply_err(reply, cap, rc, "reg read failed"); }
            return rc;
        }
        int rc = cm_halt(&s_dap);
        if (rc < 0) { return reply_err(reply, cap, rc, "halt failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_arr(&w, "regs");
        for (uint8_t r = 0; r <= 18; r++) {
            uint32_t v = 0;
            if (cm_reg_read(&s_dap, r, &v) < 0) { return reply_err(reply, cap, PEX_EIO, "reg read failed"); }
            char hex[12];
            pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)v);
            pex_jw_str(&w, NULL, hex);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }
    if (strcmp(act, "set_reg") == 0) {
        int64_t reg = 0;
        uint32_t val = 0;
        if (!pex_json_int(params, "reg", &reg) || reg < 0 || reg > 20 ||
            !parse_u32_field(params, "val", &val)) {
            return reply_err(reply, cap, PEX_EINVAL, "need reg and val");
        }
        int rc = cm_reg_write(&s_dap, (uint8_t)reg, val);
        if (rc < 0) { return reply_err(reply, cap, rc, "reg write failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true}");
        return (int)strlen(reply);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown action");
}

static int op_swd_mem(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!s_dap.connected) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }
#ifndef CONFIG_SWD_MEM_ACCESS
    return reply_err(reply, cap, PEX_ENOTSUP, "memory access disabled");
#else
    char act[16] = "read";
    pex_json_str(params, "action", act, sizeof act);
    uint32_t addr = 0;
    if (!parse_u32_field(params, "addr", &addr)) {
        return reply_err(reply, cap, PEX_EINVAL, "need addr");
    }
    int64_t width = 32;
    pex_json_int(params, "width", &width);

    if (strcmp(act, "read") == 0) {
        int64_t len = 4;
        pex_json_int(params, "len", &len);
        if (len <= 0 || len > 512) { return reply_err(reply, cap, PEX_EINVAL, "len must be 1..512"); }
        static uint8_t buf[512];
        int rc = PEX_OK;
        if (len == 4 && width == 32 && (addr & 3u) == 0) {
            uint32_t v = 0;
            rc = adiv5_mem_read32(&s_dap, addr, &v);
            memcpy(buf, &v, 4);
        } else if (len == 2 && width == 16 && (addr & 1u) == 0) {
            uint16_t v = 0;
            rc = adiv5_mem_read16(&s_dap, addr, &v);
            memcpy(buf, &v, 2);
        } else if (len == 1 && width == 8) {
            rc = adiv5_mem_read8(&s_dap, addr, buf);
        } else {
            rc = adiv5_mem_read(&s_dap, addr, buf, (uint32_t)len);
        }
        if (rc < 0) { return reply_err(reply, cap, rc, "read failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_hex(&w, "hex", buf, (size_t)len);
        if (len == 4) {
            uint32_t v = 0;
            memcpy(&v, buf, 4);
            char h[12];
            pex_snprintf(h, sizeof h, "0x%08x", (unsigned)v);
            pex_jw_str(&w, "u32", h);
        }
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }
    if (strcmp(act, "write") == 0) {
        uint32_t val = 0;
        static char hex[1025];
        static uint8_t buf[512];
        int rc;
        if (parse_u32_field(params, "val", &val)) {
            if (width == 8) { rc = adiv5_mem_write8(&s_dap, addr, (uint8_t)val); }
            else if (width == 16) { rc = adiv5_mem_write16(&s_dap, addr, (uint16_t)val); }
            else { rc = adiv5_mem_write32(&s_dap, addr, val); }
        } else if (pex_json_str(params, "hex", hex, sizeof hex)) {
            int n = hex_decode(hex, buf, sizeof buf);
            if (n <= 0) { return reply_err(reply, cap, PEX_EINVAL, "bad hex"); }
            rc = adiv5_mem_write(&s_dap, addr, buf, (uint32_t)n);
        } else {
            return reply_err(reply, cap, PEX_EINVAL, "need val or hex");
        }
        if (rc < 0) { return reply_err(reply, cap, rc, "write failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true}");
        return (int)strlen(reply);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown action");
#endif
}

static int op_swd_job(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "run";
    pex_json_str(params, "action", act, sizeof act);
    if (strcmp(act, "caps") == 0) { return build_caps_json(reply, cap); }
    if (strcmp(act, "status") == 0) { return swd_job_status_json(reply, cap); }
    if (strcmp(act, "abort") == 0) {
        size_t rlen = 0;
        const char *rraw = pex_json_find(params, "ref", &rlen);
        char tok[40];
        if (rraw && rlen > 0 && rlen < sizeof tok) {
            memcpy(tok, rraw, rlen);
            tok[rlen] = 0;
            int rc = swd_job_abort(tok);
            if (rc < 0) { return reply_err(reply, cap, rc, "ref not found"); }
        } else {
            swd_job_abort(NULL);
        }
        pex_snprintf(reply, cap, "{\"aborted\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "run") == 0) {
        return swd_job_submit(params, reply, cap);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown action");
}

static int op_swd_rtt(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
#ifndef CONFIG_SWD_RTT
    return reply_err(reply, cap, PEX_ENOTSUP, "RTT disabled in Kconfig");
#else
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);
    if (strcmp(act, "status") == 0) { return swd_rtt_status_json(reply, cap); }
    if (strcmp(act, "log_status") == 0) { return swd_rtt_log_status_json(reply, cap); }
    if (strcmp(act, "log_start") == 0) {
        char vol[16] = "auto", dir[32] = "", name[48] = "";
        uint32_t ch_mask = 0xFFu, quota_kb = 0u;
        pex_json_str(params, "vol", vol, sizeof vol);
        pex_json_str(params, "dir", dir, sizeof dir);
        pex_json_str(params, "name", name, sizeof name);
        parse_u32_field(params, "ch_mask", &ch_mask);
        parse_u32_field(params, "quota_kb", &quota_kb);
        char emsg[80] = "";
        int rc = swd_rtt_log_start(vol, dir, name, ch_mask, quota_kb, emsg, sizeof emsg);
        if (rc < 0) { return reply_err(reply, cap, rc, emsg[0] ? emsg : "log start failed"); }
        return swd_rtt_log_status_json(reply, cap);
    }
    if (strcmp(act, "log_pause") == 0) {
        int rc = swd_rtt_log_pause();
        if (rc < 0) { return reply_err(reply, cap, rc, "logger not recording"); }
        return swd_rtt_log_status_json(reply, cap);
    }
    if (strcmp(act, "log_resume") == 0) {
        int rc = swd_rtt_log_resume();
        if (rc < 0) { return reply_err(reply, cap, rc, "logger not paused"); }
        return swd_rtt_log_status_json(reply, cap);
    }
    if (strcmp(act, "log_stop") == 0) {
        swd_rtt_log_stop();
        return swd_rtt_log_status_json(reply, cap);
    }
    if (strcmp(act, "log_delete") == 0) {
        char path[120] = "", emsg[80] = "";
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_err(reply, cap, PEX_EINVAL, "missing path");
        }
        int rc = swd_rtt_log_delete(path, emsg, sizeof emsg);
        if (rc < 0) { return reply_err(reply, cap, rc, emsg[0] ? emsg : "delete failed"); }
        pex_snprintf(reply, cap, "{\"deleted\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "stop") == 0) {
        swd_rtt_stop();
        pex_snprintf(reply, cap, "{\"active\":false}");
        return (int)strlen(reply);
    }
    if (!s_dap.connected) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }
    if (strcmp(act, "start") == 0 || strcmp(act, "rescan") == 0) {
        uint32_t addr = 0, ch_mask = 1, poll_ms = CONFIG_SWD_RTT_POLL_MS;
        uint32_t scan_start = s_tinfo.ram_base ? s_tinfo.ram_base : CONFIG_SWD_RTT_SCAN_START;
        uint32_t scan_len   = s_tinfo.ram_size ? s_tinfo.ram_size : CONFIG_SWD_RTT_SCAN_LEN;
        int has_addr = (strcmp(act, "rescan") == 0) ? 0 : parse_u32_field(params, "addr", &addr);
        int ws_emit = 1;
        parse_u32_field(params, "ch_mask", &ch_mask);
        parse_u32_field(params, "poll_ms", &poll_ms);
        parse_u32_field(params, "scan_start", &scan_start);
        parse_u32_field(params, "scan_len", &scan_len);
        pex_json_bool(params, "ws_emit", &ws_emit);
        int rc = swd_rtt_start(addr, has_addr, ch_mask, poll_ms, ws_emit, scan_start, scan_len);
        if (rc < 0) { return reply_err(reply, cap, rc, "rtt start failed"); }
        return swd_rtt_status_json(reply, cap);
    }
    if (strcmp(act, "boot_capture") == 0) {
        uint32_t prev_cb = swd_rtt_last_cb_addr();
        swd_rtt_stop();

        int record = 0, nreset = 0, clear_cb = 1, scan_all = 0, ws_emit = 1;
        pex_json_bool(params, "record", &record);
        pex_json_bool(params, "nreset", &nreset);
        pex_json_bool(params, "clear_cb", &clear_cb);
        pex_json_bool(params, "scan_all", &scan_all);
        pex_json_bool(params, "ws_emit", &ws_emit);

        uint32_t ch_mask = 1u, poll_ms = 5u;
        uint32_t scan_start = s_tinfo.ram_base ? s_tinfo.ram_base : CONFIG_SWD_RTT_SCAN_START;
        uint32_t scan_len   = s_tinfo.ram_size ? s_tinfo.ram_size : CONFIG_SWD_RTT_SCAN_LEN;
        parse_u32_field(params, "ch_mask", &ch_mask);
        parse_u32_field(params, "poll_ms", &poll_ms);
        parse_u32_field(params, "scan_start", &scan_start);
        parse_u32_field(params, "scan_len", &scan_len);

        uint32_t addr = 0;
        int has_addr = parse_u32_field(params, "addr", &addr);
        if (!has_addr && !scan_all && prev_cb != 0u &&
            prev_cb >= scan_start && prev_cb < scan_start + scan_len) {
            addr = prev_cb;
            has_addr = 1;
        }

        if (record) {
            char vol[16] = "auto", dir[32] = "", name[48] = "", emsg[80] = "";
            uint32_t quota_kb = 0u;
            pex_json_str(params, "vol", vol, sizeof vol);
            pex_json_str(params, "dir", dir, sizeof dir);
            pex_json_str(params, "name", name, sizeof name);
            parse_u32_field(params, "quota_kb", &quota_kb);
            int lrc = swd_rtt_log_start(vol, dir, name, ch_mask ? ch_mask : 0xFFu, quota_kb, emsg, sizeof emsg);
            if (lrc < 0 && lrc != PEX_EBUSY) {
                return reply_err(reply, cap, lrc, emsg[0] ? emsg : "log start failed");
            }
        }

        int rc = (s_tgt && s_tgt->reset) ? s_tgt->reset(&s_dap, 1, nreset)
                                         : cm_reset(&s_dap, 1, nreset);
        if (rc < 0) { return reply_err(reply, cap, rc, "reset-halt failed"); }

        if (clear_cb && has_addr && addr != 0u) {
            (void)adiv5_mem_write32(&s_dap, addr, 0u);
        }

        rc = swd_rtt_start(addr, has_addr, ch_mask, poll_ms, ws_emit, scan_start, scan_len);
        if (rc < 0) { return reply_err(reply, cap, rc, "rtt start failed"); }

        rc = (s_tgt && s_tgt->resume) ? s_tgt->resume(&s_dap, 0) : cm_resume(&s_dap, 0);
        if (rc < 0) { return reply_err(reply, cap, rc, "resume failed"); }
        return swd_rtt_status_json(reply, cap);
    }
    if (strcmp(act, "write") == 0) {
        int64_t ch = 0;
        pex_json_int(params, "ch", &ch);
        if (ch < 0) { return reply_err(reply, cap, PEX_EINVAL, "bad channel"); }
        static uint8_t buf[256];
        static char txt[256];
        static char hex[513];
        int n = 0;
        if (pex_json_str(params, "hex", hex, sizeof hex)) {
            n = hex_decode(hex, buf, sizeof buf);
            if (n < 0) { return reply_err(reply, cap, n, "bad hex"); }
        } else if (pex_json_str(params, "data", txt, sizeof txt)) {
            n = (int)strlen(txt);
            memcpy(buf, txt, (size_t)n);
        } else {
            return reply_err(reply, cap, PEX_EINVAL, "need data or hex");
        }
        int wr = swd_rtt_write_ch((uint32_t)ch, buf, (uint32_t)n);
        if (wr < 0) { return reply_err(reply, cap, wr, "rtt write failed"); }
        pex_snprintf(reply, cap, "{\"written\":%d}", wr);
        return (int)strlen(reply);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown action");
#endif
}

static int op_swd_lfs(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
#ifndef CONFIG_SWD_TARGET_LFS
    (void)params;
    return reply_err(reply, cap, PEX_ENOTSUP, "target lfs2 disabled in Kconfig");
#else
    return swd_lfs_op(params, reply, cap);
#endif
}

#ifdef SWD_HAS_EFR32_DCI
static int parse_dci_slot(const char *params, uint8_t *slot_out) {
    char s[16] = "";
    if (!pex_json_str(params, "slot", s, sizeof s)) { return PEX_EINVAL; }
    if (strcmp(s, "sign") == 0) { *slot_out = EFR32_DCI_SLOT_SIGN; return PEX_OK; }
    if (strcmp(s, "command") == 0 || strcmp(s, "cmd") == 0) {
        *slot_out = EFR32_DCI_SLOT_COMMAND;
        return PEX_OK;
    }
    return PEX_EINVAL;
}

static int dci_err(char *reply, size_t cap, int rc, uint16_t se_st, const char *what) {
    static char msg[96];
    pex_snprintf(msg, sizeof msg, "%s (rc=%d se_status=0x%04x)", what, rc, (unsigned)se_st);
    return reply_err(reply, cap, rc, msg);
}

static int op_swd_dci(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!s_dap.connected) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }
    char act[32] = "se_status";
    pex_json_str(params, "action", act, sizeof act);
    uint16_t se_st = 0;

    if (strcmp(act, "se_status") == 0) {
        uint32_t words[9];
        uint32_t n = 0;
        int rc = efr32_dci_read_se_status(&s_dap, words, &n, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI se_status failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_int(&w, "boot_status", (int64_t)words[0]);
        if (n >= 6u) {
            char fw[24];
            uint32_t v = words[5];
            pex_snprintf(fw, sizeof fw, "%u.%u.%u",
                         (unsigned)((v >> 16) & 0xFFu),
                         (unsigned)((v >> 8) & 0xFFu),
                         (unsigned)(v & 0xFFu));
            pex_jw_str(&w, "se_fw", fw);
        }
        if (n >= 8u) {
            uint32_t dbg = words[7];
            pex_jw_bool(&w, "debug_lock_applied",   (dbg & (1u << 0)) != 0u);
            pex_jw_bool(&w, "device_erase_enabled", (dbg & (1u << 1)) != 0u);
            pex_jw_bool(&w, "secure_debug_enabled", (dbg & (1u << 2)) != 0u);
            pex_jw_bool(&w, "debug_lock_active",    (dbg & (1u << 5)) != 0u);
        }
        if (n >= 9u) {
            int otp_init = (words[8] != 0xFFFFFFFFu);
            pex_jw_bool(&w, "otp_init", otp_init);
            pex_jw_bool(&w, "secure_boot", otp_init && ((words[8] & 1u) != 0u));
        }
        pex_jw_arr(&w, "words");
        for (uint32_t i = 0; i < n; i++) {
            char hex[12];
            pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)words[i]);
            pex_jw_str(&w, NULL, hex);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "se_serial") == 0) {
        uint8_t ser[16];
        int rc = efr32_dci_read_se_serial(&s_dap, ser, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI se_serial failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_hex(&w, "serial_hex", ser, 16u);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "read_otp_config") == 0) {
        uint32_t cfg[6];
        int rc = efr32_dci_read_otp_config(&s_dap, cfg, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI read_otp_config failed"); }
        uint8_t raw[24];
        for (uint32_t i = 0; i < 6u; i++) {
            raw[i * 4u + 0u] = (uint8_t)(cfg[i] & 0xFFu);
            raw[i * 4u + 1u] = (uint8_t)((cfg[i] >> 8) & 0xFFu);
            raw[i * 4u + 2u] = (uint8_t)((cfg[i] >> 16) & 0xFFu);
            raw[i * 4u + 3u] = (uint8_t)((cfg[i] >> 24) & 0xFFu);
        }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_bool(&w, "secure_boot", (cfg[0] & (1u << 16)) != 0u);
        pex_jw_hex(&w, "hex", raw, 24u);
        pex_jw_arr(&w, "words");
        for (uint32_t i = 0; i < 6u; i++) {
            char hex[12];
            pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)cfg[i]);
            pex_jw_str(&w, NULL, hex);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "read_pubkey") == 0) {
        uint8_t slot = 0;
        if (parse_dci_slot(params, &slot) < 0) {
            return reply_err(reply, cap, PEX_EINVAL, "slot must be 'sign' or 'command'");
        }
        uint8_t key[64];
        int rc = efr32_dci_read_pubkey(&s_dap, slot, key, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI read_pubkey failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "slot", slot == EFR32_DCI_SLOT_SIGN ? "sign" : "command");
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_hex(&w, "hex", key, 64u);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "get_challenge") == 0) {
        uint8_t chal[16];
        int rc = efr32_dci_get_challenge(&s_dap, chal, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI get_challenge failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_hex(&w, "challenge_hex", chal, 16u);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "roll_challenge") == 0) {
        uint8_t chal[16];
        int rc = efr32_dci_roll_challenge(&s_dap, chal, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI roll_challenge failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_hex(&w, "challenge_hex", chal, 16u);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "open_debug") == 0) {
        uint32_t unlock_bits = EFR32_DCI_DEBUG_UNLOCK_ALL;
        (void)parse_u32_field(params, "unlock_bits", &unlock_bits);
        char hexbuf[452];
        uint8_t tok[EFR32_DCI_UNLOCK_TOKEN_SIZE];
        int tok_len = 0;
        if (pex_json_str(params, "token_hex", hexbuf, sizeof hexbuf) && hexbuf[0]) {
            tok_len = hex_decode(hexbuf, tok, sizeof tok);
            if (tok_len != (int)EFR32_DCI_UNLOCK_TOKEN_SIZE) {
                memset(hexbuf, 0, sizeof hexbuf);
                return reply_err(reply, cap, PEX_EINVAL,
                                 "token_hex must be 220 bytes (440 hex chars: 156B access_cert + 64B challenge_sig)");
            }
        } else {
            int ok_cert = pex_json_str(params, "cert_hex", hexbuf, sizeof hexbuf) &&
                          hex_decode(hexbuf, tok, EFR32_DCI_ACCESS_CERT_SIZE) == (int)EFR32_DCI_ACCESS_CERT_SIZE;
            int ok_sig = ok_cert && pex_json_str(params, "sig_hex", hexbuf, sizeof hexbuf) &&
                         hex_decode(hexbuf, tok + EFR32_DCI_ACCESS_CERT_SIZE, EFR32_DCI_CHALLENGE_SIG_SIZE) == (int)EFR32_DCI_CHALLENGE_SIG_SIZE;
            if (!ok_sig) {
                memset(hexbuf, 0, sizeof hexbuf);
                return reply_err(reply, cap, PEX_EINVAL,
                                 "need token_hex (220B) or cert_hex (156B) + sig_hex (64B)");
            }
            tok_len = (int)EFR32_DCI_UNLOCK_TOKEN_SIZE;
        }
        memset(hexbuf, 0, sizeof hexbuf);

        int rc = efr32_dci_open_debug(&s_dap, unlock_bits, tok, (uint32_t)tok_len, &se_st);
        memset(tok, 0, sizeof tok);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI open_debug failed"); }

        /* Re-probe AHB-AP #0 so s_tinfo reflects unlocked state immediately */
        if (s_tgt && s_tgt->probe) {
            (void)s_tgt->probe(&s_dap, &s_tinfo);
        }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_int(&w, "se_status", (int64_t)se_st);
        pex_jw_bool(&w, "unlocked", !s_tinfo.locked);
        pex_jw_bool(&w, "locked", s_tinfo.locked ? 1 : 0);
        pex_jw_int(&w, "id_reg", (int64_t)s_tinfo.id_reg);
        pex_jw_int(&w, "flash_size", (int64_t)s_tinfo.flash_size);
        pex_jw_int(&w, "ram_base", (int64_t)s_tinfo.ram_base);
        pex_jw_int(&w, "ram_size", (int64_t)s_tinfo.ram_size);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    /* All OTP / key / lifecycle mutations require explicit confirm: true */
    int confirm = 0;
    pex_json_bool(params, "confirm", &confirm);
    if (!confirm) {
        return reply_err(reply, cap, PEX_EINVAL, "OTP/lock operation requires confirm:true");
    }

    if (strcmp(act, "write_pubkey") == 0) {
        uint8_t slot = 0;
        if (parse_dci_slot(params, &slot) < 0) {
            return reply_err(reply, cap, PEX_EINVAL, "slot must be 'sign' or 'command'");
        }
        static char hex[140];
        uint8_t key[64];
        if (!pex_json_str(params, "hex", hex, sizeof hex) || hex_decode(hex, key, 64u) != 64) {
            return reply_err(reply, cap, PEX_EINVAL, "need 64-byte (128 hex char) raw ECDSA-P256 pubkey");
        }
        int verify = 1;
        pex_json_bool(params, "verify", &verify);
        int rc = efr32_dci_write_pubkey(&s_dap, slot, key, verify, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI write_pubkey failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"slot\":\"%s\",\"verified\":%s,\"se_status\":0}",
                     slot == EFR32_DCI_SLOT_SIGN ? "sign" : "command", verify ? "true" : "false");
        return (int)strlen(reply);
    }

    if (strcmp(act, "write_aes_key") == 0) {
        char hex[40];
        uint8_t key[16];
        if (!pex_json_str(params, "hex", hex, sizeof hex) || hex_decode(hex, key, 16u) != 16) {
            return reply_err(reply, cap, PEX_EINVAL, "need 16-byte (32 hex char) AES-128 key");
        }
        int rc = efr32_dci_write_aes128(&s_dap, key, &se_st);
        memset(key, 0, sizeof key);
        memset(hex, 0, sizeof hex);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI write_aes_key failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"se_status\":0}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "write_otp_config") == 0) {
        char hex[64];
        uint8_t raw[24];
        if (!pex_json_str(params, "hex", hex, sizeof hex) || hex_decode(hex, raw, 24u) != 24) {
            return reply_err(reply, cap, PEX_EINVAL, "need 24-byte (48 hex char) OTP config");
        }
        uint32_t cfg[6];
        for (uint32_t i = 0; i < 6u; i++) {
            cfg[i] = (uint32_t)raw[i * 4u] | ((uint32_t)raw[i * 4u + 1u] << 8) |
                     ((uint32_t)raw[i * 4u + 2u] << 16) | ((uint32_t)raw[i * 4u + 3u] << 24);
        }
        int verify = 1;
        pex_json_bool(params, "verify", &verify);
        int rc = efr32_dci_write_otp_config(&s_dap, cfg, verify, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI write_otp_config failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"verified\":%s,\"se_status\":0}",
                     verify ? "true" : "false");
        return (int)strlen(reply);
    }

    if (strcmp(act, "lock_debug") == 0) {
        int rc = efr32_dci_lock_debug(&s_dap, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI lock_debug failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"locked\":true,\"se_status\":0}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "enable_secure_debug") == 0) {
        int rc = efr32_dci_enable_secure_debug(&s_dap, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI enable_secure_debug failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"secure_debug_enabled\":true,\"se_status\":0}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "disable_secure_debug") == 0) {
        int rc = efr32_dci_disable_secure_debug(&s_dap, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI disable_secure_debug failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"secure_debug_enabled\":false,\"se_status\":0}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "disable_device_erase") == 0) {
        int rc = efr32_dci_disable_device_erase(&s_dap, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI disable_device_erase failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"device_erase_disabled\":true,\"se_status\":0}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "erase_device") == 0) {
        int rc = efr32_dci_erase_device(&s_dap, &se_st);
        if (rc < 0) { return dci_err(reply, cap, rc, se_st, "DCI erase_device failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"erased\":true,\"se_status\":0}");
        return (int)strlen(reply);
    }

    return reply_err(reply, cap, PEX_EINVAL, "unknown dci action");
}
#endif

/* ---- Exported C API for sibling PEX modules ------------------------------- */
int swd_rtt_subscribe(const char *mod_name, uint32_t fn_addr, void *arg, uint32_t ch_mask) {
#ifdef CONFIG_SWD_RTT
    return swd_rtt_sub_add(mod_name, fn_addr, arg, ch_mask);
#else
    (void)mod_name; (void)fn_addr; (void)arg; (void)ch_mask;
    return PEX_ENOTSUP;
#endif
}
PEX_EXPORT(swd_rtt_subscribe);

int swd_rtt_unsubscribe(int sub_id) {
#ifdef CONFIG_SWD_RTT
    return swd_rtt_sub_del(sub_id);
#else
    (void)sub_id;
    return PEX_ENOTSUP;
#endif
}
PEX_EXPORT(swd_rtt_unsubscribe);

int swd_rtt_write(uint32_t ch, const void *data, uint32_t len) {
#ifdef CONFIG_SWD_RTT
    return swd_rtt_write_ch(ch, (const uint8_t *)data, len);
#else
    (void)ch; (void)data; (void)len;
    return PEX_ENOTSUP;
#endif
}
PEX_EXPORT(swd_rtt_write);

int swd_rtt_read(uint32_t ch, void *out, uint32_t cap) {
#ifdef CONFIG_SWD_RTT
    return swd_rtt_read_pull(ch, (uint8_t *)out, cap);
#else
    (void)ch; (void)out; (void)cap;
    return PEX_ENOTSUP;
#endif
}
PEX_EXPORT(swd_rtt_read);

int swd_mem_read32(uint32_t addr, uint32_t *out) { return adiv5_mem_read32(&s_dap, addr, out); }
PEX_EXPORT(swd_mem_read32);

int swd_mem_write32(uint32_t addr, uint32_t val) { return adiv5_mem_write32(&s_dap, addr, val); }
PEX_EXPORT(swd_mem_write32);

int swd_ctl_halt(void) { return cm_halt(&s_dap); }
PEX_EXPORT(swd_ctl_halt);

int swd_ctl_resume(void) { return cm_resume(&s_dap, 0); }
PEX_EXPORT(swd_ctl_resume);

int swd_ctl_reset(int halt_after, int use_nreset) { return cm_reset(&s_dap, halt_after, use_nreset); }
PEX_EXPORT(swd_ctl_reset);

/* ---- PEX lifecycle -------------------------------------------------------- */
int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host;
    switch (reason) {
    case PEX_INIT:
        s_tgt = swd_target_get();
        swd_job_init(&s_dap, s_tgt, &s_tinfo);
#ifdef CONFIG_SWD_RTT
        swd_rtt_init(&s_dap);
#endif
#ifdef CONFIG_SWD_TARGET_LFS
        swd_lfs_init(&s_dap, s_tgt, &s_tinfo);
#endif
        return PEX_OK;
    case PEX_APP_RUN: {
        int rc = pex_bus_op("swd.ctl", op_swd_ctl, NULL);
        if (rc < 0) { return rc; }
        rc = pex_bus_op("swd.mem", op_swd_mem, NULL);
        if (rc < 0) { return rc; }
        rc = pex_bus_op("swd.job", op_swd_job, NULL);
        if (rc < 0) { return rc; }
        rc = pex_bus_op("swd.rtt", op_swd_rtt, NULL);
        if (rc < 0) { return rc; }
        rc = pex_bus_op("swd.lfs", op_swd_lfs, NULL);
        if (rc < 0) { return rc; }
        (void)swd_stream_register();
        if (pex_avail(pex_bus_declare_events)) {
            static PEX_PTR_TABLE pex_ev_desc_t k_evs[] = {
                { "swd.rtt.attached", PEX_EV_STATE, 0u },
                { "swd.rtt.up",       PEX_EV_BURST, 0u },
                { "swd.rtt.log",      PEX_EV_MED,   0u },
                { "swd.job.step",     PEX_EV_RPC,   0u },
                { "swd.job.done",     PEX_EV_RPC,   0u },
            };
            (void)pex_bus_declare_events(k_evs, 5u);
        }
#ifdef SWD_HAS_EFR32_DCI
        rc = pex_bus_op("swd.dci", op_swd_dci, NULL);
        if (rc < 0) { return rc; }
#endif
#ifdef CONFIG_SWD_RTT
        if (pex_has(17u) >= 0x00010000u && pex_avail(pex_ui_register)) {
            if (pex_ui_register(SWD_RTT_UI_ID, SWD_RTT_UI_TITLE, SWD_RTT_UI_ENTRY) == PEX_OK) {
                s_ui_registered = 1;
            }
        }
#endif
        const char *cfg = (const char *)arg;
        if (cfg && cfg[0]) {
            int64_t dummy = 0;
            if (pex_json_int(cfg, "swclk", &dummy)) {
                char err[96];
                if (connect_with_json(cfg, err, sizeof err) < 0) {
                    pex_log(PEX_LOG_WARN, "auto-connect failed: %s", err);
                }
            }
        }
        return PEX_OK;
    }
    case PEX_APP_STOP:
    case PEX_DEINIT:
        pex_bus_op_remove("swd.ctl");
        pex_bus_op_remove("swd.mem");
        pex_bus_op_remove("swd.job");
        pex_bus_op_remove("swd.rtt");
        pex_bus_op_remove("swd.lfs");
        swd_stream_unregister();
#ifdef SWD_HAS_EFR32_DCI
        pex_bus_op_remove("swd.dci");
#endif
        disconnect_all();
#ifdef CONFIG_SWD_RTT
        if (s_ui_registered && pex_avail(pex_ui_unregister)) {
            (void)pex_ui_unregister(SWD_RTT_UI_ID);
            s_ui_registered = 0;
        }
        swd_rtt_deinit();
#endif
        swd_job_deinit();
        return PEX_OK;
    default:
        return PEX_OK;
    }
}
