#ifndef BTGW_PIO_PORT_H
#define BTGW_PIO_PORT_H
/*
 * The only PIO surface pio_res.c uses. The Pico port talks to the SDK.
 * Host tests link a fake of 3 blocks, 4 machines, and 32 instruction words.
 * pio_res.c does not include hardware/pio.h.
 */
#include <stddef.h>
#include <stdint.h>

/* Applied after the ledger has checked the pins. wrap is the program range. */
typedef struct {
    uint8_t out_base, out_count;
    uint8_t set_base, set_count;
    uint8_t sideset_base, sideset_count, sideset_opt;
    int16_t in_base;                 /* -1: leave the input mapping alone */
    int16_t jmp_pin;                 /* -1: leave the jump pin alone */
    uint8_t shift_right, autopush, autopull;
    uint8_t push_thresh, pull_thresh; /* 0 means 32 */
    uint8_t fifo_join;               /* 0 none, 1 TX, 2 RX */
    uint16_t div_int;
    uint8_t div_frac;
    uint16_t wrap_target, wrap;
} pio_port_smcfg_t;

/* Optional pin setup applied around state-machine init. NULL keeps the old
 * behaviour: every out, set, and sideset pin is forced to an output.
 * Masks are GPIO numbers, bit i = GP i, and only bits 0-31 are meaningful.
 * claimed is every pin this machine owns. pindirs_init 1 makes an out, set,
 * or sideset pin an output; other claimed pins stay inputs. */
typedef struct {
    uint32_t claimed;
    uint32_t pindirs_init;
    uint32_t pull_up;
    uint32_t pull_down;
    uint32_t pull_none;
} pio_port_pincfg_t;

int pio_port_nblocks(void);          /* 2 on RP2040, 3 on RP2350 */
int pio_port_base_movable(void);     /* 0 when the GPIO base is fixed at 0 */
/* SDK PIO*, or NULL. The header stays free of hardware/pio.h. */
void *pio_port_instance(int block);
int pio_port_set_gpio_base(int block, int base);

/* 0: this owner may use the pin. -1: someone else holds it (*who set).
 * -2: no such pin. check does not claim. take claims a free pin for owner
 * (*took is 1) or notices the owner already has it (*took is 0). */
int pio_port_pin_check(int pin, const char *owner, char *who, size_t who_cap);
int pio_port_pin_take(int pin, const char *owner, int *took, char *who, size_t who_cap);
void pio_port_pin_give(int pin, const char *owner);

int pio_port_sm_claim(int block, int sm);
void pio_port_sm_unclaim(int block, int sm);
void pio_port_write_instr(int block, int offset, const uint16_t *words, int n);
void pio_port_clear_instr(int block, int offset, int n);
/* pins NULL forces out/set/sideset to outputs. Otherwise direction and pulls
 * are applied before the pin function is PIO and before the machine is enabled. */
int pio_port_sm_init(int block, int sm, const pio_port_smcfg_t *cfg,
                     const pio_port_pincfg_t *pins);
void pio_port_sm_enable(int block, int sm, int on);
int pio_port_put(int block, int sm, uint32_t word);          /* 0, or -1 full */
int pio_port_get(int block, int sm, uint32_t *word);         /* 0, or -1 empty */
void pio_port_levels(int block, int sm, uint32_t *tx, uint32_t *rx);

/* sources: bit 0 RX not empty, bit 1 TX not full, bit 2 instruction flags.
 * instr_flags is bits 0-3 of this block. */
void pio_port_irq_arm(int block, int line, int sm, uint32_t sources, uint32_t instr_flags);
void pio_port_irq_disarm(int block, int line);
void pio_port_irq_unmask(int block, int line);

void pio_port_gpio_init(int block, int pin);
void pio_port_gpio_release(int pin);     /* SIO input, pulls off */
void pio_port_gpio_release_up(int pin);  /* SIO input, pull-up */

/* Module DMA. The ledger caps how many of these exist. The port only
 * claims an unused channel and paces it off the state machine's TX DREQ.
 * inc 0 holds the read address (a single zero word). */
uint32_t pio_port_lock(void);
void pio_port_unlock(uint32_t key);
int pio_port_dma_claim(void);             /* channel, or -1 */
void pio_port_dma_unclaim(int ch);
int pio_port_dma_start(int ch, int block, int sm, const uint32_t *src,
                       uint32_t nwords, int inc);
/* Continuous RX into dest. nwords is a power of two, 2..8192, and dest is
 * aligned to nwords*4. The write address wraps inside that window. The
 * channel interrupts every half ring. */
int pio_port_dma_rx_start(int ch, int block, int sm, uint32_t *dest, uint32_t nwords);
/* Current DMA write address, or 0 when the channel is not an RX ring. */
uintptr_t pio_port_dma_write_addr(int ch);
void pio_port_dma_abort(int ch);
void pio_port_dma_ack(int ch);
/* Halt, drop the FIFO, and jump to pc so the next word is bit-aligned. */
void pio_port_tx_resync(int block, int sm, int pc);

#endif
