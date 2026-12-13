/*
 * Host unit tests for Silicon Labs EFR32MG21 & EFR32MG24 (XIAO MG24) SWD targets:
 *   - ADIv5 JTAG-to-SWD connect & Cortex-M33 DPIDR
 *   - DEVINFO (PART, MEMINFO, MSIZE) probing + locked DEVINFO fallback
 *   - MG21 (flash_base=0x00000000, no CMU_CLKEN1) vs MG24 (flash_base=0x08000000, CMU_CLKEN1_SET)
 *   - MSC flash erase (ERASEPAGE), write (MSC_LOCK, WRITECTRL, ADDRB, WDATA/WDATAREADY, WRITEEND)
 *   - Chip erase (MSC_MISCLOCKWORD.MELOCKBIT clear + ERASEMAIN0)
 *   - TrustZone Non-Secure alias fallback (0x50030000 / 0x50008000)
 *   - AIRCR.SYSRESETREQ (and halt-on-reset via DEMCR.VC_CORERESET)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "pex.h"
#include "swd_pex.h"

#ifdef CONFIG_SWD_TARGET_EFR32MG24
#define SIM_IS_MG24          1
#define SIM_FAMILY_STR       "efr32mg24"
#define SIM_FLASH_BASE       0x08000000u
#define SIM_FLASH_KB         1536u
#define SIM_RAM_KB           256u
#define SIM_PART_REG         0x08000220u
#else
#define SIM_IS_MG24          0
#define SIM_FAMILY_STR       "efr32mg21"
#define SIM_FLASH_BASE       0x00000000u
#define SIM_FLASH_KB         1024u
#define SIM_RAM_KB           96u
#define SIM_PART_REG         0x00010200u
#endif

#define SIM_DPIDR            0x6BA02477u
#define SIM_AP_IDR           0x84770001u

static int g_fail;
static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL (%s): %s\n", SIM_FAMILY_STR, msg);
    g_fail++;
}

static uint32_t g_ms = 100;
static uint32_t g_gpio_claimed;
static uint8_t  g_gpio_dir[30];
static uint8_t  g_gpio_val[30];

typedef struct {
    char name[40];
    pex_op_fn fn;
    void *arg;
} sim_op_t;
static sim_op_t g_ops[12];
static int g_nops;

typedef struct {
    char topic[40];
    char json[1400];
} sim_evt_t;
static sim_evt_t g_evts[64];
static int g_nevts;

typedef struct {
    int id;
    int kind;
    uint32_t period;
    uint32_t due;
    pex_task_fn fn;
    void *arg;
} sim_task_t;
static sim_task_t g_tasks[16];
static int g_next_tid = 1;

typedef struct {
    int used;
    char path[64];
    uint8_t data[4096];
    uint32_t size;
} mem_file_t;
static mem_file_t g_mem_files[8];

typedef struct {
    int used;
    int file_idx;
    uint32_t pos;
    int writable;
} open_fd_t;
static open_fd_t g_fds[8];

/* ---- Simulated EFR32MG21 / EFR32MG24 over ADIv5 SWD ---------------------- */
static struct {
    int      reset_ones;
    int      jtag_switch_seen;
    int      dormant_seen;
    int      swd_active;

    uint32_t dp_ctrl;
    uint32_t dp_select;
    uint32_t dp_rdbuff;
    uint32_t ap_csw;
    uint32_t ap_tar;

    uint32_t dhcsr;
    uint32_t demcr;
    uint32_t dcrdr;
    uint32_t regs[20];
    int      reset_count;
    int      last_reset_halted;

    /* Configuration flags for simulation modes */
    int      ns_only;
    int      require_clken1;
    int      devinfo_locked;

    /* CMU + MSC state */
    uint32_t cmu_clken1;
    int      cmu_clken1_writes;
    uint32_t msc_lock;
    uint32_t msc_writectrl;
    uint32_t msc_addrb;
    uint32_t msc_status;
    uint32_t msc_misclockword;
    int      msc_busy_polls;
    int      msc_wdata_stall;
    int      msc_unlock_calls;
    int      msc_erasepage_calls;
    int      msc_writeend_calls;
    int      msc_wdata_writes;
    int      msc_erasemain0_calls;
    int      sram_prog_calls;
    int      sram_crc_calls;
    uint32_t last_msc_base;
    uint32_t last_cmu_base;

    uint8_t  flash[64 * 1024];
    uint8_t  ram[64 * 1024];

    int      phase;
    uint8_t  cur_req;
    uint32_t cur_wdata;
    uint32_t cur_rdata;
} g_mcu;

static uint8_t sim_par32(uint32_t v) {
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v &= 0xFu;
    return (uint8_t)((0x6996u >> v) & 1u);
}

static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void mcu_init(int ns_only, int require_clken1, int devinfo_locked) {
    memset(&g_mcu, 0, sizeof g_mcu);
    memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
    g_mcu.ns_only = ns_only;
    g_mcu.require_clken1 = require_clken1;
    g_mcu.devinfo_locked = devinfo_locked;
    g_mcu.ap_csw = 0x23000042u;
    g_mcu.regs[13] = 0x20010000u;
    g_mcu.regs[15] = SIM_FLASH_BASE + 0x100u;
    g_mcu.msc_lock = 1u;
    g_mcu.msc_misclockword = 0x11u;
    g_mcu.msc_status = (1u << 16) | (1u << 3); /* REGLOCK | WDATAREADY */
    if (!SIM_IS_MG24 || !require_clken1) {
        g_mcu.cmu_clken1 = (1u << 17);
    }
}

static int addr_matches_alias(uint32_t addr, uint32_t s_base, uint32_t ns_base, uint32_t span, uint32_t *off_out) {
    uint32_t active_base = g_mcu.ns_only ? ns_base : s_base;
    if (addr >= active_base && addr < active_base + span) {
        *off_out = addr - active_base;
        return 1;
    }
    return 0;
}

static int msc_clk_enabled(void) {
    return !g_mcu.require_clken1 || ((g_mcu.cmu_clken1 & (1u << 17)) != 0u);
}

static int flash_off(uint32_t addr, uint32_t size, uint32_t *off_out) {
    uint32_t off = addr - SIM_FLASH_BASE;
    if (off > sizeof g_mcu.flash || size > sizeof g_mcu.flash - off) {
        return 0;
    }
    *off_out = off;
    return 1;
}

static uint32_t mcu_mem_read32(uint32_t addr) {
    if (addr == 0x0FE08004u) { return g_mcu.devinfo_locked ? 0xFFFFFFFFu : SIM_PART_REG; }
    if (addr == 0x0FE08008u) { return g_mcu.devinfo_locked ? 0xFFFFFFFFu : 0x00000003u; } /* FLASHPAGESIZE=3 (8192B) */
    if (addr == 0x0FE0800Cu) { return g_mcu.devinfo_locked ? 0xFFFFFFFFu : ((SIM_RAM_KB << 16) | SIM_FLASH_KB); }

    uint32_t foff = 0;
    if (flash_off(addr, 4u, &foff)) {
        return rd32_le(g_mcu.flash + foff);
    }
    if (addr >= 0x20000000u && addr + 4u <= 0x20000000u + sizeof g_mcu.ram) {
        return rd32_le(g_mcu.ram + (addr - 0x20000000u));
    }
    if (addr == 0xE000EDF0u) { return g_mcu.dhcsr; }
    if (addr == 0xE000EDF8u) { return g_mcu.dcrdr; }
    if (addr == 0xE000EDFCu) { return g_mcu.demcr; }
    if (addr == 0xE000ED00u) { return 0x410FD210u; } /* Cortex-M33 CPUID */

    uint32_t off = 0;
    if (addr_matches_alias(addr, 0x40030000u, 0x50030000u, 0x100u, &off)) {
        if (!msc_clk_enabled()) { return 0u; }
        if (off == 0x000u) { return 0x00000002u; } /* MSC_IPVERSION */
        if (off == 0x00Cu) { return g_mcu.msc_writectrl; }
        if (off == 0x014u) { return g_mcu.msc_addrb; }
        if (off == 0x01Cu) {
            uint32_t st = g_mcu.msc_status;
            if (g_mcu.msc_busy_polls > 0) {
                g_mcu.msc_busy_polls--;
                st |= (1u << 0); /* BUSY */
            }
            if (g_mcu.msc_wdata_stall > 0) {
                g_mcu.msc_wdata_stall--;
                st &= ~(1u << 3); /* !WDATAREADY */
            }
            return st;
        }
        if (off == 0x03Cu) { return g_mcu.msc_lock; }
        if (off == 0x040u) { return g_mcu.msc_misclockword; }
    }
    return 0u;
}

static uint32_t sim_ieee_crc32(uint32_t init_crc, const uint8_t *buf, uint32_t len) {
    uint32_t crc = ~init_crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static void exec_sram_trampoline(void) {
    uint32_t fn = g_mcu.regs[4] & ~1u;
    if (fn == 0x200000C0u) {
        uint32_t dst = g_mcu.regs[1];
        uint32_t src = g_mcu.regs[2];
        uint32_t nwords = g_mcu.regs[3];
        uint32_t foff = 0u;
        if (flash_off(dst, nwords * 4u, &foff) &&
            src >= 0x20000000u && src + nwords * 4u <= 0x20000000u + sizeof g_mcu.ram) {
            for (uint32_t i = 0; i < nwords * 4u; i++) {
                g_mcu.flash[foff + i] &= g_mcu.ram[(src - 0x20000000u) + i];
            }
            g_mcu.regs[0] = g_mcu.msc_status;
        } else {
            g_mcu.regs[0] = (1u << 2); /* INVADDR */
        }
        g_mcu.sram_prog_calls++;
    } else if (fn == 0x20000020u) {
        uint32_t addr = g_mcu.regs[0], len = g_mcu.regs[1], seed = g_mcu.regs[3];
        uint32_t foff = 0u;
        if (flash_off(addr, len, &foff)) {
            g_mcu.regs[0] = sim_ieee_crc32(seed, g_mcu.flash + foff, len);
        }
        g_mcu.sram_crc_calls++;
    }
    g_mcu.dhcsr |= (1u << 17) | (1u << 1);
}

static void mcu_mem_write32_masked(uint32_t addr, uint32_t val, uint32_t mask) {
    uint32_t cur = mcu_mem_read32(addr);
    val = (cur & ~mask) | (val & mask);

    if (addr >= 0x20000000u && addr + 4u <= 0x20000000u + sizeof g_mcu.ram) {
        wr32_le(g_mcu.ram + (addr - 0x20000000u), val);
        return;
    }
    if (addr == 0xE000EDF0u && ((val >> 16) == 0xA05Fu)) {
        uint32_t low = val & 0xFFFFu;
        g_mcu.dhcsr = low | ((low & (1u << 1)) ? (1u << 17) : 0u);
        if (!(low & (1u << 1)) && (low & (1u << 0)) && g_mcu.regs[15] == 0x20000000u) {
            exec_sram_trampoline();
        }
        return;
    }
    if (addr == 0xE000EDF4u) {
        uint32_t sel = val & 0x1Fu;
        if (sel < 20u) {
            if (val & (1u << 16)) { g_mcu.regs[sel] = g_mcu.dcrdr; }
            else { g_mcu.dcrdr = g_mcu.regs[sel]; }
        }
        g_mcu.dhcsr |= (1u << 16);
        return;
    }
    if (addr == 0xE000EDF8u) { g_mcu.dcrdr = val; return; }
    if (addr == 0xE000EDFCu) { g_mcu.demcr = val; return; }
    if (addr == 0xE000ED0Cu && ((val >> 16) == 0x05FAu) && (val & (1u << 2))) {
        g_mcu.reset_count++;
        if (g_mcu.demcr & 1u) {
            g_mcu.dhcsr |= (1u << 17) | (1u << 1);
            g_mcu.last_reset_halted = 1;
        } else {
            g_mcu.dhcsr &= ~((1u << 17) | (1u << 1));
            g_mcu.last_reset_halted = 0;
        }
        return;
    }

    uint32_t off = 0;
    if (addr_matches_alias(addr, 0x40008000u, 0x50008000u, 0x2000u, &off)) {
        if (off == 0x1068u) { /* CMU_CLKEN1_SET */
            g_mcu.cmu_clken1 |= val;
            g_mcu.cmu_clken1_writes++;
            g_mcu.last_cmu_base = addr - off;
        }
        return;
    }

    if (addr_matches_alias(addr, 0x40030000u, 0x50030000u, 0x100u, &off)) {
        if (!msc_clk_enabled()) { return; }
        g_mcu.last_msc_base = addr - off;
        if (off == 0x03Cu) { /* MSC_LOCK */
            if (val == 0x1B71u) {
                g_mcu.msc_lock = 0u;
                g_mcu.msc_status &= ~(1u << 16);
                g_mcu.msc_unlock_calls++;
            } else {
                g_mcu.msc_lock = 1u;
                g_mcu.msc_status |= (1u << 16);
            }
            return;
        }
        if (g_mcu.msc_lock) { return; }
        if (off == 0x00Cu) { /* MSC_WRITECTRL */
            g_mcu.msc_writectrl = val & 1u;
            return;
        }
        if (off == 0x040u) { /* MSC_MISCLOCKWORD */
            g_mcu.msc_misclockword = val;
            return;
        }
        if (off == 0x014u) { /* MSC_ADDRB */
            g_mcu.msc_addrb = val;
            g_mcu.msc_status &= ~((1u << 1) | (1u << 2));
            g_mcu.msc_status |= (1u << 3); /* WDATAREADY */
            return;
        }
        if (off == 0x018u) { /* MSC_WDATA */
            if (!(g_mcu.msc_writectrl & 1u)) {
                g_mcu.msc_status |= (1u << 1);
                return;
            }
            uint32_t foff = 0;
            if (!flash_off(g_mcu.msc_addrb, 4u, &foff)) {
                g_mcu.msc_status |= (1u << 2); /* INVADDR */
                return;
            }
            uint32_t prev = rd32_le(g_mcu.flash + foff);
            wr32_le(g_mcu.flash + foff, prev & val);
            g_mcu.msc_addrb += 4u;
            g_mcu.msc_wdata_writes++;
            g_mcu.msc_wdata_stall = 1; /* Exercise WDATAREADY polling */
            return;
        }
        if (off == 0x010u) { /* MSC_WRITECMD */
            if (!(g_mcu.msc_writectrl & 1u)) {
                g_mcu.msc_status |= (1u << 1);
                return;
            }
            if (val & (1u << 1)) { /* ERASEPAGE */
                uint32_t foff = 0;
                if (!flash_off(g_mcu.msc_addrb, 8192u, &foff) || (g_mcu.msc_addrb & 8191u) != 0u) {
                    g_mcu.msc_status |= (1u << 2);
                    return;
                }
                memset(g_mcu.flash + foff, 0xFF, 8192u);
                g_mcu.msc_busy_polls = 2;
                g_mcu.msc_erasepage_calls++;
            } else if (val & (1u << 2)) { /* WRITEEND */
                g_mcu.msc_busy_polls = 1;
                g_mcu.msc_writeend_calls++;
            } else if (val & (1u << 12)) { /* ERASEMAIN0 */
                if (g_mcu.msc_misclockword & 1u) { /* MELOCKBIT set -> LOCKED */
                    g_mcu.msc_status |= (1u << 1);
                    return;
                }
                memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
                g_mcu.msc_busy_polls = 2;
                g_mcu.msc_erasemain0_calls++;
            }
            return;
        }
    }
}

static int ap_bank_ok(uint8_t reg, uint8_t *full_out) {
    if ((g_mcu.dp_select & 0xFF000000u) != 0u) { return 0; }
    *full_out = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
    return 1;
}

static void mcu_tar_inc(void) {
    if (((g_mcu.ap_csw >> 4) & 3u) == 1u) {
        uint32_t sz = g_mcu.ap_csw & 7u;
        uint32_t step = (sz == 0) ? 1u : (sz == 1) ? 2u : 4u;
        uint32_t lo = (g_mcu.ap_tar + step) & 0x3FFu;
        g_mcu.ap_tar = (g_mcu.ap_tar & ~0x3FFu) | lo;
    }
}

static uint32_t mcu_ap_read(uint8_t reg) {
    uint8_t full = 0;
    if (!ap_bank_ok(reg, &full)) { return 0u; }
    if (full == 0x00u) { return g_mcu.ap_csw; }
    if (full == 0x04u) { return g_mcu.ap_tar; }
    if (full == 0x0Cu) {
        uint32_t v = mcu_mem_read32(g_mcu.ap_tar);
        mcu_tar_inc();
        return v;
    }
    if (full == 0xFCu) { return SIM_AP_IDR; }
    return 0u;
}

static void mcu_ap_write(uint8_t reg, uint32_t val) {
    uint8_t full = 0;
    if (!ap_bank_ok(reg, &full)) { return; }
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
        if (a == 0x00u) { g_mcu.cur_rdata = SIM_DPIDR; }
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

/* ---- Host API stubs ------------------------------------------------------- */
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
    if (g_nops >= 12) { return PEX_ENOMEM; }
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
int pex_bus_emit(const char *topic, const char *json) {
    if (g_nevts < 64) {
        snprintf(g_evts[g_nevts].topic, sizeof g_evts[0].topic, "%s", topic);
        snprintf(g_evts[g_nevts].json, sizeof g_evts[0].json, "%s", json);
        g_nevts++;
    }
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
pex_mod_t *pex_find(const char *name) { (void)name; return NULL; }
uint64_t pex_call(pex_mod_t *m, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    (void)m; (void)fn; (void)a0; (void)a1; (void)a2; (void)a3; return (uint64_t)(int64_t)PEX_ENOENT;
}

int pex_gpio_claim(uint8_t pin, uint32_t flags) {
    if (pin >= 30) { return PEX_EINVAL; }
    g_gpio_claimed |= (1u << pin);
    g_gpio_dir[pin] = (flags & PEX_GPIO_OUT) ? 1 : 0;
    g_gpio_val[pin] = (flags & PEX_GPIO_INIT_HIGH) ? 1 : 0;
    return PEX_OK;
}
int pex_gpio_release(uint8_t pin) { g_gpio_claimed &= ~(1u << pin); return PEX_OK; }
int pex_gpio_dir(uint8_t pin, int out) { g_gpio_dir[pin] = out ? 1 : 0; return PEX_OK; }
int pex_gpio_pulls(uint8_t pin, int up, int down) { (void)pin; (void)up; (void)down; return PEX_OK; }
int pex_gpio_put(uint8_t pin, int val) { g_gpio_val[pin] = val ? 1 : 0; return PEX_OK; }
int pex_gpio_get(uint8_t pin) { return g_gpio_val[pin]; }
void pex_gpio_delay_ns(uint32_t ns) { (void)ns; }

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
            if (nbits == 32 && tx == 0x6209F392u) {
                g_mcu.dormant_seen = 1;
                return PEX_OK;
            }
            if (nbits >= 24 && tx == 0xFFFFFFFFu) {
                g_mcu.reset_ones += nbits;
                return PEX_OK;
            }
            if (nbits == 16 && tx == 0xE79Eu) {
                if (g_mcu.reset_ones >= 50) { g_mcu.jtag_switch_seen = 1; }
                g_mcu.reset_ones = 0;
                return PEX_OK;
            }
            if (nbits == 8 && tx == 0u) {
                if (g_mcu.jtag_switch_seen && g_mcu.reset_ones >= 50) {
                    g_mcu.swd_active = 1;
                }
                g_mcu.reset_ones = 0;
                return PEX_OK;
            }
            if (nbits == 8 && (tx & 0xC1u) == 0x81u && g_mcu.swd_active) {
                g_mcu.cur_req = (uint8_t)tx;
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
            g_mcu.phase = 9;
            return PEX_OK;
        } else if (g_mcu.phase == 8 || g_mcu.phase == 9) {
            g_mcu.phase = 0;
            return PEX_OK;
        }
    } else {
        if (g_mcu.phase == 1 && nbits == 1) {
            g_mcu.phase = 2;
            return PEX_OK;
        }
        if (g_mcu.phase == 2 && nbits == 3) {
            int rnw = (g_mcu.cur_req >> 2) & 1;
            if (rx) { *rx = 1u; }
            if (rnw) {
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
            g_mcu.phase = 9;
            return PEX_OK;
        }
    }
    return PEX_OK;
}

static int find_mem_file(const char *path, int create) {
    for (int i = 0; i < 8; i++) {
        if (g_mem_files[i].used && strcmp(g_mem_files[i].path, path) == 0) {
            if (create) { g_mem_files[i].size = 0; }
            return i;
        }
    }
    if (!create) { return -1; }
    for (int i = 0; i < 8; i++) {
        if (!g_mem_files[i].used) {
            g_mem_files[i].used = 1;
            snprintf(g_mem_files[i].path, sizeof g_mem_files[i].path, "%s", path);
            g_mem_files[i].size = 0;
            return i;
        }
    }
    return -1;
}

static void reg_mem_file(const char *path, const void *data, uint32_t size) {
    int idx = find_mem_file(path, 1);
    if (idx >= 0 && size <= sizeof g_mem_files[idx].data) {
        memcpy(g_mem_files[idx].data, data, size);
        g_mem_files[idx].size = size;
    }
}

int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    int wr = (mode & PEX_FS_WRITE) != 0;
    int idx = find_mem_file(path, wr);
    if (idx < 0) { return PEX_ENOENT; }
    for (int fd = 0; fd < 8; fd++) {
        if (!g_fds[fd].used) {
            g_fds[fd].used = 1;
            g_fds[fd].file_idx = idx;
            g_fds[fd].pos = 0;
            g_fds[fd].writable = wr;
            return fd;
        }
    }
    return PEX_ENOMEM;
}
int pex_fs_seek(int fd, uint32_t pos, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (fd < 0 || fd >= 8 || !g_fds[fd].used) { return PEX_EINVAL; }
    uint32_t sz = g_mem_files[g_fds[fd].file_idx].size;
    g_fds[fd].pos = (pos > sz) ? sz : pos;
    return PEX_OK;
}
int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (fd < 0 || fd >= 8 || !g_fds[fd].used) { return PEX_EINVAL; }
    mem_file_t *mf = &g_mem_files[g_fds[fd].file_idx];
    uint32_t rem = mf->size - g_fds[fd].pos;
    uint32_t take = ((uint32_t)n > rem) ? rem : (uint32_t)n;
    if (take > 0) {
        memcpy(buf, mf->data + g_fds[fd].pos, take);
        g_fds[fd].pos += take;
    }
    return (int)take;
}
int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (fd < 0 || fd >= 8 || !g_fds[fd].used || !g_fds[fd].writable) { return PEX_EINVAL; }
    mem_file_t *mf = &g_mem_files[g_fds[fd].file_idx];
    if (g_fds[fd].pos + n > sizeof mf->data) { return PEX_ENOMEM; }
    memcpy(mf->data + g_fds[fd].pos, buf, n);
    g_fds[fd].pos += (uint32_t)n;
    if (g_fds[fd].pos > mf->size) { mf->size = g_fds[fd].pos; }
    return (int)n;
}
int32_t pex_fs_size(int fd) {
    if (fd < 0 || fd >= 8 || !g_fds[fd].used) { return PEX_EINVAL; }
    return (int32_t)g_mem_files[g_fds[fd].file_idx].size;
}
int pex_fs_close(int fd) {
    if (fd < 0 || fd >= 8 || !g_fds[fd].used) { return PEX_EINVAL; }
    g_fds[fd].used = 0;
    return PEX_OK;
}

static int call_op(const char *name, const char *params, char *reply, size_t cap) {
    for (int i = 0; i < g_nops; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params, reply, cap);
        }
    }
    return PEX_ENOENT;
}

static void sim_pump(int max_ms, int step_ms) {
    for (int elapsed = 0; elapsed <= max_ms; elapsed += step_ms) {
        int progressed = 1;
        while (progressed) {
            progressed = 0;
            for (int i = 0; i < 16; i++) {
                if (g_tasks[i].kind && (int32_t)(g_ms - g_tasks[i].due) >= 0) {
                    pex_task_fn fn = g_tasks[i].fn;
                    void *arg = g_tasks[i].arg;
                    if (g_tasks[i].kind == 2) { g_tasks[i].kind = 0; }
                    else { g_tasks[i].due = g_ms + g_tasks[i].period; }
                    fn(arg);
                    progressed = 1;
                }
            }
        }
        g_ms += (uint32_t)step_ms;
    }
}

static void check_last_job_done_ok(const char *label) {
    int found = 0;
    for (int i = g_nevts - 1; i >= 0; i--) {
        if (strcmp(g_evts[i].topic, "swd.job.done") == 0) {
            expect(strstr(g_evts[i].json, "\"rc\":0") != NULL, label);
            found = 1;
            break;
        }
    }
    expect(found, label);
}

int main(void) {
    char reply[1024];
    pex_host_t host = { sizeof host, 1, 0, PEX_TARGET_ARMV8M_MAIN, 1, "test", NULL };

    /* ---- Scenario 1: Standard Secure alias (0x40030000 / 0x40008000) -------- */
    mcu_init(0, SIM_IS_MG24 ? 1 : 0, 0);
    expect(pex_main(&host, PEX_INIT, NULL) == PEX_OK, "PEX_INIT");
    expect(pex_main(&host, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN");

    expect(call_op("swd.ctl", "{\"action\":\"caps\"}", reply, sizeof reply) > 0, "caps");
    expect(strstr(reply, SIM_FAMILY_STR) != NULL, "caps reports target family");
    expect(strstr(reply, "\"lfs\":false") != NULL, "caps reports lfs=false");

    expect(call_op("swd.ctl",
                   "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000}",
                   reply, sizeof reply) > 0, "connect ok");
    expect(strstr(reply, "\"connected\":true") != NULL, "connect reports connected:true");
    expect(strstr(reply, "\"locked\":false") != NULL, "DEVINFO unlocked");
    expect(strstr(reply, "\"sector_size\":8192") != NULL, "DEVINFO_MEMINFO sector_size=8192");
    expect(strstr(reply, "\"flasher_stub\":true") != NULL, "default flasher_stub=true");
    expect(strstr(reply, "\"page_size\":4096") != NULL, "fast stub page_size=4096");
    if (SIM_IS_MG24) {
        expect(strstr(reply, "\"flash_size\":1572864") != NULL, "MG24 DEVINFO_MSIZE flash_size=1536 KiB");
        expect(strstr(reply, "\"ram_size\":262144") != NULL, "MG24 DEVINFO_MSIZE ram_size=256 KiB");
    } else {
        expect(strstr(reply, "\"flash_size\":1048576") != NULL, "MG21 DEVINFO_MSIZE flash_size=1024 KiB");
        expect(strstr(reply, "\"ram_size\":98304") != NULL, "MG21 DEVINFO_MSIZE ram_size=96 KiB");
    }
    expect(g_mcu.jtag_switch_seen == 1 && g_mcu.dormant_seen == 0,
           "single-drop JTAG-to-SWD used (no Dormant)");

    /* Direct memory read/write */
    expect(call_op("swd.mem", "{\"action\":\"write\",\"addr\":\"0x20000400\",\"val\":\"0xCAFEBABE\"}",
                   reply, sizeof reply) > 0, "write32 SRAM");
    expect(rd32_le(g_mcu.ram + 0x400u) == 0xCAFEBABEu, "SRAM write reached target RAM");

    /* Flash .bin job (600 bytes -> 256 + 256 + 88 w/ 0xFF tail padding, default flash_base) */
    uint8_t fw[600];
    for (uint32_t i = 0; i < sizeof fw; i++) { fw[i] = (uint8_t)(i ^ 0x5Au); }
    /* Pre-dirty flash sector so ERASEPAGE is proven necessary */
    memset(g_mcu.flash, 0x00, 8192);
    reg_mem_file("lfs:/app.bin", fw, sizeof fw);
    g_nevts = 0;
    expect(call_op("swd.job", "{\"ref\":1,\"path\":\"lfs:/app.bin\"}", reply, sizeof reply) > 0,
           "queue .bin flash job");
    sim_pump(200, 10);
    check_last_job_done_ok("bin flash job rc=0");

    expect(memcmp(g_mcu.flash, fw, sizeof fw) == 0, "MSC flashed 600B at default flash_base");
    expect(g_mcu.flash[sizeof fw] == 0xFFu && g_mcu.flash[8191] == 0xFFu,
           "erased tail bytes remain 0xFF");
    expect(g_mcu.msc_unlock_calls >= 1, "MSC_LOCK unlocked with 0x1B71");
    expect(g_mcu.msc_erasepage_calls == 1, "MSC ERASEPAGE called for 1 sector (8192B)");
    expect(g_mcu.sram_prog_calls == 1 && g_mcu.msc_wdata_writes == 0,
           "default flasher_stub=true flashed 600B via single SRAM stub burst");
    expect(g_mcu.sram_crc_calls >= 1, "default flasher_stub=true verified CRC32 via SRAM stub");
    expect(g_mcu.msc_lock == 1u && g_mcu.msc_writectrl == 0u, "flash_finish relocked MSC");
    expect(g_mcu.last_msc_base == 0x40030000u, "Secure MSC alias 0x40030000 used");
    if (SIM_IS_MG24) {
        expect(g_mcu.cmu_clken1_writes >= 1 && g_mcu.last_cmu_base == 0x40008000u,
               "MG24 wrote CMU_CLKEN1_SET at 0x40008000+0x1068");
    } else {
        expect(g_mcu.cmu_clken1_writes == 0, "MG21 did not write CMU_CLKEN1_SET");
    }
    expect(g_mcu.reset_count == 1 && g_mcu.last_reset_halted == 0,
           "bin job triggered SYSRESETREQ run");

    /* Halt-after-reset via swd.ctl reset */
    expect(call_op("swd.ctl", "{\"action\":\"reset\",\"halt\":true}", reply, sizeof reply) > 0,
           "SYSRESETREQ with halt");
    expect(g_mcu.reset_count == 2 && g_mcu.last_reset_halted == 1,
           "SYSRESETREQ halted via VC_CORERESET");

    /* Chip erase (ERASEMAIN0 + MISCLOCKWORD.MELOCKBIT clear) */
    expect(call_op("swd.ctl", "{\"action\":\"chip_erase\"}", reply, sizeof reply) > 0,
           "chip_erase");
    expect(g_mcu.msc_erasemain0_calls == 1, "MSC ERASEMAIN0 called");
    expect((g_mcu.msc_misclockword & 1u) == 0u, "MSC_MISCLOCKWORD.MELOCKBIT cleared");
    expect(g_mcu.flash[0] == 0xFFu && g_mcu.flash[599] == 0xFFu, "ERASEMAIN0 cleared flash");

    /* ---- Scenario 2: Non-Secure TZ alias + --no-flasher-stub (DAP-only fallback) */
    expect(call_op("swd.ctl", "{\"action\":\"disconnect\"}", reply, sizeof reply) > 0, "disconnect");
    mcu_init(1, SIM_IS_MG24 ? 1 : 0, 0);
    expect(call_op("swd.ctl",
                   "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000,\"flasher_stub\":false}",
                   reply, sizeof reply) > 0, "connect NS target no-stub");
    expect(strstr(reply, "\"flasher_stub\":false") != NULL, "no-stub caps reports flasher_stub=false");
    expect(strstr(reply, "\"page_size\":256") != NULL, "no-stub caps reports page_size=256");
    uint8_t fw_ns[300];
    for (uint32_t i = 0; i < sizeof fw_ns; i++) { fw_ns[i] = (uint8_t)(0xC3u ^ i); }
    reg_mem_file("lfs:/ns.bin", fw_ns, sizeof fw_ns);
    g_nevts = 0;
    expect(call_op("swd.job", "{\"ref\":2,\"path\":\"lfs:/ns.bin\"}", reply, sizeof reply) > 0,
           "queue NS .bin flash job no-stub");
    sim_pump(200, 10);
    check_last_job_done_ok("NS bin flash job no-stub rc=0");
    expect(memcmp(g_mcu.flash, fw_ns, sizeof fw_ns) == 0, "NS fallback programmed flash");
    expect(g_mcu.msc_writeend_calls == 2 && g_mcu.msc_wdata_writes == 75 && g_mcu.sram_prog_calls == 0,
           "no-stub used pure DAP MSC_WDATA (75 words, 2 chunks, zero CPU stub)");
    expect(g_mcu.sram_crc_calls == 0, "no-stub verified CRC32 via DAP readback (zero CPU stub)");
    expect(g_mcu.last_msc_base == 0x50030000u, "NS MSC alias 0x50030000 selected");
    if (SIM_IS_MG24) {
        expect(g_mcu.last_cmu_base == 0x50008000u && (g_mcu.cmu_clken1 & (1u << 17)) != 0u,
               "MG24 NS fallback paired CMU_NS_BASE 0x50008000");
    }

    /* ---- Scenario 3: Locked DEVINFO returns locked=true with family defaults - */
    expect(call_op("swd.ctl", "{\"action\":\"disconnect\"}", reply, sizeof reply) > 0, "disconnect 2");
    mcu_init(0, 0, 1);
    expect(call_op("swd.ctl",
                   "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000}",
                   reply, sizeof reply) > 0, "connect locked target");
    expect(strstr(reply, "\"locked\":true") != NULL, "locked DEVINFO sets locked=true");
    expect(strstr(reply, "\"sector_size\":8192") != NULL, "locked fallback sector_size=8192");

    expect(pex_main(&host, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP");
    expect(g_gpio_claimed == 0, "all claimed GPIOs released on stop");

    if (g_fail) {
        fprintf(stderr, "swd_efr32_unit_test(%s): %d failures\n", SIM_FAMILY_STR, g_fail);
        return 1;
    }
    printf("swd_efr32_unit_test(%s): all checks passed\n", SIM_FAMILY_STR);
    return 0;
}
