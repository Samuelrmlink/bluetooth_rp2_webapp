/*
 * Host unit tests for RP2040 and RP2350 PEX SWD targets:
 *   - ADIv5.2 Dormant-to-SWD wake sequence & multi-drop TARGETSEL (RP2040)
 *   - ADIv6 DP_SELECT & DPv3 IDR (RP2350)
 *   - BootROM flash trampoline & erase/program/flush/XIP restore (both)
 *   - Watchdog + PSM reset without nRESET pin
 *   - Live LittleFS v2 target provisioning (swd.lfs: format, mount, mkdir,
 *     write, read, ls, stat, push, pull, rm, unmount)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "pex.h"
#include "swd_pex.h"
#include "lfs.h"
#include "targets/cm_lfs_mbox.h"

#ifdef CONFIG_SWD_TARGET_RP2350
#define SIM_IS_RP2350      1
#define SIM_FAMILY_STR     "rp2350"
#define SIM_CHIP_PART      0x0004u
#define SIM_DPIDR          0x4C013477u
#define SIM_AP_IDR         0x00247000u
#define SIM_AP_BASE        0x00002000u
#define SIM_PSM_WDSEL_ADDR 0x40018008u
#define SIM_PSM_WDSEL_VAL  0x01FFFFF3u
#define SIM_WD_CTRL_ADDR   0x400D8000u
#define SIM_WD_SCR4_ADDR   0x400D801Cu
#else
#define SIM_IS_RP2350      0
#define SIM_FAMILY_STR     "rp2040"
#define SIM_CHIP_PART      0x0002u
#define SIM_DPIDR          0x0BC12477u
#define SIM_AP_IDR         0x04770031u
#define SIM_AP_BASE        0x00000000u
#define SIM_PSM_WDSEL_ADDR 0x40010008u
#define SIM_PSM_WDSEL_VAL  0x0001FFFCu
#define SIM_WD_CTRL_ADDR   0x40058000u
#define SIM_WD_SCR4_ADDR   0x4005801Cu
#endif

#define ROM_FN_BASE        0x00001000u
#define ROM_CODE(c1, c2)   ((uint32_t)(uint8_t)(c1) | ((uint32_t)(uint8_t)(c2) << 8))

#define ROM_FN(c1, c2)     (ROM_FN_BASE + (ROM_CODE((c1), (c2)) << 2))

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

/* In-memory host filesystem supporting both read and write (for push/pull/job) */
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

/* ---- Simulated RP2040 / RP2350 over ADIv5.2 / ADIv6 SWD ------------------ */
static struct {
    int      alert_stage; /* 0..4=alert words, 5=4-bit 0, 6=0x1A, 7=line_reset */
    int      reset_ones;
    int      dormant_woken;
    int      swd_active;
    int      selected;
    uint32_t target_sel_val;

    uint32_t dp_ctrl;
    uint32_t dp_select;
    uint32_t dp_rdbuff;
    uint32_t ap_csw;
    uint32_t ap_tar;

    uint32_t dhcsr;
    uint32_t dcrdr;
    uint32_t regs[20];
    uint32_t nvic_icer0;
    uint32_t nvic_icer1;
    uint32_t psm_wdsel;
    uint32_t wd_scr4;
    int      reset_count;
    int      state_reset_calls;
    int      flash_connected;
    int      xip_enabled;
    int      flush_calls;
    int      erase_calls;
    int      prog_calls;
    int      stub_crc_calls;
    int      stub_lfs_calls;

#if SIM_IS_RP2350
    uint32_t otp_archsel;
    uint32_t otp_archsel_status;
    uint32_t rv_ap_csw;
    uint32_t rv_ap_tar;
    uint32_t rv_dmcontrol;
    uint32_t rv_data0;
    uint32_t rv_sbcs;
    uint32_t rv_sbaddr;
    uint32_t rv_sbdata;
    uint32_t rv_dpc;
    uint32_t rv_dcsr;
    uint32_t rv_misa;
    uint32_t rv_regs[32];
    int      rv_halted;
    int      rv_sba_ops;
#endif

    uint8_t  flash[256 * 1024];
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

static void mcu_init(void) {
    memset(&g_mcu, 0, sizeof g_mcu);
    memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
    g_mcu.xip_enabled = 1;
    g_mcu.regs[13] = 0x20040000u;
    g_mcu.regs[15] = 0x10000100u;
    g_mcu.ap_csw = 0x23000002u;
#if SIM_IS_RP2350
    g_mcu.rv_ap_csw = 0x80000002u;
    g_mcu.rv_dpc = 0x10000100u;
    g_mcu.rv_dcsr = 0x40000003u;
    g_mcu.rv_misa = 0x40901105u; /* RV32IMAC + X */
    g_mcu.rv_regs[2] = 0x20082000u;
    g_mcu.rv_regs[10] = 0x48415A33u; /* "HAZ3" */
#endif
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

static struct {
    lfs_t lfs;
    struct lfs_config cfg;
    lfs_file_t wf;
    struct lfs_file_config wf_cfg;
    uint8_t rbuf[256], pbuf[256], lbuf[32], fbuf[256];
    uint8_t mounted, wf_open;
    uint32_t fs_off;
} g_sim_lfs;

static int sim_lfs_read(const struct lfs_config *c, lfs_block_t blk, lfs_off_t off, void *dst, lfs_size_t sz) {
    uint32_t a = g_sim_lfs.fs_off + blk * c->block_size + off;
    if (a + sz > sizeof g_mcu.flash) { return LFS_ERR_IO; }
    memcpy(dst, g_mcu.flash + a, sz);
    return 0;
}
static int sim_lfs_prog(const struct lfs_config *c, lfs_block_t blk, lfs_off_t off, const void *src, lfs_size_t sz) {
    uint32_t a = g_sim_lfs.fs_off + blk * c->block_size + off;
    if (a + sz > sizeof g_mcu.flash) { return LFS_ERR_IO; }
    for (uint32_t i = 0; i < sz; i++) { g_mcu.flash[a + i] &= ((const uint8_t *)src)[i]; }
    return 0;
}
static int sim_lfs_erase(const struct lfs_config *c, lfs_block_t blk) {
    uint32_t a = g_sim_lfs.fs_off + blk * c->block_size;
    if (a + c->block_size > sizeof g_mcu.flash) { return LFS_ERR_IO; }
    memset(g_mcu.flash + a, 0xFF, c->block_size);
    return 0;
}
static int sim_lfs_sync(const struct lfs_config *c) { (void)c; return 0; }

static void exec_sim_lfs_mbox(void) {
    cm_lfs_mbox_t *mb = (cm_lfs_mbox_t *)(g_mcu.ram + (CM_LFS_MBOX_ADDR - 0x20000000u));
    expect(rd32_le(g_mcu.ram + (CM_LFS_STUB_BASE - 0x20000000u)) == CM_LFS_STUB_MAGIC,
           "target LFS stub binary uploaded at 0x20002000");
    g_mcu.stub_lfs_calls++;
    if (mb->op == CM_LFS_OP_MOUNT || mb->op == CM_LFS_OP_FORMAT) {
        if (g_sim_lfs.wf_open) { lfs_file_close(&g_sim_lfs.lfs, &g_sim_lfs.wf); }
        if (g_sim_lfs.mounted) { lfs_unmount(&g_sim_lfs.lfs); }
        memset(&g_sim_lfs, 0, sizeof g_sim_lfs);
        g_sim_lfs.fs_off = mb->fs_offset;
        g_sim_lfs.cfg.read = sim_lfs_read; g_sim_lfs.cfg.prog = sim_lfs_prog;
        g_sim_lfs.cfg.erase = sim_lfs_erase; g_sim_lfs.cfg.sync = sim_lfs_sync;
        g_sim_lfs.cfg.read_size = 256; g_sim_lfs.cfg.prog_size = 256;
        g_sim_lfs.cfg.block_size = mb->block_size ? mb->block_size : 4096u;
        g_sim_lfs.cfg.block_count = mb->block_count;
        g_sim_lfs.cfg.block_cycles = 500; g_sim_lfs.cfg.cache_size = 256;
        g_sim_lfs.cfg.lookahead_size = 32; g_sim_lfs.cfg.name_max = 64;
        g_sim_lfs.cfg.read_buffer = g_sim_lfs.rbuf;
        g_sim_lfs.cfg.prog_buffer = g_sim_lfs.pbuf;
        g_sim_lfs.cfg.lookahead_buffer = g_sim_lfs.lbuf;
        int rc = (mb->op == CM_LFS_OP_FORMAT) ? lfs_format(&g_sim_lfs.lfs, &g_sim_lfs.cfg) : 0;
        if (rc == 0) { rc = lfs_mount(&g_sim_lfs.lfs, &g_sim_lfs.cfg); }
        if (rc == 0) {
            g_sim_lfs.mounted = 1;
            struct lfs_fsinfo fi;
            memset(&fi, 0, sizeof fi);
            if (lfs_fs_stat(&g_sim_lfs.lfs, &fi) >= 0) {
                mb->out_len = fi.block_count;
                mb->out_type = fi.block_size;
                mb->out_total = fi.name_max;
            } else {
                mb->out_len = mb->block_count;
                mb->out_type = g_sim_lfs.cfg.block_size;
                mb->out_total = g_sim_lfs.cfg.name_max;
            }
        }
        mb->rc = rc;
        g_mcu.regs[0] = (uint32_t)rc;
        return;
    }
    if (!g_sim_lfs.mounted) { mb->rc = LFS_ERR_INVAL; g_mcu.regs[0] = (uint32_t)mb->rc; return; }
    int rc = 0;
    if (mb->op == CM_LFS_OP_UNMOUNT) {
        if (g_sim_lfs.wf_open) { lfs_file_close(&g_sim_lfs.lfs, &g_sim_lfs.wf); g_sim_lfs.wf_open = 0; }
        rc = lfs_unmount(&g_sim_lfs.lfs);
        g_sim_lfs.mounted = 0;
    } else if (mb->op == CM_LFS_OP_MKDIR) {
        char tmp[CM_LFS_PATH_MAX]; snprintf(tmp, sizeof tmp, "%s", mb->path);
        for (char *p = tmp + 1; *p; p++) {
            if (*p == '/') { *p = 0; lfs_mkdir(&g_sim_lfs.lfs, tmp); *p = '/'; }
        }
        rc = lfs_mkdir(&g_sim_lfs.lfs, mb->path);
        if (rc == LFS_ERR_EXIST) { rc = 0; }
    } else if (mb->op == CM_LFS_OP_RM) {
        rc = lfs_remove(&g_sim_lfs.lfs, mb->path);
    } else if (mb->op == CM_LFS_OP_STAT) {
        struct lfs_info info;
        rc = lfs_stat(&g_sim_lfs.lfs, mb->path, &info);
        if (rc == 0) { mb->out_len = info.size; mb->out_type = info.type; }
    } else if (mb->op == CM_LFS_OP_READ) {
        lfs_file_t rf; struct lfs_file_config rcfg = {0}; rcfg.buffer = g_sim_lfs.fbuf;
        rc = lfs_file_opencfg(&g_sim_lfs.lfs, &rf, mb->path, LFS_O_RDONLY, &rcfg);
        if (rc == 0) {
            if (mb->arg_off) { lfs_file_seek(&g_sim_lfs.lfs, &rf, (lfs_soff_t)mb->arg_off, LFS_SEEK_SET); }
            lfs_ssize_t g = lfs_file_read(&g_sim_lfs.lfs, &rf, mb->buf, mb->arg_len);
            if (g < 0) { rc = (int)g; } else { mb->out_len = (uint32_t)g; rc = 0; }
            lfs_file_close(&g_sim_lfs.lfs, &rf);
        }
    } else if (mb->op == CM_LFS_OP_WRITE) {
        if (mb->arg_flags & 1u) {
            if (g_sim_lfs.wf_open) { lfs_file_close(&g_sim_lfs.lfs, &g_sim_lfs.wf); g_sim_lfs.wf_open = 0; }
            char tmp[CM_LFS_PATH_MAX]; snprintf(tmp, sizeof tmp, "%s", mb->path);
            for (char *p = tmp + 1; *p; p++) {
                if (*p == '/') { *p = 0; lfs_mkdir(&g_sim_lfs.lfs, tmp); *p = '/'; }
            }
            memset(&g_sim_lfs.wf_cfg, 0, sizeof g_sim_lfs.wf_cfg);
            g_sim_lfs.wf_cfg.buffer = g_sim_lfs.fbuf;
            rc = lfs_file_opencfg(&g_sim_lfs.lfs, &g_sim_lfs.wf, mb->path,
                                  LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &g_sim_lfs.wf_cfg);
            if (rc == 0) { g_sim_lfs.wf_open = 1; }
        }
        if (rc == 0 && mb->arg_len > 0) {
            lfs_ssize_t w = lfs_file_write(&g_sim_lfs.lfs, &g_sim_lfs.wf, mb->buf, mb->arg_len);
            if (w < 0) { rc = (int)w; }
        }
        if ((mb->arg_flags & 2u) || rc < 0) {
            if (g_sim_lfs.wf_open) {
                int crc = lfs_file_close(&g_sim_lfs.lfs, &g_sim_lfs.wf);
                g_sim_lfs.wf_open = 0;
                if (rc == 0) { rc = crc; }
            }
        }
    } else if (mb->op == CM_LFS_OP_FINISH_WR) {
        if (g_sim_lfs.wf_open) { rc = lfs_file_close(&g_sim_lfs.lfs, &g_sim_lfs.wf); g_sim_lfs.wf_open = 0; }
    } else if (mb->op == CM_LFS_OP_LS) {
        lfs_dir_t d;
        rc = lfs_dir_open(&g_sim_lfs.lfs, &d, mb->path[0] ? mb->path : "/");
        if (rc == 0) {
            struct lfs_info info; uint32_t pos = 0, idx = 0; mb->out_total = 0;
            while (lfs_dir_read(&g_sim_lfs.lfs, &d, &info) > 0) {
                if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) { continue; }
                mb->out_total++;
                if (idx >= mb->arg_off) {
                    uint8_t nl = (uint8_t)strlen(info.name);
                    if (pos + 6u + nl <= CM_LFS_BUF_SIZE) {
                        mb->buf[pos++] = info.type; mb->buf[pos++] = nl;
                        wr32_le(mb->buf + pos, info.size); pos += 4u;
                        memcpy(mb->buf + pos, info.name, nl); pos += nl;
                    }
                }
                idx++;
            }
            mb->out_len = pos;
            lfs_dir_close(&g_sim_lfs.lfs, &d);
        }
    }
    mb->rc = rc;
    g_mcu.regs[0] = (uint32_t)rc;
}

static void exec_rom_trampoline(void) {
    /* Verify rp2_flash wrote { 0xBE0047A0, 0xBF00E7FE } at 0x20000000 */
    expect(rd32_le(g_mcu.ram + 0) == 0xBE0047A0u && rd32_le(g_mcu.ram + 4) == 0xBF00E7FEu,
           "BootROM trampoline matches blx r4; bkpt #0; b .");
    uint32_t fn = g_mcu.regs[4] & ~1u;
    if (fn == 0x0200u && !SIM_IS_RP2350) {
        expect(g_mcu.regs[0] == 0x0100u, "RP2040 lookup uses ROM func_table");
        g_mcu.regs[0] = ROM_FN_BASE + (g_mcu.regs[1] << 2);
    } else if (fn == 0x0202u && SIM_IS_RP2350) {
        expect(g_mcu.regs[1] == 0x0004u, "RP2350 lookup passes RT_FLAG_FUNC_ARM_SEC");
        g_mcu.regs[0] = ROM_FN_BASE + (g_mcu.regs[0] << 2);
    } else if (fn == ROM_FN('S', 'R')) {
        g_mcu.state_reset_calls++;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('I', 'F')) {
        g_mcu.flash_connected = 1;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('E', 'X')) {
        g_mcu.xip_enabled = 0;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('R', 'E')) {
        uint32_t off = g_mcu.regs[0];
        uint32_t cnt = g_mcu.regs[1];
        expect(g_mcu.flash_connected && !g_mcu.xip_enabled, "erase called with flash connected & XIP exited");
        if (off + cnt <= sizeof g_mcu.flash) {
            memset(g_mcu.flash + off, 0xFF, cnt);
        }
        g_mcu.erase_calls++;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('R', 'P')) {
        uint32_t off = g_mcu.regs[0];
        uint32_t buf = g_mcu.regs[1];
        uint32_t cnt = g_mcu.regs[2];
        expect(g_mcu.flash_connected && !g_mcu.xip_enabled, "program called with flash connected & XIP exited");
        if (buf >= 0x20000000u && buf - 0x20000000u + cnt <= sizeof g_mcu.ram &&
            off + cnt <= sizeof g_mcu.flash) {
            for (uint32_t i = 0; i < cnt; i++) {
                g_mcu.flash[off + i] &= g_mcu.ram[(buf - 0x20000000u) + i];
            }
        }
        g_mcu.prog_calls++;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('F', 'C')) {
        g_mcu.flush_calls++;
        g_mcu.regs[0] = 0;
    } else if (fn == ROM_FN('C', 'X')) {
        g_mcu.xip_enabled = 1;
        g_mcu.regs[0] = 0;
    } else if (fn == 0x20000020u) {
        expect(g_mcu.xip_enabled == 1, "CRC32 SRAM stub called with XIP enabled");
        uint32_t addr = g_mcu.regs[0], len = g_mcu.regs[1], seed = g_mcu.regs[3];
        if (addr >= 0x10000000u && addr - 0x10000000u + len <= sizeof g_mcu.flash) {
            g_mcu.regs[0] = sim_ieee_crc32(seed, g_mcu.flash + (addr - 0x10000000u), len);
        }
        g_mcu.stub_crc_calls++;
    } else if (rd32_le(g_mcu.ram + (CM_LFS_STUB_BASE - 0x20000000u)) == CM_LFS_STUB_MAGIC &&
               fn >= CM_LFS_STUB_BASE && fn < CM_LFS_STUB_BASE + 0x8000u) {
        exec_sim_lfs_mbox();
    }
    /* Halt after bkpt #0 */
    g_mcu.dhcsr |= (1u << 17) | (1u << 1);
}

static uint32_t mcu_mem_read32(uint32_t addr) {
    if (addr == 0x40000000u) {
        return (SIM_CHIP_PART << 12) | 0x927u;
    }
    if (addr == 0x00000014u) {
        return SIM_IS_RP2350 ? (0x0202u << 16) : 0x0100u;
    }
    if (addr == 0x00000018u && !SIM_IS_RP2350) {
        return 0x0200u;
    }
    if (addr >= 0x10000000u && addr + 4u <= 0x10000000u + sizeof g_mcu.flash) {
        if (!g_mcu.xip_enabled) { return 0xDEADBEEFu; }
        return rd32_le(g_mcu.flash + (addr - 0x10000000u));
    }
    if (addr >= 0x20000000u && addr + 4u <= 0x20000000u + sizeof g_mcu.ram) {
        return rd32_le(g_mcu.ram + (addr - 0x20000000u));
    }
    if (addr == 0xE000EDF0u) { return g_mcu.dhcsr; }
    if (addr == 0xE000EDF8u) { return g_mcu.dcrdr; }
    if (addr == 0xE000ED00u) { return SIM_IS_RP2350 ? 0x411FD210u : 0x410CC601u; }
#if SIM_IS_RP2350
    if (addr == 0x40120158u) { return g_mcu.otp_archsel; }
    if (addr == 0x4012015Cu) { return g_mcu.otp_archsel_status; }
#endif
    return 0u;
}

static void mcu_mem_write32_masked(uint32_t addr, uint32_t val, uint32_t mask) {
    uint32_t a4 = addr & ~3u;
    uint32_t cur = mcu_mem_read32(a4);
    val = (cur & ~mask) | (val & mask);

    if (a4 >= 0x20000000u && a4 + 4u <= 0x20000000u + sizeof g_mcu.ram) {
        wr32_le(g_mcu.ram + (a4 - 0x20000000u), val);
        return;
    }
    if (addr == 0xE000E180u) { g_mcu.nvic_icer0 |= val; return; }
    if (addr == 0xE000E184u) { g_mcu.nvic_icer1 |= val; return; }
    if (addr == SIM_PSM_WDSEL_ADDR) { g_mcu.psm_wdsel = val; return; }
    if (addr == SIM_WD_SCR4_ADDR) { g_mcu.wd_scr4 = val; return; }
    if (addr == SIM_WD_CTRL_ADDR) {
        if (val & ((1u << 31) | (1u << 30))) {
            expect(g_mcu.psm_wdsel == SIM_PSM_WDSEL_VAL, "Watchdog reset armed PSM_WDSEL");
            expect(g_mcu.wd_scr4 == 0u, "Watchdog cleared SCRATCH4 for clean flash boot");
            g_mcu.reset_count++;
            g_mcu.xip_enabled = 1;
            g_mcu.dhcsr &= ~(1u << 17);
        }
        return;
    }
    if (addr == 0xE000EDF0u && ((val >> 16) == 0xA05Fu)) {
        uint32_t low = val & 0xFFFFu;
        g_mcu.dhcsr = low | ((low & (1u << 1)) ? (1u << 17) : 0u);
        if (!(low & (1u << 1)) && (low & (1u << 0)) && g_mcu.regs[15] == 0x20000000u) {
            exec_rom_trampoline();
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
#if SIM_IS_RP2350
    if (addr == 0x40120158u) { g_mcu.otp_archsel = val & 3u; return; }
    if (addr == 0x40018004u + 0x3000u && (val & (1u << 23))) {
        g_mcu.otp_archsel_status = g_mcu.otp_archsel;
        return;
    }
#endif
}

#if SIM_IS_RP2350
static uint32_t rv_dm_sim_read(uint32_t byte_addr) {
    uint32_t reg = byte_addr >> 2;
    if (reg == 0x04u) { return g_mcu.rv_data0; }
    if (reg == 0x10u) { return g_mcu.rv_dmcontrol; }
    if (reg == 0x11u) {
        uint32_t st = 2u; /* DM v0.13 */
        if (g_mcu.rv_halted) { st |= (1u << 8) | (1u << 9); }
        else                 { st |= (1u << 10) | (1u << 11) | (1u << 16) | (1u << 17); }
        return st;
    }
    if (reg == 0x16u) { return 0u; } /* ABSTRACTCS: not busy, cmderr=0 */
    if (reg == 0x38u) { return g_mcu.rv_sbcs & ~(7u << 12); }
    if (reg == 0x39u) { return g_mcu.rv_sbaddr; }
    if (reg == 0x3Cu) {
        uint32_t v = g_mcu.rv_sbdata;
        if (g_mcu.rv_sbcs & (1u << 16)) { g_mcu.rv_sbaddr += 4u; }
        if (g_mcu.rv_sbcs & (1u << 15)) {
            g_mcu.rv_sbdata = mcu_mem_read32(g_mcu.rv_sbaddr & ~3u);
            g_mcu.rv_sba_ops++;
        }
        return v;
    }
    return 0u;
}

static void rv_dm_sim_write(uint32_t byte_addr, uint32_t val) {
    uint32_t reg = byte_addr >> 2;
    if (reg == 0x04u) { g_mcu.rv_data0 = val; return; }
    if (reg == 0x10u) {
        g_mcu.rv_dmcontrol = val & 0x03FF000Fu;
        if (val & (1u << 31)) { g_mcu.rv_halted = 1; }
        if (val & (1u << 30)) {
            if (g_mcu.rv_dcsr & (1u << 2)) {
                g_mcu.rv_dpc += 4u;
                g_mcu.rv_halted = 1;
            } else {
                g_mcu.rv_halted = 0;
            }
        }
        if ((val & (1u << 1)) && (val & (1u << 3))) {
            g_mcu.rv_halted = 1;
            g_mcu.reset_count++;
        }
        return;
    }
    if (reg == 0x17u) {
        uint16_t regno = (uint16_t)(val & 0xFFFFu);
        int wr = (val & (1u << 16)) != 0u;
        uint32_t *slot = NULL;
        if (regno >= 0x1000u && regno < 0x1020u) { slot = &g_mcu.rv_regs[regno - 0x1000u]; }
        else if (regno == 0x07B1u) { slot = &g_mcu.rv_dpc; }
        else if (regno == 0x07B0u) { slot = &g_mcu.rv_dcsr; }
        else if (regno == 0x0301u) { slot = &g_mcu.rv_misa; }
        if (slot) {
            if (wr) { if (regno != 0x1000u) { *slot = g_mcu.rv_data0; } }
            else    { g_mcu.rv_data0 = *slot; }
        }
        return;
    }
    if (reg == 0x38u) { g_mcu.rv_sbcs = val; return; }
    if (reg == 0x39u) {
        g_mcu.rv_sbaddr = val;
        if (g_mcu.rv_sbcs & (1u << 20)) {
            uint32_t acc = (g_mcu.rv_sbcs >> 17) & 7u;
            uint32_t w = mcu_mem_read32(val & ~3u);
            if (acc == 0u)      { g_mcu.rv_sbdata = (w >> ((val & 3u) * 8u)) & 0xFFu; }
            else if (acc == 1u) { g_mcu.rv_sbdata = (w >> ((val & 2u) * 8u)) & 0xFFFFu; }
            else                { g_mcu.rv_sbdata = w; }
            g_mcu.rv_sba_ops++;
        }
        return;
    }
    if (reg == 0x3Cu) {
        uint32_t acc = (g_mcu.rv_sbcs >> 17) & 7u;
        uint32_t mask = 0xFFFFFFFFu, shifted = val;
        if (acc == 0u)      { mask = 0xFFu << ((g_mcu.rv_sbaddr & 3u) * 8u); shifted = (val & 0xFFu) << ((g_mcu.rv_sbaddr & 3u) * 8u); }
        else if (acc == 1u) { mask = 0xFFFFu << ((g_mcu.rv_sbaddr & 2u) * 8u); shifted = (val & 0xFFFFu) << ((g_mcu.rv_sbaddr & 2u) * 8u); }
        mcu_mem_write32_masked(g_mcu.rv_sbaddr, shifted, mask);
        g_mcu.rv_sba_ops++;
        if (g_mcu.rv_sbcs & (1u << 16)) { g_mcu.rv_sbaddr += 4u; }
        return;
    }
}
#endif

static int ap_bank_ok(uint8_t reg, uint8_t *full_out) {
#if SIM_IS_RP2350
    uint32_t hi = g_mcu.dp_select & 0xFFFFFF00u;
    if (hi == (SIM_AP_BASE + 0xD00u)) {
        *full_out = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
        return 1;
    }
    if (hi == (0x0000A000u + 0xD00u)) {
        *full_out = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
        return 2; /* RISC-V Debug Module APB-AP */
    }
    return 0;
#else
    if ((g_mcu.dp_select & 0xFF000000u) != 0u) { return 0; }
    *full_out = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
    return 1;
#endif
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
    int which = ap_bank_ok(reg, &full);
    if (!which) { return 0u; }
#if SIM_IS_RP2350
    if (which == 2) {
        if (full == 0x00u) { return g_mcu.rv_ap_csw; }
        if (full == 0x04u) { return g_mcu.rv_ap_tar; }
        if (full == 0x0Cu) { return rv_dm_sim_read(g_mcu.rv_ap_tar); }
        if (full == 0xFCu) { return 0x04770002u; } /* APB-AP IDR */
        return 0u;
    }
#endif
    if (full == 0x00u) { return g_mcu.ap_csw; }
    if (full == 0x04u) { return g_mcu.ap_tar; }
    if (full == 0x0Cu) {
        uint32_t v = mcu_mem_read32(g_mcu.ap_tar & ~3u);
        mcu_tar_inc();
        return v;
    }
    if (full == 0xFCu) { return SIM_AP_IDR; }
    return 0u;
}

static void mcu_ap_write(uint8_t reg, uint32_t val) {
    uint8_t full = 0;
    int which = ap_bank_ok(reg, &full);
    if (!which) { return; }
#if SIM_IS_RP2350
    if (which == 2) {
        if (full == 0x00u) { g_mcu.rv_ap_csw = val; return; }
        if (full == 0x04u) { g_mcu.rv_ap_tar = val; return; }
        if (full == 0x0Cu) { rv_dm_sim_write(g_mcu.rv_ap_tar, val); return; }
        return;
    }
#endif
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
        else if (a == 0x0Cu) {
            g_mcu.target_sel_val = val;
            if (val == 0x01002927u) { g_mcu.selected = 1; }
        }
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
int pex_bus_stream_reg(const char *name, const pex_stream_ops_t *ops, void *arg) {
    (void)name; (void)ops; (void)arg;
    return PEX_OK;
}
int pex_bus_stream_unreg(const char *name) {
    (void)name;
    return PEX_OK;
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
    static const uint32_t k_alert[4] = { 0x6209F392u, 0x86852D95u, 0xE3DDAFE9u, 0x19BC0EA2u };
    if (drive_io) {
        if (g_mcu.phase == 0) {
            if (g_mcu.alert_stage == 0 && nbits == 8 && (tx & 0xFFu) == 0xFFu) {
                g_mcu.alert_stage = 1;
                return PEX_OK;
            }
            if (g_mcu.alert_stage >= 1 && g_mcu.alert_stage <= 4 &&
                nbits == 32 && tx == k_alert[g_mcu.alert_stage - 1]) {
                g_mcu.alert_stage++;
                return PEX_OK;
            }
            if (g_mcu.alert_stage == 5 && nbits == 4 && tx == 0u) {
                g_mcu.alert_stage = 6;
                return PEX_OK;
            }
            if (g_mcu.alert_stage == 6 && nbits == 8 && tx == 0x1Au) {
                g_mcu.dormant_woken = 1;
                g_mcu.alert_stage = 7;
                g_mcu.reset_ones = 0;
                return PEX_OK;
            }
            if (nbits >= 24 && tx == 0xFFFFFFFFu) {
                g_mcu.reset_ones += nbits;
                return PEX_OK;
            }
            if (nbits == 8 && tx == 0u) {
                if (g_mcu.dormant_woken && g_mcu.reset_ones >= 50) {
                    g_mcu.swd_active = 1;
                    g_mcu.selected = SIM_IS_RP2350 ? 1 : 0; /* RP2040 awaits TARGETSEL */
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
            int ap = (g_mcu.cur_req >> 1) & 1;
            int rnw = (g_mcu.cur_req >> 2) & 1;
            uint8_t a = (uint8_t)(((g_mcu.cur_req >> 3) & 3u) << 2);
            int is_targetsel = (!ap && !rnw && a == 0x0Cu);
            if (is_targetsel) {
                /* ADIv5.2 multi-drop TARGETSEL yields no ACK on wire (7) */
                if (rx) { *rx = 7u; }
                g_mcu.phase = 5;
                return PEX_OK;
            }
            if (!g_mcu.selected) {
                if (rx) { *rx = 7u; }
                g_mcu.phase = 8;
                return PEX_OK;
            }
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

int main(void) {
    char reply[1024];
    pex_host_t host = { sizeof host, 1, 0, PEX_TARGET_ARMV8M_MAIN, 1, "test", NULL };

    mcu_init();
    expect(pex_main(&host, PEX_INIT, NULL) == PEX_OK, "PEX_INIT");
    expect(pex_main(&host, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN");

    /* 1. Capabilities check */
    expect(call_op("swd.ctl", "{\"action\":\"caps\"}", reply, sizeof reply) > 0, "caps");
    expect(strstr(reply, SIM_FAMILY_STR) != NULL, "caps reports target family");
    expect(strstr(reply, "\"lfs\":true") != NULL, "caps advertises swd.lfs support");

    /* 2. Connect via Dormant-to-SWD (+ TARGETSEL on RP2040, + ADIv6 DP_SELECT on RP2350) */
    expect(call_op("swd.ctl", "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000}",
                   reply, sizeof reply) > 0, "connect ok");
    expect(strstr(reply, "\"connected\":true") != NULL, "connect reports connected:true");
    expect(strstr(reply, SIM_FAMILY_STR) != NULL, "connect identifies chip family");
    expect(g_mcu.dormant_woken == 1, "Dormant-to-SWD sequence sent");
    expect(g_mcu.selected == 1, "Target DP selected");
    if (!SIM_IS_RP2350) {
        expect(g_mcu.target_sel_val == 0x01002927u, "RP2040 TARGETSEL = 0x01002927 sent");
    }

    /* 3. Direct register / memory access */
    expect(call_op("swd.mem", "{\"action\":\"read\",\"addr\":\"0x40000000\",\"len\":4}", reply, sizeof reply) > 0,
           "read32 SYSINFO.CHIP_ID");
    expect(call_op("swd.mem", "{\"action\":\"write\",\"addr\":\"0x20000400\",\"val\":\"0x12345678\"}", reply, sizeof reply) > 0,
           "write32 SRAM");
    expect(rd32_le(g_mcu.ram + 0x400u) == 0x12345678u, "SRAM write reached target RAM");

    /* 4. Flash raw .bin job defaulting to tinfo->flash_base (0x10000000) via BootROM */
    uint8_t fw[512];
    for (uint32_t i = 0; i < sizeof fw; i++) { fw[i] = (uint8_t)(i ^ 0xA5u); }
    reg_mem_file("lfs:/app.bin", fw, sizeof fw);
    expect(call_op("swd.job", "{\"ref\":1,\"path\":\"lfs:/app.bin\"}", reply, sizeof reply) > 0,
           "queue .bin flash job");
    sim_pump(100, 10);
    expect(memcmp(g_mcu.flash, fw, sizeof fw) == 0, "BootROM erased and flashed 512B to 0x10000000");
    expect(g_mcu.erase_calls >= 1 && g_mcu.prog_calls >= 1 && g_mcu.flush_calls >= 1,
           "BootROM erase, program, and flush called");
    expect(g_mcu.xip_enabled == 1, "BootROM restored XIP after flash job");
    if (SIM_IS_RP2350) {
        expect(g_mcu.state_reset_calls >= 1, "RP2350 called bootrom_state_reset('S','R')");
    }

    /* 5. Target LittleFS v2 live provisioning (swd.lfs) at offset 0x20000 (128 KB) */
    expect(call_op("swd.lfs", "{\"action\":\"status\"}", reply, sizeof reply) > 0, "lfs status");
    expect(strstr(reply, "\"mounted\":false") != NULL, "lfs initially unmounted");

    expect(call_op("swd.lfs",
                   "{\"action\":\"format\",\"offset\":\"0x20000\",\"blocks\":32}",
                   reply, sizeof reply) > 0, "lfs format");
    expect(strstr(reply, "\"block_count\":32") != NULL, "lfs format block_count=32");
    expect(strstr(reply, "\"mounted\":true") != NULL, "lfs mounted after format");
    expect(g_mcu.xip_enabled == 1, "XIP restored immediately after lfs format/mount");

    expect(call_op("swd.lfs", "{\"action\":\"mkdir\",\"path\":\"/cfg/net\"}", reply, sizeof reply) > 0,
           "lfs mkdir recursive");
    expect(strstr(reply, "\"ok\":true") != NULL, "lfs mkdir ok");

    expect(call_op("swd.lfs",
                   "{\"action\":\"write\",\"path\":\"/cfg/net/ssid.txt\",\"data\":\"TestNet\"}",
                   reply, sizeof reply) > 0, "lfs write text");
    expect(strstr(reply, "\"written\":7") != NULL, "lfs write wrote 7 bytes");

    expect(call_op("swd.lfs",
                   "{\"action\":\"write\",\"path\":\"/cfg/bin.dat\",\"hex\":\"DEADBEEF\"}",
                   reply, sizeof reply) > 0, "lfs write hex");
    expect(strstr(reply, "\"written\":4") != NULL, "lfs write hex wrote 4 bytes");

    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"/cfg/net/ssid.txt\"}", reply, sizeof reply) > 0,
           "lfs read text");
    expect(strstr(reply, "\"text\":\"TestNet\"") != NULL, "lfs read text content matches");

    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"/cfg/bin.dat\"}", reply, sizeof reply) > 0,
           "lfs read hex");
    expect(strstr(reply, "\"hex\":\"deadbeef\"") != NULL, "lfs read hex content matches");

    expect(call_op("swd.lfs", "{\"action\":\"ls\",\"path\":\"/cfg\"}", reply, sizeof reply) > 0,
           "lfs ls /cfg");
    expect(strstr(reply, "\"name\":\"net\"") != NULL && strstr(reply, "\"name\":\"bin.dat\"") != NULL,
           "lfs ls lists directory and file");

    expect(call_op("swd.lfs", "{\"action\":\"stat\",\"path\":\"/cfg/bin.dat\"}", reply, sizeof reply) > 0,
           "lfs stat");
    expect(strstr(reply, "\"size\":4") != NULL, "lfs stat reports size 4");

    /* Push from BTGW lfs:/ -> target LittleFS, then pull back to lfs:/out.bin */
    const char *blob = "PROVISION_PAYLOAD_123456";
    reg_mem_file("lfs:/payload.txt", blob, (uint32_t)strlen(blob));
    expect(call_op("swd.lfs",
                   "{\"action\":\"push\",\"src\":\"lfs:/payload.txt\",\"dst\":\"/prov/payload.txt\"}",
                   reply, sizeof reply) > 0, "lfs push");
    expect(strstr(reply, "\"bytes\":24") != NULL, "lfs push wrote 24 bytes");

    expect(call_op("swd.lfs",
                   "{\"action\":\"pull\",\"src\":\"/prov/payload.txt\",\"dst\":\"lfs:/pulled.txt\"}",
                   reply, sizeof reply) > 0, "lfs pull");
    expect(strstr(reply, "\"bytes\":24") != NULL, "lfs pull read 24 bytes");

    int pfd = find_mem_file("lfs:/pulled.txt", 0);
    expect(pfd >= 0 && g_mem_files[pfd].size == 24 &&
           memcmp(g_mem_files[pfd].data, blob, 24) == 0, "pulled host file matches pushed payload");

    /* Re-mount cleanly (without format) to prove flash persistence across unmount/mount */
    expect(call_op("swd.lfs", "{\"action\":\"unmount\"}", reply, sizeof reply) > 0, "lfs unmount");
    expect(call_op("swd.lfs", "{\"action\":\"mount\",\"offset\":\"0x20000\"}", reply, sizeof reply) > 0,
           "lfs remount with auto block_count from superblock");
    expect(strstr(reply, "\"block_count\":32") != NULL, "remount auto-detected block_count=32");
    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"/prov/payload.txt\"}", reply, sizeof reply) > 0,
           "lfs read after remount");
    expect(strstr(reply, "PROVISION_PAYLOAD_123456") != NULL, "data survived unmount + remount in target flash");

    /* Async cooperative mount over simulated SWD timers */
    expect(call_op("swd.lfs", "{\"action\":\"unmount\"}", reply, sizeof reply) > 0, "lfs unmount before async mount");
    expect(call_op("swd.lfs", "{\"action\":\"mount\",\"offset\":\"0x20000\",\"async\":true}", reply, sizeof reply) > 0,
           "lfs async mount started");
    expect(strstr(reply, "\"mounting\":true") != NULL, "async mount reports mounting=true");
    expect(call_op("swd.lfs", "{\"action\":\"ls\",\"path\":\"/\"}", reply, sizeof reply) < 0,
           "ls rejected while mount in progress");
    for (int i = 0; i < 64; i++) {
        sim_pump(2, 1);
        expect(call_op("swd.lfs", "{\"action\":\"status\"}", reply, sizeof reply) > 0, "lfs status poll");
        if (strstr(reply, "\"mounted\":true") != NULL) { break; }
    }
    expect(strstr(reply, "\"mounted\":true") != NULL && strstr(reply, "\"mounting\":false") != NULL,
           "async cooperative mount completed");
    expect(strstr(reply, "\"block_count\":32") != NULL, "async mount detected block_count=32");
    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"/prov/payload.txt\"}", reply, sizeof reply) > 0,
           "lfs read after async mount");
    expect(strstr(reply, "PROVISION_PAYLOAD_123456") != NULL, "data readable after async cooperative mount");

    /* Remove & verify */
    expect(call_op("swd.lfs", "{\"action\":\"rm\",\"path\":\"/cfg/bin.dat\"}", reply, sizeof reply) > 0, "lfs rm");
    expect(call_op("swd.lfs", "{\"action\":\"stat\",\"path\":\"/cfg/bin.dat\"}", reply, sizeof reply) < 0,
           "stat after rm fails");
    expect(call_op("swd.lfs", "{\"action\":\"unmount\"}", reply, sizeof reply) > 0, "lfs unmount before job tests");

    /* 5b. 64KB block erase + pipelined Base64 write_data + flash_finish + verify_crc32 */
    int erase_before = g_mcu.erase_calls;
    expect(call_op("swd.job",
                   "{\"action\":\"run\",\"ref\":10,\"steps\":[{\"op\":\"erase_sectors\",\"addr\":\"0x10010000\",\"size\":65536,\"finish\":false}]}",
                   reply, sizeof reply) > 0,
           "queue 64KB block erase");
    /* Base64 for "HELLO_SWD_STREAM" (16 bytes) = "SEVMTE9fU1dEX1NUUkVBTQ==" */
    expect(call_op("swd.job",
                   "{\"action\":\"run\",\"ref\":11,\"steps\":[{\"op\":\"write_data\",\"addr\":\"0x10010000\",\"finish\":false,\"b64\":\"SEVMTE9fU1dEX1NUUkVBTQ==\"}]}",
                   reply, sizeof reply) > 0,
           "pipeline write_data while erase queued");
    /* CRC32 of "HELLO_SWD_STREAM" = 0x521e9f0c? Compute dynamically! */
    static const uint8_t stream_pat[16] = "HELLO_SWD_STREAM";
    uint32_t scrc = 0xFFFFFFFFu;
    for (int i = 0; i < 16; i++) {
        scrc ^= stream_pat[i];
        for (int b = 0; b < 8; b++) { scrc = (scrc & 1u) ? ((scrc >> 1) ^ 0xEDB88320u) : (scrc >> 1); }
    }
    scrc = ~scrc;
    char crc_job[192];
    snprintf(crc_job, sizeof crc_job,
             "{\"action\":\"run\",\"ref\":12,\"steps\":[{\"op\":\"flash_finish\"},{\"op\":\"verify_crc32\",\"addr\":\"0x10010000\",\"size\":16,\"crc32\":\"0x%08x\"}]}",
             (unsigned)scrc);
    expect(call_op("swd.job", crc_job, reply, sizeof reply) > 0, "queue flash_finish + verify_crc32");
    sim_pump(200, 5);
    expect(g_mcu.erase_calls == erase_before + 1, "64KB block erase used single BootROM call");
    expect(memcmp(g_mcu.flash + 0x10000u, stream_pat, 16) == 0, "streamed b64 write_data flashed cleanly");
    expect(g_mcu.xip_enabled == 1, "flash_finish restored XIP");

    /* 5c. Autonomous device-specific .tar applying LittleFS cfg files */
    static uint8_t dev_tar[4096];
    memset(dev_tar, 0, sizeof dev_tar);
    const char *dev_mf = "{\"steps\":[{\"op\":\"lfs_mount\",\"offset\":\"0x20000\",\"blocks\":32},"
                         "{\"op\":\"lfs_write\",\"file\":\"cfg/device.json\",\"dst\":\"cfg/device.json\"},"
                         "{\"op\":\"lfs_unmount\"}]}";
    const char *dev_cfg = "{\"hostname\":\"unit-rp2\"}";
    struct { const char *name; const void *data; uint32_t sz; } items[2] = {
        {"manifest.json", dev_mf, (uint32_t)strlen(dev_mf)},
        {"cfg/device.json", dev_cfg, (uint32_t)strlen(dev_cfg)},
    };
    uint32_t toff = 0;
    for (int k = 0; k < 2; k++) {
        uint8_t *h = dev_tar + toff;
        snprintf((char *)h, 100, "%s", items[k].name);
        memcpy(h + 100, "0000644\0" "0000000\0" "0000000\0", 24);
        snprintf((char *)h + 124, 12, "%011o", (unsigned)items[k].sz);
        memcpy(h + 136, "00000000000\0" "        ", 20);
        h[156] = '0';
        memcpy(h + 257, "ustar\0" "00", 8);
        uint32_t sum = 0;
        for (int i = 0; i < 512; i++) { sum += h[i]; }
        snprintf((char *)h + 148, 7, "%06o", (unsigned)sum);
        h[155] = ' ';
        toff += 512;
        memcpy(dev_tar + toff, items[k].data, items[k].sz);
        toff += ((items[k].sz + 511u) & ~511u);
    }
    toff += 1024;
    reg_mem_file("lfs:/dev.tar", dev_tar, toff);
    g_nevts = 0;
    expect(call_op("swd.job", "{\"action\":\"run\",\"ref\":13,\"path\":\"lfs:/dev.tar\"}", reply, sizeof reply) > 0,
           "queue autonomous device .tar job");
    sim_pump(300, 5);
    int dev_ok = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "swd.job.done") == 0 && strstr(g_evts[i].json, "\"ref\":13") != NULL) {
            dev_ok = strstr(g_evts[i].json, "\"rc\":0") != NULL;
        }
    }
    expect(dev_ok == 1, "autonomous device .tar completed rc=0");
    expect(call_op("swd.lfs", "{\"action\":\"mount\",\"offset\":\"0x20000\"}", reply, sizeof reply) > 0, "remount after device.tar");
    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"cfg/device.json\"}", reply, sizeof reply) > 0, "read cfg/device.json");
    expect(strstr(reply, "unit-rp2") != NULL, "device.tar wrote cfg/device.json to target lfs");
    expect(call_op("swd.lfs", "{\"action\":\"unmount\"}", reply, sizeof reply) > 0, "unmount after device.tar");
    expect(g_mcu.stub_crc_calls >= 1, "default flasher_stub=true used target CRC32 stub");
    expect(g_mcu.stub_lfs_calls >= 1, "default flasher_stub=true used target LFS2 stub");

    /* 5d. Verify --no-flasher-stub fallback (flasher_stub=false -> DAP CRC32 + host swd_lfs) */
    int prev_crc_stubs = g_mcu.stub_crc_calls;
    int prev_lfs_stubs = g_mcu.stub_lfs_calls;
    expect(call_op("swd.ctl", "{\"action\":\"disconnect\"}", reply, sizeof reply) > 0, "disconnect for no-stub");
    expect(call_op("swd.ctl",
                   "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000,\"flasher_stub\":false}",
                   reply, sizeof reply) > 0, "connect flasher_stub=false");
    expect(strstr(reply, "\"flasher_stub\":false") != NULL, "caps reports flasher_stub=false");
    expect(strstr(reply, "\"page_size\":512") != NULL, "no-stub caps reports 512B page_size");
    g_nevts = 0;
    uint32_t exp_crc = sim_ieee_crc32(0u, fw, sizeof fw);
    char vjob[128];
    snprintf(vjob, sizeof vjob, "{\"action\":\"run\",\"ref\":14,\"steps\":[{\"op\":\"verify_crc32\",\"addr\":\"0x10000000\",\"size\":%u,\"crc32\":%u}]}",
             (unsigned)sizeof fw, (unsigned)exp_crc);
    expect(call_op("swd.job", vjob, reply, sizeof reply) > 0, "queue verify_crc32 no-stub");
    sim_pump(200, 10);
    int v_ok = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "swd.job.done") == 0 && strstr(g_evts[i].json, "\"ref\":14") != NULL) {
            v_ok = strstr(g_evts[i].json, "\"rc\":0") != NULL;
        }
    }
    expect(v_ok == 1, "no-stub verify_crc32 passed via DAP readback");
    expect(g_mcu.stub_crc_calls == prev_crc_stubs, "no-stub did not execute CRC32 stub");
    expect(call_op("swd.lfs", "{\"action\":\"mount\",\"offset\":\"0x20000\",\"async\":true}", reply, sizeof reply) > 0,
           "no-stub async cooperative mount");
    sim_pump(500, 5);
    expect(call_op("swd.lfs", "{\"action\":\"read\",\"path\":\"cfg/device.json\"}", reply, sizeof reply) > 0,
           "no-stub read cfg/device.json");
    expect(strstr(reply, "unit-rp2") != NULL, "no-stub read back stub-written file cleanly");
    expect(g_mcu.stub_lfs_calls == prev_lfs_stubs, "no-stub did not execute target LFS stub");
    expect(call_op("swd.lfs", "{\"action\":\"unmount\"}", reply, sizeof reply) > 0, "no-stub unmount");

    /* 6. Watchdog + PSM reset without nRESET */
    int prev_rst = g_mcu.reset_count;
    expect(call_op("swd.ctl", "{\"action\":\"reset\",\"halt\":false}", reply, sizeof reply) > 0,
           "2-wire SWD watchdog reset");
    expect(g_mcu.reset_count == prev_rst + 1, "Watchdog reset incremented reset_count");

#if SIM_IS_RP2350
    /* 7. RP2350 Hazard3 RISC-V core switch, DM halt/regs/step/resume, SBA mem, and back to ARM */
    expect(call_op("swd.ctl", "{\"action\":\"set_arch\",\"arch\":\"riscv\",\"halt\":true}", reply, sizeof reply) > 0,
           "switch RP2350 to Hazard3 RISC-V");
    expect(strstr(reply, "\"core\":\"hazard3\"") != NULL, "caps reports core=hazard3");
    expect(g_mcu.otp_archsel_status == 3u && g_mcu.rv_halted == 1, "OTP_ARCHSEL_STATUS=3 and Hazard3 halted");

    int sba_before = g_mcu.rv_sba_ops;
    expect(call_op("swd.mem", "{\"action\":\"write\",\"addr\":\"0x20001000\",\"val\":\"0x48415a33\"}", reply, sizeof reply) > 0,
           "SBA write32 in Hazard3 mode");
    expect(call_op("swd.mem", "{\"action\":\"read\",\"addr\":\"0x20001000\",\"len\":4}", reply, sizeof reply) > 0,
           "SBA read32 in Hazard3 mode");
    expect(strstr(reply, "0x48415a33") != NULL && g_mcu.rv_sba_ops > sba_before, "SBA readback matched via RISC-V DM");

    expect(call_op("swd.ctl", "{\"action\":\"regs\"}", reply, sizeof reply) > 0, "Hazard3 regs read");
    expect(strstr(reply, "\"core\":\"hazard3\"") != NULL && strstr(reply, "\"dpc\":\"0x10000100\"") != NULL &&
           strstr(reply, "\"misa\":\"0x40901105\"") != NULL && strstr(reply, "0x48415a33") != NULL,
           "Hazard3 regs reported dpc, misa, and x10");

    expect(call_op("swd.ctl", "{\"action\":\"step\"}", reply, sizeof reply) > 0, "Hazard3 single-step");
    expect(g_mcu.rv_dpc == 0x10000104u && g_mcu.rv_halted == 1, "Hazard3 step advanced dpc by 4");

    expect(call_op("swd.ctl", "{\"action\":\"resume\"}", reply, sizeof reply) > 0, "Hazard3 resume");
    expect(g_mcu.rv_halted == 0, "Hazard3 resumed");
    expect(call_op("swd.ctl", "{\"action\":\"halt\"}", reply, sizeof reply) > 0, "Hazard3 halt");
    expect(g_mcu.rv_halted == 1, "Hazard3 halted");

    expect(call_op("swd.ctl", "{\"action\":\"set_arch\",\"arch\":\"arm\",\"halt\":true}", reply, sizeof reply) > 0,
           "switch RP2350 back to Cortex-M33");
    expect(strstr(reply, "\"core\":\"cortex-m33\"") != NULL && g_mcu.otp_archsel_status == 0u,
           "caps reports core=cortex-m33 after switching back");
#endif

    /* Verify app flash data remained intact after all lfs ops at 0x20000 */
    expect(memcmp(g_mcu.flash, fw, sizeof fw) == 0, "firmware at 0x000000 preserved after lfs ops at 0x20000");

    expect(pex_main(&host, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP");
    expect(g_gpio_claimed == 0, "all claimed GPIOs released on stop");

    if (g_fail) {
        fprintf(stderr, "swd_rp2_unit_test(%s): %d failures\n", SIM_FAMILY_STR, g_fail);
        return 1;
    }
    printf("swd_rp2_unit_test(%s): all checks passed\n", SIM_FAMILY_STR);
    return 0;
}
