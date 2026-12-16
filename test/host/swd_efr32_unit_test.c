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
    uint8_t data[12288];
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

    /* Simulated Series 2 HSE DCI (ADIv5 AP #1) */
    uint32_t dci_csw;
    uint32_t dci_tar;
    uint32_t dci_tx[96];
    uint32_t dci_tx_len;
    uint32_t dci_rx[32];
    uint32_t dci_rx_len;
    uint32_t dci_rx_pos;
    int      dci_wpending_polls;
    int      dci_cmd_pubkey_set;
    uint8_t  dci_cmd_pubkey[64];
    int      dci_sign_pubkey_set;
    uint8_t  dci_sign_pubkey[64];
    int      dci_aes_key_set;
    uint8_t  dci_aes_key[16];
    int      dci_otp_set;
    uint32_t dci_otp_cfg[6];
    int      dci_debug_locked;
    int      dci_secure_debug_enabled;
    int      dci_erase_disabled;
    int      dci_erase_calls;
    int      dci_open_debug_calls;
    uint32_t dci_last_unlock_bits;
    uint32_t dci_challenge_seq;
    int      dci_bad_parity_seen;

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

static uint32_t sim_xor_words(const uint32_t *w, uint32_t n) {
    uint32_t a = 0u;
    for (uint32_t i = 0; i < n; i++) { a ^= w[i]; }
    return a;
}

static void dci_set_resp(uint16_t se_st, const uint32_t *payload, uint32_t nwords) {
    g_mcu.dci_rx[0] = ((uint32_t)se_st << 16) | ((nwords + 1u) * 4u);
    for (uint32_t i = 0; i < nwords && i + 1u < 32u; i++) {
        g_mcu.dci_rx[1u + i] = payload[i];
    }
    g_mcu.dci_rx_len = 1u + nwords;
    g_mcu.dci_rx_pos = 0u;
}

static void dci_exec_cmd(void) {
    uint32_t n = g_mcu.dci_tx_len;
    uint32_t cmd = g_mcu.dci_tx[1];
    g_mcu.dci_tx_len = 0u;

    if (cmd == 0xFE010000u && n == 2u) { /* READ_SE_STATUS */
        uint32_t st[9] = {
            0x00000020u, 0u, 0u, 0u, 0x00000020u,
            0x0001020Du, /* SE FW 1.2.13 */
            0x00000000u,
            (uint32_t)(g_mcu.dci_debug_locked ? ((1u << 0) | (1u << 5)) : 0u) |
                (uint32_t)(g_mcu.dci_erase_disabled ? 0u : (1u << 1)) |
                (uint32_t)(g_mcu.dci_secure_debug_enabled ? (1u << 2) : 0u),
            g_mcu.dci_otp_set ? ((g_mcu.dci_otp_cfg[0] & (1u << 16)) ? 1u : 0u) : 0xFFFFFFFFu
        };
        dci_set_resp(0u, st, 9u);
        return;
    }
    if (cmd == 0xFE000000u && n == 2u) { /* READ_SE_SERIAL */
        uint32_t ser[4] = { 0x44332211u, 0x88776655u, 0xCCBBAA99u, 0x00FFEEDDu };
        dci_set_resp(0u, ser, 4u);
        return;
    }
    if (cmd == 0xFE040000u && n == 2u) { /* READ_OTP_CONFIG */
        if (!g_mcu.dci_otp_set) { dci_set_resp(0x0005u, NULL, 0u); return; }
        dci_set_resp(0u, g_mcu.dci_otp_cfg, 6u);
        return;
    }
    if ((cmd == 0xFF080101u || cmd == 0xFF080201u) && n == 2u) { /* READ_PUB_KEY */
        int is_sign = (cmd == 0xFF080101u);
        if (!(is_sign ? g_mcu.dci_sign_pubkey_set : g_mcu.dci_cmd_pubkey_set)) {
            dci_set_resp(0x0005u, NULL, 0u);
            return;
        }
        const uint8_t *src = is_sign ? g_mcu.dci_sign_pubkey : g_mcu.dci_cmd_pubkey;
        uint32_t kw[16];
        for (uint32_t i = 0; i < 16u; i++) { kw[i] = rd32_le(src + i * 4u); }
        dci_set_resp(0u, kw, 16u);
        return;
    }
    if ((cmd == 0xFF070101u || cmd == 0xFF070201u) && n == 19u) { /* WRITE_PUB_KEY */
        if (g_mcu.dci_tx[2] != sim_xor_words(&g_mcu.dci_tx[3], 16u)) {
            g_mcu.dci_bad_parity_seen++;
            dci_set_resp(0x0002u, NULL, 0u);
            return;
        }
        int is_sign = (cmd == 0xFF070101u);
        if (is_sign ? g_mcu.dci_sign_pubkey_set : g_mcu.dci_cmd_pubkey_set) {
            dci_set_resp(0x0004u, NULL, 0u);
            return;
        }
        uint8_t *dst = is_sign ? g_mcu.dci_sign_pubkey : g_mcu.dci_cmd_pubkey;
        for (uint32_t i = 0; i < 16u; i++) { wr32_le(dst + i * 4u, g_mcu.dci_tx[3u + i]); }
        if (is_sign) { g_mcu.dci_sign_pubkey_set = 1; }
        else { g_mcu.dci_cmd_pubkey_set = 1; }
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0xFF0B0501u && n == 7u) { /* WRITE_AES128_KEY */
        if (g_mcu.dci_tx[2] != sim_xor_words(&g_mcu.dci_tx[3], 4u)) {
            g_mcu.dci_bad_parity_seen++;
            dci_set_resp(0x0002u, NULL, 0u);
            return;
        }
        for (uint32_t i = 0; i < 4u; i++) { wr32_le(g_mcu.dci_aes_key + i * 4u, g_mcu.dci_tx[3u + i]); }
        g_mcu.dci_aes_key_set = 1;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0xFF000001u && n == 10u) { /* WRITE_OTP_CONFIG */
        if (g_mcu.dci_tx[3] != 24u || g_mcu.dci_tx[2] != sim_xor_words(&g_mcu.dci_tx[4], 6u)) {
            g_mcu.dci_bad_parity_seen++;
            dci_set_resp(0x0002u, NULL, 0u);
            return;
        }
        if (g_mcu.dci_otp_set) { dci_set_resp(0x0004u, NULL, 0u); return; }
        for (uint32_t i = 0; i < 6u; i++) { g_mcu.dci_otp_cfg[i] = g_mcu.dci_tx[4u + i]; }
        g_mcu.dci_otp_set = 1;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0x430C0000u && n == 2u) { /* LOCK_DEBUG */
        g_mcu.dci_debug_locked = 1;
        g_mcu.devinfo_locked = 1;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0x430D0000u && n == 2u) { /* ENABLE_SECURE_DEBUG */
        g_mcu.dci_secure_debug_enabled = 1;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0x430E0000u && n == 2u) { /* DISABLE_SECURE_DEBUG */
        g_mcu.dci_secure_debug_enabled = 0;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0x43100000u && n == 2u) { /* DISABLE_DEVICE_ERASE */
        g_mcu.dci_erase_disabled = 1;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0xFD000001u && n == 2u) { /* GET_CHALLENGE */
        uint32_t s = g_mcu.dci_challenge_seq;
        uint32_t ch[4] = { 0x11223344u + s, 0x55667788u + s, 0x99AABBCCu + s, 0xDDEEFF00u + s };
        dci_set_resp(0u, ch, 4u);
        return;
    }
    if (cmd == 0xFD000101u && n == 2u) { /* ROLL_CHALLENGE */
        g_mcu.dci_challenge_seq++;
        uint32_t s = g_mcu.dci_challenge_seq;
        uint32_t ch[4] = { 0x11223344u + s, 0x55667788u + s, 0x99AABBCCu + s, 0xDDEEFF00u + s };
        dci_set_resp(0u, ch, 4u);
        return;
    }
    if (cmd == 0xFD010001u && n == 58u) { /* OPEN_DEBUG (3 hdr + 39 cert + 16 sig) */
        if (!g_mcu.dci_secure_debug_enabled || g_mcu.dci_tx[3] != 0xE5ECCE01u) {
            dci_set_resp(0x0002u, NULL, 0u);
            return;
        }
        g_mcu.dci_last_unlock_bits = g_mcu.dci_tx[2];
        g_mcu.dci_open_debug_calls++;
        g_mcu.dci_debug_locked = 0;
        g_mcu.devinfo_locked = 0;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    if (cmd == 0x430F0000u && n == 2u) { /* ERASE_DEVICE */
        if (g_mcu.dci_erase_disabled) { dci_set_resp(0x0007u, NULL, 0u); return; }
        g_mcu.dci_debug_locked = 0;
        memset(g_mcu.flash, 0xFF, sizeof g_mcu.flash);
        g_mcu.dci_erase_calls++;
        dci_set_resp(0u, NULL, 0u);
        return;
    }
    dci_set_resp(0x0001u, NULL, 0u);
}

static uint32_t dci_ap_read(uint8_t full) {
    if (full == 0x00u) { return g_mcu.dci_csw; }
    if (full == 0x04u) { return g_mcu.dci_tar; }
    if (full == 0x0Cu) {
        if (g_mcu.dci_tar == 0x1008u) { /* DCI_STATUS */
            uint32_t st = 0u;
            if (g_mcu.dci_wpending_polls > 0) {
                g_mcu.dci_wpending_polls--;
                st |= (1u << 0); /* WPENDING */
            }
            if (g_mcu.dci_rx_pos < g_mcu.dci_rx_len) {
                st |= (1u << 8); /* RDATAVALID */
            }
            return st;
        }
        if (g_mcu.dci_tar == 0x1004u) { /* DCI_RDATA */
            if (g_mcu.dci_rx_pos < g_mcu.dci_rx_len) {
                return g_mcu.dci_rx[g_mcu.dci_rx_pos++];
            }
            return 0u;
        }
    }
    if (full == 0xFCu) { return 0x14770015u; } /* DCI AP IDR */
    return 0u;
}

static void dci_ap_write(uint8_t full, uint32_t val) {
    if (full == 0x00u) { g_mcu.dci_csw = val; return; }
    if (full == 0x04u) { g_mcu.dci_tar = val; return; }
    if (full == 0x0Cu && g_mcu.dci_tar == 0x1000u) { /* DCI_WDATA */
        if (g_mcu.dci_tx_len < 96u) {
            g_mcu.dci_tx[g_mcu.dci_tx_len++] = val;
        }
        g_mcu.dci_wpending_polls = 1;
        uint32_t expect_words = (g_mcu.dci_tx_len >= 1u && g_mcu.dci_tx[0] >= 8u && (g_mcu.dci_tx[0] & 3u) == 0u)
                                ? (g_mcu.dci_tx[0] / 4u) : 0u;
        if (expect_words > 0u && g_mcu.dci_tx_len >= expect_words) {
            dci_exec_cmd();
        }
    }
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
    uint8_t apsel = (uint8_t)((g_mcu.dp_select >> 24) & 0xFFu);
    uint8_t full = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
    if (apsel == 1u) { return dci_ap_read(full); }
    if (apsel != 0u) { return 0u; }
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
    uint8_t apsel = (uint8_t)((g_mcu.dp_select >> 24) & 0xFFu);
    uint8_t full = (uint8_t)((g_mcu.dp_select & 0xF0u) | (reg & 0x0Cu));
    if (apsel == 1u) { dci_ap_write(full, val); return; }
    if (apsel != 0u) { return; }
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

static uint32_t tar_append_entry(uint8_t *dst, uint32_t off, uint32_t cap,
                                 const char *name, const void *data, uint32_t size) {
    uint32_t padded = (size + 511u) & ~511u;
    if (off + 512u + padded > cap) { return off; }
    uint8_t *hdr = dst + off;
    memset(hdr, 0, 512u);
    snprintf((char *)hdr, 100, "%s", name);
    memcpy(hdr + 100, "0000644", 7);
    memcpy(hdr + 108, "0000000", 7);
    memcpy(hdr + 116, "0000000", 7);
    snprintf((char *)(hdr + 124), 12, "%011o", (unsigned)size);
    memcpy(hdr + 136, "00000000000", 11);
    memset(hdr + 148, ' ', 8);
    hdr[156] = '0';
    memcpy(hdr + 257, "ustar", 6);
    memcpy(hdr + 263, "00", 2);
    uint32_t sum = 0u;
    for (uint32_t i = 0; i < 512u; i++) { sum += hdr[i]; }
    snprintf((char *)(hdr + 148), 8, "%06o", (unsigned)sum);
    hdr[154] = 0;
    hdr[155] = ' ';
    if (size > 0u) {
        memcpy(dst + off + 512u, data, size);
        if (padded > size) { memset(dst + off + 512u + size, 0, padded - size); }
    }
    return off + 512u + padded;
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
    expect(strstr(reply, "\"dci\":true") != NULL, "caps reports dci=true");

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

    /* ---- Scenario 4: Series 2 HSE DCI (AP #1) bus ops + autonomous .tar ---- */
    expect(call_op("swd.ctl", "{\"action\":\"disconnect\"}", reply, sizeof reply) > 0, "disconnect 3");
    mcu_init(0, SIM_IS_MG24 ? 1 : 0, 0);
    expect(call_op("swd.ctl",
                   "{\"action\":\"connect\",\"driver\":\"gpio\",\"swclk\":21,\"swdio\":20,\"freq_khz\":1000}",
                   reply, sizeof reply) > 0, "connect for DCI");

    /* Read-only queries before OTP initialization */
    expect(call_op("swd.dci", "{\"action\":\"se_status\"}", reply, sizeof reply) > 0, "dci se_status");
    expect(strstr(reply, "\"se_fw\":\"1.2.13\"") != NULL, "dci se_status reports SE FW 1.2.13");
    expect(strstr(reply, "\"otp_init\":false") != NULL, "dci se_status reports otp_init=false");
    expect(strstr(reply, "\"secure_boot\":false") != NULL, "dci se_status reports secure_boot=false");

    expect(call_op("swd.dci", "{\"action\":\"se_serial\"}", reply, sizeof reply) > 0, "dci se_serial");
    expect(strstr(reply, "112233445566778899aabbccddeeff00") != NULL, "dci se_serial matches");

    /* Uninitialized pubkey / OTP config read returns error with se_status=5 */
    expect(call_op("swd.dci", "{\"action\":\"read_otp_config\"}", reply, sizeof reply) < 0,
           "dci read_otp_config before init returns error");
    expect(call_op("swd.dci", "{\"action\":\"read_pubkey\",\"slot\":\"sign\"}", reply, sizeof reply) < 0,
           "dci read_pubkey before init returns error");

    /* Confirm guard enforcement on all mutating DCI actions */
    expect(call_op("swd.dci", "{\"action\":\"lock_debug\"}", reply, sizeof reply) == PEX_EINVAL,
           "dci lock_debug rejected without confirm:true");
    expect(call_op("swd.dci", "{\"action\":\"disable_device_erase\"}", reply, sizeof reply) == PEX_EINVAL,
           "dci disable_device_erase rejected without confirm:true");
    expect(call_op("swd.dci", "{\"action\":\"erase_device\"}", reply, sizeof reply) == PEX_EINVAL,
           "dci erase_device rejected without confirm:true");
    expect(g_mcu.dci_debug_locked == 0 && g_mcu.dci_erase_disabled == 0 && g_mcu.dci_erase_calls == 0,
           "rejected DCI actions did not touch hardware");

    /* Test erase_device with confirm:true */
    g_mcu.flash[0] = 0x12u;
    expect(call_op("swd.dci", "{\"action\":\"erase_device\",\"confirm\":true}", reply, sizeof reply) > 0,
           "dci erase_device with confirm:true");
    expect(g_mcu.dci_erase_calls == 1 && g_mcu.flash[0] == 0xFFu, "dci erase_device cleared flash");

    /* Verify AP #0 memory access still works cleanly right after AP #1 DCI switch */
    expect(call_op("swd.mem", "{\"action\":\"write\",\"addr\":\"0x20000500\",\"val\":\"0x13579BDF\"}",
                   reply, sizeof reply) > 0, "AP #0 SRAM write after DCI");
    expect(rd32_le(g_mcu.ram + 0x500u) == 0x13579BDFu, "AP #0 SRAM intact after DCI");

    /* Build autonomous security .tar with all payloads and run via swd.job */
    uint8_t cmd_pub[64], sign_pub[64], aes_key[16], otp_raw[24];
    for (uint32_t i = 0; i < 64u; i++) {
        cmd_pub[i] = (uint8_t)(0x10u + i);
        sign_pub[i] = (uint8_t)(0xA0u ^ i);
    }
    for (uint32_t i = 0; i < 16u; i++) { aes_key[i] = (uint8_t)(0x55u + i * 3u); }
    const uint32_t otp_words[6] = {
        0x00010000u, 0x40440400u, 0x04040004u, 0x00000000u, 0x40040004u, 0x00000000u
    };
    for (uint32_t i = 0; i < 6u; i++) { wr32_le(otp_raw + i * 4u, otp_words[i]); }

    const char *sec_manifest =
        "{\"steps\":["
        "{\"op\":\"dci_se_status\"},"
        "{\"op\":\"dci_write_pubkey\",\"slot\":\"command\",\"file\":\"cmd_pubkey.bin\",\"confirm\":true,\"verify\":true},"
        "{\"op\":\"dci_write_pubkey\",\"slot\":\"sign\",\"file\":\"sign_pubkey.bin\",\"confirm\":true,\"verify\":true},"
        "{\"op\":\"dci_write_aes_key\",\"file\":\"aes128_key.bin\",\"confirm\":true},"
        "{\"op\":\"dci_write_otp_config\",\"file\":\"otp_config.bin\",\"confirm\":true,\"verify\":true},"
        "{\"op\":\"dci_se_status\"},"
        "{\"op\":\"dci_disable_device_erase\",\"confirm\":true},"
        "{\"op\":\"dci_lock_debug\",\"confirm\":true}"
        "]}";

    uint8_t tar_buf[12288];
    memset(tar_buf, 0, sizeof tar_buf);
    uint32_t toff = 0u;
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "manifest.json",
                            sec_manifest, (uint32_t)strlen(sec_manifest));
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "cmd_pubkey.bin", cmd_pub, sizeof cmd_pub);
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "sign_pubkey.bin", sign_pub, sizeof sign_pub);
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "aes128_key.bin", aes_key, sizeof aes_key);
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "otp_config.bin", otp_raw, sizeof otp_raw);
    toff += 1024u; /* ustar EOF blocks */
    reg_mem_file("lfs:/sec_prov.tar", tar_buf, toff);

    g_nevts = 0;
    expect(call_op("swd.job", "{\"ref\":\"dci-1\",\"path\":\"lfs:/sec_prov.tar\"}",
                   reply, sizeof reply) > 0, "queue DCI security .tar job");
    sim_pump(300, 10);
    check_last_job_done_ok("DCI security .tar job rc=0");

    expect(g_mcu.dci_bad_parity_seen == 0, "zero XOR parity errors across all DCI writes");
    expect(g_mcu.dci_cmd_pubkey_set == 1 && memcmp(g_mcu.dci_cmd_pubkey, cmd_pub, 64u) == 0,
           "Command pubkey burned bit-exact");
    expect(g_mcu.dci_sign_pubkey_set == 1 && memcmp(g_mcu.dci_sign_pubkey, sign_pub, 64u) == 0,
           "Sign pubkey burned bit-exact");
    expect(g_mcu.dci_aes_key_set == 1 && memcmp(g_mcu.dci_aes_key, aes_key, 16u) == 0,
           "AES-128 key burned bit-exact");
    expect(g_mcu.dci_otp_set == 1 && memcmp(g_mcu.dci_otp_cfg, otp_words, sizeof otp_words) == 0,
           "OTP config burned bit-exact");
    expect(g_mcu.dci_erase_disabled == 1, "DISABLE_DEVICE_ERASE executed");
    expect(g_mcu.dci_debug_locked == 1, "LOCK_DEBUG executed");

    /* Readback queries now succeed and reflect OTP init + Secure Boot */
    expect(call_op("swd.dci", "{\"action\":\"se_status\"}", reply, sizeof reply) > 0, "dci se_status post-prov");
    expect(strstr(reply, "\"otp_init\":true") != NULL, "post-prov otp_init=true");
    expect(strstr(reply, "\"secure_boot\":true") != NULL, "post-prov secure_boot=true");

    expect(call_op("swd.dci", "{\"action\":\"read_otp_config\"}", reply, sizeof reply) > 0, "dci read_otp_config");
    expect(strstr(reply, "\"secure_boot\":true") != NULL, "read_otp_config secure_boot=true");
    expect(strstr(reply, "0x40440400") != NULL, "read_otp_config tamper word matches");

    expect(call_op("swd.dci", "{\"action\":\"read_pubkey\",\"slot\":\"command\"}", reply, sizeof reply) > 0,
           "dci read_pubkey command");
    expect(strstr(reply, "1011121314151617") != NULL, "read_pubkey command bytes match");

    /* Device erase must now be refused by SE since DISABLE_DEVICE_ERASE was burned */
    expect(call_op("swd.dci", "{\"action\":\"erase_device\",\"confirm\":true}", reply, sizeof reply) < 0,
           "erase_device rejected after disable_device_erase");

    /* Secure Debug: enable_secure_debug, get_challenge, roll_challenge, and open_debug */
    expect(call_op("swd.dci", "{\"action\":\"enable_secure_debug\",\"confirm\":true}", reply, sizeof reply) > 0,
           "dci enable_secure_debug with confirm:true");
    expect(call_op("swd.dci", "{\"action\":\"se_status\"}", reply, sizeof reply) > 0, "se_status with secure_debug");
    expect(strstr(reply, "\"secure_debug_enabled\":true") != NULL, "se_status decodes secure_debug_enabled=true");
    expect(strstr(reply, "\"debug_lock_active\":true") != NULL, "se_status decodes debug_lock_active=true");

    expect(call_op("swd.dci", "{\"action\":\"get_challenge\"}", reply, sizeof reply) > 0, "dci get_challenge");
    expect(strstr(reply, "4433221188776655ccbbaa9900ffeedd") != NULL, "get_challenge returned 16-byte nonce");

    expect(call_op("swd.dci", "{\"action\":\"roll_challenge\"}", reply, sizeof reply) > 0, "dci roll_challenge");
    expect(strstr(reply, "4533221189776655cdbbaa9901ffeedd") != NULL, "roll_challenge rotated 16-byte nonce");

    {
        /* Build 220-byte unlock token with AN1190 magic 0xE5ECCE01 and unlock_bits=0x3E */
        uint8_t tok[220];
        memset(tok, 0xA5, sizeof tok);
        wr32_le(tok + 0, 0xE5ECCE01u);
        wr32_le(tok + 4, 0x0000003Eu);
        wr32_le(tok + 8, 0x00000000u);
        char tok_hex[441];
        static const char hx[] = "0123456789abcdef";
        for (size_t i = 0; i < sizeof tok; i++) {
            tok_hex[i * 2]     = hx[(tok[i] >> 4) & 0xFu];
            tok_hex[i * 2 + 1] = hx[tok[i] & 0xFu];
        }
        tok_hex[440] = 0;
        char open_params[560];
        snprintf(open_params, sizeof open_params,
                 "{\"action\":\"open_debug\",\"unlock_bits\":\"0x3e\",\"token_hex\":\"%s\"}", tok_hex);
        expect(call_op("swd.dci", open_params, reply, sizeof reply) > 0, "dci open_debug succeeded");
        expect(strstr(reply, "\"unlocked\":true") != NULL && strstr(reply, "\"locked\":false") != NULL,
               "open_debug re-probed AHB-AP and reported unlocked=true");
        expect(g_mcu.dci_open_debug_calls == 1 && g_mcu.dci_last_unlock_bits == 0x0000003Eu &&
               g_mcu.dci_debug_locked == 0 && g_mcu.devinfo_locked == 0,
               "open_debug unlocked simulated EFR32 debug port");
    }

    /* Manifest step without confirm:true must fail cleanly even with on_error:continue */
    g_nevts = 0;
    expect(call_op("swd.job",
                   "{\"ref\":\"dci-guard\",\"steps\":[{\"op\":\"dci_lock_debug\",\"on_error\":\"continue\"}]}",
                   reply, sizeof reply) > 0, "queue unconfirmed inline DCI job");
    sim_pump(100, 10);
    {
        int found_err = 0;
        for (int i = g_nevts - 1; i >= 0; i--) {
            if (strcmp(g_evts[i].topic, "swd.job.done") == 0) {
                found_err = (strstr(g_evts[i].json, "\"rc\":0") == NULL);
                break;
            }
        }
        expect(found_err, "unconfirmed dci_lock_debug manifest step fails even with on_error:continue");
    }

    /* Per-step on_error:"continue" skips already-burned OTP slots and completes remaining steps */
    const char *cont_manifest =
        "{\"steps\":["
        "{\"op\":\"dci_write_pubkey\",\"slot\":\"command\",\"file\":\"cmd_pubkey.bin\",\"confirm\":true,\"on_error\":\"continue\"},"
        "{\"op\":\"dci_write_otp_config\",\"file\":\"otp_config.bin\",\"confirm\":true,\"on_error\":\"continue\"},"
        "{\"op\":\"dci_se_status\"}"
        "]}";
    memset(tar_buf, 0, sizeof tar_buf);
    toff = 0u;
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "manifest.json",
                            cont_manifest, (uint32_t)strlen(cont_manifest));
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "cmd_pubkey.bin", cmd_pub, sizeof cmd_pub);
    toff = tar_append_entry(tar_buf, toff, sizeof tar_buf, "otp_config.bin", otp_raw, sizeof otp_raw);
    toff += 1024u;
    reg_mem_file("lfs:/sec_cont.tar", tar_buf, toff);

    g_nevts = 0;
    expect(call_op("swd.job", "{\"ref\":\"dci-cont\",\"path\":\"lfs:/sec_cont.tar\"}",
                   reply, sizeof reply) > 0, "queue continue-on-error .tar job");
    sim_pump(200, 10);
    {
        int found = 0;
        for (int i = g_nevts - 1; i >= 0; i--) {
            if (strcmp(g_evts[i].topic, "swd.job.done") == 0) {
                expect(strstr(g_evts[i].json, "\"rc\":0") != NULL, "continue-on-error job finishes rc=0");
                expect(strstr(g_evts[i].json, "\"continued\":true") != NULL, "continue-on-error logs continued:true");
                expect(strstr(g_evts[i].json, "\"se_status\":4") != NULL, "continue-on-error logs se_status=4");
                expect(strstr(g_evts[i].json, "\"se_fw\":\"1.2.13\"") != NULL, "subsequent dci_se_status ran");
                found = 1;
                break;
            }
        }
        expect(found, "continue-on-error swd.job.done received");
    }

    /* Per-step on_error:"halt" (default) aborts on already-burned OTP slot */
    g_nevts = 0;
    expect(call_op("swd.job",
                   "{\"ref\":\"dci-halt\",\"steps\":[{\"op\":\"dci_erase_device\",\"confirm\":true,\"on_error\":\"halt\"},{\"op\":\"dci_se_status\"}]}",
                   reply, sizeof reply) > 0, "queue halt-on-error inline job");
    sim_pump(100, 10);
    {
        int found_halt = 0;
        for (int i = g_nevts - 1; i >= 0; i--) {
            if (strcmp(g_evts[i].topic, "swd.job.done") == 0) {
                found_halt = (strstr(g_evts[i].json, "\"rc\":-12") != NULL &&
                              strstr(g_evts[i].json, "\"step\":0") != NULL);
                break;
            }
        }
        expect(found_halt, "on_error:halt aborts at failing step 0");
    }

    expect(pex_main(&host, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP");
    expect(g_gpio_claimed == 0, "all claimed GPIOs released on stop");

    if (g_fail) {
        fprintf(stderr, "swd_efr32_unit_test(%s): %d failures\n", SIM_FAMILY_STR, g_fail);
        return 1;
    }
    printf("swd_efr32_unit_test(%s): all checks passed\n", SIM_FAMILY_STR);
    return 0;
}
