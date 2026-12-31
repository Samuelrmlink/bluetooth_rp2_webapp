/*
 * Standalone host C unit & integration test suite for esp_flasher.pex.
 *
 * Includes:
 *  - Mock PEX host runtime (async PEX_EPENDING SD FS, scheduler, bus, PIO/GPIO)
 *  - Mock Espressif ROM SLIP bootloader (SYNC, SPI_ATTACH, CHANGE_BAUDRATE,
 *    FLASH_BEGIN/DATA/END, FLASH_DEFL_BEGIN/DATA/END, SPI_FLASH_MD5)
 *  - Unit tests: SLIP codec, XOR checksum, RFC 1321 MD5, PIO clkdiv & lifecycle
 *  - Integration tests:
 *      1. Happy-path autonomous update (active->prev backup, 921600 flash, MD5,
 *         c6.quiesce/c6.health handoff, promote update->active)
 *      2. Health-check timeout -> automatic rollback reflashes prev.bin, verifies
 *         prev.bin MD5, renames bad update.bin -> failed.bin, emits rolled_back
 *      3. Boot-time recovery when state.json left in "testing" -> auto rollback
 *      4. MD5 mismatch -> auto rollback, baudrate fallback (921600 -> 460800),
 *         compressed .z (FLASH_DEFL_*), explicit confirm & status RPCs
 */
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pex.h"
#include "esp_flasher.h"
#include "esp_md5.h"
#include "esp_slip.h"
#include "pio_uart.h"

/* Satisfy PEX weak import GOT probes in host test binary */
void *__pex_got_pex_bus_call           = (void *)1;
void *__pex_got_pex_bus_declare_events = (void *)1;
void *__pex_got_pex_pio_load           = (void *)1;
void *__pex_got_pex_pio_pins         = (void *)1;
void *__pex_got_pex_pio_init         = (void *)1;
void *__pex_got_pex_pio_enable       = (void *)1;
void *__pex_got_pex_pio_put          = (void *)1;
void *__pex_got_pex_pio_get          = (void *)1;
void *__pex_got_pex_pio_levels       = (void *)1;
void *__pex_got_pex_pio_release      = (void *)1;
void *__pex_got_pex_pio_dma_rx       = (void *)1;
void *__pex_got_pex_pio_dma_rx_head  = (void *)1;
void *__pex_got_pex_pio_dma_rx_stop  = (void *)1;
void *__pex_got_pex_board_cpu_hz     = (void *)1;
void *__pex_got_pex_gpio_claim       = (void *)1;
void *__pex_got_pex_gpio_release     = (void *)1;
void *__pex_got_pex_gpio_dir         = (void *)1;
void *__pex_got_pex_gpio_put         = (void *)1;
void *__pex_got_pex_gpio_delay_ns    = (void *)1;

static int g_checks = 0;
static int g_fails  = 0;

static void check(int cond, const char *msg) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_fails++;
    }
}

/* ============================================================================
 * Mock PEX Host Runtime (clock, scheduler, bus, async SD FS, PIO/GPIO)
 * ==========================================================================*/
static uint32_t g_now_ms = 1000u;

uint32_t pex_ms(void) { return g_now_ms; }
uint64_t pex_us(void) { return (uint64_t)g_now_ms * 1000ULL; }

uint32_t pex_has(uint32_t group) {
    (void)group;
    return (1u << 16) | 4u;
}

uint32_t pex_board_cpu_hz(void) { return 150000000u; }

int pex_snprintf(char *dst, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    return r;
}

void pex_log(int level, const char *fmt, ...) {
    (void)level; (void)fmt;
}

void *pex_alloc_ex(size_t size, uint32_t flags) {
    size_t align = 8u;
    uint32_t req = flags & ~PEX_MEM_DMA;
    if (req >= 32u) { align = req; }
    else if (flags & PEX_MEM_DMA) { align = 32u; }
    void *p = NULL;
    if (posix_memalign(&p, align, size) != 0) { return NULL; }
    return p;
}

void pex_free(void *p) { free(p); }

/* ---- Mock Scheduler ------------------------------------------------------- */
typedef struct {
    int         used;
    int         id;
    uint32_t    period;
    uint32_t    next_ms;
    pex_task_fn fn;
    void       *arg;
} mock_task_t;

static mock_task_t g_tasks[8];
static int g_next_tid = 1;

int pex_sched_every(uint32_t period_ms, pex_task_fn fn, void *arg) {
    for (int i = 0; i < 8; i++) {
        if (!g_tasks[i].used) {
            g_tasks[i].used    = 1;
            g_tasks[i].id      = g_next_tid++;
            g_tasks[i].period  = period_ms ? period_ms : 1u;
            g_tasks[i].next_ms = g_now_ms + g_tasks[i].period;
            g_tasks[i].fn      = fn;
            g_tasks[i].arg     = arg;
            return g_tasks[i].id;
        }
    }
    return PEX_ENOMEM;
}

int pex_sched_cancel(int id) {
    for (int i = 0; i < 8; i++) {
        if (g_tasks[i].used && g_tasks[i].id == id) {
            g_tasks[i].used = 0;
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

/* ---- Mock Bus Ops, Events, and C6 Driver Handoff -------------------------- */
typedef struct {
    char      name[48];
    pex_op_fn fn;
    void     *arg;
} mock_op_t;

static mock_op_t g_ops[16];

typedef struct {
    char topic[48];
    char json[320];
} mock_evt_t;

static mock_evt_t g_evts[128];
static int        g_evt_count = 0;

static int g_c6_quiesced = 0;
static int g_c6_quiesce_calls = 0;
static int g_c6_health_calls = 0;
static int g_c6_health_ok_after = 0; /* >0: ok on call >= N; -1: always fail */
static int g_c6_crash_loop = 0;      /* >0: regress uptime_ms every N ok polls */
static uint32_t g_c6_boot_ms = 0u;

static void bus_reset(void) {
    memset(g_ops, 0, sizeof(g_ops));
    memset(g_evts, 0, sizeof(g_evts));
    g_evt_count = 0;
    g_c6_quiesced = 0;
    g_c6_quiesce_calls = 0;
    g_c6_health_calls = 0;
    g_c6_health_ok_after = 1;
    g_c6_crash_loop = 0;
    g_c6_boot_ms = g_now_ms;
}

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    for (int i = 0; i < 16; i++) {
        if (!g_ops[i].fn || strcmp(g_ops[i].name, name) == 0) {
            snprintf(g_ops[i].name, sizeof(g_ops[i].name), "%s", name);
            g_ops[i].fn = fn;
            g_ops[i].arg = arg;
            return PEX_OK;
        }
    }
    return PEX_ENOMEM;
}

int pex_bus_op_remove(const char *name) {
    for (int i = 0; i < 16; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            memset(&g_ops[i], 0, sizeof(g_ops[i]));
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

static int call_registered_op(const char *name, const char *params, char *reply, size_t cap) {
    for (int i = 0; i < 16; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params ? params : "{}", reply, cap);
        }
    }
    return PEX_ENOENT;
}

int pex_bus_emit(const char *topic, const char *json) {
    if (g_evt_count < 128) {
        snprintf(g_evts[g_evt_count].topic, sizeof(g_evts[0].topic), "%s", topic);
        snprintf(g_evts[g_evt_count].json, sizeof(g_evts[0].json), "%s", json ? json : "");
        g_evt_count++;
    }
    return PEX_OK;
}

int pex_bus_declare_events(const pex_ev_desc_t *evs, uint32_t count) {
    (void)evs; (void)count;
    return PEX_OK;
}

static int has_event(const char *topic, const char *substr) {
    for (int i = 0; i < g_evt_count; i++) {
        if (strcmp(g_evts[i].topic, topic) == 0 && strstr(g_evts[i].json, substr) != NULL) {
            return 1;
        }
    }
    return 0;
}

int pex_bus_call(const char *op, const char *params_json, char *reply, size_t cap) {
    if (strcmp(op, "c6.quiesce") == 0) {
        g_c6_quiesce_calls++;
        int hold = 0;
        if (pex_json_bool(params_json, "hold", &hold)) {
            g_c6_quiesced = hold;
        }
        return snprintf(reply, cap, "{\"quiesced\":%s}", g_c6_quiesced ? "true" : "false");
    }
    if (strcmp(op, "c6.health") == 0) {
        g_c6_health_calls++;
        int ok = (g_c6_health_ok_after > 0 && g_c6_health_calls >= g_c6_health_ok_after);
        uint32_t up = (g_now_ms >= g_c6_boot_ms) ? (g_now_ms - g_c6_boot_ms) : 0u;
        if (ok && g_c6_crash_loop > 0 && (g_c6_health_calls % g_c6_crash_loop) == 0) {
            /* Simulate a C6 reboot / watchdog crash loop */
            g_c6_boot_ms = g_now_ms;
            up = 50u;
        }
        return snprintf(reply, cap,
                        "{\"ok\":%s,\"wifi_up\":%s,\"ble_up\":%s,\"hci_ok\":%s,\"uptime_ms\":%u}",
                        ok ? "true" : "false", ok ? "true" : "false",
                        ok ? "true" : "false", ok ? "true" : "false",
                        (unsigned)up);
    }
    return PEX_ENOENT;
}

/* ---- Mock Async SD Filesystem (returns PEX_EPENDING like real sd:/) ------- */
#define MOCK_FS_MAX_FILES 16
#define MOCK_FS_MAX_DATA  32768u

typedef struct {
    int      used;
    char     path[128];
    uint8_t  data[MOCK_FS_MAX_DATA];
    uint32_t size;
} mock_file_t;

typedef struct {
    int      used;
    int      file_idx;
    uint32_t pos;
    int      mode;
} mock_fd_t;

typedef struct {
    int       pending;
    pex_fs_cb cb;
    void     *arg;
    int       rc;
} mock_fs_async_t;

static mock_file_t     g_fs_files[MOCK_FS_MAX_FILES];
static mock_fd_t       g_fs_fds[4];
static mock_fs_async_t g_fs_pend;
static int             g_fs_async_mode = 1; /* 1 = async PEX_EPENDING */

static void mock_fs_reset(void) {
    memset(g_fs_files, 0, sizeof(g_fs_files));
    memset(g_fs_fds, 0, sizeof(g_fs_fds));
    memset(&g_fs_pend, 0, sizeof(g_fs_pend));
}

static int mock_fs_find(const char *path) {
    for (int i = 0; i < MOCK_FS_MAX_FILES; i++) {
        if (g_fs_files[i].used && strcmp(g_fs_files[i].path, path) == 0) { return i; }
    }
    return -1;
}

static void mock_fs_put(const char *path, const void *data, uint32_t size) {
    int idx = mock_fs_find(path);
    if (idx < 0) {
        for (int i = 0; i < MOCK_FS_MAX_FILES; i++) {
            if (!g_fs_files[i].used) { idx = i; break; }
        }
    }
    assert(idx >= 0 && size <= MOCK_FS_MAX_DATA);
    g_fs_files[idx].used = 1;
    snprintf(g_fs_files[idx].path, sizeof(g_fs_files[idx].path), "%s", path);
    if (size > 0u) { memcpy(g_fs_files[idx].data, data, size); }
    g_fs_files[idx].size = size;
}

static const mock_file_t *mock_fs_get(const char *path) {
    int idx = mock_fs_find(path);
    return idx >= 0 ? &g_fs_files[idx] : NULL;
}

static int mock_fs_deliver(int rc, pex_fs_cb cb, void *arg) {
    if (g_fs_async_mode && cb) {
        assert(!g_fs_pend.pending);
        g_fs_pend.pending = 1;
        g_fs_pend.cb = cb;
        g_fs_pend.arg = arg;
        g_fs_pend.rc = rc;
        return PEX_EPENDING;
    }
    return rc;
}

static void mock_fs_poll(void) {
    if (g_fs_pend.pending) {
        pex_fs_cb cb = g_fs_pend.cb;
        void *arg = g_fs_pend.arg;
        int rc = g_fs_pend.rc;
        g_fs_pend.pending = 0;
        cb(arg, rc);
    }
}

int pex_fs_media(pex_fs_media_t *out) {
    memset(out, 0, sizeof(*out));
    out->lfs_ok = 1;
    snprintf(out->sd_state, sizeof(out->sd_state), "ok");
    out->sd_free = 1000000000ULL;
    out->sd_total = 2000000000ULL;
    return PEX_OK;
}

int pex_fs_mkdir(const char *path, pex_fs_cb cb, void *arg) {
    (void)path;
    return mock_fs_deliver(PEX_OK, cb, arg);
}

int pex_fs_stat(const char *path, pex_fs_entry_t *out, pex_fs_cb cb, void *arg) {
    int idx = mock_fs_find(path);
    if (idx < 0) {
        return mock_fs_deliver(PEX_ENOENT, cb, arg);
    }
    if (out) {
        memset(out, 0, sizeof(*out));
        const char *slash = strrchr(path, '/');
        snprintf(out->name, sizeof(out->name), "%s", slash ? slash + 1 : path);
        out->is_dir = 0;
        out->size = g_fs_files[idx].size;
    }
    return mock_fs_deliver(PEX_OK, cb, arg);
}

int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    int fd = -1;
    for (int i = 0; i < 4; i++) {
        if (!g_fs_fds[i].used) { fd = i; break; }
    }
    if (fd < 0) { return mock_fs_deliver(PEX_ENOMEM, cb, arg); }

    int idx = mock_fs_find(path);
    if (mode == PEX_FS_READ) {
        if (idx < 0) { return mock_fs_deliver(PEX_ENOENT, cb, arg); }
    } else {
        if (idx < 0) {
            for (int i = 0; i < MOCK_FS_MAX_FILES; i++) {
                if (!g_fs_files[i].used) { idx = i; break; }
            }
            if (idx < 0) { return mock_fs_deliver(PEX_ENOMEM, cb, arg); }
            g_fs_files[idx].used = 1;
            snprintf(g_fs_files[idx].path, sizeof(g_fs_files[idx].path), "%s", path);
            g_fs_files[idx].size = 0u;
        }
        if (mode == PEX_FS_WRITE) {
            g_fs_files[idx].size = 0u;
        }
    }
    g_fs_fds[fd].used = 1;
    g_fs_fds[fd].file_idx = idx;
    g_fs_fds[fd].pos = (mode == PEX_FS_APPEND) ? g_fs_files[idx].size : 0u;
    g_fs_fds[fd].mode = mode;
    return mock_fs_deliver(fd, cb, arg);
}

int32_t pex_fs_size(int fd) {
    if (fd < 0 || fd >= 4 || !g_fs_fds[fd].used) { return PEX_EINVAL; }
    return (int32_t)g_fs_files[g_fs_fds[fd].file_idx].size;
}

int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= 4 || !g_fs_fds[fd].used) { return mock_fs_deliver(PEX_EINVAL, cb, arg); }
    mock_file_t *f = &g_fs_files[g_fs_fds[fd].file_idx];
    uint32_t rem = (g_fs_fds[fd].pos < f->size) ? (f->size - g_fs_fds[fd].pos) : 0u;
    /* Cap to 700 bytes per read in test to also exercise multi-read assembly! */
    uint32_t take = (n < rem) ? (uint32_t)n : rem;
    if (take > 700u) { take = 700u; }
    if (take > 0u) {
        memcpy(buf, f->data + g_fs_fds[fd].pos, take);
        g_fs_fds[fd].pos += take;
    }
    return mock_fs_deliver((int)take, cb, arg);
}

int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg) {
    if (fd < 0 || fd >= 4 || !g_fs_fds[fd].used) { return mock_fs_deliver(PEX_EINVAL, cb, arg); }
    mock_file_t *f = &g_fs_files[g_fs_fds[fd].file_idx];
    if (g_fs_fds[fd].pos + n > MOCK_FS_MAX_DATA) { return mock_fs_deliver(PEX_ENOSPC, cb, arg); }
    memcpy(f->data + g_fs_fds[fd].pos, buf, n);
    g_fs_fds[fd].pos += (uint32_t)n;
    if (g_fs_fds[fd].pos > f->size) { f->size = g_fs_fds[fd].pos; }
    return mock_fs_deliver((int)n, cb, arg);
}

int pex_fs_close(int fd) {
    if (fd < 0 || fd >= 4 || !g_fs_fds[fd].used) { return PEX_EINVAL; }
    g_fs_fds[fd].used = 0;
    return PEX_OK;
}

int pex_fs_remove(const char *path, pex_fs_cb cb, void *arg) {
    int idx = mock_fs_find(path);
    if (idx < 0) { return mock_fs_deliver(PEX_ENOENT, cb, arg); }
    g_fs_files[idx].used = 0;
    return mock_fs_deliver(PEX_OK, cb, arg);
}

int pex_fs_rename(const char *from, const char *to, pex_fs_cb cb, void *arg) {
    int idx = mock_fs_find(from);
    if (idx < 0) { return mock_fs_deliver(PEX_ENOENT, cb, arg); }
    if (mock_fs_find(to) >= 0) {
        /* Enforce FatFS semantics: rename fails if destination already exists */
        return mock_fs_deliver(PEX_EEXIST, cb, arg);
    }
    snprintf(g_fs_files[idx].path, sizeof(g_fs_files[idx].path), "%s", to);
    return mock_fs_deliver(PEX_OK, cb, arg);
}

/* ---- Mock PIO + GPIO host functions (for pio_uart.c lifecycle unit test) -- */
typedef struct {
    int       used;
    int       enabled;
    uint8_t   pin;
    uint32_t  clkdiv;
    uint32_t *dma_ring;
    uint32_t  dma_nwords;
    uint32_t  dma_head;
    int       dma_on;
    uint8_t   tx_cap[64];
    size_t    tx_len;
} mock_pio_sm_t;

static mock_pio_sm_t g_pio_sms[4];
static uint8_t       g_gpio_claimed[48];
static uint8_t       g_gpio_val[48];
static uint8_t       g_gpio_dir[48];

int pex_pio_load(const uint8_t *pins, size_t npins, const uint16_t *words, size_t nwords) {
    (void)words; (void)nwords;
    if (!pins || npins == 0u) { return PEX_EINVAL; }
    for (int i = 0; i < 4; i++) {
        if (!g_pio_sms[i].used) {
            memset(&g_pio_sms[i], 0, sizeof(g_pio_sms[i]));
            g_pio_sms[i].used = 1;
            g_pio_sms[i].pin = pins[0];
            return i + 1;
        }
    }
    return PEX_EBUSY;
}
int pex_pio_pins(int h, const pex_pio_pins_cfg_t *cfg) { (void)h; (void)cfg; return PEX_OK; }
int pex_pio_init(int h, const pex_pio_cfg_t *cfg) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].used) { return PEX_EINVAL; }
    g_pio_sms[h - 1].clkdiv = cfg->clkdiv;
    return PEX_OK;
}
int pex_pio_enable(int h, int on) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].used) { return PEX_EINVAL; }
    g_pio_sms[h - 1].enabled = on ? 1 : 0;
    return PEX_OK;
}
int pex_pio_put(int h, uint32_t word) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].used) { return PEX_EINVAL; }
    mock_pio_sm_t *s = &g_pio_sms[h - 1];
    if (s->tx_len < sizeof(s->tx_cap)) { s->tx_cap[s->tx_len++] = (uint8_t)word; }
    return PEX_OK;
}
int pex_pio_get(int h, uint32_t *word) { (void)h; (void)word; return PEX_EAGAIN; }
int pex_pio_levels(int h, uint32_t *tx, uint32_t *rx) {
    (void)h;
    if (tx) { *tx = 0u; }
    if (rx) { *rx = 0u; }
    return PEX_OK;
}
int pex_pio_release(int h) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].used) { return PEX_EINVAL; }
    g_pio_sms[h - 1].used = 0;
    g_pio_sms[h - 1].dma_on = 0;
    return PEX_OK;
}
int pex_pio_dma_rx(int h, uint32_t *buf, uint32_t nwords) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].used) { return PEX_EINVAL; }
    uintptr_t bytes = (uintptr_t)nwords * 4u;
    if (((uintptr_t)buf & (bytes - 1u)) != 0u) { return PEX_EINVAL; }
    g_pio_sms[h - 1].dma_ring = buf;
    g_pio_sms[h - 1].dma_nwords = nwords;
    g_pio_sms[h - 1].dma_head = 0u;
    g_pio_sms[h - 1].dma_on = 1;
    return PEX_OK;
}
int pex_pio_dma_rx_head(int h, uint32_t *head) {
    if (h < 1 || h > 4 || !g_pio_sms[h - 1].dma_on) { return PEX_EINVAL; }
    *head = g_pio_sms[h - 1].dma_head;
    return PEX_OK;
}
int pex_pio_dma_rx_stop(int h) {
    if (h < 1 || h > 4) { return PEX_EINVAL; }
    g_pio_sms[h - 1].dma_on = 0;
    return PEX_OK;
}
int pex_gpio_claim(uint8_t pin, uint32_t flags) {
    if (pin >= 48u || g_gpio_claimed[pin]) { return PEX_EBUSY; }
    g_gpio_claimed[pin] = 1u;
    g_gpio_dir[pin] = (flags & PEX_GPIO_OUT) ? 1u : 0u;
    g_gpio_val[pin] = (flags & PEX_GPIO_INIT_HIGH) ? 1u : 0u;
    return PEX_OK;
}
int pex_gpio_release(uint8_t pin) {
    if (pin >= 48u || !g_gpio_claimed[pin]) { return PEX_EINVAL; }
    g_gpio_claimed[pin] = 0u;
    return PEX_OK;
}
int pex_gpio_dir(uint8_t pin, int out) {
    if (pin >= 48u || !g_gpio_claimed[pin]) { return PEX_EINVAL; }
    g_gpio_dir[pin] = out ? 1u : 0u;
    return PEX_OK;
}
int pex_gpio_put(uint8_t pin, int val) {
    if (pin >= 48u || !g_gpio_claimed[pin]) { return PEX_EINVAL; }
    g_gpio_val[pin] = val ? 1u : 0u;
    return PEX_OK;
}
void pex_gpio_delay_ns(uint32_t ns) { (void)ns; }

/* ============================================================================
 * Mock Espressif ESP32-C6 ROM SLIP Bootloader over Virtual PIO UART
 * ==========================================================================*/
#define MOCK_FLASH_SIZE 32768u

typedef struct {
    int            is_open;
    uint32_t       host_baud;
    uint32_t       rom_baud;
    int            boot_pin_lvl;
    int            rst_pin_lvl;
    int            in_bootloader;
    int            spi_attached;
    int            normal_resets;
    int            seen_quiesce_violation;

    /* Fault injection knobs */
    int            corrupt_flash_once;
    uint32_t       reject_baud;         /* reject exact baud or >= reject_baud_min */
    uint32_t       reject_baud_min;
    uint32_t       reject_block_over;   /* reject FLASH_BEGIN/DATA with block_size > this */
    int            defl_cmd_count;
    uint8_t        defl_expand_buf[MOCK_FLASH_SIZE];
    uint32_t       defl_expand_len;

    /* Active flash transaction state */
    uint32_t       fl_offset;
    uint32_t       fl_size;
    uint32_t       fl_block_size;
    uint32_t       fl_next_seq;
    int            fl_defl_mode;

    /* Simulated ESP32-C6 SPI flash */
    uint8_t        flash[MOCK_FLASH_SIZE];

    /* Host RX queue (ROM -> Host) */
    uint8_t        rx_q[4096];
    size_t         rx_head;
    size_t         rx_tail;

    /* ROM SLIP decoder (Host -> ROM) */
    esp_slip_dec_t dec;
    uint8_t        pkt_buf[4224];

    /* Stats */
    uint32_t       last_flash_baud;
    uint32_t       last_flash_block_size;
    int            md5_checks;
} mock_rom_t;

static mock_rom_t g_rom;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void rom_reset(void) {
    memset(&g_rom, 0, sizeof(g_rom));
    memset(g_rom.flash, 0xFF, sizeof(g_rom.flash));
    g_rom.boot_pin_lvl = 1;
    g_rom.rst_pin_lvl  = 1;
    esp_slip_dec_init(&g_rom.dec, g_rom.pkt_buf, sizeof(g_rom.pkt_buf));
}

static void rom_push_rx(const uint8_t *data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t next = (g_rom.rx_head + 1u) % sizeof(g_rom.rx_q);
        if (next != g_rom.rx_tail) {
            g_rom.rx_q[g_rom.rx_head] = data[i];
            g_rom.rx_head = next;
        }
    }
}

static void rom_send_resp(uint8_t op, uint32_t val, const uint8_t *data, size_t data_len,
                          uint8_t status, uint8_t err) {
    uint8_t raw[128];
    uint16_t body_sz = (uint16_t)(data_len + 4u);
    raw[0] = ESP_DIR_RESP;
    raw[1] = op;
    wr16(raw + 2, body_sz);
    wr32(raw + 4, val);
    if (data_len > 0u) { memcpy(raw + 8, data, data_len); }
    raw[8 + data_len + 0] = status;
    raw[8 + data_len + 1] = err;
    raw[8 + data_len + 2] = 0u;
    raw[8 + data_len + 3] = 0u;

    uint8_t enc[280];
    int elen = esp_slip_encode(raw, 8u + body_sz, enc, sizeof(enc));
    assert(elen > 0);
    rom_push_rx(enc, (size_t)elen);
}

static void rom_handle_packet(const uint8_t *pkt, size_t len) {
    if (!g_rom.in_bootloader || g_rom.host_baud != g_rom.rom_baud) {
        return; /* baud mismatch or not in ROM bootloader: drop silently */
    }
    if (len < 8u || pkt[0] != ESP_DIR_REQ) { return; }
    uint8_t  op    = pkt[1];
    uint16_t plen  = rd16(pkt + 2);
    uint32_t cksum = rd32(pkt + 4);
    if (8u + plen > len) { return; }
    const uint8_t *pay = pkt + 8;

    switch (op) {
    case ESP_CMD_SYNC:
        /* Real ESP32-C6 ROM replies with 8 SYNC responses */
        for (int i = 0; i < 8; i++) {
            rom_send_resp(ESP_CMD_SYNC, 0x07071220u, NULL, 0u, 0u, 0u);
        }
        break;

    case ESP_CMD_SPI_ATTACH:
        if (plen != 8u) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u);
            break;
        }
        for (int i = 0; i < 8; i++) {
            if (pay[i] != 0u) { rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u); return; }
        }
        g_rom.spi_attached = 1;
        rom_send_resp(op, 0u, NULL, 0u, 0u, 0u);
        break;

    case ESP_CMD_CHANGE_BAUDRATE: {
        if (plen != 8u) { rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u); break; }
        uint32_t new_baud = rd32(pay);
        rom_send_resp(op, 0u, NULL, 0u, 0u, 0u);
        /* Simulate framing failure at rejected baud by switching ROM to wrong rate */
        if ((g_rom.reject_baud && new_baud == g_rom.reject_baud) ||
            (g_rom.reject_baud_min && new_baud >= g_rom.reject_baud_min)) {
            g_rom.rom_baud = new_baud + 12345u;
        } else {
            g_rom.rom_baud = new_baud;
        }
        break;
    }

    case ESP_CMD_FLASH_BEGIN:
    case ESP_CMD_FLASH_DEFL_BEGIN: {
        if (!g_rom.spi_attached || plen != 20u) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x06u);
            break;
        }
        uint32_t erase_sz   = rd32(pay + 0);
        uint32_t block_size = rd32(pay + 8);
        uint32_t offset     = rd32(pay + 12);
        uint32_t encrypted  = rd32(pay + 16);
        if (encrypted != 0u || offset + erase_sz > MOCK_FLASH_SIZE ||
            (g_rom.reject_block_over && block_size > g_rom.reject_block_over)) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u);
            break;
        }
        memset(g_rom.flash + offset, 0xFF, erase_sz);
        g_rom.fl_offset     = offset;
        g_rom.fl_size       = erase_sz;
        g_rom.fl_block_size = block_size;
        g_rom.fl_next_seq   = 0u;
        g_rom.fl_defl_mode  = (op == ESP_CMD_FLASH_DEFL_BEGIN);
        if (g_rom.fl_defl_mode) { g_rom.defl_cmd_count++; }
        g_rom.last_flash_baud = g_rom.rom_baud;
        g_rom.last_flash_block_size = block_size;
        rom_send_resp(op, 0u, NULL, 0u, 0u, 0u);
        break;
    }

    case ESP_CMD_FLASH_DATA:
    case ESP_CMD_FLASH_DEFL_DATA: {
        if (!g_rom.spi_attached || plen < 16u) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u);
            break;
        }
        uint32_t dlen = rd32(pay + 0);
        uint32_t seq  = rd32(pay + 4);
        if (16u + dlen != plen || seq != g_rom.fl_next_seq) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u);
            break;
        }
        uint32_t got_chk = esp_slip_checksum(pay + 16, dlen);
        if (got_chk != cksum) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x07u);
            break;
        }
        if (op == ESP_CMD_FLASH_DATA) {
            uint32_t dst = g_rom.fl_offset + seq * g_rom.fl_block_size;
            if (dst + dlen > MOCK_FLASH_SIZE) {
                rom_send_resp(op, 0u, NULL, 0u, 1u, 0x08u);
                break;
            }
            memcpy(g_rom.flash + dst, pay + 16, dlen);
        } else {
            g_rom.defl_cmd_count++;
        }
        g_rom.fl_next_seq++;
        rom_send_resp(op, 0u, NULL, 0u, 0u, 0u);
        break;
    }

    case ESP_CMD_FLASH_END:
    case ESP_CMD_FLASH_DEFL_END: {
        if (op == ESP_CMD_FLASH_DEFL_END) {
            g_rom.defl_cmd_count++;
            if (g_rom.defl_expand_len > 0u &&
                g_rom.fl_offset + g_rom.defl_expand_len <= MOCK_FLASH_SIZE) {
                memcpy(g_rom.flash + g_rom.fl_offset, g_rom.defl_expand_buf, g_rom.defl_expand_len);
            }
        }
        if (g_rom.corrupt_flash_once) {
            g_rom.corrupt_flash_once = 0;
            g_rom.flash[g_rom.fl_offset] ^= 0x5Au;
        }
        rom_send_resp(op, 0u, NULL, 0u, 0u, 0u);
        break;
    }

    case ESP_CMD_SPI_FLASH_MD5: {
        if (!g_rom.spi_attached || plen != 16u) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x06u);
            break;
        }
        uint32_t addr = rd32(pay + 0);
        uint32_t sz   = rd32(pay + 4);
        if (addr + sz > MOCK_FLASH_SIZE) {
            rom_send_resp(op, 0u, NULL, 0u, 1u, 0x0Au);
            break;
        }
        esp_md5_ctx_t m;
        uint8_t dig[16];
        char hex[33];
        esp_md5_init(&m);
        esp_md5_update(&m, g_rom.flash + addr, sz);
        esp_md5_final(&m, dig);
        esp_md5_hex(dig, hex);
        g_rom.md5_checks++;
        /* Standard ESP32-C6 ROM returns 32 ASCII hex bytes + 4-byte status tail */
        rom_send_resp(op, 0u, (const uint8_t *)hex, 32u, 0u, 0u);
        break;
    }

    default:
        rom_send_resp(op, 0u, NULL, 0u, 1u, 0x05u);
        break;
    }
}

/* Mock UART ops wired to g_rom */
static int mock_uart_open(void *ctx, const pio_uart_cfg_t *cfg) {
    (void)ctx;
    if (cfg->tx_pin == PIO_UART_DEFAULT_TX_PIN && !g_c6_quiesced) {
        g_rom.seen_quiesce_violation = 1;
    }
    g_rom.is_open = 1;
    g_rom.host_baud = cfg->baud;
    g_rom.rx_head = g_rom.rx_tail = 0u;
    esp_slip_dec_reset(&g_rom.dec);
    return PEX_OK;
}

static void mock_uart_close(void *ctx) {
    (void)ctx;
    g_rom.is_open = 0;
}

static int mock_uart_set_baud(void *ctx, uint32_t baud) {
    (void)ctx;
    g_rom.host_baud = baud;
    return PEX_OK;
}

static int mock_uart_write(void *ctx, const uint8_t *buf, size_t len) {
    (void)ctx;
    /* Simulate realistic chunked non-blocking writes (max 300 B per call) */
    size_t send = len > 300u ? 300u : len;
    for (size_t i = 0; i < send; i++) {
        int flen = esp_slip_dec_feed(&g_rom.dec, buf[i]);
        if (flen > 0) {
            rom_handle_packet(g_rom.pkt_buf, (size_t)flen);
        }
    }
    return (int)send;
}

static int mock_uart_read(void *ctx, uint8_t *buf, size_t cap) {
    (void)ctx;
    size_t got = 0u;
    while (got < cap && g_rom.rx_tail != g_rom.rx_head) {
        buf[got++] = g_rom.rx_q[g_rom.rx_tail];
        g_rom.rx_tail = (g_rom.rx_tail + 1u) % sizeof(g_rom.rx_q);
    }
    return (int)got;
}

static void mock_uart_flush_rx(void *ctx) {
    (void)ctx;
    g_rom.rx_head = g_rom.rx_tail = 0u;
}

static int mock_uart_tx_idle(void *ctx) { (void)ctx; return 1; }

static int mock_uart_set_boot(void *ctx, int level) {
    (void)ctx;
    g_rom.boot_pin_lvl = level ? 1 : 0;
    return PEX_OK;
}

static int mock_uart_set_reset(void *ctx, int level) {
    (void)ctx;
    int prev = g_rom.rst_pin_lvl;
    g_rom.rst_pin_lvl = level ? 1 : 0;
    if (prev == 0 && g_rom.rst_pin_lvl == 1) {
        if (g_rom.boot_pin_lvl == 0) {
            /* Rising edge on RESET while BOOT LOW -> enter ROM download mode */
            g_rom.in_bootloader = 1;
            g_rom.spi_attached = 0;
            g_rom.rom_baud = 115200u;
            esp_slip_dec_reset(&g_rom.dec);
            const char *banner = "ESP-ROM:esp32c6-20220919\r\nwaiting for download\r\n";
            rom_push_rx((const uint8_t *)banner, strlen(banner));
        } else {
            /* Normal boot */
            g_rom.in_bootloader = 0;
            g_rom.normal_resets++;
        }
    }
    return PEX_OK;
}

static const pio_uart_ops_t g_mock_uart_ops = {
    .open      = mock_uart_open,
    .close     = mock_uart_close,
    .set_baud  = mock_uart_set_baud,
    .write     = mock_uart_write,
    .read      = mock_uart_read,
    .flush_rx  = mock_uart_flush_rx,
    .tx_idle   = mock_uart_tx_idle,
    .set_boot  = mock_uart_set_boot,
    .set_reset = mock_uart_set_reset,
};

/* Advance mock clock & run scheduler + async SD worker */
static void pump_ms(uint32_t total_ms) {
    for (uint32_t elapsed = 0; elapsed < total_ms; elapsed += 5u) {
        g_now_ms += 5u;
        mock_fs_poll();
        for (int i = 0; i < 8; i++) {
            if (g_tasks[i].used && (int32_t)(g_now_ms - g_tasks[i].next_ms) >= 0) {
                g_tasks[i].next_ms = g_now_ms + g_tasks[i].period;
                if (g_tasks[i].fn(g_tasks[i].arg) == PEX_TASK_DONE) {
                    g_tasks[i].used = 0;
                }
            }
        }
    }
}

static void fill_pattern(uint8_t *buf, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        /* Deliberately sprinkle SLIP special bytes 0xC0 and 0xDB */
        if ((i % 19u) == 0u)      { buf[i] = 0xC0u; }
        else if ((i % 23u) == 0u) { buf[i] = 0xDBu; }
        else                      { buf[i] = (uint8_t)((i * 37u + seed) & 0xFFu); }
    }
}

static void compute_md5_hex(const uint8_t *buf, size_t n, char out[33]) {
    esp_md5_ctx_t m;
    uint8_t d[16];
    esp_md5_init(&m);
    esp_md5_update(&m, buf, n);
    esp_md5_final(&m, d);
    esp_md5_hex(d, out);
}

/* ============================================================================
 * Test 1: Pure Protocol Unit Tests (SLIP, Checksum, MD5, PIO UART PHY)
 * ==========================================================================*/
static void test_unit_slip_md5_pio(void) {
    printf("[Test 1] SLIP codec, XOR checksum, MD5 vectors, PIO UART PHY...\n");

    /* 1a. SLIP encode/decode edge cases (0xC0, 0xDB, 0xDC, 0xDD) */
    const uint8_t raw[] = { 0xC0, 0x01, 0xDB, 0xDC, 0xDD, 0xC0, 0xDB, 0xFF, 0x00 };
    uint8_t enc[64], dec_buf[64];
    int elen = esp_slip_encode(raw, sizeof(raw), enc, sizeof(enc));
    check(elen == (int)(sizeof(raw) + 4 + 2), "slip encode exact escaped len");
    check(enc[0] == 0xC0 && enc[elen - 1] == 0xC0, "slip delimiters");

    esp_slip_dec_t dec;
    esp_slip_dec_init(&dec, dec_buf, sizeof(dec_buf));
    /* Feed leading junk banner + consecutive 0xC0 + frame */
    const char *junk = "boot banner\r\n";
    for (size_t i = 0; i < strlen(junk); i++) {
        check(esp_slip_dec_feed(&dec, (uint8_t)junk[i]) == 0, "ignore banner");
    }
    check(esp_slip_dec_feed(&dec, 0xC0) == 0, "extra leading 0xC0");
    int got_len = 0;
    for (int i = 0; i < elen; i++) {
        int r = esp_slip_dec_feed(&dec, enc[i]);
        if (r > 0) { got_len = r; }
    }
    check(got_len == (int)sizeof(raw) && memcmp(dec_buf, raw, sizeof(raw)) == 0,
          "slip round-trip matches byte-for-byte");

    /* Bad escape recovery followed by valid frame */
    const uint8_t bad_and_good[] = { 0xC0, 0xDB, 0x99, 0xC0, 0xC0, 0x41, 0x42, 0xC0 };
    int saw_err = 0;
    got_len = 0;
    for (size_t i = 0; i < sizeof(bad_and_good); i++) {
        int r = esp_slip_dec_feed(&dec, bad_and_good[i]);
        if (r < 0) { saw_err = 1; }
        if (r > 0) { got_len = r; }
    }
    check(saw_err && got_len == 2 && dec_buf[0] == 0x41 && dec_buf[1] == 0x42,
          "slip recovers cleanly after bad escape");

    /* 1b. XOR checksum (seed 0xEF) */
    const uint8_t cdata[4] = { 0x10, 0x20, 0x30, 0x40 };
    check(esp_slip_checksum(NULL, 0) == 0xEFu, "checksum empty == 0xEF");
    check(esp_slip_checksum(cdata, 4) == (0xEFu ^ 0x10u ^ 0x20u ^ 0x30u ^ 0x40u),
          "checksum 4 bytes");

    /* 1c. RFC 1321 MD5 test vectors (including streaming unaligned chunks) */
    struct { const char *in; const char *expect; } vecs[] = {
        { "",                           "d41d8cd98f00b204e9800998ecf8427e" },
        { "a",                          "0cc175b9c0f1b6a831c399e269772661" },
        { "abc",                        "900150983cd24fb0d6963f7d28e17f72" },
        { "message digest",             "f96b697d7cb7938d525a2f31aaf161d0" },
        { "abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b" },
        { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
                                        "d174ab98d277d9f5a5611c2c9f419d9f" },
    };
    for (size_t i = 0; i < sizeof(vecs) / sizeof(vecs[0]); i++) {
        esp_md5_ctx_t m;
        uint8_t dig[16];
        char hex[33];
        esp_md5_init(&m);
        size_t len = strlen(vecs[i].in);
        size_t pos = 0;
        while (pos < len) {
            size_t step = (pos % 7u) + 1u;
            if (pos + step > len) { step = len - pos; }
            esp_md5_update(&m, (const uint8_t *)vecs[i].in + pos, step);
            pos += step;
        }
        esp_md5_final(&m, dig);
        esp_md5_hex(dig, hex);
        check(strcmp(hex, vecs[i].expect) == 0, "RFC 1321 MD5 vector match");
    }

    /* 1d. PIO clkdiv accuracy & PIO UART PHY open/DMA-RX/set_baud/close */
    uint32_t d2m = pio_uart_calc_clkdiv(150000000u, 2000000u);
    check(d2m == 2400u, "RP2350 2000000 baud clkdiv == 2400 (0.000% exact error)");
    uint32_t d921 = pio_uart_calc_clkdiv(150000000u, 921600u);
    check(d921 == 5208u, "RP2350 921600 baud clkdiv == 5208 (0.006% error)");
    uint32_t d115 = pio_uart_calc_clkdiv(150000000u, 115200u);
    check(d115 == 41667u, "RP2350 115200 baud clkdiv == 41667");

    memset(g_pio_sms, 0, sizeof(g_pio_sms));
    memset(g_gpio_claimed, 0, sizeof(g_gpio_claimed));
    pio_uart_cfg_t ucfg = {
        .tx_pin = 8, .rx_pin = 9, .reset_pin = 22, .boot_pin = 23, .baud = 115200u
    };
    check(pio_uart_pio_ops.open(NULL, &ucfg) == PEX_OK, "pio_uart open ok");
    check(g_pio_sms[0].used && g_pio_sms[1].used, "pio_uart claims TX + RX SMs");
    check(g_pio_sms[1].dma_on && g_pio_sms[1].dma_ring != NULL, "pio_uart starts aligned DMA RX ring");
    check(g_gpio_claimed[22] && g_gpio_claimed[23], "pio_uart claims reset & boot GPIOs");

    /* Inject bytes into DMA RX ring (in MSB [31:24] like PIO RX shift_right) */
    g_pio_sms[1].dma_ring[0] = ((uint32_t)0xC0u) << 24;
    g_pio_sms[1].dma_ring[1] = ((uint32_t)0x5Au) << 24;
    g_pio_sms[1].dma_head = 2u;
    uint8_t rbuf[8];
    int rn = pio_uart_pio_ops.read(NULL, rbuf, sizeof(rbuf));
    check(rn == 2 && rbuf[0] == 0xC0u && rbuf[1] == 0x5Au, "pio_uart reads from DMA RX ring");

    check(pio_uart_pio_ops.set_baud(NULL, 921600u) == PEX_OK, "pio_uart set_baud 921600 ok");
    check(g_pio_sms[0].clkdiv == d921 && g_pio_sms[1].clkdiv == d921, "pio_uart updates both SM clkdivs");
    check(g_pio_sms[1].dma_on, "pio_uart restarts DMA RX ring after set_baud");

    pio_uart_pio_ops.close(NULL);
    check(!g_pio_sms[0].used && !g_pio_sms[1].used, "pio_uart close releases both PIO SMs");
    check(!g_gpio_claimed[22] && !g_gpio_claimed[23], "pio_uart close releases reset & boot GPIOs");
}

/* ============================================================================
 * Test 2: Full Happy-Path Autonomous Update (update.bin -> active.bin)
 * ==========================================================================*/
static void test_happy_path_autonomous_update(void) {
    printf("[Test 2] Autonomous update happy path (backup -> 921600 flash -> MD5 -> c6.health -> promote)...\n");
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_v1[5137], fw_v2[6211];
    fill_pattern(fw_v1, sizeof(fw_v1), 0x11u);
    fill_pattern(fw_v2, sizeof(fw_v2), 0x77u);
    char md5_v1[33], md5_v2[33];
    compute_md5_hex(fw_v1, sizeof(fw_v1), md5_v1);
    compute_md5_hex(fw_v2, sizeof(fw_v2), md5_v2);

    mock_fs_put("sd:/fw/c6/active.bin", fw_v1, sizeof(fw_v1));
    mock_fs_put("sd:/fw/c6/update.bin", fw_v2, sizeof(fw_v2));
    g_c6_health_ok_after = 3; /* Fail first 2 polls, succeed on 3rd */

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    check(pex_main(NULL, PEX_INIT, NULL) == PEX_OK, "PEX_INIT ok");
    check(pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":50,\"health_timeout_ms\":7000,\"auto_stop\":false}") == PEX_OK,
          "PEX_APP_RUN ok");

    pump_ms(9000u);

    check(memcmp(g_rom.flash, fw_v2, sizeof(fw_v2)) == 0, "ESP32-C6 flash matches update.bin byte-for-byte");
    check(g_rom.last_flash_baud == 2000000u, "flashed at 2000000 baud default");
    check(g_rom.last_flash_block_size == 4096u, "flashed with 4096 B block size default");
    check(g_rom.md5_checks == 1, "SPI_FLASH_MD5 verified once");
    check(g_rom.normal_resets == 1, "normal reset pulse executed");
    check(!g_rom.is_open, "PIO UART released after flash");
    check(!g_rom.seen_quiesce_violation, "c6.quiesce held before claiming UART");
    check(!g_c6_quiesced && g_c6_quiesce_calls >= 2, "c6.quiesce acquired and released");
    check(g_c6_health_calls >= 7, "c6.health polled across 3 s stability soak");

    const mock_file_t *prev = mock_fs_get("sd:/fw/c6/prev.bin");
    const mock_file_t *act  = mock_fs_get("sd:/fw/c6/active.bin");
    const mock_file_t *upd  = mock_fs_get("sd:/fw/c6/update.bin");
    const mock_file_t *stf  = mock_fs_get("sd:/fw/c6/state.json");
    check(prev && prev->size == sizeof(fw_v1) && memcmp(prev->data, fw_v1, sizeof(fw_v1)) == 0,
          "active.bin backed up to prev.bin");
    check(act && act->size == sizeof(fw_v2) && memcmp(act->data, fw_v2, sizeof(fw_v2)) == 0,
          "update.bin promoted to active.bin");
    check(upd == NULL, "update.bin removed after promotion");
    check(stf != NULL, "state.json written");
    if (stf) {
        char js[384];
        size_t n = stf->size < sizeof(js) - 1u ? stf->size : sizeof(js) - 1u;
        memcpy(js, stf->data, n); js[n] = '\0';
        char s_state[32] = "", s_act[40] = "", s_prev[40] = "";
        pex_json_str(js, "state", s_state, sizeof(s_state));
        pex_json_str(js, "active_md5", s_act, sizeof(s_act));
        pex_json_str(js, "prev_md5", s_prev, sizeof(s_prev));
        check(strcmp(s_state, "idle") == 0, "state.json == idle");
        check(strcmp(s_act, md5_v2) == 0, "state.json active_md5 == MD5(fw_v2)");
        check(strcmp(s_prev, md5_v1) == 0, "state.json prev_md5 == MD5(fw_v1)");
    }
    check(has_event("esp_flasher.event", "\"confirmed\""), "emitted confirmed event");
    check(has_event("esp_flasher.progress", "\"write\""), "emitted write progress");
    check(has_event("esp_flasher.progress", "\"md5\""), "emitted md5 progress");
    check(has_event("esp_flasher.progress", "\"verify\""), "emitted verify progress");

    /* Check esp_flasher.status RPC */
    char reply[384];
    int rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, md5_v2) != NULL && strstr(reply, "\"idle\"") != NULL,
          "esp_flasher.status reports idle & active_md5");

    check(pex_main(NULL, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP ok");
}

/* ============================================================================
 * Test 3: Health-Check Failure -> Automatic Rollback to prev.bin + MD5 Verify
 * ==========================================================================*/
static void test_health_failure_auto_rollback(void) {
    printf("[Test 3] Health-check timeout -> automatic rollback to prev.bin & failed.bin...\n");
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_good[4096], fw_bad[5000];
    fill_pattern(fw_good, sizeof(fw_good), 0x22u);
    fill_pattern(fw_bad, sizeof(fw_bad), 0x99u);
    char md5_good[33];
    compute_md5_hex(fw_good, sizeof(fw_good), md5_good);

    mock_fs_put("sd:/fw/c6/active.bin", fw_good, sizeof(fw_good));
    mock_fs_put("sd:/fw/c6/update.bin", fw_bad, sizeof(fw_bad));
    g_c6_health_ok_after = -1; /* Always unhealthy! */

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":1500}");

    pump_ms(6000u);

    check(memcmp(g_rom.flash, fw_good, sizeof(fw_good)) == 0,
          "ESP32-C6 flash rolled back to prev.bin byte-for-byte");
    check(g_rom.md5_checks == 2, "SPI_FLASH_MD5 verified for both update and rollback");
    check(!g_rom.is_open && !g_c6_quiesced, "UART closed & C6 quiesce released after rollback");

    const mock_file_t *upd  = mock_fs_get("sd:/fw/c6/update.bin");
    const mock_file_t *fail = mock_fs_get("sd:/fw/c6/failed.bin");
    const mock_file_t *stf  = mock_fs_get("sd:/fw/c6/state.json");
    check(upd == NULL, "bad update.bin removed");
    check(fail && fail->size == sizeof(fw_bad) && memcmp(fail->data, fw_bad, sizeof(fw_bad)) == 0,
          "bad update.bin renamed to failed.bin");
    check(stf != NULL, "state.json persisted");
    if (stf) {
        char js[384];
        size_t n = stf->size < sizeof(js) - 1u ? stf->size : sizeof(js) - 1u;
        memcpy(js, stf->data, n); js[n] = '\0';
        char s_state[32] = "", s_act[40] = "";
        pex_json_str(js, "state", s_state, sizeof(s_state));
        pex_json_str(js, "active_md5", s_act, sizeof(s_act));
        check(strcmp(s_state, "rolled_back") == 0, "state.json == rolled_back");
        check(strcmp(s_act, md5_good) == 0, "state.json active_md5 restored to prev.bin MD5");
    }
    check(has_event("esp_flasher.event", "\"rolled_back\""), "emitted rolled_back event");
    check(has_event("esp_flasher.progress", "\"rollback\""), "emitted rollback progress");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

/* ============================================================================
 * Test 4: Boot-Time Recovery when state.json left in "testing"
 * ==========================================================================*/
static void test_boot_recovery_testing_state(void) {
    printf("[Test 4] Boot-time crash recovery (state.json == 'testing' -> auto rollback)...\n");
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_good[3333], fw_bad[4444];
    fill_pattern(fw_good, sizeof(fw_good), 0x33u);
    fill_pattern(fw_bad, sizeof(fw_bad), 0xAAu);
    char md5_good[33], md5_bad[33];
    compute_md5_hex(fw_good, sizeof(fw_good), md5_good);
    compute_md5_hex(fw_bad, sizeof(fw_bad), md5_bad);

    /* Simulate ESP32-C6 currently running bad firmware, RP2350 crashed during "testing" */
    memcpy(g_rom.flash, fw_bad, sizeof(fw_bad));
    mock_fs_put("sd:/fw/c6/prev.bin", fw_good, sizeof(fw_good));
    mock_fs_put("sd:/fw/c6/update.bin", fw_bad, sizeof(fw_bad));

    char st_json[256];
    snprintf(st_json, sizeof(st_json),
             "{\"state\":\"testing\",\"active_md5\":\"%s\",\"prev_md5\":\"%s\","
             "\"pending_md5\":\"%s\",\"offset\":0,\"baud\":921600,\"attempts\":1}",
             md5_good, md5_good, md5_bad);
    mock_fs_put("sd:/fw/c6/state.json", st_json, (uint32_t)strlen(st_json));

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":2000,\"auto_stop\":false}");

    pump_ms(4000u);

    check(memcmp(g_rom.flash, fw_good, sizeof(fw_good)) == 0,
          "boot recovery reflashed prev.bin onto ESP32-C6");
    check(g_rom.md5_checks == 1, "boot recovery verified prev.bin MD5");
    check(mock_fs_get("sd:/fw/c6/update.bin") == NULL, "bad update.bin moved out of way");
    check(mock_fs_get("sd:/fw/c6/failed.bin") != NULL, "bad update.bin saved as failed.bin");
    check(has_event("esp_flasher.event", "\"boot_recovery\""), "emitted boot_recovery event");
    check(has_event("esp_flasher.event", "\"rolled_back\""), "emitted rolled_back event");

    const mock_file_t *stf = mock_fs_get("sd:/fw/c6/state.json");
    check(stf != NULL, "state.json updated");
    if (stf) {
        char js[384];
        size_t n = stf->size < sizeof(js) - 1u ? stf->size : sizeof(js) - 1u;
        memcpy(js, stf->data, n); js[n] = '\0';
        char s_state[32] = "";
        pex_json_str(js, "state", s_state, sizeof(s_state));
        check(strcmp(s_state, "rolled_back") == 0, "state.json transitioned testing -> rolled_back");
    }

    pex_main(NULL, PEX_APP_STOP, NULL);
}

/* ============================================================================
 * Test 5: MD5 Mismatch Rollback, Baud Fallback, Compressed .z & RPC Ops
 * ==========================================================================*/
static void test_md5_mismatch_baud_fallback_defl_rpcs(void) {
    printf("[Test 5] MD5 mismatch rollback, baud fallback (921600->460800), .z DEFL, confirm RPC...\n");

    /* 5a. MD5 mismatch triggers automatic rollback AND baudrate fallback 921600 -> 460800 */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_good[2048], fw_corrupt[2048];
    fill_pattern(fw_good, sizeof(fw_good), 0x44u);
    fill_pattern(fw_corrupt, sizeof(fw_corrupt), 0xBBu);
    mock_fs_put("sd:/fw/c6/active.bin", fw_good, sizeof(fw_good));
    mock_fs_put("sd:/fw/c6/update.bin", fw_corrupt, sizeof(fw_corrupt));

    g_rom.corrupt_flash_once = 1;    /* Corrupt first flash so MD5 mismatches */
    g_rom.reject_baud_min = 921600u; /* Reject 2000000 & 921600 -> fall back 2M->921600->460800 */

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":2000,\"auto_stop\":false}");

    pump_ms(10000u);

    check(g_rom.last_flash_baud == 460800u, "fell back cleanly 2000000 -> 921600 -> 460800 baud");
    check(memcmp(g_rom.flash, fw_good, sizeof(fw_good)) == 0,
          "MD5 mismatch triggered automatic rollback to prev.bin");
    check(has_event("esp_flasher.event", "\"rolled_back\""), "emitted rolled_back on MD5 mismatch");

    /* 5b. Unmanaged compressed .z flash via esp_flasher.flash RPC (multi-block 4 KB + block fallback) */
    uint8_t fake_z[5000], expanded[6000];
    fill_pattern(fake_z, sizeof(fake_z), 0x55u);
    fill_pattern(expanded, sizeof(expanded), 0x66u);
    char exp_md5[33];
    compute_md5_hex(expanded, sizeof(expanded), exp_md5);
    mock_fs_put("sd:/ext_esp.bin.z", fake_z, sizeof(fake_z));
    memcpy(g_rom.defl_expand_buf, expanded, sizeof(expanded));
    g_rom.defl_expand_len = sizeof(expanded);
    g_rom.reject_baud = 0u;
    g_rom.reject_baud_min = 0u;
    g_rom.reject_block_over = 1024u; /* Force 4096 -> 1024 automatic block-size fallback at 2M baud */
    g_rom.defl_cmd_count = 0;

    char req[256], reply[384];
    snprintf(req, sizeof(req),
             "{\"path\":\"sd:/ext_esp.bin.z\",\"offset\":4096,\"baud\":2000000,"
             "\"tx\":12,\"rx\":13,\"rst\":14,\"boot\":15,\"managed\":false,"
             "\"uncompressed_size\":%u,\"expect_md5\":\"%s\"}",
             (unsigned)sizeof(expanded), exp_md5);
    int rlen = call_registered_op("esp_flasher.flash", req, reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"started\":true") != NULL, "esp_flasher.flash .z accepted");
    pump_ms(4000u);
    check(g_rom.last_flash_baud == 2000000u, "kept 2000000 baud during 4096 -> 1024 block fallback");
    check(g_rom.last_flash_block_size == 1024u, "automatically fell back from 4096 B to 1024 B blocks");
    check(g_rom.defl_cmd_count >= 6, "used FLASH_DEFL_BEGIN/DATA/END for .z image");
    check(memcmp(g_rom.flash + 4096, expanded, sizeof(expanded)) == 0,
          "compressed .z image flashed at offset 4096 & MD5 verified");
    check(has_event("esp_flasher.event", "\"done\""), "emitted done for unmanaged flash");
    g_rom.reject_block_over = 0u;

    /* 5c. Explicit esp_flasher.check + esp_flasher.confirm during testing window */
    uint8_t fw_v3[2500];
    fill_pattern(fw_v3, sizeof(fw_v3), 0xCCu);
    char md5_v3[33];
    compute_md5_hex(fw_v3, sizeof(fw_v3), md5_v3);
    mock_fs_put("sd:/fw/c6/update.bin", fw_v3, sizeof(fw_v3));
    g_c6_health_ok_after = -1; /* Health not yet OK; manual confirm will promote */

    rlen = call_registered_op("esp_flasher.check", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"checking\":true") != NULL, "esp_flasher.check started");
    pump_ms(1000u); /* Should now be in "testing" state */

    rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"testing\"") != NULL, "in testing state before confirm");

    rlen = call_registered_op("esp_flasher.confirm", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"confirming\":true") != NULL, "esp_flasher.confirm accepted");
    pump_ms(500u);

    const mock_file_t *act = mock_fs_get("sd:/fw/c6/active.bin");
    check(act && act->size == sizeof(fw_v3) && memcmp(act->data, fw_v3, sizeof(fw_v3)) == 0,
          "esp_flasher.confirm promoted update.bin to active.bin");

    /* 5d. Explicit esp_flasher.rollback RPC reflashes prev.bin (fw_good) */
    rlen = call_registered_op("esp_flasher.rollback", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"rolling_back\":true") != NULL, "esp_flasher.rollback accepted");
    pump_ms(2000u);
    check(memcmp(g_rom.flash, fw_good, sizeof(fw_good)) == 0,
          "esp_flasher.rollback reflashed prev.bin onto ESP32-C6");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

/* ============================================================================
 * Test 6: Boot Recovery from "flashing" & Crash-Loop Soak Rejection -> Rollback
 * ==========================================================================*/
static void test_boot_recovery_flashing_and_crash_loop_soak(void) {
    printf("[Test 6] Interrupted 'flashing' boot recovery & crash-loop soak rejection...\n");

    /* 6a. Power cut mid-flash (state.json == "flashing") triggers rollback */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_good[2048], fw_half[2048];
    fill_pattern(fw_good, sizeof(fw_good), 0x5Au);
    fill_pattern(fw_half, sizeof(fw_half), 0xE1u);
    char md5_good[33];
    compute_md5_hex(fw_good, sizeof(fw_good), md5_good);

    memcpy(g_rom.flash, fw_half, sizeof(fw_half));
    mock_fs_put("sd:/fw/c6/prev.bin", fw_good, sizeof(fw_good));
    mock_fs_put("sd:/fw/c6/update.bin", fw_half, sizeof(fw_half));
    char st_json[256];
    snprintf(st_json, sizeof(st_json),
             "{\"state\":\"flashing\",\"active_md5\":\"%s\",\"prev_md5\":\"%s\","
             "\"pending_md5\":\"\",\"offset\":0,\"baud\":921600,\"attempts\":1}",
             md5_good, md5_good);
    mock_fs_put("sd:/fw/c6/state.json", st_json, (uint32_t)strlen(st_json));

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":4000,\"auto_stop\":false}");
    pump_ms(4000u);

    check(memcmp(g_rom.flash, fw_good, sizeof(fw_good)) == 0,
          "interrupted 'flashing' boot recovery reflashed prev.bin");
    check(has_event("esp_flasher.event", "\"interrupted_flashing\""),
          "emitted interrupted_flashing boot_recovery detail");
    check(has_event("esp_flasher.event", "\"rolled_back\""),
          "emitted rolled_back after interrupted flashing");
    pex_main(NULL, PEX_APP_STOP, NULL);

    /* 6b. C6 reports ok:true but crash-loops (uptime_ms resets every 3 polls) ->
     * stability soak never reaches 3 s -> auto rollback on health_timeout. */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_v1[2048], fw_flaky[2048];
    fill_pattern(fw_v1, sizeof(fw_v1), 0x31u);
    fill_pattern(fw_flaky, sizeof(fw_flaky), 0xF0u);
    mock_fs_put("sd:/fw/c6/active.bin", fw_v1, sizeof(fw_v1));
    mock_fs_put("sd:/fw/c6/update.bin", fw_flaky, sizeof(fw_flaky));
    g_c6_health_ok_after = 1;
    g_c6_crash_loop = 3; /* Reset C6 uptime every 3rd poll (~1.5 s < 3 s soak) */

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":5000,\"auto_stop\":false}");
    pump_ms(9000u);

    check(memcmp(g_rom.flash, fw_v1, sizeof(fw_v1)) == 0,
          "crash-looping C6 rejected by 3 s soak and rolled back to prev.bin");
    check(mock_fs_get("sd:/fw/c6/failed.bin") != NULL,
          "crash-looping update.bin moved to failed.bin");
    check(!has_event("esp_flasher.event", "\"confirmed\""),
          "crash-looping C6 was NOT confirmed");
    check(has_event("esp_flasher.event", "\"rolled_back\""),
          "crash-looping C6 emitted rolled_back");
    pex_main(NULL, PEX_APP_STOP, NULL);
}

/* ============================================================================
 * Test 7: LFS-staged C6 Rollback Cleanup (No Boot Loop on Bad Bundle)
 * ==========================================================================*/
static void test_lfs_rollback_cleanup_no_boot_loop(void) {
    printf("[Test 7] LFS-staged C6 rollback removes lfs:/fw/c6/update.bin (no boot loop)...\n");

    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_v1[2048], fw_bad[2048];
    fill_pattern(fw_v1, sizeof(fw_v1), 0x42u);
    fill_pattern(fw_bad, sizeof(fw_bad), 0xEEu);
    mock_fs_put("sd:/fw/c6/active.bin", fw_v1, sizeof(fw_v1));
    mock_fs_put("lfs:/fw/c6/update.bin", fw_bad, sizeof(fw_bad));
    g_c6_health_ok_after = -1; /* bad C6 never passes health */

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":2500,\"auto_stop\":false}");
    pump_ms(7000u);

    check(memcmp(g_rom.flash, fw_v1, sizeof(fw_v1)) == 0,
          "LFS bad C6 update rolled back to sd:/fw/c6/prev.bin");
    check(mock_fs_get("lfs:/fw/c6/update.bin") == NULL,
          "lfs:/fw/c6/update.bin removed after rollback (no boot loop)");
    check(has_event("esp_flasher.event", "\"rolled_back\""),
          "LFS rollback emitted rolled_back event");
    pex_main(NULL, PEX_APP_STOP, NULL);

    /* 7b. Even if prev.bin is missing, bad lfs:/fw/c6/update.bin is still removed */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));
    mock_fs_put("lfs:/fw/c6/update.bin", fw_bad, sizeof(fw_bad));
    g_c6_health_ok_after = -1;

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, "{\"boot_delay_ms\":20,\"health_timeout_ms\":2000,\"auto_stop\":false}");
    pump_ms(6000u);

    check(mock_fs_get("lfs:/fw/c6/update.bin") == NULL,
          "lfs:/fw/c6/update.bin removed even when prev.bin missing");
    check(has_event("esp_flasher.event", "\"failed\""),
          "missing prev.bin emitted failed event");
    pex_main(NULL, PEX_APP_STOP, NULL);
}

/* ============================================================================
 * Test 8: Coordinated TBYB hold_confirm (verified -> confirm & verified -> rollback)
 * ==========================================================================*/
static void test_hold_confirm_and_rollback(void) {
    printf("[Test 8] Coordinated TBYB hold_confirm (verified -> confirm & verified -> rollback)...\n");

    /* 8a. hold_confirm: true -> passes soak -> holds in testing/verified past health_timeout_ms -> confirm promotes */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    uint8_t fw_v1[3072], fw_v2[4096];
    fill_pattern(fw_v1, sizeof(fw_v1), 0x15u);
    fill_pattern(fw_v2, sizeof(fw_v2), 0x85u);
    char md5_v1[33], md5_v2[33];
    compute_md5_hex(fw_v1, sizeof(fw_v1), md5_v1);
    compute_md5_hex(fw_v2, sizeof(fw_v2), md5_v2);

    mock_fs_put("sd:/fw/c6/active.bin", fw_v1, sizeof(fw_v1));
    mock_fs_put("sd:/fw/c6/update.bin", fw_v2, sizeof(fw_v2));
    g_c6_health_ok_after = 1;

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    check(pex_main(NULL, PEX_INIT, NULL) == PEX_OK, "hold_confirm init ok");
    check(pex_main(NULL, PEX_APP_RUN,
                   "{\"boot_delay_ms\":20,\"health_timeout_ms\":5000,\"auto_stop\":false,\"hold_confirm\":true}") == PEX_OK,
          "hold_confirm run ok");

    /* Pump well PAST health_timeout_ms (12 s > 5 s): must stay verified/testing, NOT timeout or auto-promote! */
    pump_ms(12000u);

    check(memcmp(g_rom.flash, fw_v2, sizeof(fw_v2)) == 0, "hold_confirm flashed fw_v2");
    check(has_event("esp_flasher.event", "\"verified\""), "hold_confirm emitted verified event");
    check(!has_event("esp_flasher.event", "\"confirmed\""), "hold_confirm did NOT auto-confirm");
    check(!has_event("esp_flasher.event", "\"rolled_back\""), "hold_confirm did NOT timeout-rollback after verified");

    char reply[384];
    int rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"state\":\"testing\"") != NULL &&
          strstr(reply, "\"phase\":\"verified\"") != NULL &&
          strstr(reply, "\"verified\":true") != NULL,
          "status reports testing + phase=verified + verified=true");

    /* state.json must still be "testing" and update.bin still present (not yet promoted) */
    const mock_file_t *stf = mock_fs_get("sd:/fw/c6/state.json");
    check(stf != NULL, "hold_confirm state.json exists");
    if (stf) {
        char js[384];
        size_t n = stf->size < sizeof(js) - 1u ? stf->size : sizeof(js) - 1u;
        memcpy(js, stf->data, n); js[n] = '\0';
        char s_state[32] = "";
        pex_json_str(js, "state", s_state, sizeof(s_state));
        check(strcmp(s_state, "testing") == 0, "state.json held in testing while awaiting host confirm");
    }
    check(mock_fs_get("sd:/fw/c6/update.bin") != NULL, "update.bin not promoted before esp_flasher.confirm");

    /* Host TBYB confirms -> esp_flasher.confirm promotes update.bin -> active.bin */
    rlen = call_registered_op("esp_flasher.confirm", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"confirming\":true") != NULL, "hold_confirm esp_flasher.confirm accepted");
    pump_ms(1000u);

    const mock_file_t *act = mock_fs_get("sd:/fw/c6/active.bin");
    check(act && act->size == sizeof(fw_v2) && memcmp(act->data, fw_v2, sizeof(fw_v2)) == 0,
          "esp_flasher.confirm promoted fw_v2 to active.bin");
    check(mock_fs_get("sd:/fw/c6/update.bin") == NULL, "update.bin removed after confirm");
    check(has_event("esp_flasher.event", "\"confirmed\""), "confirmed event emitted after explicit confirm");
    rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"state\":\"idle\"") != NULL, "status returns to idle after confirm");

    pex_main(NULL, PEX_APP_STOP, NULL);

    /* 8b. hold_confirm: true -> passes soak (verified) -> host TBYB fails & calls esp_flasher.rollback -> prev.bin restored! */
    mock_fs_reset();
    bus_reset();
    rom_reset();
    memset(g_tasks, 0, sizeof(g_tasks));

    mock_fs_put("sd:/fw/c6/active.bin", fw_v1, sizeof(fw_v1));
    mock_fs_put("sd:/fw/c6/update.bin", fw_v2, sizeof(fw_v2));
    g_c6_health_ok_after = 1;

    esp_flasher_set_uart_override(&g_mock_uart_ops, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN,
             "{\"boot_delay_ms\":20,\"health_timeout_ms\":5000,\"auto_stop\":false,\"hold_confirm\":true}");

    pump_ms(6000u);
    rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"phase\":\"verified\"") != NULL, "8b reached verified state");

    /* Host TBYB aborts -> call esp_flasher.rollback during OP_HEALTH_POLL */
    rlen = call_registered_op("esp_flasher.rollback", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"rolling_back\":true") != NULL,
          "esp_flasher.rollback allowed while holding in OP_HEALTH_POLL/verified");
    pump_ms(4000u);

    check(memcmp(g_rom.flash, fw_v1, sizeof(fw_v1)) == 0,
          "hold_confirm rollback restored prev.bin (fw_v1) byte-for-byte");
    check(mock_fs_get("sd:/fw/c6/update.bin") == NULL, "hold_confirm rollback quarantined update.bin");
    check(mock_fs_get("sd:/fw/c6/failed.bin") != NULL, "hold_confirm rollback saved failed.bin");
    check(has_event("esp_flasher.event", "\"rolled_back\""), "hold_confirm rollback emitted rolled_back");
    rlen = call_registered_op("esp_flasher.status", "{}", reply, sizeof(reply));
    check(rlen > 0 && strstr(reply, "\"state\":\"rolled_back\"") != NULL,
          "status reports rolled_back after host-triggered rollback");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

int main(void) {
    test_unit_slip_md5_pio();
    test_happy_path_autonomous_update();
    test_health_failure_auto_rollback();
    test_boot_recovery_testing_state();
    test_md5_mismatch_baud_fallback_defl_rpcs();
    test_boot_recovery_flashing_and_crash_loop_soak();
    test_lfs_rollback_cleanup_no_boot_loop();
    test_hold_confirm_and_rollback();

    printf("\n=== esp_flasher host tests: %d checks, %d failures ===\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
