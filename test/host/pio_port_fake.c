/*
 * Host stand-in for src/io/pio_port_pico.c: 3 blocks, 4 machines, 32 words.
 * Instruction memory can be dropped, the way the real INSTR_MEM cannot be read.
 * GPIO base moves, so a test can refuse one window and land on another.
 */
#include "io/pio_port.h"

#include <stdio.h>
#include <string.h>

#define BLOCKS 3
#define SMS    4
#define WORDS  32

static uint16_t s_mem[BLOCKS][WORDS];
static int s_dropped;
static int s_base[BLOCKS];
static uint8_t s_sm[BLOCKS];
static char s_pin_owner[48][24];
static uint8_t s_pin_sticky[48];
/* func: 0 untouched, 1 SIO, 2 PIO. dir: 0 in, 1 out. pull: 0 none, 1 up, 2 down. */
static uint8_t s_pin_func[48];
static uint8_t s_pin_dir[48];
static uint8_t s_pin_pull[48];
static uint8_t s_pin_ever_out[48];
static int s_forced_outputs;

static uint8_t s_tx_n[BLOCKS][SMS];
static uint8_t s_rx_n[BLOCKS][SMS];
static uint8_t s_tx_cap[BLOCKS][SMS];
static uint8_t s_rx_cap[BLOCKS][SMS];
static uint32_t s_tx[BLOCKS][SMS][8];
static uint32_t s_rx[BLOCKS][SMS][8];
static int s_ready;

static void ensure(void) {
    if (s_ready) { return; }
    s_ready = 1;
    for (int b = 0; b < BLOCKS; b++) {
        s_base[b] = -1;
        for (int sm = 0; sm < SMS; sm++) {
            s_tx_cap[b][sm] = 4;
            s_rx_cap[b][sm] = 4;
        }
    }
}

void pio_port_fake_reserve(int pin, const char *owner) {
    if (pin < 0 || pin >= 48) { return; }
    snprintf(s_pin_owner[pin], sizeof s_pin_owner[pin], "%s", owner ? owner : "");
    s_pin_sticky[pin] = 1;
}

void pio_port_fake_drop_instr(void) {
    s_dropped = 1;
    memset(s_mem, 0, sizeof s_mem);
}

int pio_port_fake_dropped(void) { return s_dropped; }

uint16_t pio_port_fake_mem(int block, int offset) {
    if (block < 0 || block >= BLOCKS || offset < 0 || offset >= WORDS) { return 0; }
    return s_mem[block][offset];
}

int pio_port_nblocks(void) { return BLOCKS; }
int pio_port_base_movable(void) { return 1; }
void *pio_port_instance(int block) { (void)block; return NULL; }

int pio_port_set_gpio_base(int block, int base) {
    ensure();
    if (block < 0 || block >= BLOCKS || (base != 0 && base != 16)) { return -1; }
    s_base[block] = base;
    return 0;
}

static int classify(int pin, const char *owner, char *who, size_t who_cap) {
    if (pin < 0 || pin >= 48) { return -2; }
    if (!s_pin_owner[pin][0]) { return 0; }
    if (owner && strcmp(s_pin_owner[pin], owner) == 0) { return 1; }
    if (who && who_cap) { snprintf(who, who_cap, "%s", s_pin_owner[pin]); }
    return -1;
}

int pio_port_pin_check(int pin, const char *owner, char *who, size_t who_cap) {
    int c = classify(pin, owner, who, who_cap);
    return c < 0 ? c : 0;
}

int pio_port_pin_take(int pin, const char *owner, int *took, char *who, size_t who_cap) {
    if (took) { *took = 0; }
    int c = classify(pin, owner, who, who_cap);
    if (c < 0) { return c; }
    if (c == 1) { return 0; }
    snprintf(s_pin_owner[pin], sizeof s_pin_owner[pin], "%s", owner ? owner : "");
    if (took) { *took = 1; }
    return 0;
}

void pio_port_pin_give(int pin, const char *owner) {
    if (pin < 0 || pin >= 48 || s_pin_sticky[pin]) { return; }
    if (owner && strcmp(s_pin_owner[pin], owner) == 0) { s_pin_owner[pin][0] = 0; }
}

int pio_port_sm_claim(int block, int sm) {
    ensure();
    if (block < 0 || block >= BLOCKS || sm < 0 || sm >= SMS) { return -1; }
    if (s_sm[block] & (1u << sm)) { return -1; }
    s_sm[block] = (uint8_t)(s_sm[block] | (1u << sm));
    return 0;
}

void pio_port_sm_unclaim(int block, int sm) {
    if (block < 0 || block >= BLOCKS || sm < 0 || sm >= SMS) { return; }
    s_sm[block] = (uint8_t)(s_sm[block] & ~(1u << sm));
    s_tx_n[block][sm] = 0;
    s_rx_n[block][sm] = 0;
    s_tx_cap[block][sm] = 4;
    s_rx_cap[block][sm] = 4;
}

void pio_port_write_instr(int block, int offset, const uint16_t *words, int n) {
    if (s_dropped || block < 0 || block >= BLOCKS || !words) { return; }
    if (offset < 0 || n < 0 || offset + n > WORDS) { return; }
    memcpy(&s_mem[block][offset], words, (size_t)n * sizeof(uint16_t));
}

void pio_port_clear_instr(int block, int offset, int n) {
    if (block < 0 || block >= BLOCKS || offset < 0 || n < 0 || offset + n > WORDS) { return; }
    memset(&s_mem[block][offset], 0, (size_t)n * sizeof(uint16_t));
}

static uint32_t pin_run_mask(int base, int count) {
    if (count <= 0 || base < 0 || base >= 32) { return 0; }
    int n = count;
    if (base + n > 32) { n = 32 - base; }
    return n >= 32 ? 0xffffffffu : ((1u << n) - 1u) << base;
}

static void note_out(int pin) {
    if (pin < 0 || pin >= 48) { return; }
    s_pin_dir[pin] = 1;
    s_pin_ever_out[pin] = 1;
}

int pio_port_sm_init(int block, int sm, const pio_port_smcfg_t *cfg,
                     const pio_port_pincfg_t *pins) {
    ensure();
    if (block < 0 || block >= BLOCKS || sm < 0 || sm >= SMS || !cfg) { return -1; }
    if (cfg->fifo_join == 1) { s_tx_cap[block][sm] = 8; s_rx_cap[block][sm] = 0; }
    else if (cfg->fifo_join == 2) { s_tx_cap[block][sm] = 0; s_rx_cap[block][sm] = 8; }
    else { s_tx_cap[block][sm] = 4; s_rx_cap[block][sm] = 4; }
    s_tx_n[block][sm] = 0;
    s_rx_n[block][sm] = 0;
    uint32_t mapped = pin_run_mask(cfg->out_base, cfg->out_count) |
                      pin_run_mask(cfg->set_base, cfg->set_count) |
                      pin_run_mask(cfg->sideset_base, cfg->sideset_count);
    if (!pins) {
        for (int pin = 0; pin < 32; pin++) {
            if ((mapped & (1u << pin)) == 0) { continue; }
            s_pin_func[pin] = 2;
            note_out(pin);
            s_forced_outputs++;
        }
        return 0;
    }
    uint32_t touch = pins->claimed | mapped | pins->pull_up | pins->pull_down | pins->pull_none;
    for (int pin = 0; pin < 32; pin++) {
        if ((touch & (1u << pin)) == 0) { continue; }
        if (s_pin_func[pin] == 2) { s_pin_dir[pin] = 0; }
        s_pin_func[pin] = 1;
        int out = (mapped & (1u << pin)) && (pins->pindirs_init & (1u << pin));
        if (out) { note_out(pin); }
        else { s_pin_dir[pin] = 0; }
        if (pins->pull_up & (1u << pin)) { s_pin_pull[pin] = 1; }
        else if (pins->pull_down & (1u << pin)) { s_pin_pull[pin] = 2; }
        else { s_pin_pull[pin] = 0; }
        s_pin_func[pin] = 2;
    }
    return 0;
}

void pio_port_sm_enable(int block, int sm, int on) { (void)block; (void)sm; (void)on; }

int pio_port_put(int block, int sm, uint32_t word) {
    ensure();
    if (block < 0 || block >= BLOCKS || sm < 0 || sm >= SMS) { return -1; }
    if (s_tx_n[block][sm] >= s_tx_cap[block][sm]) { return -1; }
    s_tx[block][sm][s_tx_n[block][sm]++] = word;
    return 0;
}

int pio_port_get(int block, int sm, uint32_t *word) {
    ensure();
    if (block < 0 || block >= BLOCKS || sm < 0 || sm >= SMS || !word) { return -1; }
    if (s_rx_n[block][sm] == 0) { return -1; }
    *word = s_rx[block][sm][0];
    s_rx_n[block][sm]--;
    memmove(&s_rx[block][sm][0], &s_rx[block][sm][1], s_rx_n[block][sm] * sizeof(uint32_t));
    return 0;
}

void pio_port_levels(int block, int sm, uint32_t *tx, uint32_t *rx) {
    ensure();
    if (tx) { *tx = (block >= 0 && sm >= 0) ? s_tx_n[block][sm] : 0; }
    if (rx) { *rx = (block >= 0 && sm >= 0) ? s_rx_n[block][sm] : 0; }
}

void pio_port_irq_arm(int block, int line, int sm, uint32_t sources, uint32_t instr_flags) {
    (void)block; (void)line; (void)sm; (void)sources; (void)instr_flags;
}
void pio_port_irq_disarm(int block, int line) { (void)block; (void)line; }
void pio_port_irq_unmask(int block, int line) { (void)block; (void)line; }
void pio_port_gpio_init(int block, int pin) {
    (void)block;
    if (pin < 0 || pin >= 48) { return; }
    s_pin_func[pin] = 2;
}
void pio_port_gpio_release(int pin) {
    if (pin < 0 || pin >= 48) { return; }
    s_pin_func[pin] = 1;
    s_pin_dir[pin] = 0;
    s_pin_pull[pin] = 0;
}
void pio_port_gpio_release_up(int pin) {
    if (pin < 0 || pin >= 48) { return; }
    s_pin_func[pin] = 1;
    s_pin_dir[pin] = 0;
    s_pin_pull[pin] = 1;
}

int pio_port_fake_pin_func(int pin) { return (pin >= 0 && pin < 48) ? s_pin_func[pin] : 0; }
int pio_port_fake_pin_dir(int pin) { return (pin >= 0 && pin < 48) ? s_pin_dir[pin] : 0; }
int pio_port_fake_pin_pull(int pin) { return (pin >= 0 && pin < 48) ? s_pin_pull[pin] : 0; }
int pio_port_fake_pin_ever_out(int pin) { return (pin >= 0 && pin < 48) ? s_pin_ever_out[pin] : 0; }
int pio_port_fake_forced_outputs(void) { return s_forced_outputs; }

#define DMA_N 8

static int s_dma_used[DMA_N];
static int s_dma_block[DMA_N];
static int s_dma_sm[DMA_N];
static const uint32_t *s_dma_src[DMA_N];
static uint32_t s_dma_n[DMA_N];
static int s_dma_inc[DMA_N];
static int s_dma_active[DMA_N];
static int s_dma_starts;
static int s_dma_aborts;
static int s_dma_drains;
static int s_dma_last = -1;
static int s_dma_rx[DMA_N];
static uint32_t *s_dma_dst[DMA_N];
static uint32_t s_dma_ring[DMA_N];
static uint32_t s_dma_woff[DMA_N];

uint32_t pio_port_lock(void) { return 0; }
void pio_port_unlock(uint32_t key) { (void)key; }

int pio_port_dma_claim(void) {
    for (int i = 0; i < DMA_N; i++) {
        if (!s_dma_used[i]) {
            s_dma_used[i] = 1;
            s_dma_active[i] = 0;
            return i;
        }
    }
    return -1;
}

void pio_port_dma_unclaim(int ch) {
    if (ch < 0 || ch >= DMA_N) { return; }
    s_dma_used[ch] = 0;
    s_dma_active[ch] = 0;
    s_dma_rx[ch] = 0;
}

int pio_port_dma_start(int ch, int block, int sm, const uint32_t *src, uint32_t nwords, int inc) {
    if (ch < 0 || ch >= DMA_N || !s_dma_used[ch] || !src || nwords < 1) { return -1; }
    s_dma_block[ch] = block;
    s_dma_sm[ch] = sm;
    s_dma_src[ch] = src;
    s_dma_n[ch] = nwords;
    s_dma_inc[ch] = inc ? 1 : 0;
    s_dma_rx[ch] = 0;
    s_dma_dst[ch] = NULL;
    s_dma_active[ch] = 1;
    s_dma_starts++;
    s_dma_last = ch;
    return 0;
}

int pio_port_dma_rx_start(int ch, int block, int sm, uint32_t *dest, uint32_t nwords) {
    if (ch < 0 || ch >= DMA_N || !s_dma_used[ch] || !dest || nwords < 2) { return -1; }
    s_dma_block[ch] = block;
    s_dma_sm[ch] = sm;
    s_dma_src[ch] = NULL;
    s_dma_n[ch] = nwords;
    s_dma_inc[ch] = 0;
    s_dma_rx[ch] = 1;
    s_dma_dst[ch] = dest;
    s_dma_ring[ch] = nwords;
    s_dma_woff[ch] = 0;
    s_dma_active[ch] = 1;
    s_dma_starts++;
    s_dma_last = ch;
    return 0;
}

uintptr_t pio_port_dma_write_addr(int ch) {
    if (ch < 0 || ch >= DMA_N || !s_dma_rx[ch] || !s_dma_dst[ch]) { return 0; }
    return (uintptr_t)(s_dma_dst[ch] + s_dma_woff[ch]);
}

void pio_port_fake_dma_rx_advance(int ch, uint32_t words) {
    if (ch < 0 || ch >= DMA_N || !s_dma_rx[ch] || !s_dma_ring[ch] || !s_dma_active[ch]) { return; }
    s_dma_woff[ch] = (s_dma_woff[ch] + words) % s_dma_ring[ch];
}

void pio_port_dma_abort(int ch) {
    if (ch < 0 || ch >= DMA_N || !s_dma_used[ch]) { return; }
    s_dma_active[ch] = 0;
    s_dma_rx[ch] = 0;
    s_dma_aborts++;
}

void pio_port_dma_ack(int ch) { (void)ch; }

void pio_port_tx_resync(int block, int sm, int pc) {
    (void)block; (void)sm; (void)pc;
    s_dma_drains++;
}

int pio_port_fake_dma_starts(void) { return s_dma_starts; }
int pio_port_fake_dma_aborts(void) { return s_dma_aborts; }
int pio_port_fake_dma_drains(void) { return s_dma_drains; }
int pio_port_fake_dma_last(void) { return s_dma_last; }
const uint32_t *pio_port_fake_dma_src(int ch) {
    if (ch < 0 || ch >= DMA_N) { return NULL; }
    return s_dma_src[ch];
}
int pio_port_fake_dma_inc(int ch) {
    if (ch < 0 || ch >= DMA_N) { return -1; }
    return s_dma_inc[ch];
}
int pio_port_fake_dma_active(int ch) {
    if (ch < 0 || ch >= DMA_N) { return 0; }
    return s_dma_active[ch];
}
