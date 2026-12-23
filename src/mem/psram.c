/*
 * System-level external QSPI PSRAM driver (RP2350 QMI CS1 -> 0x11000000),
 * owner-tracked dynamic allocator, and named content-addressed cache.
 *
 * Hardware notes (RP2350):
 *   - QMI CS1 maps up to 16 MiB at XIP_BASE + 0x01000000 (0x11000000 cached,
 *     0x15000000 uncached).
 *   - Valid hardware XIP_CS1 GPIOs are 0, 8, 19, and 47.
 *   - Probe runs in RAM (__no_inline_not_in_flash_func) with IRQs masked while
 *     QMI direct mode is active, checks APS6404L/LY68L6400/ESP-PSRAM64 JEDEC
 *     ID (MFID=0x0D, KGD=0x5D), enters QPI (0x35), configures M1 timing for
 *     tCEM <= 8 us and 1024-byte pagebreaks, and verifies write/readback.
 *   - If no chip responds, the CS pin is restored to GPIO_FUNC_NULL and all
 *     APIs gracefully report present=false without affecting the rest of boot.
 */
#include "mem/psram.h"

#include <stdio.h>
#include <string.h>

#include "crypto/sha256.h"
#include "ota/crc32.h"

#ifndef BTGW_PSRAM_HOST_TEST
#include "autoconf.h"
#include "pico/stdlib.h"
#include "io/pins.h"
#if !PICO_RP2040
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#endif
#endif

#if !defined(BTGW_PSRAM_HOST_TEST) && (PICO_RP2040 || !CONFIG_PSRAM)

uint32_t    psram_init(void) { return 0u; }
void        psram_init_buffer(void *base, size_t size) { (void)base; (void)size; }
bool        psram_available(void) { return false; }
uint32_t    psram_size(void) { return 0u; }
void        psram_stats(psram_stats_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    out->cs_pin = -1;
}
size_t      psram_info_json(char *dst, size_t cap) {
    if (!dst || cap == 0u) { return 0u; }
    int n = snprintf(dst, cap,
                     "{\"present\":false,\"cs_pin\":-1,\"size\":0,\"used\":0,"
                     "\"free\":0,\"largest_free\":0,\"alloc_count\":0,"
                     "\"cache_count\":0,\"cache_bytes\":0}");
    if (n < 0) { dst[0] = '\0'; return 0u; }
    return ((size_t)n >= cap) ? (cap - 1u) : (size_t)n;
}
void       *psram_alloc(size_t size, void *owner) { (void)size; (void)owner; return NULL; }
void        psram_free(void *ptr) { (void)ptr; }
void        psram_free_owner(void *owner) { (void)owner; }
int         psram_cache_begin(const char *name, const char *target, uint32_t expected_size, uint32_t flags) {
    (void)name; (void)target; (void)expected_size; (void)flags;
    return PSRAM_ENODEV;
}
int         psram_cache_write(int handle, const void *src, uint32_t len) {
    (void)handle; (void)src; (void)len;
    return PSRAM_ENODEV;
}
int         psram_cache_commit(int handle, const uint8_t *expect_sha256) {
    (void)handle; (void)expect_sha256;
    return PSRAM_ENODEV;
}
void        psram_cache_abort(int handle) { (void)handle; }
int         psram_cache_stat(const char *name, psram_cache_info_t *out) {
    (void)name; (void)out;
    return PSRAM_ENODEV;
}
int         psram_cache_find_sha256(const uint8_t sha256[32], psram_cache_info_t *out) {
    (void)sha256; (void)out;
    return PSRAM_ENODEV;
}
const void *psram_cache_map(const char *name, uint32_t *size_out) {
    (void)name;
    if (size_out) { *size_out = 0u; }
    return NULL;
}
int         psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len) {
    (void)name; (void)off; (void)dst; (void)len;
    return PSRAM_ENODEV;
}
int         psram_cache_list(uint32_t idx, psram_cache_info_t *out) {
    (void)idx; (void)out;
    return PSRAM_ENODEV;
}
int         psram_cache_delete(const char *name) { (void)name; return PSRAM_ENODEV; }
int         psram_cache_clear(bool include_pinned) { (void)include_pinned; return PSRAM_ENODEV; }
int         psram_cache_pin(const char *name, bool pinned) { (void)name; (void)pinned; return PSRAM_ENODEV; }

#else /* BTGW_PSRAM_HOST_TEST || (!PICO_RP2040 && CONFIG_PSRAM) */

static uint32_t psram_now_ms(void) {
#ifdef BTGW_PSRAM_HOST_TEST
    static uint32_t s_tick = 1000u;
    return ++s_tick;
#else
    return (uint32_t)to_ms_since_boot(get_absolute_time());
#endif
}

/* ---- Hardware detection (RP2350 QMI CS1) ---------------------------------- */

#if !defined(BTGW_PSRAM_HOST_TEST) && !PICO_RP2040 && CONFIG_PSRAM

#define PSRAM_XIP_BASE      0x11000000u
#define PSRAM_XIP_UNCACHED  0x15000000u
#define PSRAM_MAX_SIZE      (16u * 1024u * 1024u)

#define PSRAM_CMD_RESET_EN  0x66u
#define PSRAM_CMD_RESET     0x99u
#define PSRAM_CMD_RDID      0x9Fu
#define PSRAM_CMD_QUAD_EN   0x35u
#define PSRAM_CMD_QUAD_EXIT 0xF5u
#define PSRAM_CMD_Q_READ    0xEBu
#define PSRAM_CMD_Q_WRITE   0x38u

static int psram_select_cs_pin(void) {
#if defined(CONFIG_PSRAM_CS_PIN) && (CONFIG_PSRAM_CS_PIN >= 0)
    int pin = CONFIG_PSRAM_CS_PIN;
#elif defined(PICO_PSRAM_CS_PIN)
    int pin = PICO_PSRAM_CS_PIN;
#else
    int pin = -1;
#endif
    if (pin == 0 || pin == 8 || pin == 19 || pin == 47) {
        return pin;
    }
    return -1;
}

static uint32_t __no_inline_not_in_flash_func(psram_qmi_direct_xfer)(uint8_t byte) {
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_TXFULL_BITS) {}
    qmi_hw->direct_tx = byte;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_RXEMPTY_BITS) {}
    return qmi_hw->direct_rx;
}

static void __no_inline_not_in_flash_func(psram_qmi_drain_rx)(void) {
    while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_RXEMPTY_BITS)) {
        (void)qmi_hw->direct_rx;
    }
}

/* Runs strictly from SRAM with IRQs masked while QMI direct mode pauses XIP.
 * All timing calculations and size decoding stay outside direct mode so GCC
 * can never emit a .rodata flash read while XIP is paused.
 * Returns raw EID[47:40] | 0x100 on valid MFID=0x0D/KGD=0x5D, or 0 if absent. */
static uint32_t __no_inline_not_in_flash_func(psram_hw_probe_qmi)(uint32_t m1_timing) {
    uint32_t saved_csr = qmi_hw->direct_csr;

    /* Enter QMI direct mode at conservative ~5 MHz (clkdiv=30 at 150 MHz). */
    qmi_hw->direct_csr = (30u << QMI_DIRECT_CSR_CLKDIV_LSB) | QMI_DIRECT_CSR_EN_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    psram_qmi_drain_rx();

    /* Exit QPI first (in case warm reboot left PSRAM in quad mode), then SPI reset. */
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_TXFULL_BITS) {}
    qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS | (2u << QMI_DIRECT_TX_IWIDTH_LSB) | PSRAM_CMD_QUAD_EXIT;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    psram_qmi_drain_rx();
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    /* Reset Enable (0x66) */
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    (void)psram_qmi_direct_xfer(PSRAM_CMD_RESET_EN);
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    /* Reset (0x99) */
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    (void)psram_qmi_direct_xfer(PSRAM_CMD_RESET);
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    /* Brief settle (~50 us at 150 MHz) */
    for (volatile int d = 0; d < 2000; d++) {}

    /* Read ID (0x9F + 3 address bytes + 8 ID bytes) */
    uint8_t id0 = 0, id1 = 0, id2 = 0;
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    (void)psram_qmi_direct_xfer(PSRAM_CMD_RDID);
    (void)psram_qmi_direct_xfer(0x00u);
    (void)psram_qmi_direct_xfer(0x00u);
    (void)psram_qmi_direct_xfer(0x00u);
    id0 = (uint8_t)psram_qmi_direct_xfer(0x00u);
    id1 = (uint8_t)psram_qmi_direct_xfer(0x00u);
    id2 = (uint8_t)psram_qmi_direct_xfer(0x00u);
    for (int i = 3; i < 8; i++) {
        (void)psram_qmi_direct_xfer(0x00u);
    }
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    /* APS6404L / LY68L6400 / ESP-PSRAM64 / IPS6404: MFID=0x0D, KGD=0x5D */
    if (id0 != 0x0Du || id1 != 0x5Du) {
        qmi_hw->direct_csr = saved_csr & ~QMI_DIRECT_CSR_EN_BITS;
        while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
        return 0u;
    }

    /* Enter QPI mode (0x35) */
    hw_set_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    (void)psram_qmi_direct_xfer(PSRAM_CMD_QUAD_EN);
    hw_clear_bits(&qmi_hw->direct_csr, QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    qmi_hw->m[1].timing = m1_timing;

    /* QPI Fast Read Quad (0xEB): Q prefix (8b), Q addr (24b), Q dummy (6 clocks = 24b), Q data */
    qmi_hw->m[1].rfmt =
        (QMI_M1_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_PREFIX_WIDTH_LSB) |
        (QMI_M1_RFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_RFMT_ADDR_WIDTH_LSB)   |
        (QMI_M1_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_SUFFIX_WIDTH_LSB) |
        (QMI_M1_RFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_RFMT_DUMMY_WIDTH_LSB)  |
        (QMI_M1_RFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_RFMT_DATA_WIDTH_LSB)   |
        (QMI_M1_RFMT_PREFIX_LEN_VALUE_8   << QMI_M1_RFMT_PREFIX_LEN_LSB)   |
        (QMI_M1_RFMT_DUMMY_LEN_VALUE_24   << QMI_M1_RFMT_DUMMY_LEN_LSB);
    qmi_hw->m[1].rcmd = (PSRAM_CMD_Q_READ << QMI_M1_RCMD_PREFIX_LSB);

    /* QPI Quad Write (0x38): Q prefix (8b), Q addr (24b), no dummy, Q data */
    qmi_hw->m[1].wfmt =
        (QMI_M1_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_PREFIX_WIDTH_LSB) |
        (QMI_M1_WFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_WFMT_ADDR_WIDTH_LSB)   |
        (QMI_M1_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_SUFFIX_WIDTH_LSB) |
        (QMI_M1_WFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_WFMT_DUMMY_WIDTH_LSB)  |
        (QMI_M1_WFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_WFMT_DATA_WIDTH_LSB)   |
        (QMI_M1_WFMT_PREFIX_LEN_VALUE_8   << QMI_M1_WFMT_PREFIX_LEN_LSB);
    qmi_hw->m[1].wcmd = (PSRAM_CMD_Q_WRITE << QMI_M1_WCMD_PREFIX_LSB);

    /* Ensure identity ATRANS[4..7] mapping for M1 (0x11000000..0x11FFFFFF) */
    for (uint32_t i = 0; i < 4u; i++) {
        qmi_hw->atrans[4u + i] = (0x400u << QMI_ATRANS4_SIZE_LSB) | (i * 0x400u);
    }

    /* Exit QMI direct mode and allow writes through XIP M1 */
    qmi_hw->direct_csr = saved_csr & ~QMI_DIRECT_CSR_EN_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
    return 0x100u | (uint32_t)id2;
}

static uint32_t s_m1_timing;

/* Update QMI M1 timing from SRAM with IRQs masked (used if boot self-test
 * needs to adjust rxdelay). */
static void __no_inline_not_in_flash_func(psram_apply_m1_timing)(uint32_t m1_timing) {
    uint32_t ints = save_and_disable_interrupts();
    qmi_hw->m[1].timing = m1_timing;
    __asm volatile("dsb\nisb" ::: "memory");
    restore_interrupts(ints);
}

/* Stress-verify physical QMI PSRAM reads & writes through the uncached alias
 * (0x15000000, bypassing the 16 KB XIP cache) across multiple 1024-byte
 * pagebreak boundaries at both the start and end of the detected chip. */
static bool psram_verify_uncached(uint32_t detected) {
    enum { TEST_WORDS = 1024u }; /* 4 KB = 4 x 1024 B pagebreak spans */
    const uint32_t offsets[2] = { 0u, detected - (TEST_WORDS * 4u) };
    for (int pass = 0; pass < 2; pass++) {
        uint32_t xor_mask = pass ? 0xFFFFFFFFu : 0u;
        for (int r = 0; r < 2; r++) {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(PSRAM_XIP_UNCACHED + offsets[r]);
            uint32_t s = 0xA55A1234u ^ ((uint32_t)r * 0x9E3779B9u) ^ xor_mask;
            for (uint32_t i = 0; i < TEST_WORDS; i++) {
                s ^= s << 13;
                s ^= s >> 17;
                s ^= s << 5;
                p[i] = s;
            }
        }
        __asm volatile("dsb" ::: "memory");
        /* Read back twice to catch intermittent single-bit RXDELAY edge errors. */
        for (int rd = 0; rd < 2; rd++) {
            for (int r = 0; r < 2; r++) {
                volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(PSRAM_XIP_UNCACHED + offsets[r]);
                uint32_t s = 0xA55A1234u ^ ((uint32_t)r * 0x9E3779B9u) ^ xor_mask;
                for (uint32_t i = 0; i < TEST_WORDS; i++) {
                    s ^= s << 13;
                    s ^= s >> 17;
                    s ^= s << 5;
                    if (p[i] != s) {
                        return false;
                    }
                }
            }
        }
    }
    for (int r = 0; r < 2; r++) {
        volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(PSRAM_XIP_UNCACHED + offsets[r]);
        for (uint32_t i = 0; i < TEST_WORDS; i++) {
            p[i] = 0u;
        }
    }
    __asm volatile("dsb" ::: "memory");
    return true;
}

/* Registered with pico-sdk flash_set_qmi_cs1_setup_function() so every
 * flash_range_erase() / flash_range_program() restores QPI M1 read & write
 * framing and WRITABLE_M1 after ROM flash_exit_xip() completes.
 * Runs strictly from SRAM with zero flash references. */
static void __no_inline_not_in_flash_func(psram_qmi_cs1_restore)(void) {
    qmi_hw->m[1].timing = s_m1_timing;
    qmi_hw->m[1].rfmt =
        (QMI_M1_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_PREFIX_WIDTH_LSB) |
        (QMI_M1_RFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_RFMT_ADDR_WIDTH_LSB)   |
        (QMI_M1_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_SUFFIX_WIDTH_LSB) |
        (QMI_M1_RFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_RFMT_DUMMY_WIDTH_LSB)  |
        (QMI_M1_RFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_RFMT_DATA_WIDTH_LSB)   |
        (QMI_M1_RFMT_PREFIX_LEN_VALUE_8   << QMI_M1_RFMT_PREFIX_LEN_LSB)   |
        (QMI_M1_RFMT_DUMMY_LEN_VALUE_24   << QMI_M1_RFMT_DUMMY_LEN_LSB);
    qmi_hw->m[1].rcmd = (PSRAM_CMD_Q_READ << QMI_M1_RCMD_PREFIX_LSB);
    qmi_hw->m[1].wfmt =
        (QMI_M1_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_PREFIX_WIDTH_LSB) |
        (QMI_M1_WFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_WFMT_ADDR_WIDTH_LSB)   |
        (QMI_M1_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_SUFFIX_WIDTH_LSB) |
        (QMI_M1_WFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_WFMT_DUMMY_WIDTH_LSB)  |
        (QMI_M1_WFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_WFMT_DATA_WIDTH_LSB)   |
        (QMI_M1_WFMT_PREFIX_LEN_VALUE_8   << QMI_M1_WFMT_PREFIX_LEN_LSB);
    qmi_hw->m[1].wcmd = (PSRAM_CMD_Q_WRITE << QMI_M1_WCMD_PREFIX_LSB);
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
}

#endif /* !BTGW_PSRAM_HOST_TEST && !PICO_RP2040 && CONFIG_PSRAM */

/* ---- Coalescing first-fit PSRAM allocator --------------------------------- */

#define PSRAM_BLK_MAGIC 0x5053524Du /* "PSRM" */
#define PSRAM_ALIGN(n)  (((size_t)(n) + 7u) & ~(size_t)7u)

typedef struct psram_blk {
    uint32_t          magic;
    uint32_t          size;     /* payload bytes (8-byte aligned) */
    uint8_t           used;
    uint8_t           pad[3];
    void             *owner;
    struct psram_blk *next;
    struct psram_blk *prev;
} psram_blk_t;

typedef struct {
    uint8_t           active;
    uint8_t           complete;
    uint8_t           pad[2];
    char              name[PSRAM_CACHE_NAME_MAX];
    char              target[PSRAM_CACHE_TARGET_MAX];
    uint8_t           sha256[32];
    uint32_t          crc32;
    uint32_t          size;
    uint32_t          capacity;
    uint32_t          flags;
    uint32_t          created_ms;
    uint32_t          last_used_ms;
    uint32_t          use_count;
    uint8_t          *data;
    sha256_ctx_t      sha_ctx;
} cache_slot_t;

static uint8_t      *s_base;
static uint32_t      s_size;
static int8_t        s_cs_pin = -1;
static bool          s_inited;
static psram_blk_t  *s_head;
static cache_slot_t  s_cache[PSRAM_CACHE_MAX_ENTRIES];

static int           s_cache_owner_tag; /* unique owner address for cache allocations */
#define CACHE_OWNER  ((void *)&s_cache_owner_tag)

static void heap_setup(void *base, size_t size) {
    memset(s_cache, 0, sizeof s_cache);
    s_base = NULL;
    s_size = 0u;
    s_head = NULL;
    if (!base || size <= sizeof(psram_blk_t) + 64u) {
        return;
    }
    uintptr_t p = ((uintptr_t)base + 7u) & ~(uintptr_t)7u;
    size_t trim = (size_t)(p - (uintptr_t)base);
    size_t usable = (size - trim) & ~(size_t)7u;
    if (usable <= sizeof(psram_blk_t) + 64u) {
        return;
    }
    s_base = (uint8_t *)p;
    s_size = (uint32_t)usable;
    psram_blk_t *b = (psram_blk_t *)s_base;
    b->magic = PSRAM_BLK_MAGIC;
    b->size  = (uint32_t)(usable - sizeof(psram_blk_t));
    b->used  = 0u;
    b->owner = NULL;
    b->next  = NULL;
    b->prev  = NULL;
    s_head = b;
}

void psram_init_buffer(void *base, size_t size) {
    s_inited = true;
    s_cs_pin = -1;
    heap_setup(base, size);
}

uint32_t psram_init(void) {
    if (s_inited) { return s_size; }
    s_inited = true;
    s_cs_pin = -1;
    s_base = NULL;
    s_size = 0u;
    s_head = NULL;

#if !defined(BTGW_PSRAM_HOST_TEST) && !PICO_RP2040 && CONFIG_PSRAM
    int pin = psram_select_cs_pin();
    if (pin < 0) {
        printf("psram: disabled (no XIP_CS1 pin configured for %s)\n", PICO_BOARD);
        return 0u;
    }

    /* Pre-compute QMI M1 timing in normal flash code before masking IRQs / direct mode. */
    uint32_t sys_hz = clock_get_hz(clk_sys);
    uint32_t max_psram_hz = 109000000u;
    uint32_t clkdiv = (sys_hz + max_psram_hz - 1u) / max_psram_hz;
    if (clkdiv < 2u) { clkdiv = 2u; }
    if (clkdiv > 255u) { clkdiv = 255u; }

    /* tCEM <= 8 us (units of 64 clk_sys cycles; subtract 1 for margin). */
    uint32_t max_sel = (uint32_t)(((uint64_t)sys_hz * 8ULL) / (1000000ULL * 64ULL));
    if (max_sel > 1u) { max_sel -= 1u; }
    if (max_sel > 63u) { max_sel = 63u; }
    if (max_sel < 1u) { max_sel = 1u; }

    /* tCPH >= 50 ns (units of clk_sys cycles). */
    uint32_t min_desel = (uint32_t)(((uint64_t)sys_hz * 50ULL + 999999999ULL) / 1000000000ULL);
    if (min_desel > 31u) { min_desel = 31u; }
    if (min_desel < 2u) { min_desel = 2u; }

    /* RXDELAY is in half clk_sys cycles (RP2350 QMI M1_TIMING).
     * Standard RP2350 formula: rxdelay = clkdiv (+1 if SCK > 100 MHz), max 7.
     * At 150 MHz (clkdiv=2, 75 MHz SCK): rxdelay=2 (6.67 ns).
     * At 240 MHz (clkdiv=3, 80 MHz SCK): rxdelay=3 (6.25 ns). */
    uint32_t rxdelay = clkdiv;
    if (sys_hz / clkdiv > 100000000u) {
        rxdelay += 1u;
    }
    if (rxdelay > 7u) { rxdelay = 7u; }

    uint32_t m1_timing_base =
        (1u << QMI_M1_TIMING_COOLDOWN_LSB) |
        (QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB) |
        (max_sel << QMI_M1_TIMING_MAX_SELECT_LSB) |
        (min_desel << QMI_M1_TIMING_MIN_DESELECT_LSB) |
        (clkdiv << QMI_M1_TIMING_CLKDIV_LSB);
    uint32_t m1_timing = m1_timing_base | (rxdelay << QMI_M1_TIMING_RXDELAY_LSB);

    /* Configure CS1 pin and probe in SRAM with IRQs masked. */
    gpio_set_function((uint)pin, GPIO_FUNC_XIP_CS1);
    uint32_t ints = save_and_disable_interrupts();
    uint32_t raw_id2 = psram_hw_probe_qmi(m1_timing);
    restore_interrupts(ints);

    if (raw_id2 == 0u) {
        gpio_set_function((uint)pin, GPIO_FUNC_NULL);
        printf("psram: not detected on GP%d\n", pin);
        return 0u;
    }

    uint32_t density_code = ((raw_id2 & 0xFFu) >> 5) & 0x7u;
    uint32_t detected;
    switch (density_code) {
        case 0u: detected = 2u * 1024u * 1024u; break;
        case 1u: detected = 4u * 1024u * 1024u; break;
        case 2u: detected = 8u * 1024u * 1024u; break;
        case 4u: detected = 16u * 1024u * 1024u; break;
        default: detected = 8u * 1024u * 1024u; break;
    }
    if (detected > PSRAM_MAX_SIZE) { detected = PSRAM_MAX_SIZE; }

    /* Uncached multi-page read/write verification across 1024-byte pagebreak
     * boundaries. If nominal rxdelay shows any bit error, try adjacent taps. */
    bool verify_ok = psram_verify_uncached(detected);
    if (!verify_ok) {
        const int8_t deltas[2] = { 1, -1 };
        for (int k = 0; k < 2 && !verify_ok; k++) {
            int cand = (int)rxdelay + (int)deltas[k];
            if (cand < 1 || cand > 7) { continue; }
            uint32_t cand_timing = m1_timing_base | ((uint32_t)cand << QMI_M1_TIMING_RXDELAY_LSB);
            psram_apply_m1_timing(cand_timing);
            if (psram_verify_uncached(detected)) {
                rxdelay = (uint32_t)cand;
                m1_timing = cand_timing;
                verify_ok = true;
            }
        }
    }
    if (!verify_ok) {
        hw_clear_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
        gpio_set_function((uint)pin, GPIO_FUNC_NULL);
        printf("psram: GP%d ID ok (%u KB) but uncached readback verify failed\n", pin, (unsigned)(detected / 1024u));
        return 0u;
    }

    s_m1_timing = m1_timing;
    flash_set_qmi_cs1_setup_function(psram_qmi_cs1_restore);
    s_cs_pin = (int8_t)pin;
    pins_reserve((uint8_t)pin, PIN_FN_SPI, "psram");
    heap_setup((void *)(uintptr_t)PSRAM_XIP_BASE, detected);
    printf("psram: %u KB ready on GP%d @ 0x%08x (clkdiv=%u rxdelay=%u)\n",
           (unsigned)(s_size / 1024u), pin, (unsigned)PSRAM_XIP_BASE,
           (unsigned)clkdiv, (unsigned)rxdelay);
    return s_size;
#else
    return 0u;
#endif
}

bool psram_available(void) { return s_size > 0u && s_base != NULL; }
uint32_t psram_size(void)  { return s_size; }

void *psram_alloc(size_t size, void *owner) {
    if (!s_head || size == 0u) { return NULL; }
    size_t want = PSRAM_ALIGN(size);
    if (want > s_size) { return NULL; }

    for (psram_blk_t *b = s_head; b; b = b->next) {
        if (b->magic != PSRAM_BLK_MAGIC) { return NULL; }
        if (b->used || b->size < want) { continue; }

        size_t rem = (size_t)b->size - want;
        if (rem >= sizeof(psram_blk_t) + 32u) {
            psram_blk_t *nb = (psram_blk_t *)((uint8_t *)(b + 1) + want);
            nb->magic = PSRAM_BLK_MAGIC;
            nb->size  = (uint32_t)(rem - sizeof(psram_blk_t));
            nb->used  = 0u;
            nb->owner = NULL;
            nb->next  = b->next;
            nb->prev  = b;
            if (b->next) { b->next->prev = nb; }
            b->next = nb;
            b->size = (uint32_t)want;
        }
        b->used  = 1u;
        b->owner = owner;
        return (void *)(b + 1);
    }
    return NULL;
}

void psram_free(void *ptr) {
    if (!ptr || !s_base || !s_head) { return; }
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t lo = (uintptr_t)s_base + sizeof(psram_blk_t);
    uintptr_t hi = (uintptr_t)s_base + s_size;
    if (p < lo || p >= hi) { return; }

    psram_blk_t *b = ((psram_blk_t *)ptr) - 1;
    if (b->magic != PSRAM_BLK_MAGIC || !b->used) { return; }
    b->used  = 0u;
    b->owner = NULL;

    /* Coalesce with next free block */
    if (b->next && !b->next->used && b->next->magic == PSRAM_BLK_MAGIC) {
        psram_blk_t *nx = b->next;
        b->size += (uint32_t)(sizeof(psram_blk_t) + nx->size);
        b->next = nx->next;
        if (nx->next) { nx->next->prev = b; }
        nx->magic = 0u;
    }
    /* Coalesce with previous free block */
    if (b->prev && !b->prev->used && b->prev->magic == PSRAM_BLK_MAGIC) {
        psram_blk_t *pv = b->prev;
        pv->size += (uint32_t)(sizeof(psram_blk_t) + b->size);
        pv->next = b->next;
        if (b->next) { b->next->prev = pv; }
        b->magic = 0u;
    }
}

void psram_free_owner(void *owner) {
    if (!owner || !s_head) { return; }
    psram_blk_t *b = s_head;
    while (b) {
        if (b->magic != PSRAM_BLK_MAGIC) { break; }
        psram_blk_t *nx = b->next;
        if (b->used && b->owner == owner) {
            psram_free((void *)(b + 1));
            /* Coalescing may have merged with nx; restart cleanly from prev or head */
            b = s_head;
            continue;
        }
        b = nx;
    }
}

void psram_stats(psram_stats_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    out->present = psram_available() ? 1u : 0u;
    out->cs_pin  = s_cs_pin;
    out->size    = s_size;
    if (!out->present) { return; }

    for (psram_blk_t *b = s_head; b; b = b->next) {
        if (b->magic != PSRAM_BLK_MAGIC) { break; }
        if (b->used) {
            out->used += b->size + (uint32_t)sizeof(psram_blk_t);
            out->alloc_count++;
        } else {
            out->free += b->size;
            if (b->size > out->largest_free) { out->largest_free = b->size; }
        }
    }
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            out->cache_count++;
            out->cache_bytes += s_cache[i].size;
        }
    }
}

size_t psram_info_json(char *dst, size_t cap) {
    if (!dst || cap == 0u) { return 0u; }
    psram_stats_t st;
    psram_stats(&st);
    int n = snprintf(dst, cap,
                     "{\"present\":%s,\"cs_pin\":%d,\"size\":%lu,\"used\":%lu,"
                     "\"free\":%lu,\"largest_free\":%lu,\"alloc_count\":%lu,"
                     "\"cache_count\":%u,\"cache_bytes\":%lu}",
                     st.present ? "true" : "false", (int)st.cs_pin,
                     (unsigned long)st.size, (unsigned long)st.used,
                     (unsigned long)st.free, (unsigned long)st.largest_free,
                     (unsigned long)st.alloc_count, (unsigned)st.cache_count,
                     (unsigned long)st.cache_bytes);
    if (n < 0) { dst[0] = 0; return 0u; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}

/* ---- Named Content-Addressed PSRAM Cache ---------------------------------- */

static bool valid_cache_name(const char *name) {
    if (!name || !name[0]) { return false; }
    size_t len = strlen(name);
    if (len >= PSRAM_CACHE_NAME_MAX) { return false; }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == '"' || c == '\\' || c == '/') { return false; }
    }
    return true;
}

static void fill_cache_info(const cache_slot_t *s, psram_cache_info_t *out) {
    if (!s || !out) { return; }
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", s->name);
    snprintf(out->target, sizeof out->target, "%s", s->target);
    memcpy(out->sha256, s->sha256, 32u);
    out->crc32        = s->crc32;
    out->size         = s->size;
    out->flags        = s->flags;
    out->created_ms   = s->created_ms;
    out->last_used_ms = s->last_used_ms;
    out->use_count    = s->use_count;
}

static void free_cache_slot(cache_slot_t *s) {
    if (s->data) {
        psram_free(s->data);
        s->data = NULL;
    }
    memset(s, 0, sizeof *s);
}

/* Evict the least-recently-used unpinned complete cache slot. Returns true if one was evicted. */
static bool evict_one_lru(const char *skip_name) {
    int best = -1;
    uint32_t oldest = 0u;
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        cache_slot_t *s = &s_cache[i];
        if (!s->active || !s->complete) { continue; }
        if (s->flags & PSRAM_CACHE_FLAG_PINNED) { continue; }
        if (skip_name && strcmp(s->name, skip_name) == 0) { continue; }
        if (best < 0 || (int32_t)(s->last_used_ms - oldest) < 0) {
            best = (int)i;
            oldest = s->last_used_ms;
        }
    }
    if (best < 0) { return false; }
    free_cache_slot(&s_cache[best]);
    return true;
}

static cache_slot_t *find_complete_by_name(const char *name) {
    if (!name || !name[0]) { return NULL; }
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete && strcmp(s_cache[i].name, name) == 0) {
            return &s_cache[i];
        }
    }
    return NULL;
}

int psram_cache_begin(const char *name, const char *target, uint32_t expected_size, uint32_t flags) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    if (!valid_cache_name(name) || expected_size == 0u || expected_size >= s_size) {
        return PSRAM_EINVAL;
    }

    /* Find a free cache slot (evict LRU if table is full). */
    int idx = -1;
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (!s_cache[i].active) { idx = (int)i; break; }
    }
    if (idx < 0) {
        if (!evict_one_lru(NULL)) { return PSRAM_ENOSPC; }
        for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
            if (!s_cache[i].active) { idx = (int)i; break; }
        }
        if (idx < 0) { return PSRAM_ENOSPC; }
    }

    /* Allocate PSRAM backing storage, evicting unpinned LRU entries if needed. */
    uint8_t *buf = (uint8_t *)psram_alloc(expected_size, CACHE_OWNER);
    while (!buf && evict_one_lru(name)) {
        buf = (uint8_t *)psram_alloc(expected_size, CACHE_OWNER);
    }
    /* Last resort: if replacing an existing unpinned entry with the same name, free it first. */
    if (!buf) {
        cache_slot_t *old = find_complete_by_name(name);
        if (old && !(old->flags & PSRAM_CACHE_FLAG_PINNED)) {
            free_cache_slot(old);
            buf = (uint8_t *)psram_alloc(expected_size, CACHE_OWNER);
        }
    }
    if (!buf) { return PSRAM_ENOMEM; }

    cache_slot_t *s = &s_cache[idx];
    memset(s, 0, sizeof *s);
    s->active     = 1u;
    s->complete   = 0u;
    snprintf(s->name, sizeof s->name, "%s", name);
    snprintf(s->target, sizeof s->target, "%s", (target && target[0]) ? target : "");
    s->capacity   = expected_size;
    s->size       = 0u;
    s->flags      = flags & PSRAM_CACHE_FLAG_PINNED;
    s->created_ms = psram_now_ms();
    s->last_used_ms = s->created_ms;
    s->data       = buf;
    s->crc32      = 0u;
    sha256_init(&s->sha_ctx);
    return idx;
}

int psram_cache_write(int handle, const void *src, uint32_t len) {
    if (handle < 0 || (uint32_t)handle >= PSRAM_CACHE_MAX_ENTRIES) { return PSRAM_EINVAL; }
    cache_slot_t *s = &s_cache[handle];
    if (!s->active || s->complete || !s->data) { return PSRAM_ESTATE; }
    if (len == 0u) { return 0; }
    if (!src) { return PSRAM_EINVAL; }
    if (s->size + len > s->capacity) { return PSRAM_ENOSPC; }

    memcpy(s->data + s->size, src, len);
    sha256_update(&s->sha_ctx, src, len);
    s->crc32 = crc32_update(s->crc32, src, len);
    s->size += len;
    return (int)len;
}

int psram_cache_commit(int handle, const uint8_t *expect_sha256) {
    if (handle < 0 || (uint32_t)handle >= PSRAM_CACHE_MAX_ENTRIES) { return PSRAM_EINVAL; }
    cache_slot_t *s = &s_cache[handle];
    if (!s->active || s->complete || !s->data) { return PSRAM_ESTATE; }
    if (s->size == 0u) {
        free_cache_slot(s);
        return PSRAM_EINVAL;
    }

    sha256_final(&s->sha_ctx, s->sha256);
    if (expect_sha256 && memcmp(s->sha256, expect_sha256, 32u) != 0) {
        free_cache_slot(s);
        return PSRAM_ECRC;
    }

#if !defined(BTGW_PSRAM_HOST_TEST) && !PICO_RP2040 && CONFIG_PSRAM
    /* Flush dirty write-back XIP cache lines for this cached image to the PSRAM die
     * using range-clean (avoids RP2350-E11 full-cache invalidation of Flash XIP lines). */
    uintptr_t off = ((uintptr_t)s->data - XIP_BASE) & ~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u);
    uintptr_t end = (((uintptr_t)s->data + s->size - XIP_BASE) + (XIP_CACHE_LINE_SIZE - 1u)) &
                    ~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u);
    if (end > off) {
        xip_cache_clean_range(off, end - off);
    }
#endif

    /* Atomically replace any older complete entry with the same name. */
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if ((int)i != handle && s_cache[i].active && s_cache[i].complete &&
            strcmp(s_cache[i].name, s->name) == 0) {
            free_cache_slot(&s_cache[i]);
        }
    }

    s->complete = 1u;
    s->last_used_ms = psram_now_ms();
    return PSRAM_OK;
}

void psram_cache_abort(int handle) {
    if (handle < 0 || (uint32_t)handle >= PSRAM_CACHE_MAX_ENTRIES) { return; }
    cache_slot_t *s = &s_cache[handle];
    if (s->active && !s->complete) {
        free_cache_slot(s);
    }
}

int psram_cache_stat(const char *name, psram_cache_info_t *out) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    cache_slot_t *s = find_complete_by_name(name);
    if (!s) { return PSRAM_ENOENT; }
    if (out) { fill_cache_info(s, out); }
    return PSRAM_OK;
}

int psram_cache_find_sha256(const uint8_t sha256[32], psram_cache_info_t *out) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    if (!sha256) { return PSRAM_EINVAL; }
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete &&
            memcmp(s_cache[i].sha256, sha256, 32u) == 0) {
            if (out) { fill_cache_info(&s_cache[i], out); }
            return PSRAM_OK;
        }
    }
    return PSRAM_ENOENT;
}

const void *psram_cache_map(const char *name, uint32_t *size_out) {
    if (size_out) { *size_out = 0u; }
    if (!psram_available()) { return NULL; }
    cache_slot_t *s = find_complete_by_name(name);
    if (!s || !s->data) { return NULL; }
    s->last_used_ms = psram_now_ms();
    s->use_count++;
    if (size_out) { *size_out = s->size; }
    return s->data;
}

int psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    if (!dst && len > 0u) { return PSRAM_EINVAL; }
    cache_slot_t *s = find_complete_by_name(name);
    if (!s || !s->data) { return PSRAM_ENOENT; }
    if (off >= s->size) { return 0; }
    uint32_t avail = s->size - off;
    uint32_t n = len < avail ? len : avail;
    if (n > 0u) {
        memcpy(dst, s->data + off, n);
    }
    s->last_used_ms = psram_now_ms();
    return (int)n;
}

int psram_cache_list(uint32_t idx, psram_cache_info_t *out) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    uint32_t seen = 0u;
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            if (seen == idx) {
                if (out) { fill_cache_info(&s_cache[i], out); }
                return PSRAM_OK;
            }
            seen++;
        }
    }
    return PSRAM_ENOENT;
}

int psram_cache_delete(const char *name) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    cache_slot_t *s = find_complete_by_name(name);
    if (!s) { return PSRAM_ENOENT; }
    free_cache_slot(s);
    return PSRAM_OK;
}

int psram_cache_clear(bool include_pinned) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    int count = 0;
    for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            if (!include_pinned && (s_cache[i].flags & PSRAM_CACHE_FLAG_PINNED)) {
                continue;
            }
            free_cache_slot(&s_cache[i]);
            count++;
        }
    }
    return count;
}

int psram_cache_pin(const char *name, bool pinned) {
    if (!psram_available()) { return PSRAM_ENODEV; }
    cache_slot_t *s = find_complete_by_name(name);
    if (!s) { return PSRAM_ENOENT; }
    if (pinned) { s->flags |= PSRAM_CACHE_FLAG_PINNED; }
    else        { s->flags &= ~PSRAM_CACHE_FLAG_PINNED; }
    return PSRAM_OK;
}

#endif /* !BTGW_PSRAM_HOST_TEST && (PICO_RP2040 || !CONFIG_PSRAM) */

void psram_sha256_hex(const uint8_t sha[32], char out[65]) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = hx[(sha[i] >> 4) & 0xFu];
        out[i * 2 + 1] = hx[sha[i] & 0xFu];
    }
    out[64] = '\0';
}

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

bool psram_parse_sha256_hex(const char *hex, uint8_t out[32]) {
    if (!hex || !out || strlen(hex) != 64u) { return false; }
    for (int i = 0; i < 32; i++) {
        int hi = hex_nib(hex[i * 2]);
        int lo = hex_nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) { return false; }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}
