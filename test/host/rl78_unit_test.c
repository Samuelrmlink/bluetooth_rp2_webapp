/*
 * Host unit tests for pex/modules/rl78 (rl78_tool0):
 *  - Verifies 20-word RP2040/RP2350 half-duplex 1-wire TOOL0 PIO program opcodes.
 *  - Simulates a Renesas RL78/L13 (R5F10WMG: 128 KiB code flash + 4 KiB data flash)
 *    implementing Protocol A (R01AN0815) over TOOL0.
 *  - Tests entry handshake, 0x3A mode select, 0x9A baud rate switch (500 kbps),
 *    0x00 reset sync, 0xC0 silicon signature, 0x22 1KB block erase, 0x32 blank
 *    check, 0x40 multi-frame ETB/ETX programming, 0x13 verify (match + mismatch),
 *    0xB0 16-bit checksum, 0xA1/0xA0 security get/set (confirm:true guard),
 *    base64 write_chunk/verify_chunk streaming, and autonomous multi-segment .tar
 *    flashing (code flash + data flash) + reset_run teardown.
 */
#include "pex.h"
#include "rl78_pex.h"
#include "rl78_phy.h"
#include "rl78_proto.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void rl78_set_phy_override(const rl78_phy_ops_t *phy);
extern int  pex_main(const pex_host_t *host, uint32_t reason, void *arg);

static int g_fail;
static void expect(int cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_fail++;
    }
}

/* ---- Host PEX Runtime Shims ----------------------------------------------- */
static uint32_t g_now_ms = 1000u;
static int      g_has_pio = 1;
static int      g_has_gpio = 1;
uint32_t pex_ms(void) { return g_now_ms++; }
uint32_t pex_has(uint32_t group) {
    if (group == PEX_GROUP_PIO)  { return g_has_pio  ? 0x00010004u : 0u; }
    if (group == PEX_GROUP_GPIO) { return g_has_gpio ? 0x00010000u : 0u; }
    return 0x00010004u;
}
int pex_snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}
void pex_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }

/* Unused weak PIO host symbols (rl78_phy_pio is linked too) */
int pex_pio_load(const uint8_t *p, size_t n, const uint16_t *w, size_t nw) { (void)p;(void)n;(void)w;(void)nw; return PEX_ENOTSUP; }
int pex_pio_pins(int h, const pex_pio_pins_cfg_t *c) { (void)h;(void)c; return PEX_ENOTSUP; }
int pex_pio_init(int h, const pex_pio_cfg_t *c) { (void)h;(void)c; return PEX_ENOTSUP; }
int pex_pio_enable(int h, int on) { (void)h;(void)on; return PEX_ENOTSUP; }
int pex_pio_put(int h, uint32_t w) { (void)h;(void)w; return PEX_ENOTSUP; }
int pex_pio_get(int h, uint32_t *w) { (void)h;(void)w; return PEX_ENOTSUP; }
int pex_pio_levels(int h, uint32_t *tx, uint32_t *rx) { (void)h;(void)tx;(void)rx; return PEX_ENOTSUP; }
int pex_pio_release(int h) { (void)h; return PEX_ENOTSUP; }
uint32_t pex_board_cpu_hz(void) { return 150000000u; }

/* Simulated GPIO wire harness for rl78_phy_gpio unit tests */
typedef struct {
    int      level;
    uint32_t dur_ns;
} gpio_seg_t;

static struct {
    int        claimed[48];
    int        dir_out[48];
    int        val_out[48];
    int        pull_up[48];
    uint8_t    tool0_pin;
    int        record_tx;
    gpio_seg_t tx_segs[512];
    size_t     tx_n;
    int        rx_active;
    gpio_seg_t rx_segs[512];
    size_t     rx_n;
    uint64_t   sim_ns;
} g_gpio;

static void sim_gpio_reset(uint8_t tool0_pin) {
    memset(&g_gpio, 0, sizeof g_gpio);
    g_gpio.tool0_pin = tool0_pin;
}

static void sim_gpio_rx_push_byte(uint8_t b, uint32_t bit_ns) {
    g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ 0, bit_ns }; /* start */
    for (int i = 0; i < 8; i++) {
        g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ (b >> i) & 1, bit_ns };
    }
    g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ 1, bit_ns }; /* stop */
}

int pex_gpio_claim(uint8_t p, uint32_t f) {
    if (p >= 48u) { return PEX_EINVAL; }
    g_gpio.claimed[p] = 1;
    g_gpio.dir_out[p] = (f & PEX_GPIO_OUT) ? 1 : 0;
    g_gpio.pull_up[p] = (f & PEX_GPIO_PULL_UP) ? 1 : 0;
    if (f & PEX_GPIO_OUT) { g_gpio.val_out[p] = (f & PEX_GPIO_INIT_HIGH) ? 1 : 0; }
    return PEX_OK;
}
int pex_gpio_release(uint8_t p) {
    if (p >= 48u || !g_gpio.claimed[p]) { return PEX_ENOENT; }
    g_gpio.claimed[p] = 0;
    g_gpio.dir_out[p] = 0;
    g_gpio.pull_up[p] = 0;
    return PEX_OK;
}
int pex_gpio_dir(uint8_t p, int o) {
    if (p >= 48u || !g_gpio.claimed[p]) { return PEX_EINVAL; }
    g_gpio.dir_out[p] = (o != 0);
    return PEX_OK;
}
int pex_gpio_pulls(uint8_t p, int up, int down) {
    (void)down;
    if (p >= 48u || !g_gpio.claimed[p]) { return PEX_EINVAL; }
    g_gpio.pull_up[p] = (up != 0);
    return PEX_OK;
}
int pex_gpio_put(uint8_t p, int v) {
    if (p >= 48u || !g_gpio.claimed[p]) { return PEX_EINVAL; }
    g_gpio.val_out[p] = (v != 0);
    return PEX_OK;
}
int pex_gpio_get(uint8_t p) {
    if (p >= 48u || !g_gpio.claimed[p]) { return PEX_EINVAL; }
    if (g_gpio.dir_out[p]) { return g_gpio.val_out[p]; }
    if (p == g_gpio.tool0_pin && g_gpio.rx_active) {
        uint64_t t = g_gpio.sim_ns;
        g_gpio.sim_ns += 100u; /* small poll step */
        uint64_t acc = 0;
        for (size_t i = 0; i < g_gpio.rx_n; i++) {
            acc += g_gpio.rx_segs[i].dur_ns;
            if (t < acc) { return g_gpio.rx_segs[i].level; }
        }
        return 1; /* idle HIGH after waveform ends */
    }
    return g_gpio.pull_up[p] ? 1 : 0;
}
void pex_gpio_delay_ns(uint32_t ns) {
    g_gpio.sim_ns += ns;
    if (g_gpio.record_tx && g_gpio.dir_out[g_gpio.tool0_pin] && g_gpio.tx_n < 512u) {
        g_gpio.tx_segs[g_gpio.tx_n++] = (gpio_seg_t){ g_gpio.val_out[g_gpio.tool0_pin], ns };
    }
}

typedef struct { char name[32]; pex_op_fn fn; void *arg; } sim_op_t;
static sim_op_t g_ops[8];
static int g_nops;

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = fn; g_ops[i].arg = arg; return PEX_OK; }
    }
    snprintf(g_ops[g_nops].name, sizeof g_ops[g_nops].name, "%s", name);
    g_ops[g_nops].fn = fn; g_ops[g_nops].arg = arg;
    g_nops++;
    return PEX_OK;
}
int pex_bus_op_remove(const char *name) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = NULL; return PEX_OK; }
    }
    return PEX_ENOENT;
}

typedef struct { char topic[32]; char json[256]; } sim_evt_t;
static sim_evt_t g_evts[64];
static int g_nevts;
int pex_bus_emit(const char *topic, const char *json) {
    if (g_nevts < 64) {
        snprintf(g_evts[g_nevts].topic, sizeof g_evts[0].topic, "%s", topic);
        snprintf(g_evts[g_nevts].json, sizeof g_evts[0].json, "%s", json);
        g_nevts++;
    }
    return PEX_OK;
}
int pex_bus_declare_events(const pex_ev_desc_t *descs, uint32_t count) {
    (void)descs; (void)count;
    return PEX_OK;
}
uint64_t pex_bus_caller(void) { return 0u; }
int32_t pex_bus_caller_id(void) { return 0; }
int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *topic, const char *json) {
    (void)caller; (void)rid;
    return pex_bus_emit(topic, json);
}
int pex_bus_has_subs(const char *topic) { (void)topic; return 1; }

static pex_task_fn g_task_fn;
static void *g_task_arg;
static int g_task_active;
int pex_sched_after(uint32_t ms, pex_task_fn fn, void *arg) {
    (void)ms;
    g_task_fn = fn; g_task_arg = arg; g_task_active = 1;
    return 1;
}
int pex_sched_cancel(int id) { (void)id; g_task_active = 0; return PEX_OK; }

static void pump_tasks(int max_steps) {
    for (int i = 0; i < max_steps && g_task_active; i++) {
        pex_task_fn fn = g_task_fn;
        void *arg = g_task_arg;
        g_task_active = 0;
        int r = fn(arg);
        if (r == PEX_TASK_AGAIN) { g_task_active = 1; }
    }
}

/* Simulated in-memory filesystem (matches PEX async callback contract) */
typedef struct { char path[64]; const uint8_t *data; uint32_t size; } mem_file_t;
static mem_file_t g_files[4];
static int g_nfiles;
static uint32_t g_fd_pos[4];
static void reg_file(const char *path, const uint8_t *data, uint32_t size) {
    snprintf(g_files[g_nfiles].path, sizeof g_files[g_nfiles].path, "%s", path);
    g_files[g_nfiles].data = data;
    g_files[g_nfiles].size = size;
    g_nfiles++;
}
int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    (void)mode;
    int fd = PEX_ENOENT;
    for (int i = 0; i < g_nfiles; i++) {
        if (strcmp(g_files[i].path, path) == 0) { g_fd_pos[i] = 0; fd = i; break; }
    }
    if (strncmp(path, "sd:/", 4) == 0) {
        if (cb) { cb(arg, fd); }
        return PEX_EAGAIN;
    }
    return fd;
}
int pex_fs_close(int fd) { (void)fd; return PEX_OK; }
int32_t pex_fs_size(int fd) {
    if (fd < 0 || fd >= g_nfiles) { return PEX_EINVAL; }
    return (int32_t)g_files[fd].size;
}
int pex_fs_seek(int fd, uint32_t off, pex_fs_cb cb, void *arg) {
    int rc = (fd < 0 || fd >= g_nfiles || off > g_files[fd].size) ? PEX_EINVAL : PEX_OK;
    if (rc == PEX_OK) { g_fd_pos[fd] = off; }
    if (fd >= 0 && fd < g_nfiles && strncmp(g_files[fd].path, "sd:/", 4) == 0) {
        if (cb) { cb(arg, rc); }
        return PEX_EAGAIN;
    }
    return rc;
}
int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= g_nfiles) { return PEX_EINVAL; }
    uint32_t rem = g_files[fd].size - g_fd_pos[fd];
    if (n > rem) { n = rem; }
    memcpy(buf, g_files[fd].data + g_fd_pos[fd], n);
    g_fd_pos[fd] += (uint32_t)n;
    if (strncmp(g_files[fd].path, "sd:/", 4) == 0) {
        if (cb) { cb(arg, (int)n); }
        return PEX_EAGAIN;
    }
    return (int)n;
}

/* ---- Simulated Renesas RL78/L13 (R5F10WMG) over TOOL0 --------------------- */
static struct {
    int      in_mode;
    int      got_3a;
    uint32_t baud;
    uint8_t  vdd_code;
    int      reset_run_calls;
    uint8_t  code_flash[128 * 1024];
    uint8_t  data_flash[4 * 1024];
    uint8_t  sec[8];

    /* Active multi-frame programming / verify state */
    uint8_t  data_cmd; /* 0, RL78_CMD_PROGRAMMING, RL78_CMD_VERIFY, RL78_CMD_SECURITY_SET */
    uint32_t cur_addr;
    uint32_t end_addr;

    /* RX queue (RL78 -> host) */
    uint8_t  rxq[512];
    size_t   rx_head;
    size_t   rx_tail;
} g_rl78;

static void rl78_sim_reset_hw(void) {
    memset(&g_rl78, 0, sizeof g_rl78);
    memset(g_rl78.code_flash, 0xFF, sizeof g_rl78.code_flash);
    memset(g_rl78.data_flash, 0xFF, sizeof g_rl78.data_flash);
    g_rl78.sec[0] = 0xFFu; /* all security protections unlocked */
    g_rl78.sec[1] = 0x03u; /* boot cluster */
    g_rl78.sec[2] = 0x00u; g_rl78.sec[3] = 0x00u;
    g_rl78.sec[4] = 0x7Fu; g_rl78.sec[5] = 0x00u;
}

static uint8_t *rl78_flash_ptr(uint32_t addr, uint32_t len) {
    if (addr + len <= sizeof g_rl78.code_flash) {
        return g_rl78.code_flash + addr;
    }
    if (addr >= RL78_DATA_FLASH_BASE &&
        addr + len <= RL78_DATA_FLASH_BASE + sizeof g_rl78.data_flash) {
        return g_rl78.data_flash + (addr - RL78_DATA_FLASH_BASE);
    }
    return NULL;
}

static void sim_push_stx(const uint8_t *payload, size_t n) {
    uint8_t len_b = (uint8_t)(n & 0xFFu);
    g_rl78.rxq[g_rl78.rx_tail++] = RL78_STX;
    g_rl78.rxq[g_rl78.rx_tail++] = len_b;
    memcpy(g_rl78.rxq + g_rl78.rx_tail, payload, n);
    g_rl78.rx_tail += n;
    g_rl78.rxq[g_rl78.rx_tail++] = rl78_frame_checksum(len_b, payload, n);
    g_rl78.rxq[g_rl78.rx_tail++] = RL78_ETX;
}

static void sim_push_st1(uint8_t st1) { sim_push_stx(&st1, 1u); }
static void sim_push_st2(uint8_t st1, uint8_t st2) { uint8_t b[2] = { st1, st2 }; sim_push_stx(b, 2u); }

static uint32_t sim_u24(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static int sim_enter_mode(const rl78_phy_cfg_t *cfg) {
    (void)cfg;
    g_rl78.in_mode = 1;
    g_rl78.got_3a = 0;
    g_rl78.baud = 115200u;
    g_rl78.rx_head = g_rl78.rx_tail = 0;
    return PEX_OK;
}
static int sim_set_baud(uint32_t baud) { g_rl78.baud = baud; return PEX_OK; }
static int sim_reset_run(const rl78_phy_cfg_t *cfg) {
    (void)cfg;
    g_rl78.in_mode = 0;
    g_rl78.reset_run_calls++;
    return PEX_OK;
}
static void sim_deinit(void) { g_rl78.in_mode = 0; }
static void sim_rx_flush(void) { g_rl78.rx_head = g_rl78.rx_tail = 0; }

static int sim_tx(const uint8_t *buf, size_t len) {
    if (!g_rl78.in_mode) { return PEX_ESTATE; }
    if (!g_rl78.got_3a) {
        if (len == 1u && buf[0] == RL78_MODE_1WIRE) { g_rl78.got_3a = 1; return PEX_OK; }
        return PEX_EIO;
    }
    if (len < 4u) { return PEX_EINVAL; }
    uint8_t hdr = buf[0];
    uint8_t len_b = buf[1];
    size_t dlen = len_b ? (size_t)len_b : 256u;
    if (len != dlen + 4u) { return PEX_EINVAL; }
    uint8_t sum = rl78_frame_checksum(len_b, buf + 2, dlen);
    if (buf[2 + dlen] != sum) {
        sim_push_st1(RL78_ST_NACK);
        return PEX_OK;
    }
    uint8_t term = buf[3 + dlen];

    if (hdr == RL78_SOH) {
        uint8_t cmd = buf[2];
        const uint8_t *p = buf + 3;
        g_rl78.data_cmd = 0u;
        if (cmd == RL78_CMD_BAUD_RATE_SET && dlen == 3u) {
            g_rl78.vdd_code = p[1];
            uint8_t resp[3] = { RL78_ST_ACK, 0x00u, 24u };
            sim_push_stx(resp, 3u);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_RESET && dlen == 1u) {
            sim_push_st1(RL78_ST_ACK);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_SIGNATURE && dlen == 1u) {
            sim_push_st1(RL78_ST_ACK);
            uint8_t sig[22];
            memset(sig, 0, sizeof sig);
            sig[0] = 0x10u; sig[1] = 0x00u; sig[2] = 0x06u;
            memcpy(&sig[3], "R5F10WMG  ", 10u);
            /* Code flash end: 0x01FFFF (128 KiB) */
            sig[13] = 0xFFu; sig[14] = 0xFFu; sig[15] = 0x01u;
            /* Data flash end: 0x0F1FFF (4 KiB) */
            sig[16] = 0xFFu; sig[17] = 0x1Fu; sig[18] = 0x0Fu;
            sig[19] = 3u; sig[20] = 0u; sig[21] = 1u;
            sim_push_stx(sig, 22u);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_BLOCK_ERASE && dlen == 4u) {
            uint32_t addr = sim_u24(p);
            uint8_t *fp = rl78_flash_ptr(addr, RL78_BLOCK_SIZE);
            if (!fp) { sim_push_st1(RL78_ST_ERR_PARAM); return PEX_OK; }
            memset(fp, 0xFF, RL78_BLOCK_SIZE);
            sim_push_st1(RL78_ST_ACK);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_BLANK_CHECK && dlen == 8u) {
            uint32_t sa = sim_u24(&p[0]), ea = sim_u24(&p[3]);
            uint8_t *fp = rl78_flash_ptr(sa, ea - sa + 1u);
            if (!fp) { sim_push_st1(RL78_ST_ERR_PARAM); return PEX_OK; }
            int blank = 1;
            for (uint32_t i = 0; i <= ea - sa; i++) { if (fp[i] != 0xFFu) { blank = 0; break; } }
            sim_push_st1(blank ? RL78_ST_ACK : RL78_ST_ERR_BLANK);
            return PEX_OK;
        }
        if ((cmd == RL78_CMD_PROGRAMMING || cmd == RL78_CMD_VERIFY) && dlen == 7u) {
            uint32_t sa = sim_u24(&p[0]), ea = sim_u24(&p[3]);
            if (!rl78_flash_ptr(sa, ea - sa + 1u)) { sim_push_st1(RL78_ST_ERR_PARAM); return PEX_OK; }
            g_rl78.data_cmd = cmd;
            g_rl78.cur_addr = sa;
            g_rl78.end_addr = ea;
            sim_push_st1(RL78_ST_ACK);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_CHECKSUM && dlen == 7u) {
            uint32_t sa = sim_u24(&p[0]), ea = sim_u24(&p[3]);
            uint8_t *fp = rl78_flash_ptr(sa, ea - sa + 1u);
            if (!fp) { sim_push_st1(RL78_ST_ERR_PARAM); return PEX_OK; }
            uint16_t cs = rl78_data_checksum16(fp, ea - sa + 1u);
            sim_push_st1(RL78_ST_ACK);
            uint8_t cb[2] = { (uint8_t)(cs & 0xFFu), (uint8_t)(cs >> 8) };
            sim_push_stx(cb, 2u);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_SECURITY_GET && dlen == 1u) {
            sim_push_st1(RL78_ST_ACK);
            sim_push_stx(g_rl78.sec, 8u);
            return PEX_OK;
        }
        if (cmd == RL78_CMD_SECURITY_SET && dlen == 1u) {
            g_rl78.data_cmd = RL78_CMD_SECURITY_SET;
            sim_push_st1(RL78_ST_ACK);
            return PEX_OK;
        }
        sim_push_st1(RL78_ST_ERR_COMMAND);
        return PEX_OK;
    }

    if (hdr == RL78_STX) {
        const uint8_t *d = buf + 2;
        if (g_rl78.data_cmd == RL78_CMD_PROGRAMMING) {
            uint8_t *fp = rl78_flash_ptr(g_rl78.cur_addr, (uint32_t)dlen);
            if (!fp) { sim_push_st2(RL78_ST_ACK, RL78_ST_ERR_WRITE); return PEX_OK; }
            for (size_t i = 0; i < dlen; i++) { fp[i] &= d[i]; }
            g_rl78.cur_addr += (uint32_t)dlen;
            sim_push_st2(RL78_ST_ACK, RL78_ST_ACK);
            if (term == RL78_ETX) {
                sim_push_st1(RL78_ST_ACK);
                g_rl78.data_cmd = 0u;
            }
            return PEX_OK;
        }
        if (g_rl78.data_cmd == RL78_CMD_VERIFY) {
            uint8_t *fp = rl78_flash_ptr(g_rl78.cur_addr, (uint32_t)dlen);
            int ok = fp && memcmp(fp, d, dlen) == 0;
            g_rl78.cur_addr += (uint32_t)dlen;
            sim_push_st2(RL78_ST_ACK, ok ? RL78_ST_ACK : RL78_ST_ERR_VERIFY);
            if (term == RL78_ETX) { g_rl78.data_cmd = 0u; }
            return PEX_OK;
        }
        if (g_rl78.data_cmd == RL78_CMD_SECURITY_SET && dlen == 8u) {
            memcpy(g_rl78.sec, d, 8u);
            g_rl78.data_cmd = 0u;
            sim_push_st1(RL78_ST_ACK);
            return PEX_OK;
        }
    }
    sim_push_st1(RL78_ST_ERR_COMMAND);
    return PEX_OK;
}

static int sim_rx(uint8_t *buf, size_t len, uint32_t timeout_ms) {
    (void)timeout_ms;
    size_t avail = g_rl78.rx_tail - g_rl78.rx_head;
    if (avail == 0u) { return PEX_EAGAIN; }
    size_t take = len < avail ? len : avail;
    memcpy(buf, g_rl78.rxq + g_rl78.rx_head, take);
    g_rl78.rx_head += take;
    if (g_rl78.rx_head == g_rl78.rx_tail) { g_rl78.rx_head = g_rl78.rx_tail = 0; }
    return (int)take;
}

static const rl78_phy_ops_t k_sim_phy = {
    .name       = "sim",
    .enter_mode = sim_enter_mode,
    .set_baud   = sim_set_baud,
    .reset_run  = sim_reset_run,
    .deinit     = sim_deinit,
    .tx         = sim_tx,
    .rx         = sim_rx,
    .rx_flush   = sim_rx_flush,
};

static int call_op(const char *name, const char *params, char *reply, size_t cap) {
    for (int i = 0; i < g_nops; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params, reply, cap);
        }
    }
    return PEX_ENOENT;
}

static uint32_t tar_add(uint8_t *tar, uint32_t off, const char *name, const void *data, uint32_t sz) {
    uint8_t *h = tar + off;
    memset(h, 0, 512u);
    snprintf((char *)h, 100, "%s", name);
    snprintf((char *)h + 100, 8, "0000644");
    snprintf((char *)h + 124, 12, "%011o", (unsigned)sz);
    h[156] = '0';
    memcpy(h + 257, "ustar", 5);
    h[263] = '0'; h[264] = '0';
    memset(h + 148, ' ', 8);
    uint32_t csum = 0;
    for (int i = 0; i < 512; i++) { csum += h[i]; }
    snprintf((char *)h + 148, 7, "%06o", (unsigned)csum);
    memcpy(tar + off + 512u, data, sz);
    uint32_t blocks = (sz + 511u) / 512u;
    return off + 512u + blocks * 512u;
}

int main(void) {
    char reply[1024];

    /* 1. Verify 20-word PIO program encodings */
    expect(rl78_pio_prog_words[0] == 0xE020u, "PIO[0] = set x, 0");
    expect(rl78_pio_prog_words[3] == 0x006Eu, "PIO[3] = jmp !y, 14");
    expect(rl78_pio_prog_words[9] == 0x0048u, "PIO[9] = jmp x--, 8");
    expect(rl78_pio_prog_words[14] == 0x00C1u, "PIO[14] = jmp pin, 1");
    expect(rl78_pio_prog_words[17] == 0x0050u, "PIO[17] = jmp x--, 16");
    expect(rl78_pio_prog_words[19] == 0x20A0u, "PIO[19] = wait 1 pin 0");

    /* 2. Init & start module with simulated RL78/L13 PHY */
    rl78_sim_reset_hw();
    rl78_set_phy_override(&k_sim_phy);
    expect(pex_main(NULL, PEX_INIT, NULL) == PEX_OK, "PEX_INIT ok");
    expect(pex_main(NULL, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN ok");

    /* 3. Connect at 500 kbps, 3.3V -> checks 0x3A + 0x9A + 0x00 + 0xC0 */
    int rc = call_op("rl78.ctl", "{\"action\":\"connect\",\"tool0\":20,\"reset\":21,\"baud\":500000,\"vdd_mv\":3300}", reply, sizeof reply);
    expect(rc > 0, "rl78.ctl connect succeeded");
    expect(g_rl78.baud == 500000u && g_rl78.vdd_code == 33u, "negotiated 500 kbps and 3.3V");
    expect(strstr(reply, "\"device_name\":\"R5F10WMG\"") != NULL, "parsed RL78/L13 device_name R5F10WMG");
    expect(strstr(reply, "\"code_flash_size\":131072") != NULL, "parsed 128 KiB code flash");
    expect(strstr(reply, "\"data_flash_size\":4096") != NULL, "parsed 4 KiB data flash");

    /* 4. Blank check, erase, base64 write_chunk & verify_chunk */
    rc = call_op("rl78.flash", "{\"action\":\"blank_check\",\"addr\":0,\"size\":1024}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"blank\":true") != NULL, "initial block 0 is blank");

    /* "ABCD" in base64 = "QUJDRA==" */
    rc = call_op("rl78.flash", "{\"action\":\"write_chunk\",\"addr\":\"0x00000\",\"b64\":\"QUJDRA==\"}", reply, sizeof reply);
    expect(rc > 0 && memcmp(g_rl78.code_flash, "ABCD", 4) == 0, "write_chunk programmed ABCD");
    rc = call_op("rl78.flash", "{\"action\":\"verify_chunk\",\"addr\":0,\"b64\":\"QUJDRA==\"}", reply, sizeof reply);
    expect(rc > 0, "verify_chunk matched ABCD");
    rc = call_op("rl78.flash", "{\"action\":\"verify_chunk\",\"addr\":0,\"b64\":\"QUJDRQ==\"}", reply, sizeof reply);
    expect(rc == PEX_ECRC, "verify_chunk detected mismatch (PEX_ECRC)");

    rc = call_op("rl78.flash", "{\"action\":\"blank_check\",\"addr\":0,\"size\":1024}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"blank\":false") != NULL, "block 0 now non-blank");

    rc = call_op("rl78.flash", "{\"action\":\"erase\",\"addr\":0,\"size\":1024}", reply, sizeof reply);
    expect(rc > 0 && g_rl78.code_flash[0] == 0xFFu, "block erase cleared block 0");

    /* 5. Security get / set (confirm:true guard) */
    rc = call_op("rl78.ctl", "{\"action\":\"security_get\"}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"flags\":255") != NULL, "security_get returned unlocked flags 0xFF");
    rc = call_op("rl78.ctl", "{\"action\":\"security_set\",\"hex\":\"fe0300007f000000\"}", reply, sizeof reply);
    expect(rc < 0 && g_rl78.sec[0] == 0xFFu, "security_set refused without confirm:true");
    rc = call_op("rl78.ctl", "{\"action\":\"security_set\",\"confirm\":true,\"hex\":\"fe0300007f000000\"}", reply, sizeof reply);
    expect(rc > 0 && g_rl78.sec[0] == 0xFEu, "security_set succeeded with confirm:true");

    /* 6. Multi-segment autonomous .tar flash (1536B code flash + 512B data flash + checksums + reset_run) */
    uint8_t code_img[1536], data_img[512];
    for (size_t i = 0; i < sizeof code_img; i++) { code_img[i] = (uint8_t)((i * 37u) ^ 0x5Au); }
    for (size_t i = 0; i < sizeof data_img; i++) { data_img[i] = (uint8_t)((i * 13u) + 0x11u); }
    uint16_t code_cs = rl78_data_checksum16(code_img, sizeof code_img);
    uint16_t data_cs = rl78_data_checksum16(data_img, sizeof data_img);

    char manifest[256];
    snprintf(manifest, sizeof manifest,
             "{\"target\":\"rl78_l13\",\"segments\":["
             "{\"file\":\"code.bin\",\"addr\":\"0x00000\",\"checksum\":\"0x%04x\"},"
             "{\"file\":\"data.bin\",\"addr\":\"0x0f1000\",\"checksum\":\"0x%04x\"}"
             "]}", (unsigned)code_cs, (unsigned)data_cs);

    static uint8_t tar[8192];
    memset(tar, 0, sizeof tar);
    uint32_t toff = 0;
    toff = tar_add(tar, toff, "manifest.json", manifest, (uint32_t)strlen(manifest));
    toff = tar_add(tar, toff, "code.bin", code_img, sizeof code_img);
    toff = tar_add(tar, toff, "data.bin", data_img, sizeof data_img);
    toff += 1024u;
    reg_file("lfs:/rl78_app.tar", tar, toff);

    g_nevts = 0;
    rc = call_op("rl78.flash", "{\"action\":\"start\",\"path\":\"lfs:/rl78_app.tar\",\"erase\":true,\"verify\":true,\"reset_run\":true}", reply, sizeof reply);
    expect(rc > 0 && strstr(reply, "\"started\":true") != NULL, "started 2-segment .tar flash job");
    pump_tasks(200);

    expect(memcmp(g_rl78.code_flash, code_img, sizeof code_img) == 0, "code flash programmed bit-exact (multi-frame ETB/ETX)");
    expect(memcmp(g_rl78.data_flash, data_img, sizeof data_img) == 0, "data flash 0xF1000 programmed bit-exact");
    expect(g_rl78.reset_run_calls == 1, "reset_run executed at end of .tar flash");

    int saw_done_ok = 0;
    for (int i = 0; i < g_nevts; i++) {
        if (strcmp(g_evts[i].topic, "rl78.done") == 0 && strstr(g_evts[i].json, "\"ok\":true") != NULL) {
            saw_done_ok = 1;
        }
    }
    expect(saw_done_ok, "emitted rl78.done with ok:true");

    /* 7. Clean teardown */
    expect(pex_main(NULL, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP ok");

    /* 8. Portable GPIO bit-bang PHY (rl78_phy_gpio) waveform & lifecycle tests */
    {
        rl78_phy_cfg_t gcfg = { .tool0_pin = 4u, .reset_pin = 5, .baud = 500000u, .reset_od = 1u };
        sim_gpio_reset(gcfg.tool0_pin);
        expect(strcmp(rl78_phy_gpio.name, "gpio") == 0, "rl78_phy_gpio name is gpio");
        expect(rl78_phy_gpio.enter_mode(&gcfg) == PEX_OK, "gpio enter_mode succeeded");
        expect(g_gpio.claimed[4] && !g_gpio.dir_out[4] && g_gpio.pull_up[4], "TOOL0 idle input+pullup after enter_mode");
        expect(g_gpio.claimed[5] && !g_gpio.dir_out[5], "RESET released open-drain after enter_mode");

        /* Baud validation */
        expect(rl78_phy_gpio.set_baud(9600u) == PEX_EINVAL, "gpio set_baud rejects 9600");
        expect(rl78_phy_gpio.set_baud(115200u) == PEX_OK, "gpio set_baud accepts 115200");
        expect(rl78_phy_gpio.set_baud(250000u) == PEX_OK, "gpio set_baud accepts 250000");
        expect(rl78_phy_gpio.set_baud(500000u) == PEX_OK, "gpio set_baud accepts 500000");
        expect(rl78_phy_gpio.set_baud(1000000u) == PEX_OK, "gpio set_baud accepts 1000000");

        /* TX 8N2 waveform verification at 115200 bps (2 bytes: 0x3A, 0x01) */
        expect(rl78_phy_gpio.set_baud(115200u) == PEX_OK, "gpio set_baud back to 115200");
        uint8_t tx_bytes[2] = { 0x3Au, 0x01u };
        g_gpio.tx_n = 0;
        g_gpio.record_tx = 1;
        expect(rl78_phy_gpio.tx(tx_bytes, 2u) == PEX_OK, "gpio tx 2 bytes ok");
        g_gpio.record_tx = 0;
        expect(!g_gpio.dir_out[4], "TOOL0 released back to input immediately after tx");
        /* Byte 0: 1 start + 8 data + 2 stop = 11 segs; Byte 1: 1 start + 8 data + 1 active stop = 10 segs */
        expect(g_gpio.tx_n == 21u, "gpio tx emitted 11 + 10 bit segments (8N2 + turnaround release)");
        uint8_t dec0 = 0u, dec1 = 0u;
        expect(g_gpio.tx_segs[0].level == 0 && g_gpio.tx_segs[0].dur_ns == 8680u, "byte 0 start bit LOW 8680ns");
        for (int b = 0; b < 8; b++) {
            if (g_gpio.tx_segs[1 + b].level) { dec0 |= (uint8_t)(1u << b); }
        }
        expect(dec0 == 0x3Au, "byte 0 LSB-first decoded as 0x3A");
        expect(g_gpio.tx_segs[9].level == 1 && g_gpio.tx_segs[10].level == 1, "byte 0 has 2 HIGH stop bits");
        expect(g_gpio.tx_segs[11].level == 0, "byte 1 start bit LOW");
        for (int b = 0; b < 8; b++) {
            if (g_gpio.tx_segs[12 + b].level) { dec1 |= (uint8_t)(1u << b); }
        }
        expect(dec1 == 0x01u, "byte 1 LSB-first decoded as 0x01");
        expect(g_gpio.tx_segs[20].level == 1, "byte 1 active stop bit HIGH");

        /* RX 8N1 waveform verification at 500000 bps with start-bit glitch + bit7==0 bytes */
        expect(rl78_phy_gpio.set_baud(500000u) == PEX_OK, "gpio set_baud 500000 for rx");
        uint32_t bit_ns = 2000u;
        g_gpio.rx_n = 0;
        g_gpio.sim_ns = 0;
        /* Idle HIGH, then a brief 300 ns glitch LOW (must be ignored), then idle HIGH, then 5 bytes */
        g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ 1, 1000u };
        g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ 0, 300u };
        g_gpio.rx_segs[g_gpio.rx_n++] = (gpio_seg_t){ 1, 1500u };
        uint8_t want_rx[5] = { 0x02u, 0x01u, 0x06u, 0x55u, 0x03u };
        for (size_t i = 0; i < 5u; i++) { sim_gpio_rx_push_byte(want_rx[i], bit_ns); }
        g_gpio.rx_active = 1;
        uint8_t got_rx[5] = { 0 };
        expect(rl78_phy_gpio.rx(got_rx, 5u, 50u) == 5, "gpio rx read 5 bytes after glitch");
        expect(memcmp(got_rx, want_rx, 5u) == 0, "gpio rx decoded bytes match (including bit7==0 back-to-back)");
        g_gpio.rx_active = 0;

        /* reset_run & deinit release pins cleanly */
        expect(rl78_phy_gpio.reset_run(&gcfg) == PEX_OK, "gpio reset_run ok");
        expect(!g_gpio.claimed[4], "gpio reset_run released TOOL0");
        rl78_phy_gpio.deinit();
        expect(!g_gpio.claimed[4] && !g_gpio.claimed[5], "gpio deinit released all pins");
    }

    /* 9. Dynamic PHY selection (PIO preferred on RP2, GPIO fallback on ESP32-C5/C6, explicit override) */
    {
        rl78_set_phy_override(NULL);
        expect(pex_main(NULL, PEX_INIT, NULL) == PEX_OK, "PEX_INIT ok (dynamic PHY)");
        expect(pex_main(NULL, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN ok (dynamic PHY)");

        /* Both PIO and GPIO available -> defaults to pio */
        g_has_pio = 1; g_has_gpio = 1;
        rc = call_op("rl78.ctl", "{\"action\":\"info\"}", reply, sizeof reply);
        expect(rc > 0 && strstr(reply, "\"phy\":\"pio\"") != NULL, "auto-select prefers pio when available");

        /* Only GPIO available (ESP32-C5/C6) -> falls back to gpio */
        g_has_pio = 0; g_has_gpio = 1;
        rc = call_op("rl78.ctl", "{\"action\":\"status\"}", reply, sizeof reply);
        expect(rc > 0 && strstr(reply, "\"phy\":\"gpio\"") != NULL, "auto-select falls back to gpio without PIO");

        /* Explicit phy:pio refused when PIO absent */
        rc = call_op("rl78.ctl", "{\"action\":\"connect\",\"phy\":\"pio\"}", reply, sizeof reply);
        expect(rc == PEX_ENOTSUP, "connect with phy:pio returns PEX_ENOTSUP when PIO absent");

        expect(pex_main(NULL, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP ok (dynamic PHY)");
    }

    if (g_fail) {
        fprintf(stderr, "rl78_unit_test: %d FAILED\n", g_fail);
        return 1;
    }
    printf("rl78_unit_test: all checks passed\n");
    return 0;
}
