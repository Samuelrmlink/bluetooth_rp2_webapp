/*
 * Host unit tests for pex/modules/mcu_commander:
 *   - PEX Group ui registration/unregistration
 *   - Backend discovery, capability normalization, auto-launch & switching
 *   - Standardized .tar / .bin flashing (SD & LFS -> swd.job, BLE -> mcumgr.upload)
 *   - Raw memory read32/write32 via sibling PEX_EXPORT symbols
 *   - Hardware register GPIO HAL across RP2040, RP2350 (low+high+ISO), EFR32MG21/MG24, SAMD21
 *   - Target SPI master loopback (mode 0 & 3) and Target I2C master scan + xfer
 *   - Standardized RTT auto-RAM bounds and C PEX_EXPORT ABI
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mcu_commander.h"
#include "mcu_hal.h"
#include "pex.h"

static int g_fail;
static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL (mcu_commander): %s\n", msg);
    g_fail++;
}

/* ---- Simulated Bus & Module Registry -------------------------------------- */
typedef struct { char name[32]; pex_op_fn fn; void *arg; } sim_op_t;
static sim_op_t g_ops[16];
static int g_nops;

typedef struct {
    char name[24];
    char state[16];
    int  refs;
} sim_mod_t;
static sim_mod_t g_mods[] = {
    { "swd_rp2040",    "installed", 0 },
    { "swd_rp2350",    "installed", 0 },
    { "swd_efr32mg21", "installed", 0 },
    { "swd_efr32mg24", "installed", 0 },
    { "swd_samd21",    "installed", 0 },
    { "mcumgr_ble",    "running",   0 },
};
static const int g_nmods = (int)(sizeof(g_mods) / sizeof(g_mods[0]));

static int g_ui_reg_count;
static char g_ui_id[32];
static char g_ui_entry[64];

static char g_last_bus_op[32];
static char g_last_bus_params[512];
static int  g_launch_calls;
static int  g_stop_calls;

/* ---- Simulated Target Register Bank + SPI/I2C Virtual Devices ------------- */
typedef struct { uint32_t addr; uint32_t val; } reg_t;
static reg_t g_regs[256];
static int   g_nregs;

/* SPI loopback: track MOSI -> MISO on EFR32MG24 Port A */
static int g_spi_loopback;
static uint32_t g_spi_mosi_bit;
static uint32_t g_spi_miso_bit;

/* Virtual I2C slave at 0x3C on EFR32MG24 Port A (SDA=PA4, SCL=PA5) */
static int g_i2c_sim;
static uint8_t g_i2c_sda_bit = 4u, g_i2c_scl_bit = 5u;
static uint8_t g_i2c_prev_sda = 1u, g_i2c_prev_scl = 1u;
static int g_i2c_phase;     /* 0=idle, 1=addr, 2=ack_addr, 3=tx, 4=ack_tx, 5=rx, 6=ack_rx */
static int g_i2c_bit;
static uint8_t g_i2c_byte;
static uint8_t g_i2c_drive_sda = 1u; /* 1=release, 0=pull low */
static uint8_t g_i2c_rx_data[2] = { 0xABu, 0xCDu };
static int g_i2c_rx_idx;

static void reset_regs(void) { g_nregs = 0; }

static uint32_t *find_reg(uint32_t addr, int create) {
    for (int i = 0; i < g_nregs; i++) {
        if (g_regs[i].addr == addr) { return &g_regs[i].val; }
    }
    if (!create || g_nregs >= 256) { return NULL; }
    g_regs[g_nregs].addr = addr;
    g_regs[g_nregs].val = 0u;
    return &g_regs[g_nregs++].val;
}

static void i2c_sim_step(void) {
    uint32_t *model = find_reg(0x4003C004u, 1);
    uint32_t *dout  = find_reg(0x4003C010u, 1);
    uint32_t *din   = find_reg(0x4003C014u, 1);

    uint32_t sda_mode = (*model >> (g_i2c_sda_bit * 4u)) & 0xFu;
    uint32_t scl_mode = (*model >> (g_i2c_scl_bit * 4u)) & 0xFu;
    uint8_t master_sda = (sda_mode == 4u) ? (uint8_t)((*dout >> g_i2c_sda_bit) & 1u) : 1u;
    uint8_t scl        = (scl_mode == 4u) ? (uint8_t)((*dout >> g_i2c_scl_bit) & 1u) : 1u;
    uint8_t sda        = (master_sda && g_i2c_drive_sda) ? 1u : 0u;

    /* START / STOP detection when SCL is high */
    if (scl && g_i2c_prev_scl) {
        if (g_i2c_prev_sda && !master_sda) {
            g_i2c_phase = 1; g_i2c_bit = 0; g_i2c_byte = 0; g_i2c_drive_sda = 1u;
        } else if (!g_i2c_prev_sda && master_sda) {
            g_i2c_phase = 0; g_i2c_drive_sda = 1u;
        }
    } else if (!g_i2c_prev_scl && scl) {
        /* Rising edge of SCL: sample master data */
        if (g_i2c_phase == 1) {
            g_i2c_byte = (uint8_t)((g_i2c_byte << 1) | master_sda);
            g_i2c_bit++;
        } else if (g_i2c_phase == 3) {
            g_i2c_byte = (uint8_t)((g_i2c_byte << 1) | master_sda);
            g_i2c_bit++;
        } else if (g_i2c_phase == 5) {
            g_i2c_bit++;
        }
    } else if (g_i2c_prev_scl && !scl) {
        /* Falling edge of SCL: update slave SDA output */
        if (g_i2c_phase == 1 && g_i2c_bit == 8) {
            uint8_t a7 = g_i2c_byte >> 1;
            int is_rd = g_i2c_byte & 1;
            if (a7 == 0x3Cu) {
                g_i2c_drive_sda = 0u; /* ACK */
                g_i2c_phase = is_rd ? 20 : 2;
            } else {
                g_i2c_drive_sda = 1u; /* NACK */
                g_i2c_phase = 0;
            }
        } else if (g_i2c_phase == 2) {
            g_i2c_drive_sda = 1u;
            g_i2c_phase = 3; g_i2c_bit = 0; g_i2c_byte = 0;
        } else if (g_i2c_phase == 20) {
            /* Start sending first RX byte MSB */
            g_i2c_phase = 5; g_i2c_bit = 0; g_i2c_rx_idx = 0;
            g_i2c_drive_sda = (uint8_t)((g_i2c_rx_data[0] >> 7) & 1u);
        } else if (g_i2c_phase == 3 && g_i2c_bit == 8) {
            g_i2c_drive_sda = 0u; /* ACK TX byte */
            g_i2c_phase = 4;
        } else if (g_i2c_phase == 4) {
            g_i2c_drive_sda = 1u;
            g_i2c_phase = 3; g_i2c_bit = 0; g_i2c_byte = 0;
        } else if (g_i2c_phase == 5) {
            if (g_i2c_bit < 8) {
                uint8_t b = g_i2c_rx_data[g_i2c_rx_idx & 1];
                g_i2c_drive_sda = (uint8_t)((b >> (7 - g_i2c_bit)) & 1u);
            } else {
                g_i2c_drive_sda = 1u; /* release for master ACK/NACK */
                g_i2c_phase = 6;
            }
        } else if (g_i2c_phase == 6) {
            g_i2c_rx_idx++;
            g_i2c_phase = 5; g_i2c_bit = 0;
            uint8_t b = g_i2c_rx_data[g_i2c_rx_idx & 1];
            g_i2c_drive_sda = (uint8_t)((b >> 7) & 1u);
        }
    }

    sda = (master_sda && g_i2c_drive_sda) ? 1u : 0u;
    *din = (*din & ~((1u << g_i2c_sda_bit) | (1u << g_i2c_scl_bit))) |
           ((uint32_t)sda << g_i2c_sda_bit) | ((uint32_t)scl << g_i2c_scl_bit);
    g_i2c_prev_sda = master_sda;
    g_i2c_prev_scl = scl;
}

static int mock_mem_rd32(uint32_t addr, uint32_t *out) {
    uint32_t *p = find_reg(addr, 0);
    *out = p ? *p : 0u;
    return PEX_OK;
}

static int mock_mem_wr32(uint32_t addr, uint32_t val) {
    /* Emulate EFR32 DOUT_SET / DOUT_CLR aliases -> DOUT & DIN */
    if (addr >= 0x4003D000u && addr < 0x4003E000u) {
        uint32_t base = addr - 0x1000u;
        uint32_t *p = find_reg(base, 1);
        *p |= val;
        if ((base & 0x3Fu) == 0x10u) {
            uint32_t *din = find_reg(base + 4u, 1);
            *din = *p;
        }
    } else if (addr >= 0x4003E000u && addr < 0x4003F000u) {
        uint32_t base = addr - 0x2000u;
        uint32_t *p = find_reg(base, 1);
        *p &= ~val;
        if ((base & 0x3Fu) == 0x10u) {
            uint32_t *din = find_reg(base + 4u, 1);
            *din = *p;
        }
    } else {
        uint32_t *p = find_reg(addr, 1);
        *p = val;
    }

    if (g_spi_loopback && (addr == 0x4003D010u || addr == 0x4003E010u)) {
        uint32_t *dout = find_reg(0x4003C010u, 1);
        uint32_t *din  = find_reg(0x4003C014u, 1);
        uint32_t bit = (*dout >> g_spi_mosi_bit) & 1u;
        *din = (*din & ~(1u << g_spi_miso_bit)) | (bit << g_spi_miso_bit);
    }
    if (g_i2c_sim && (addr == 0x4003C004u || addr == 0x4003D010u || addr == 0x4003E010u)) {
        i2c_sim_step();
    }
    return PEX_OK;
}

/* ---- PEX Host API Stubs --------------------------------------------------- */
uint32_t pex_has(uint32_t group) { (void)group; return 0x00010001u; }
int pex_snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int r = vsnprintf(buf, n, fmt, ap); va_end(ap); return r;
}
void pex_log(int lvl, const char *fmt, ...) { (void)lvl; (void)fmt; }

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = fn; g_ops[i].arg = arg; return PEX_OK; }
    }
    if (g_nops >= 16) { return PEX_ENOMEM; }
    snprintf(g_ops[g_nops].name, sizeof g_ops[0].name, "%s", name);
    g_ops[g_nops].fn = fn;
    g_ops[g_nops].arg = arg;
    g_nops++;
    return PEX_OK;
}

int pex_bus_op_remove(const char *name) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].name[0] = 0; g_ops[i].fn = NULL; return PEX_OK; }
    }
    return PEX_ENOENT;
}

int pex_bus_emit(const char *topic, const char *json) { (void)topic; (void)json; return PEX_OK; }

int pex_bus_call(const char *op, const char *params, char *reply, size_t cap) {
    snprintf(g_last_bus_op, sizeof g_last_bus_op, "%s", op);
    snprintf(g_last_bus_params, sizeof g_last_bus_params, "%s", params ? params : "{}");
    if (strcmp(op, "swd.ctl") == 0) {
        snprintf(reply, cap, "{\"connected\":true,\"dpidr\":1805657207}");
        return (int)strlen(reply);
    }
    if (strcmp(op, "swd.job") == 0) {
        snprintf(reply, cap, "{\"started\":true,\"job\":1}");
        return (int)strlen(reply);
    }
    if (strcmp(op, "swd.rtt") == 0) {
        snprintf(reply, cap, "{\"active\":true,\"attached\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(op, "mcumgr.upload") == 0) {
        snprintf(reply, cap, "{\"started\":true,\"via\":\"ble\"}");
        return (int)strlen(reply);
    }
    snprintf(reply, cap, "{\"ok\":true}");
    return (int)strlen(reply);
}

static sim_mod_t *find_sim_mod(const char *name) {
    for (int i = 0; i < g_nmods; i++) {
        if (strcmp(g_mods[i].name, name) == 0) { return &g_mods[i]; }
    }
    return NULL;
}

int pex_bus_mod_launch(const char *name, const char *cfg) {
    (void)cfg;
    sim_mod_t *m = find_sim_mod(name);
    if (!m) { return PEX_ENOENT; }
    /* Match real pex_load.c: task-less SWD bus-op apps transition to "exited"
     * right after PEX_APP_RUN returns while staying loaded and live. */
    snprintf(m->state, sizeof m->state, "%s",
             strncmp(name, "swd_", 4) == 0 ? "exited" : "running");
    g_launch_calls++;
    return PEX_OK;
}

int pex_bus_mod_stop(const char *name, int unload) {
    sim_mod_t *m = find_sim_mod(name);
    if (!m) { return PEX_ENOENT; }
    snprintf(m->state, sizeof m->state, "%s", unload ? "installed" : "stopped");
    g_stop_calls++;
    return PEX_OK;
}

int pex_bus_mod_state(const char *name, char *out, size_t cap) {
    sim_mod_t *m = find_sim_mod(name);
    if (!m) { return PEX_ENOENT; }
    snprintf(out, cap, "%s", m->state);
    return PEX_OK;
}

int pex_bus_mod_installed(char *out, size_t cap) {
    snprintf(out, cap, "{\"installed\":[]}");
    return (int)strlen(out);
}

pex_mod_t *pex_find(const char *name) {
    sim_mod_t *m = find_sim_mod(name);
    if (!m || (strcmp(m->state, "running") != 0 && strcmp(m->state, "exited") != 0)) { return NULL; }
    return (pex_mod_t *)m;
}
void pex_ref(pex_mod_t *m)   { ((sim_mod_t *)m)->refs++; }
void pex_unref(pex_mod_t *m) { ((sim_mod_t *)m)->refs--; }

enum { SYM_RD32 = 1, SYM_WR32 = 2, SYM_RTT_WR = 3, SYM_RTT_RD = 4 };
uint32_t pex_sym(pex_mod_t *m, const char *name) {
    (void)m;
    if (strcmp(name, "swd_mem_read32") == 0)  { return SYM_RD32; }
    if (strcmp(name, "swd_mem_write32") == 0) { return SYM_WR32; }
    if (strcmp(name, "swd_rtt_write") == 0)   { return SYM_RTT_WR; }
    if (strcmp(name, "swd_rtt_read") == 0)    { return SYM_RTT_RD; }
    return 0u;
}

uint64_t pex_call(pex_mod_t *m, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    (void)m; (void)a3;
    if (fn == SYM_RD32) {
        return (uint64_t)(uint32_t)mock_mem_rd32(a0, (uint32_t *)(uintptr_t)a1);
    }
    if (fn == SYM_WR32) {
        return (uint64_t)(uint32_t)mock_mem_wr32(a0, a1);
    }
    if (fn == SYM_RTT_WR) {
        return (uint64_t)a2;
    }
    if (fn == SYM_RTT_RD) {
        return 0u;
    }
    return (uint64_t)(uint32_t)PEX_ENOENT;
}

int pex_fs_media(pex_fs_media_t *out) {
    memset(out, 0, sizeof *out);
    out->lfs_ok = 1; out->lfs_free = 256 * 1024; out->lfs_total = 1200 * 1024;
    snprintf(out->sd_state, sizeof out->sd_state, "ready");
    out->sd_free = 1024ull * 1024ull * 512ull;
    out->sd_total = 1024ull * 1024ull * 1024ull;
    return PEX_OK;
}

int pex_ui_register(const char *id, const char *title, const char *entry) {
    (void)title;
    g_ui_reg_count++;
    snprintf(g_ui_id, sizeof g_ui_id, "%s", id);
    snprintf(g_ui_entry, sizeof g_ui_entry, "%s", entry);
    return PEX_OK;
}

int pex_ui_unregister(const char *id) {
    if (strcmp(g_ui_id, id) == 0) { g_ui_id[0] = 0; g_ui_reg_count--; }
    return PEX_OK;
}

static int call_op(const char *name, const char *params, char *out, size_t cap) {
    for (int i = 0; i < g_nops; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params, out, cap);
        }
    }
    return PEX_ENOENT;
}

extern int pex_main(const pex_host_t *host, uint32_t reason, void *arg);

int main(void) {
    char reply[2048];

    /* 1. Startup & PEX Group ui registration */
    expect(pex_main(NULL, PEX_INIT, NULL) == PEX_OK, "PEX_INIT ok");
    expect(pex_main(NULL, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN ok");
    expect(g_ui_reg_count == 1, "pex_ui_register called once");
    expect(strcmp(g_ui_id, "mcu_commander") == 0, "ui id matches");
    expect(strcmp(g_ui_entry, "js/pexui/mcu_commander/index.js") == 0, "ui entry matches");

    /* 2. Backends discovery & media */
    int rc = call_op("mcu.backends", "{}", reply, sizeof reply);
    expect(rc > 0, "mcu.backends succeeded");
    expect(strstr(reply, "\"swd_efr32mg24\"") != NULL, "lists swd_efr32mg24");
    expect(strstr(reply, "\"swd_rp2350\"") != NULL, "lists swd_rp2350");
    expect(strstr(reply, "\"mcumgr_ble\"") != NULL, "lists mcumgr_ble");
    expect(strstr(reply, "\"sd_ready\":true") != NULL, "reports sd_ready");

    /* 3. Auto-launch installed backend + stop competing SWD backend */
    rc = call_op("mcu.target", "{\"action\":\"connect\",\"backend\":\"swd_rp2350\",\"swclk\":21,\"swdio\":20}", reply, sizeof reply);
    expect(rc > 0 && g_launch_calls == 1, "launched swd_rp2350");
    expect(strcmp(g_last_bus_op, "swd.ctl") == 0, "delegated connect to swd.ctl");

    rc = call_op("mcu.target", "{\"action\":\"select\",\"backend\":\"efr32mg24\"}", reply, sizeof reply);
    expect(rc > 0 && g_launch_calls == 2 && g_stop_calls == 1, "switched to swd_efr32mg24 and stopped swd_rp2350");
    expect(strstr(reply, "\"dci\"") != NULL, "efr32mg24 reports dci cap");

    /* 4. Standardized .tar and .bin flashing */
    rc = call_op("mcu.flash", "{\"action\":\"start\",\"path\":\"sd:/bundle.tar\"}", reply, sizeof reply);
    expect(rc > 0 && strcmp(g_last_bus_op, "swd.job") == 0, "flashed sd:/bundle.tar via swd.job");
    expect(strstr(g_last_bus_params, "sd:/bundle.tar") != NULL, "passed sd path to swd.job");

    rc = call_op("mcu.flash", "{\"action\":\"start\",\"path\":\"lfs:/app.bin\"}", reply, sizeof reply);
    expect(rc > 0 && strcmp(g_last_bus_op, "swd.job") == 0, "flashed lfs:/app.bin via swd.job");
    expect(strstr(g_last_bus_params, "\"addr\":134217728") != NULL, "defaulted bin addr to efr32mg24 flash_base 0x08000000");

    /* 5. Raw memory read32/write32 */
    reset_regs();
    rc = call_op("mcu.mem", "{\"action\":\"write32\",\"addr\":\"0x20001000\",\"val\":\"0xdeadbeef\"}", reply, sizeof reply);
    expect(rc > 0, "mcu.mem write32 ok");
    rc = call_op("mcu.mem", "{\"action\":\"read32\",\"addr\":\"0x20001000\"}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "0xdeadbeef") != NULL, "mcu.mem read32 matched 0xdeadbeef");

    /* 6. Target GPIO HAL on EFR32MG24 (PA07) */
    reset_regs();
    rc = call_op("mcu.io", "{\"kind\":\"gpio\",\"op\":\"set\",\"pin\":\"PA07\",\"value\":true}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"pin\":7") != NULL, "EFR32MG24 PA07 set high");
    uint32_t *cmu = find_reg(0x40009064u, 0);
    uint32_t *model = find_reg(0x4003C004u, 0);
    uint32_t *dout = find_reg(0x4003C010u, 0);
    expect(cmu && (*cmu & (1u << 26)), "EFR32 CMU GPIO clock enabled");
    expect(model && (((*model >> 28) & 0xFu) == 4u), "EFR32 PA07 configured PUSHPULL");
    expect(dout && (*dout & (1u << 7)), "EFR32 PA07 DOUT bit 7 set");

    /* 7. Target SPI loopback on EFR32MG24 (SCK=PA1, MOSI=PA2, MISO=PA3, CS=PA0) */
    reset_regs();
    g_spi_loopback = 1; g_spi_mosi_bit = 2u; g_spi_miso_bit = 3u;
    rc = call_op("mcu.io", "{\"kind\":\"spi\",\"op\":\"xfer\",\"sck\":\"PA01\",\"mosi\":\"PA02\",\"miso\":\"PA03\",\"cs\":\"PA00\",\"mode\":0,\"value\":\"9f5a\"}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"rx\":\"9f5a\"") != NULL, "Target SPI mode 0 loopback matched 9f5a");
    rc = call_op("mcu.io", "{\"kind\":\"spi\",\"op\":\"xfer\",\"sck\":1,\"mosi\":2,\"miso\":3,\"cs\":0,\"mode\":3,\"value\":\"a5c3\"}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"rx\":\"a5c3\"") != NULL, "Target SPI mode 3 loopback matched a5c3");
    g_spi_loopback = 0;

    /* 8. Target I2C scan & write+read on EFR32MG24 (SDA=PA4, SCL=PA5, slave 0x3C) */
    reset_regs();
    g_i2c_sim = 1; g_i2c_prev_sda = 1u; g_i2c_prev_scl = 1u; g_i2c_phase = 0; g_i2c_drive_sda = 1u;
    rc = call_op("mcu.io", "{\"kind\":\"i2c\",\"op\":\"scan\",\"sda\":\"PA04\",\"scl\":\"PA05\"}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"0x3c\"") != NULL, "Target I2C scan found 0x3c");
    rc = call_op("mcu.io", "{\"kind\":\"i2c\",\"op\":\"xfer\",\"sda\":4,\"scl\":5,\"addr\":\"0x3c\",\"tx\":\"00\",\"rx_len\":2}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"rx\":\"abcd\"") != NULL, "Target I2C xfer read abcd from 0x3c");
    g_i2c_sim = 0;

    /* 9. Target GPIO HAL on RP2350 (pin 35 -> clears ISO bit 8 + sets HI_OE/HI_OUT) */
    reset_regs();
    *find_reg(0x40038004u + 35u * 4u, 1) = (1u << 8) | (1u << 7); /* ISO + OD initially set */
    expect(mcu_cmd_select("swd_rp2350", 1) == PEX_OK, "C ABI mcu_cmd_select(swd_rp2350)");
    expect(mcu_cmd_gpio_dir(35u, 1) == PEX_OK, "RP2350 pin 35 dir out");
    expect(mcu_cmd_gpio_put(35u, 1) == PEX_OK, "RP2350 pin 35 put 1");
    uint32_t *pad35 = find_reg(0x40038004u + 35u * 4u, 0);
    uint32_t *hi_oe = find_reg(0xD000003Cu, 0);
    uint32_t *hi_out = find_reg(0xD000001Cu, 0);
    expect(pad35 && ((*pad35 & (1u << 8)) == 0u), "RP2350 cleared ISO bit 8 on pad 35");
    expect(hi_oe && (*hi_oe == (1u << 3)), "RP2350 set HI_OE bit 3");
    expect(hi_out && (*hi_out == (1u << 3)), "RP2350 set HI_OUT bit 3");

    /* 10. Standardized RTT auto-RAM bounds */
    rc = call_op("mcu.rtt", "{\"action\":\"start\"}", reply, sizeof reply);
    expect(rc > 0 && strcmp(g_last_bus_op, "swd.rtt") == 0, "mcu.rtt delegated to swd.rtt");
    expect(strstr(g_last_bus_params, "\"scan_len\":532480") != NULL, "mcu.rtt auto-sized RP2350 520 KiB RAM");

    /* 11. BLE MCUmgr backend routing */
    rc = call_op("mcu.flash", "{\"action\":\"start\",\"backend\":\"mcumgr_ble\",\"path\":\"sd:/zephyr.signed.bin\"}", reply, sizeof reply);
    expect(rc > 0 && strcmp(g_last_bus_op, "mcumgr.upload") == 0, "routed BLE OTA to mcumgr.upload");

    /* 12. Clean teardown */
    expect(pex_main(NULL, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP ok");
    expect(g_ui_reg_count == 0, "pex_ui_unregister called on stop");
    for (int i = 0; i < g_nmods; i++) {
        expect(g_mods[i].refs == 0, "no leaked module refs after stop");
    }

    if (g_fail) {
        fprintf(stderr, "mcu_commander_unit_test: %d FAILED\n", g_fail);
        return 1;
    }
    printf("mcu_commander_unit_test: all checks passed\n");
    return 0;
}
