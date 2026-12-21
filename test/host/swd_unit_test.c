/*
 * Host unit tests for pex/modules/swd (ADIv5 bit-bang SWD, SAMD21 target,
 * zero-extraction ustar .tar job sequencer, ref-bounded FIFO queue, and RTT
 * multi-sink fan-out).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "pex.h"

/* Include module public exports header */
#include "swd_pex.h"

/* ---- Simulated host environment ------------------------------------------ */
static int g_fail;
static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL: %s\n", msg);
    g_fail++;
}

static uint32_t g_ms = 100;
static uint32_t g_gpio_claimed;
static uint32_t g_gpio_reserved = (1u << 23) | (1u << 24) | (1u << 25) | (1u << 29);
static uint8_t  g_gpio_dir[30];
static uint8_t  g_gpio_val[30];

/* Simulated bus ops & emitted events */
typedef struct {
    char name[40];
    pex_op_fn fn;
    void *arg;
} sim_op_t;
static sim_op_t g_ops[8];
static int g_nops;

typedef struct {
    char topic[40];
    char json[1400];
} sim_evt_t;
static sim_evt_t g_evts[64];
static int g_nevts;

/* Simulated cooperative scheduler */
typedef struct {
    int id;
    int kind; /* 0=free, 1=every, 2=after/post */
    uint32_t period;
    uint32_t due;
    pex_task_fn fn;
    void *arg;
} sim_task_t;
static sim_task_t g_tasks[16];
static int g_next_tid = 1;

/* Simulated async FS (lfs:/ sync, sd:/ async via PEX_EPENDING) */
typedef struct {
    int used;
    char path[128];
    const uint8_t *data;
    uint8_t *wbuf;
    uint32_t wcap;
    uint32_t size;
    uint32_t pos;
    int is_sd;
    int writable;
} sim_file_t;
static sim_file_t g_files[8];
static int g_sd_mounted = 1;
static char g_log_file_path[128];
static uint8_t g_log_file_buf[4096];
static uint32_t g_log_file_len;
static int g_log_file_removed;

typedef struct {
    int pending;
    pex_fs_cb cb;
    void *arg;
    int rc;
} sim_sd_pend_t;
static sim_sd_pend_t g_sd_pend;

/* Simulated RTT subscriber */
static uint8_t g_sub_buf[512];
static uint32_t g_sub_len;
static uint32_t g_sub_calls;
static uint32_t g_sub_last_ch;
static void *g_sub_last_arg;
static pex_mod_t *g_fake_sub_mod = (pex_mod_t *)(uintptr_t)0x1234u;

static void sim_sub_cb(uint32_t ch, const uint8_t *data, uint32_t len, void *arg) {
    g_sub_calls++;
    g_sub_last_ch = ch;
    g_sub_last_arg = arg;
    if (g_sub_len + len <= sizeof g_sub_buf) {
        memcpy(g_sub_buf + g_sub_len, data, len);
        g_sub_len += len;
    }
}

/* ---- Simulated ATSAMD21 over SWD wire protocol --------------------------- */
static struct {
    /* SWD wire state */
    int      reset_ones;
    uint32_t seq_shift;
    int      swd_active;
    int      wait_inject_mod;
    int      xfer_count;
    /* ADIv5 state */
    uint32_t dp_ctrl;
    uint32_t dp_select;
    uint32_t dp_rdbuff;
    uint32_t ap_csw;
    uint32_t ap_tar;
    /* Cortex-M core */
    uint32_t dhcsr;
    uint32_t demcr;
    uint32_t dcrdr;
    uint32_t regs[20];
    int      reset_count;
    /* SAMD21 Flash (256 KB), SRAM (32 KB), DSU, NVMCTRL, PORT */
    uint8_t  flash[256 * 1024];
    uint8_t  page_buf[64];
    uint8_t  ram[32 * 1024];
    uint32_t nvm_ctrlb;
    uint32_t nvm_addr;
    uint32_t dsu_addr;
    uint32_t dsu_len;
    uint32_t dsu_data;
    uint8_t  dsu_sa;
    uint32_t port_out;
    int      port_poll_cnt;
    /* Protocol phase for pex_gpio_shift */
    int      phase; /* 0=header/idle, 1=trn_ack, 2=ack, 3=rdata, 4=rpar, 5=trn_w, 6=wdata, 7=wpar, 8=trn_end */
    uint8_t  cur_req;
    uint8_t  cur_ack;
    uint32_t cur_wdata;
    uint32_t cur_rdata;
} g_mcu;

static uint32_t sim_crc32(const uint8_t *p, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static uint8_t sim_par32(uint32_t v) {
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v &= 0xFu;
    return (uint8_t)((0x6996u >> v) & 1u);
}

static void mcu_init(void) {
    memset(&g_mcu, 0, sizeof g_mcu);
    memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
    memset(g_mcu.page_buf, 0xFF, sizeof g_mcu.page_buf);
    g_mcu.regs[15] = 0x00000100u; /* PC */
    g_mcu.regs[13] = 0x20008000u; /* SP */
    g_mcu.wait_inject_mod = 17;   /* periodically return SWD WAIT to exercise retries */
}

static uint32_t mcu_mem_read32(uint32_t addr) {
    if (addr < sizeof g_mcu.flash) {
        uint32_t v = 0;
        memcpy(&v, g_mcu.flash + (addr & ~3u), 4);
        return v;
    }
    if (addr >= 0x20000000u && addr < 0x20000000u + sizeof g_mcu.ram) {
        uint32_t off = (addr - 0x20000000u) & ~3u;
        uint32_t v = 0;
        memcpy(&v, g_mcu.ram + off, 4);
        return v;
    }
    if (addr == 0xE000EDF0u) { return g_mcu.dhcsr; }
    if (addr == 0xE000EDF8u) { return g_mcu.dcrdr; }
    if (addr == 0xE000EDFCu) { return g_mcu.demcr; }
    if ((addr & ~3u) == 0x41002100u) {
        /* Byte/word read around DSU CTRL/STATUSA/STATUSB */
        return (uint32_t)g_mcu.dsu_sa << 8;
    }
    if (addr == 0x4100210Cu) { return g_mcu.dsu_data; }
    if (addr == 0x41002118u) { return 0x10010305u; } /* Processor=1 (M0+), Fam=0, Ser=0 (SAMD21) */
    if (addr == 0x41004004u) { return g_mcu.nvm_ctrlb; }
    if (addr == 0x41004008u) { return (3u << 16) | 4096u; } /* PSZ=3 (64B), NVMP=4096 -> 256 KB */
    if (addr == 0x41004014u) { return 0x01u; } /* INTFLAG.READY = 1 */
    if (addr == 0x41004420u) {
        g_mcu.port_poll_cnt++;
        if (g_mcu.port_poll_cnt >= 3) { g_mcu.port_out |= (1u << 18); }
        return g_mcu.port_out;
    }
    return 0;
}

static void mcu_mem_write32_masked(uint32_t addr, uint32_t val, uint32_t mask) {
    if (addr < sizeof g_mcu.flash) {
        uint32_t off = addr & ~3u;
        uint32_t po = off & 63u;
        uint32_t cur = 0;
        memcpy(&cur, g_mcu.page_buf + po, 4);
        cur = (cur & ~mask) | (val & mask);
        memcpy(g_mcu.page_buf + po, &cur, 4);
        return;
    }
    if (addr >= 0x20000000u && addr < 0x20000000u + sizeof g_mcu.ram) {
        uint32_t off = (addr - 0x20000000u) & ~3u;
        uint32_t cur = 0;
        memcpy(&cur, g_mcu.ram + off, 4);
        cur = (cur & ~mask) | (val & mask);
        memcpy(g_mcu.ram + off, &cur, 4);
        return;
    }
    if (addr == 0xE000ED0Cu) { /* AIRCR */
        if ((val >> 16) == 0x05FAu && (val & (1u << 2))) {
            g_mcu.reset_count++;
            if (g_mcu.demcr & 1u) { g_mcu.dhcsr |= (1u << 17); }
            else { g_mcu.dhcsr &= ~(1u << 17); }
        }
        return;
    }
    if (addr == 0xE000EDF0u) { /* DHCSR */
        if ((val >> 16) == 0xA05Fu) {
            uint32_t dbg = val & 0x7u;
            g_mcu.dhcsr = (g_mcu.dhcsr & ~0x7u) | dbg | (1u << 16);
            if (dbg & (1u << 1)) { g_mcu.dhcsr |= (1u << 17); } /* S_HALT */
            else { g_mcu.dhcsr &= ~(1u << 17); }
            if (dbg & (1u << 2)) { g_mcu.regs[15] += 2u; g_mcu.dhcsr |= (1u << 17); }
        }
        return;
    }
    if (addr == 0xE000EDF4u) { /* DCRSR */
        uint8_t r = (uint8_t)(val & 0x1Fu);
        if (val & (1u << 16)) { g_mcu.regs[r] = g_mcu.dcrdr; }
        else { g_mcu.dcrdr = g_mcu.regs[r]; }
        g_mcu.dhcsr |= (1u << 16);
        return;
    }
    if (addr == 0xE000EDF8u) { g_mcu.dcrdr = val; return; }
    if (addr == 0xE000EDFCu) { g_mcu.demcr = val; return; }
    if ((addr & ~3u) == 0x41002100u) {
        /* CTRL at +0, STATUSA at +1 */
        if ((mask & 0xFFu) && (val & (1u << 2))) {
            if (g_mcu.dsu_addr + g_mcu.dsu_len <= sizeof g_mcu.flash) {
                uint32_t crc = sim_crc32(g_mcu.flash + g_mcu.dsu_addr, g_mcu.dsu_len);
                g_mcu.dsu_data = ~crc;
            }
            g_mcu.dsu_sa |= 1u;
        }
        if ((mask & 0xFFu) && (val & (1u << 4))) {
            memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
            g_mcu.dsu_sa |= 1u;
        }
        if (mask & 0xFF00u) {
            uint8_t clr = (uint8_t)(val >> 8);
            g_mcu.dsu_sa &= (uint8_t)~clr;
        }
        return;
    }
    if (addr == 0x41002104u) { g_mcu.dsu_addr = val; return; }
    if (addr == 0x41002108u) { g_mcu.dsu_len = val; return; }
    if (addr == 0x4100210Cu) { g_mcu.dsu_data = val; return; }
    if (addr == 0x41004000u) { /* NVMCTRL.CTRLA */
        uint16_t cmd = (uint16_t)val;
        uint32_t byte_addr = g_mcu.nvm_addr << 1;
        if (cmd == 0xA502u && byte_addr + 256u <= sizeof g_mcu.flash) {
            memset(g_mcu.flash + (byte_addr & ~255u), 0xFF, 256u);
        } else if (cmd == 0xA544u) {
            memset(g_mcu.page_buf, 0xFF, 64u);
        } else if (cmd == 0xA504u && byte_addr + 64u <= sizeof g_mcu.flash) {
            uint32_t pa = byte_addr & ~63u;
            for (int i = 0; i < 64; i++) { g_mcu.flash[pa + i] &= g_mcu.page_buf[i]; }
        }
        return;
    }
    if (addr == 0x41004004u) { g_mcu.nvm_ctrlb = val; return; }
    if (addr == 0x4100401Cu) { g_mcu.nvm_addr = val; return; }
    if (addr == 0x41004420u) { g_mcu.port_out = (g_mcu.port_out & ~mask) | (val & mask); return; }
}

static void mcu_tar_inc(void) {
    if (((g_mcu.ap_csw >> 4) & 3u) == 1u) {
        uint32_t sz = g_mcu.ap_csw & 7u;
        uint32_t step = (sz == 0) ? 1u : (sz == 1) ? 2u : 4u;
        /* ADIv5 wraps at 1 KB (0x400) boundary! Tests our 1 KB reload logic. */
        uint32_t lo = (g_mcu.ap_tar + step) & 0x3FFu;
        g_mcu.ap_tar = (g_mcu.ap_tar & ~0x3FFu) | lo;
    }
}

static uint32_t mcu_ap_read(uint8_t reg) {
    uint8_t bank = (uint8_t)(g_mcu.dp_select & 0xF0u);
    uint8_t full = bank | (reg & 0x0Cu);
    if (full == 0x00u) { return g_mcu.ap_csw; }
    if (full == 0x04u) { return g_mcu.ap_tar; }
    if (full == 0x0Cu) {
        uint32_t v = mcu_mem_read32(g_mcu.ap_tar);
        mcu_tar_inc();
        return v;
    }
    if (full == 0xFCu) { return 0x04770031u; } /* Cortex-M0+ AHB-AP IDR */
    return 0;
}

static void mcu_ap_write(uint8_t reg, uint32_t val) {
    uint8_t bank = (uint8_t)(g_mcu.dp_select & 0xF0u);
    uint8_t full = bank | (reg & 0x0Cu);
    if (full == 0x00u) { g_mcu.ap_csw = val; return; }
    if (full == 0x04u) { g_mcu.ap_tar = val; return; }
    if (full == 0x0Cu) {
        uint32_t sz = g_mcu.ap_csw & 7u;
        uint32_t mask = 0xFFFFFFFFu;
        if (sz == 0) { mask = 0xFFu << ((g_mcu.ap_tar & 3u) * 8u); }
        else if (sz == 1) { mask = 0xFFFFu << ((g_mcu.ap_tar & 2u) * 8u); }
        mcu_mem_write32_masked(g_mcu.ap_tar, val, mask);
        mcu_tar_inc();
    }
}

static void mcu_exec_read(uint8_t req) {
    int ap = (req >> 1) & 1;
    uint8_t a = (uint8_t)(((req >> 3) & 3u) << 2);
    if (!ap) {
        if (a == 0x00u) { g_mcu.cur_rdata = 0x0BC11477u; }
        else if (a == 0x04u) {
            uint32_t ack = 0;
            if (g_mcu.dp_ctrl & (1u << 28)) { ack |= (1u << 29); }
            if (g_mcu.dp_ctrl & (1u << 30)) { ack |= (1u << 31); }
            g_mcu.cur_rdata = g_mcu.dp_ctrl | ack;
        } else if (a == 0x0Cu) {
            g_mcu.cur_rdata = g_mcu.dp_rdbuff;
        } else {
            g_mcu.cur_rdata = 0;
        }
    } else {
        g_mcu.cur_rdata = g_mcu.dp_rdbuff;
        g_mcu.dp_rdbuff = mcu_ap_read(a);
    }
}

static void mcu_exec_write(uint8_t req, uint32_t val) {
    int ap = (req >> 1) & 1;
    uint8_t a = (uint8_t)(((req >> 3) & 3u) << 2);
    if (!ap) {
        if (a == 0x04u) { g_mcu.dp_ctrl = val; }
        else if (a == 0x08u) { g_mcu.dp_select = val; }
    } else {
        mcu_ap_write(a, val);
    }
}

/* ---- Host API stub implementations ---------------------------------------- */
uint32_t pex_target(void) { return PEX_TARGET_ARMV8M_MAIN; }
uint32_t pex_ms(void) { return g_ms; }
uint32_t pex_has(uint32_t group) { return group == PEX_GROUP_GPIO ? 0x00010000u : 0u; }
int pex_snprintf(char *dst, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int r = vsnprintf(dst, cap, fmt, ap); va_end(ap); return r;
}
void pex_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void *pex_malloc(size_t n) { return malloc(n); }
void pex_free(void *p) { free(p); }

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = fn; g_ops[i].arg = arg; return PEX_OK; }
    }
    if (g_nops >= 8) { return PEX_ENOMEM; }
    snprintf(g_ops[g_nops].name, sizeof g_ops[0].name, "%s", name);
    g_ops[g_nops].fn = fn;
    g_ops[g_nops].arg = arg;
    g_nops++;
    return PEX_OK;
}
int pex_bus_op_remove(const char *name) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = NULL; return PEX_OK; }
    }
    return PEX_ENOENT;
}
int pex_bus_stream_reg(const char *name, const pex_stream_ops_t *ops, void *arg) {
    (void)name; (void)ops; (void)arg;
    return PEX_OK;
}
int pex_bus_stream_unreg(const char *name) {
    (void)name;
    return PEX_OK;
}
int pex_bus_emit(const char *topic, const char *json) {
    if (g_nevts >= 64) { return PEX_ENOMEM; }
    snprintf(g_evts[g_nevts].topic, sizeof g_evts[0].topic, "%s", topic);
    snprintf(g_evts[g_nevts].json, sizeof g_evts[0].json, "%s", json);
    g_nevts++;
    return PEX_OK;
}

static int sched_add(int kind, uint32_t ms, pex_task_fn fn, void *arg) {
    for (int i = 0; i < 16; i++) {
        if (!g_tasks[i].kind) {
            g_tasks[i].kind = kind;
            g_tasks[i].period = ms ? ms : 1;
            g_tasks[i].due = g_ms + (kind == 1 || ms ? ms : 0);
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].id = g_next_tid++;
            return g_tasks[i].id;
        }
    }
    return PEX_ENOMEM;
}
int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) { return sched_add(1, ms, fn, arg); }
int pex_sched_after(uint32_t ms, pex_task_fn fn, void *arg) { return sched_add(2, ms, fn, arg); }
int pex_sched_post(pex_task_fn fn, void *arg) { return sched_add(2, 0, fn, arg); }
int pex_sched_cancel(int id) {
    for (int i = 0; i < 16; i++) {
        if (g_tasks[i].kind && g_tasks[i].id == id) { g_tasks[i].kind = 0; return PEX_OK; }
    }
    return PEX_ENOENT;
}

pex_mod_t *pex_find(const char *name) {
    return (name && strcmp(name, "logger") == 0) ? g_fake_sub_mod : NULL;
}
uint64_t pex_call(pex_mod_t *m, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    if (m != g_fake_sub_mod) { return (uint64_t)(int64_t)PEX_EFAULT; }
    swd_rtt_sub_fn cb = (swd_rtt_sub_fn)(uintptr_t)fn;
    cb(a0, (const uint8_t *)(uintptr_t)a1, a2, (void *)(uintptr_t)a3);
    return 0;
}

/* GPIO + wire-level SWD simulator */
int pex_gpio_claim(uint8_t pin, uint32_t flags) {
    if (pin >= 30) { return PEX_EINVAL; }
    if (g_gpio_reserved & (1u << pin)) { return PEX_EINVAL; }
    g_gpio_claimed |= (1u << pin);
    g_gpio_dir[pin] = (flags & PEX_GPIO_OUT) ? 1 : 0;
    g_gpio_val[pin] = (flags & PEX_GPIO_INIT_HIGH) ? 1 : 0;
    return PEX_OK;
}
int pex_gpio_release(uint8_t pin) {
    if (pin >= 30 || !(g_gpio_claimed & (1u << pin))) { return PEX_ENOENT; }
    g_gpio_claimed &= ~(1u << pin);
    g_gpio_dir[pin] = 0;
    return PEX_OK;
}
int pex_gpio_dir(uint8_t pin, int out) { g_gpio_dir[pin] = out ? 1 : 0; return PEX_OK; }
int pex_gpio_pulls(uint8_t pin, int up, int down) { (void)pin; (void)up; (void)down; return PEX_OK; }
int pex_gpio_put(uint8_t pin, int val) { g_gpio_val[pin] = val ? 1 : 0; return PEX_OK; }
int pex_gpio_get(uint8_t pin) { return g_gpio_val[pin]; }
void pex_gpio_delay_ns(uint32_t ns) { (void)ns; }

/* Minimal PIO stubs so swd_phy_pio.c links on host */
uint32_t pex_board_cpu_hz(void) { return 150000000u; }
int pex_pio_load(const uint8_t *pins, size_t npins, const uint16_t *words, size_t nwords) {
    (void)pins; (void)npins; (void)words; (void)nwords; return PEX_ENOTSUP;
}
int pex_pio_init(int handle, const pex_pio_cfg_t *cfg) { (void)handle; (void)cfg; return PEX_ENOTSUP; }
int pex_pio_enable(int handle, int on) { (void)handle; (void)on; return PEX_ENOTSUP; }
int pex_pio_put(int handle, uint32_t word) { (void)handle; (void)word; return PEX_ENOTSUP; }
int pex_pio_get(int handle, uint32_t *word) { (void)handle; (void)word; return PEX_ENOTSUP; }
int pex_pio_levels(int handle, uint32_t *tx, uint32_t *rx) {
    (void)handle; if (tx) *tx = 0; if (rx) *rx = 0; return PEX_ENOTSUP;
}
int pex_pio_release(int handle) { (void)handle; return PEX_OK; }

int pex_gpio_shift(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                   int drive_io, uint32_t tx, int nbits, uint32_t *rx) {
    (void)clk_pin; (void)io_pin; (void)half_ns;
    if (drive_io) {
        if (g_mcu.phase == 0) {
            if (nbits >= 24 && tx == 0xFFFFFFFFu) {
                g_mcu.reset_ones += nbits;
                return PEX_OK;
            }
            if (nbits == 16 && (tx & 0xFFFFu) == 0xE79Eu && g_mcu.reset_ones >= 50) {
                g_mcu.swd_active = 1;
                g_mcu.reset_ones = 0;
                return PEX_OK;
            }
            if (nbits == 8 && tx == 0u) {
                g_mcu.reset_ones = 0;
                return PEX_OK;
            }
            if (nbits == 8 && (tx & 0xC1u) == 0x81u && g_mcu.swd_active) {
                uint8_t req = (uint8_t)tx;
                uint8_t p = (uint8_t)(((req >> 1) ^ (req >> 2) ^ (req >> 3) ^ (req >> 4)) & 1u);
                if (p != ((req >> 5) & 1u)) { return PEX_EIO; }
                g_mcu.cur_req = req;
                g_mcu.phase = 1;
                return PEX_OK;
            }
        } else if (g_mcu.phase == 6 && nbits == 32) {
            g_mcu.cur_wdata = tx;
            g_mcu.phase = 7;
            return PEX_OK;
        } else if (g_mcu.phase == 7 && nbits == 1) {
            if ((tx & 1u) == sim_par32(g_mcu.cur_wdata)) {
                mcu_exec_write(g_mcu.cur_req, g_mcu.cur_wdata);
            }
            g_mcu.phase = 8;
            return PEX_OK;
        } else if (g_mcu.phase == 8) {
            g_mcu.phase = 0;
            return PEX_OK;
        }
    } else {
        if (g_mcu.phase == 1 && nbits == 1) {
            g_mcu.phase = 2;
            return PEX_OK;
        }
        if (g_mcu.phase == 2 && nbits == 3) {
            g_mcu.xfer_count++;
            int is_abort = ((g_mcu.cur_req & 0x1Eu) == 0x00u);
            if (!is_abort && g_mcu.wait_inject_mod && (g_mcu.xfer_count % g_mcu.wait_inject_mod) == 0) {
                g_mcu.cur_ack = 2u; /* SWD_ACK_WAIT */
                if (rx) { *rx = 2u; }
                g_mcu.phase = 8;
                return PEX_OK;
            }
            g_mcu.cur_ack = 1u; /* SWD_ACK_OK */
            if (rx) { *rx = 1u; }
            if ((g_mcu.cur_req >> 2) & 1u) {
                mcu_exec_read(g_mcu.cur_req);
                g_mcu.phase = 3;
            } else {
                g_mcu.phase = 5;
            }
            return PEX_OK;
        }
        if (g_mcu.phase == 3 && nbits == 32) {
            if (rx) { *rx = g_mcu.cur_rdata; }
            g_mcu.phase = 4;
            return PEX_OK;
        }
        if (g_mcu.phase == 4 && nbits == 1) {
            if (rx) { *rx = sim_par32(g_mcu.cur_rdata); }
            g_mcu.phase = 8;
            return PEX_OK;
        }
        if (g_mcu.phase == 5 && nbits == 1) {
            g_mcu.phase = 6;
            return PEX_OK;
        }
        if (g_mcu.phase == 8 && nbits == 1) {
            return PEX_OK;
        }
    }
    g_mcu.phase = 0;
    return PEX_OK;
}

/* Mock FS (lfs:/ + sd:/) */
typedef struct { char path[64]; const uint8_t *data; uint32_t size; } reg_file_t;
static reg_file_t g_reg_files[8];
static int g_nreg;
static void reg_file(const char *path, const uint8_t *data, uint32_t size) {
    snprintf(g_reg_files[g_nreg].path, sizeof g_reg_files[0].path, "%s", path);
    g_reg_files[g_nreg].data = data;
    g_reg_files[g_nreg].size = size;
    g_nreg++;
}

int pex_fs_media(pex_fs_media_t *out) {
    if (!out) { return PEX_EINVAL; }
    memset(out, 0, sizeof *out);
    out->lfs_ok = 1;
    out->lfs_free = 512u * 1024u;
    out->lfs_total = 1024u * 1024u;
    if (g_sd_mounted) {
        strcpy(out->sd_state, "ok");
        out->sd_free = 64u * 1024u * 1024u;
        out->sd_total = 128u * 1024u * 1024u;
    } else {
        strcpy(out->sd_state, "none");
    }
    return PEX_OK;
}
int pex_fs_mkdir(const char *path, pex_fs_cb cb, void *arg) {
    if (strncmp(path, "sd:/", 4) == 0 && cb) {
        g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = PEX_OK;
        return PEX_EPENDING;
    }
    return PEX_OK;
}
int pex_fs_remove(const char *path, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (strcmp(path, g_log_file_path) == 0) {
        g_log_file_removed = 1;
        return PEX_OK;
    }
    return PEX_ENOENT;
}
int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    if (mode == PEX_FS_WRITE || mode == PEX_FS_APPEND) {
        for (int fd = 0; fd < 8; fd++) {
            if (!g_files[fd].used) {
                memset(&g_files[fd], 0, sizeof g_files[fd]);
                g_files[fd].used = 1;
                snprintf(g_files[fd].path, sizeof g_files[fd].path, "%s", path);
                snprintf(g_log_file_path, sizeof g_log_file_path, "%s", path);
                g_files[fd].wbuf = g_log_file_buf;
                g_files[fd].wcap = sizeof g_log_file_buf;
                g_files[fd].writable = 1;
                g_files[fd].is_sd = (strncmp(path, "sd:/", 4) == 0);
                g_log_file_len = 0;
                g_log_file_removed = 0;
                if (g_files[fd].is_sd && cb) {
                    g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = fd;
                    return PEX_EPENDING;
                }
                return fd;
            }
        }
        return PEX_ENOMEM;
    }
    for (int i = 0; i < g_nreg; i++) {
        if (strcmp(g_reg_files[i].path, path) == 0) {
            for (int fd = 0; fd < 8; fd++) {
                if (!g_files[fd].used) {
                    memset(&g_files[fd], 0, sizeof g_files[fd]);
                    g_files[fd].used = 1;
                    g_files[fd].data = g_reg_files[i].data;
                    g_files[fd].size = g_reg_files[i].size;
                    g_files[fd].pos = 0;
                    g_files[fd].is_sd = (strncmp(path, "sd:/", 4) == 0);
                    if (g_files[fd].is_sd && cb) {
                        g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = fd;
                        return PEX_EPENDING;
                    }
                    return fd;
                }
            }
            return PEX_ENOMEM;
        }
    }
    return PEX_ENOENT;
}
int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= 8 || !g_files[fd].used || !g_files[fd].writable) { return PEX_EINVAL; }
    uint32_t take = (uint32_t)n;
    if (g_files[fd].pos + take > g_files[fd].wcap) { take = g_files[fd].wcap - g_files[fd].pos; }
    memcpy(g_files[fd].wbuf + g_files[fd].pos, buf, take);
    g_files[fd].pos += take;
    if (g_files[fd].pos > g_files[fd].size) { g_files[fd].size = g_files[fd].pos; }
    g_log_file_len = g_files[fd].size;
    if (g_files[fd].is_sd && cb) {
        g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = (int)take;
        return PEX_EPENDING;
    }
    return (int)take;
}
int pex_fs_seek(int fd, uint32_t pos, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= 8 || !g_files[fd].used) { return PEX_EINVAL; }
    if (pos > g_files[fd].size) { pos = g_files[fd].size; }
    g_files[fd].pos = pos;
    if (g_files[fd].is_sd && cb) {
        g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = PEX_OK;
        return PEX_EPENDING;
    }
    return PEX_OK;
}
int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= 8 || !g_files[fd].used) { return PEX_EINVAL; }
    uint32_t rem = g_files[fd].size - g_files[fd].pos;
    uint32_t take = (uint32_t)n > rem ? rem : (uint32_t)n;
    if (g_files[fd].is_sd && take > 256u) { take = 256u; } /* exercise chunked reads on sd:/ */
    if (take > 0) { memcpy(buf, g_files[fd].data + g_files[fd].pos, take); g_files[fd].pos += take; }
    if (g_files[fd].is_sd && cb) {
        g_sd_pend.pending = 1; g_sd_pend.cb = cb; g_sd_pend.arg = arg; g_sd_pend.rc = (int)take;
        return PEX_EPENDING;
    }
    return (int)take;
}
int32_t pex_fs_size(int fd) {
    return (fd >= 0 && fd < 8 && g_files[fd].used) ? (int32_t)g_files[fd].size : PEX_EINVAL;
}
int pex_fs_close(int fd) {
    if (fd >= 0 && fd < 8 && g_files[fd].used) { g_files[fd].used = 0; return PEX_OK; }
    return PEX_EINVAL;
}

/* ---- Helpers to drive ops & cooperative ticks ----------------------------- */
static int call_op(const char *name, const char *params, char *reply, size_t cap) {
    for (int i = 0; i < g_nops; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params, reply, cap);
        }
    }
    return PEX_ENOENT;
}

static void sim_pump(uint32_t ms_steps, uint32_t step_ms) {
    for (uint32_t t = 0; t < ms_steps; t++) {
        if (g_sd_pend.pending) {
            g_sd_pend.pending = 0;
            pex_fs_cb cb = g_sd_pend.cb;
            void *arg = g_sd_pend.arg;
            int rc = g_sd_pend.rc;
            g_sd_pend.cb = NULL;
            if (cb) { cb(arg, rc); }
        }
        int ids[16], n = 0;
        for (int i = 0; i < 16; i++) {
            if (g_tasks[i].kind && (int32_t)(g_ms - g_tasks[i].due) >= 0) { ids[n++] = g_tasks[i].id; }
        }
        for (int k = 0; k < n; k++) {
            for (int i = 0; i < 16; i++) {
                if (g_tasks[i].kind && g_tasks[i].id == ids[k]) {
                    pex_task_fn fn = g_tasks[i].fn;
                    void *arg = g_tasks[i].arg;
                    int kind = g_tasks[i].kind;
                    if (kind == 1) { g_tasks[i].due = g_ms + g_tasks[i].period; }
                    else { g_tasks[i].kind = 0; }
                    int rc = fn(arg);
                    if (kind == 1 && rc != PEX_TASK_AGAIN) { g_tasks[i].kind = 0; }
                    break;
                }
            }
        }
        g_ms += step_ms;
    }
}

/* Build a minimal valid ustar archive in dst */
static uint32_t tar_add(uint8_t *dst, uint32_t off, const char *name, const uint8_t *data, uint32_t size) {
    uint8_t *h = dst + off;
    memset(h, 0, 512);
    snprintf((char *)h, 100, "%s", name);
    snprintf((char *)(h + 100), 8, "0000644");
    snprintf((char *)(h + 108), 8, "0000000");
    snprintf((char *)(h + 116), 8, "0000000");
    snprintf((char *)(h + 124), 12, "%011o", (unsigned)size);
    snprintf((char *)(h + 136), 12, "00000000000");
    memset(h + 148, ' ', 8);
    h[156] = '0';
    memcpy(h + 257, "ustar", 5);
    h[262] = ' ';
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++) { sum += h[i]; }
    snprintf((char *)(h + 148), 7, "%06o", (unsigned)sum);
    h[155] = ' ';
    uint32_t data_off = off + 512u;
    if (size > 0) { memcpy(dst + data_off, data, size); }
    uint32_t padded = (size + 511u) & ~511u;
    return data_off + padded;
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int main(void) {
    mcu_init();
    pex_host_t host = { sizeof host, 1, 0, PEX_TARGET_ARMV8M_MAIN, 1, "test", NULL };
    expect(pex_main(&host, PEX_INIT, NULL) == PEX_OK, "PEX_INIT");
    expect(pex_main(&host, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN");

    char reply[1024];

    /* 1. Capabilities before connect */
    int rc = call_op("swd.ctl", "{\"action\":\"caps\"}", reply, sizeof reply);
    expect(rc > 0, "caps reply");
    int64_t max_inf = 0;
    expect(pex_json_int(reply, "max_inflight", &max_inf) && max_inf == 4, "caps max_inflight == 4");

    /* 2. Reserved pin rejected, default pins GP21 (CLK) / GP20 (DATA) connect (2-wire, nreset optional) */
    rc = call_op("swd.ctl", "{\"action\":\"connect\",\"swclk\":23,\"swdio\":24}", reply, sizeof reply);
    expect(rc < 0, "reserved CYW43 pin refused");
    rc = call_op("swd.ctl", "{\"action\":\"connect\",\"driver\":\"gpio\",\"khz\":2000}",
                 reply, sizeof reply);
    expect(rc > 0, "swd connect ok (default GP21/GP20)");
    expect(g_gpio_claimed == ((1u << 21) | (1u << 20)), "claimed default GP21 SWD_CLK and GP20 SWD_DATA");
    int64_t fsz = 0, rsz = 0;
    expect(pex_json_int(reply, "flash_size", &fsz) && fsz == 256 * 1024, "samd21 flash_size == 256KB");
    expect(pex_json_int(reply, "ram_size", &rsz) && rsz == 32 * 1024, "samd21 ram_size == 32KB");

    /* 3. Intrusive debug + 2-wire reset */
    expect(call_op("swd.ctl", "{\"action\":\"halt\"}", reply, sizeof reply) > 0, "halt");
    expect(g_mcu.dhcsr & (1u << 17), "S_HALT set");
    expect(call_op("swd.ctl", "{\"action\":\"set_reg\",\"reg\":0,\"val\":\"0xdeadbeef\"}", reply, sizeof reply) > 0,
           "set_reg r0");
    expect(g_mcu.regs[0] == 0xdeadbeefu, "r0 updated");
    expect(call_op("swd.ctl", "{\"action\":\"reset\",\"halt\":true}", reply, sizeof reply) > 0, "2-wire reset halt");
    expect(g_mcu.reset_count == 1 && (g_mcu.dhcsr & (1u << 17)), "reset_count=1 and halted");
    expect(call_op("swd.ctl", "{\"action\":\"reset\",\"halt\":false,\"nreset\":true}", reply, sizeof reply) < 0,
           "nreset refused when unwired");
    expect(call_op("swd.ctl", "{\"action\":\"resume\"}", reply, sizeof reply) > 0, "resume");
    expect(!(g_mcu.dhcsr & (1u << 17)), "S_HALT cleared");

    /* 4. 1 KB TAR boundary crossing via swd.mem */
    uint8_t pat[48];
    for (int i = 0; i < 48; i++) { pat[i] = (uint8_t)(0xA0 + i); }
    char hex_in[97];
    for (int i = 0; i < 48; i++) { snprintf(hex_in + 2 * i, 3, "%02x", pat[i]); }
    char mem_req[200];
    snprintf(mem_req, sizeof mem_req, "{\"action\":\"write\",\"addr\":\"0x200003f0\",\"hex\":\"%s\"}", hex_in);
    expect(call_op("swd.mem", mem_req, reply, sizeof reply) > 0, "write across 1KB boundary");
    expect(memcmp(g_mcu.ram + 0x3F0, pat, 48) == 0, "target SRAM matches across 1KB boundary");
    rc = call_op("swd.mem", "{\"action\":\"read\",\"addr\":\"0x200003f0\",\"len\":48}", reply, sizeof reply);
    expect(rc > 0, "read across 1KB boundary");
    char hex_out[97];
    expect(pex_json_str(reply, "hex", hex_out, sizeof hex_out) && strcmp(hex_out, hex_in) == 0,
           "read hex matches across 1KB boundary");

    /* 5. Ref-tagged FIFO queue + max_inflight enforcement + inline GPIO register sequence */
    g_nevts = 0;
    const char *seq_gpio =
        "{\"action\":\"run\",\"ref\":101,\"steps\":["
        "{\"op\":\"write_u32\",\"addr\":\"0x41004420\",\"val\":\"0x00010000\"},"
        "{\"op\":\"rmw_u32\",\"addr\":\"0x41004420\",\"clear\":\"0x00010000\",\"set\":\"0x00020000\"},"
        "{\"op\":\"delay_ms\",\"ms\":5},"
        "{\"op\":\"poll_mask\",\"addr\":\"0x41004420\",\"mask\":\"0x00040000\",\"expect\":\"0x00040000\",\"timeout_ms\":100,\"interval_ms\":5},"
        "{\"op\":\"read_u32\",\"addr\":\"0x41004420\"}"
        "]}";
    expect(call_op("swd.job", seq_gpio, reply, sizeof reply) > 0, "submit ref 101");
    expect(call_op("swd.job", seq_gpio, reply, sizeof reply) < 0, "duplicate active ref 101 rejected");
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":\"r2\",\"steps\":[{\"op\":\"read_u32\",\"addr\":\"0x200003f0\"}]}",
                   reply, sizeof reply) > 0, "submit ref r2");
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":103,\"steps\":[{\"op\":\"halt\"}]}",
                   reply, sizeof reply) > 0, "submit ref 103");
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":104,\"steps\":[{\"op\":\"resume\"}]}",
                   reply, sizeof reply) > 0, "submit ref 104");
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":105,\"steps\":[{\"op\":\"halt\"}]}",
                   reply, sizeof reply) < 0, "5th concurrent job rejected at max_inflight=4");

    sim_pump(60, 5);
    int done_101 = 0, done_r2 = 0, done_103 = 0, done_104 = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "swd.job.done") != 0) { continue; }
        int64_t rnum = 0; char rstr[16] = "";
        int64_t jrc = -99;
        pex_json_int(g_evts[i].json, "rc", &jrc);
        if (pex_json_int(g_evts[i].json, "ref", &rnum)) {
            if (rnum == 101) {
                done_101 = (jrc == 0);
                char vhex[16] = "";
                int got = pex_json_str(g_evts[i].json, "results.1.val", vhex, sizeof vhex);
                if (!got || strcmp(vhex, "0x00060000") != 0) {
                    fprintf(stderr, "ref 101 json: %s\n", g_evts[i].json);
                }
                expect(got && strcmp(vhex, "0x00060000") == 0, "ref 101 rmw+poll+read result == 0x00060000");
            } else if (rnum == 103) { done_103 = (jrc == 0); }
            else if (rnum == 104) { done_104 = (jrc == 0); }
        } else if (pex_json_str(g_evts[i].json, "ref", rstr, sizeof rstr) && strcmp(rstr, "r2") == 0) {
            done_r2 = (jrc == 0);
        }
    }
    expect(done_101 && done_r2 && done_103 && done_104, "all 4 queued refs completed in order");

    /* 6. Zero-extraction .tar manifest job on async sd:/ */
    static uint8_t fw[1024];
    for (uint32_t i = 0; i < sizeof fw; i++) { fw[i] = (uint8_t)(i * 7u + 3u); }
    static const char manifest[] =
        "{"
        "\"target\":\"samd21\","
        "\"steps\":["
        "{\"op\":\"halt\"},"
        "{\"op\":\"erase_sectors\",\"addr\":\"0x00001000\",\"size\":1024},"
        "{\"op\":\"write_sectors\",\"addr\":\"0x00001000\",\"file\":\"fw.bin\"},"
        "{\"op\":\"verify\",\"addr\":\"0x00001000\",\"file\":\"fw.bin\"},"
        "{\"op\":\"read_sectors\",\"addr\":\"0x00001000\",\"size\":16},"
        "{\"op\":\"reset\",\"halt\":false}"
        "]"
        "}";
    static uint8_t tar_buf[8192];
    memset(tar_buf, 0, sizeof tar_buf);
    uint32_t toff = 0;
    toff = tar_add(tar_buf, toff, "manifest.json", (const uint8_t *)manifest, (uint32_t)strlen(manifest));
    toff = tar_add(tar_buf, toff, "fw.bin", fw, sizeof fw);
    toff += 1024u;
    reg_file("sd:/pkg.tar", tar_buf, toff);

    g_nevts = 0;
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":\"tar-1\",\"path\":\"sd:/pkg.tar\"}",
                   reply, sizeof reply) > 0, "submit sd:/pkg.tar");
    sim_pump(200, 1);

    int tar_steps = 0, tar_done = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "swd.job.step") == 0) {
            int64_t s = -1, src = -1;
            if (pex_json_int(g_evts[i].json, "step", &s) && pex_json_int(g_evts[i].json, "rc", &src) && src >= 0) {
                tar_steps++;
            }
        } else if (strcmp(g_evts[i].topic, "swd.job.done") == 0) {
            int64_t src = -1;
            if (pex_json_int(g_evts[i].json, "rc", &src) && src == 0) { tar_done = 1; }
            else { fprintf(stderr, "tar done json: %s\n", g_evts[i].json); }
        }
    }
    if (!tar_steps || !tar_done) { fprintf(stderr, "tar_steps=%d tar_done=%d nevts=%d\n", tar_steps, tar_done, g_nevts); }
    expect(tar_steps >= 6 && tar_done, "tar streaming job emitted step updates and succeeded");
    expect(memcmp(g_mcu.flash + 0x1000u, fw, sizeof fw) == 0, "samd21 flash matches fw.bin from .tar");

    /* 7. Standalone .bin flash on lfs:/ */
    static uint8_t bin2[512];
    for (uint32_t i = 0; i < sizeof bin2; i++) { bin2[i] = (uint8_t)(0x55u ^ i); }
    reg_file("lfs:/target_firmware.bin", bin2, sizeof bin2);
    g_nevts = 0;
    expect(call_op("swd.job",
                   "{\"action\":\"run\",\"ref\":77,\"path\":\"lfs:/target_firmware.bin\",\"addr\":\"0x00004000\"}",
                   reply, sizeof reply) > 0, "submit lfs:/target_firmware.bin");
    sim_pump(80, 1);
    expect(memcmp(g_mcu.flash + 0x4000u, bin2, sizeof bin2) == 0, "samd21 flash matches standalone .bin");

    /* 8. Unintrusive RTT multi-sink (WebSocket + PEX subscriber + pull ring + down-channel) */
    uint32_t cb_off = 0x1200u;
    uint32_t up_off = 0x1400u, dn_off = 0x1500u;
    memcpy(g_mcu.ram + cb_off, "SEGGER RTT\0\0\0\0\0\0", 16);
    wr32(g_mcu.ram + cb_off + 16, 1); /* MaxNumUpBuffers */
    wr32(g_mcu.ram + cb_off + 20, 1); /* MaxNumDownBuffers */
    /* Up[0] descriptor at cb_off + 24 */
    wr32(g_mcu.ram + cb_off + 24 + 4, 0x20000000u + up_off);
    wr32(g_mcu.ram + cb_off + 24 + 8, 32); /* SizeOfBuffer=32 to exercise wrap */
    wr32(g_mcu.ram + cb_off + 24 + 12, 6); /* WrOff=6 */
    wr32(g_mcu.ram + cb_off + 24 + 16, 26); /* RdOff=26 -> 12 bytes wrapped */
    memcpy(g_mcu.ram + up_off + 26, "HELLO_", 6);
    memcpy(g_mcu.ram + up_off + 0, "WORLD!", 6);
    /* Down[0] descriptor at cb_off + 48 */
    wr32(g_mcu.ram + cb_off + 48 + 4, 0x20000000u + dn_off);
    wr32(g_mcu.ram + cb_off + 48 + 8, 32);
    wr32(g_mcu.ram + cb_off + 48 + 12, 0);
    wr32(g_mcu.ram + cb_off + 48 + 16, 0);

    int sub_id = swd_rtt_subscribe("logger", (uint32_t)(uintptr_t)sim_sub_cb, (void *)(uintptr_t)0xCAFEu, 1u);
    expect(sub_id >= 0, "rtt subscribe ok");
    g_nevts = 0;
    expect(call_op("swd.rtt", "{\"action\":\"start\",\"poll_ms\":10,\"scan_start\":\"0x20000000\",\"scan_len\":8192}",
                   reply, sizeof reply) > 0, "rtt start (SRAM scan)");
    expect(!(g_mcu.dhcsr & (1u << 17)), "target remained running (unintrusive)");
    sim_pump(150, 10);

    expect(g_sub_len == 12 && memcmp(g_sub_buf, "HELLO_WORLD!", 12) == 0,
           "PEX subscriber received wrapped RTT up-channel data");
    expect(g_sub_last_arg == (void *)(uintptr_t)0xCAFEu, "subscriber arg preserved");

    uint8_t pull_out[32];
    int pn = swd_rtt_read(0, pull_out, sizeof pull_out);
    expect(pn == 12 && memcmp(pull_out, "HELLO_WORLD!", 12) == 0, "swd_rtt_read pull ring matches");

    int saw_rtt_ws = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "swd.rtt.up") == 0) { saw_rtt_ws = 1; }
    }
    expect(saw_rtt_ws, "WebSocket swd.rtt.up emitted");

    expect(call_op("swd.rtt", "{\"action\":\"write\",\"ch\":0,\"data\":\"PING\"}", reply, sizeof reply) > 0,
           "rtt down-channel write");
    expect(memcmp(g_mcu.ram + dn_off, "PING", 4) == 0, "down-channel data written to target SRAM");

    /* 8b. Headless RTT backend logger (async sd:/, pause/resume, stop, delete, lfs:/ fallback) */
    g_sd_mounted = 1;
    expect(call_op("swd.rtt", "{\"action\":\"log_start\",\"vol\":\"auto\",\"name\":\"test_sd.log\"}",
                   reply, sizeof reply) > 0, "rtt log_start on auto->sd");
    sim_pump(10, 5); /* completes async mkdir + open */
    /* Feed RTT up data: "PART1_" */
    memcpy(g_mcu.ram + up_off + 6, "PART1_", 6);
    wr32(g_mcu.ram + cb_off + 24 + 12, 12); /* WrOff=12, RdOff=6 */
    sim_pump(40, 20);
    /* Pause -> feed "SKIP__" -> should NOT be logged */
    expect(call_op("swd.rtt", "{\"action\":\"log_pause\"}", reply, sizeof reply) > 0, "rtt log_pause");
    memcpy(g_mcu.ram + up_off + 12, "SKIP__", 6);
    wr32(g_mcu.ram + cb_off + 24 + 12, 18);
    sim_pump(20, 20);
    /* Resume -> feed "PART2!" -> should be logged */
    expect(call_op("swd.rtt", "{\"action\":\"log_resume\"}", reply, sizeof reply) > 0, "rtt log_resume");
    memcpy(g_mcu.ram + up_off + 18, "PART2!", 6);
    wr32(g_mcu.ram + cb_off + 24 + 12, 24);
    sim_pump(20, 20);
    expect(call_op("swd.rtt", "{\"action\":\"log_stop\"}", reply, sizeof reply) > 0, "rtt log_stop");
    sim_pump(20, 10);
    expect(strcmp(g_log_file_path, "sd:/rtt_logs/test_sd.log") == 0, "log path is sd:/rtt_logs/test_sd.log");
    expect(g_log_file_len == 12 && memcmp(g_log_file_buf, "PART1_PART2!", 12) == 0,
           "async SD RTT log captured PART1_PART2! and skipped paused data");
    expect(call_op("swd.rtt", "{\"action\":\"log_delete\",\"path\":\"sd:/rtt_logs/test_sd.log\"}",
                   reply, sizeof reply) > 0 && g_log_file_removed == 1, "rtt log_delete removes SD log");

    /* Fallback to lfs:/ when SD is not mounted */
    g_sd_mounted = 0;
    expect(call_op("swd.rtt", "{\"action\":\"log_start\",\"vol\":\"sd\"}", reply, sizeof reply) < 0,
           "explicit vol=sd fails when SD not mounted");
    expect(call_op("swd.rtt", "{\"action\":\"log_start\",\"vol\":\"auto\",\"name\":\"test_lfs.log\"}",
                   reply, sizeof reply) > 0, "auto falls back to lfs:/ when SD absent");
    expect(strcmp(g_log_file_path, "lfs:/rtt_logs/test_lfs.log") == 0, "fallback log path is lfs:/rtt_logs/test_lfs.log");
    expect(call_op("swd.rtt", "{\"action\":\"log_stop\"}", reply, sizeof reply) > 0, "stop lfs log");

    /* 8c. Atomic boot_capture: reset-halt -> clear stale CB -> wait for magic -> capture & log from boot */
    int prev_resets = g_mcu.reset_count;
    expect(call_op("swd.rtt",
                   "{\"action\":\"boot_capture\",\"record\":true,\"vol\":\"lfs\",\"name\":\"boot.log\",\"poll_ms\":5}",
                   reply, sizeof reply) > 0, "rtt boot_capture armed");
    expect(g_mcu.reset_count == prev_resets + 1, "boot_capture issued SYSRESETREQ");
    expect(!(g_mcu.dhcsr & (1u << 17)), "boot_capture resumed target");
    /* Verify stale magic at cb_off was zeroed (so it is waiting for SEGGER_RTT_Init) */
    expect(memcmp(g_mcu.ram + cb_off, "SEGGER RTT", 10) != 0, "boot_capture cleared stale RTT magic");
    sim_pump(5, 5);
    /* Simulate target firmware running SEGGER_RTT_Init() and logging "BOOT_OK!" */
    memcpy(g_mcu.ram + cb_off, "SEGGER RTT\0\0\0\0\0\0", 16);
    wr32(g_mcu.ram + cb_off + 24 + 12, 8); /* WrOff=8 */
    wr32(g_mcu.ram + cb_off + 24 + 16, 0); /* RdOff=0 */
    memcpy(g_mcu.ram + up_off, "BOOT_OK!", 8);
    sim_pump(20, 5);
    expect(call_op("swd.rtt", "{\"action\":\"log_stop\"}", reply, sizeof reply) > 0, "stop boot log");
    expect(g_log_file_len == 8 && memcmp(g_log_file_buf, "BOOT_OK!", 8) == 0,
           "boot_capture attached on magic re-init and logged BOOT_OK!");

    /* 9. Clean unload releases GPIOs and removes bus ops */
    expect(pex_main(&host, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP");
    expect(g_gpio_claimed == 0, "all claimed GPIOs released on stop");

    if (g_fail) {
        fprintf(stderr, "swd_unit_test: %d failures\n", g_fail);
        return 1;
    }
    printf("swd_unit_test: all checks passed\n");
    return 0;
}
