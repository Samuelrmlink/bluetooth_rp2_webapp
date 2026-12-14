/*
 * RL78/L13 (R5F10WMG, 80-pin / QB-R5F10WMG-TB) 8:1 Multiplexed LCD Element Scan
 *
 * Drives an 8-backplane (COM0..COM7) x 32-segment (SEG4..SEG35) LCD panel,
 * lighting every single one of the 256 elements one-by-one in sequence.
 *
 * Compile-time configuration (override via Makefile or -D flags):
 *   LCD_SEG_FIRST     : First segment pin index (default 4 -> SEG4..SEG35)
 *   LCD_SEG_COUNT     : Number of segment pins  (default 32)
 *   LCD_COM_COUNT     : Number of backplanes    (default 8 -> COM0..COM7)
 *   LCD_VOLTAGE_MODE  : 1 = Internal voltage boost (default, CAPH/CAPL + VL1..VL4)
 *                       2 = Capacitor split (VL1..VL4 caps)
 *                       0 = External resistance division (VL1..VL4 resistors)
 *   LCD_VLCD          : Boost reference level when MODE=1 (default 0x04 -> VL1=1.00V, VL4=4.00V)
 *   LCD_VLM_LOW_VDD   : 1 = VDD <= 4.2V boost init (default 1 for 3.3V), 0 = VDD >= 2.7V
 *   LCD_USE_XT1       : 0 = internal fIL 15 kHz (~58.6 Hz frame, default, no crystal needed)
 *                       1 = external XT1 32.768 kHz (64.0 Hz frame)
 *   LCD_STEP_MS       : Dwell time per element in ms (default 250)
 *   LCD_ALL_ON_MS     : Startup all-segments-ON check duration in ms (default 1000, 0 to skip)
 *   LCD_SCAN_SEG_FIRST: 0 = COM-major: COM0(SEG4..35), COM1(SEG4..35), ... (default)
 *                       1 = SEG-major: SEG4(COM0..7), SEG5(COM0..7), ...
 */
#include <stdint.h>
#include "r5f10wmg_sfr.h"

#ifndef LCD_SEG_FIRST
#define LCD_SEG_FIRST       4u
#endif

#ifndef LCD_SEG_COUNT
#define LCD_SEG_COUNT       32u
#endif

#ifndef LCD_COM_COUNT
#define LCD_COM_COUNT       8u
#endif

/* 0 = external resistor divider, 1 = internal voltage boost, 2 = capacitor split */
#ifndef LCD_VOLTAGE_MODE
#define LCD_VOLTAGE_MODE    1u
#endif

/* VLCD contrast step (0x04 = 1.00V ref -> 4.00V VL4 at 1/4 bias; range 0x04..0x13) */
#ifndef LCD_VLCD
#define LCD_VLCD            0x04u
#endif

#ifndef LCD_VLM_LOW_VDD
#define LCD_VLM_LOW_VDD     1u
#endif

#ifndef LCD_USE_XT1
#define LCD_USE_XT1         0u
#endif

#ifndef LCD_STEP_MS
#define LCD_STEP_MS         250u
#endif

#ifndef LCD_ALL_ON_MS
#define LCD_ALL_ON_MS       1000u
#endif

#ifndef LCD_SCAN_SEG_FIRST
#define LCD_SCAN_SEG_FIRST  0u
#endif

/* QB-R5F10WMG-TB status LEDs on P41 (LED1) and P42 (LED2), active-LOW */
#define LED1_BIT            (1u << 1)
#define LED2_BIT            (1u << 2)

/*
 * Busy-wait delay calibrated for 8 MHz HOCO (Option Byte 0x000C2 = 0xAA).
 * Under LLVM -Os, the volatile inner loop compiles to 11 CPU clocks/iteration
 * (~727 iterations = 1.00 ms at 8 MHz).
 */
static void delay_ms(uint16_t ms) {
    while (ms--) {
        volatile uint16_t n = 727u;
        while (n--) {
            __asm__ volatile("nop");
        }
    }
}

static void leds_init(void) {
    /* Turn LEDs off first (active-low -> drive HIGH), then set P41/P42 as outputs */
    P4  |= (uint8_t)(LED1_BIT | LED2_BIT);
    PM4 &= (uint8_t)~(LED1_BIT | LED2_BIT);
}

static void led1_toggle(void) {
    P4 ^= (uint8_t)LED1_BIT;
}

static void led2_set(uint8_t on) {
    if (on) {
        P4 &= (uint8_t)~LED2_BIT;
    } else {
        P4 |= (uint8_t)LED2_BIT;
    }
}

/*
 * Build a 51-bit segment enable mask covering [LCD_SEG_FIRST .. LCD_SEG_FIRST + LCD_SEG_COUNT - 1]
 * and program PFSEG0..PFSEG6 cleanly.
 *
 * Note: SEG0..SEG3 are dedicated/shared with COM4..COM7 (not in PFSEG0 bits 0..3).
 * PFSEG0 bits 4..7 = SEG4..SEG7, PFSEG1 = SEG8..SEG15, ..., PFSEG6 bits 0..2 = SEG48..SEG50.
 */
static uint8_t bit8(uint8_t idx) {
    uint8_t m = 1u;
    while (idx--) {
        m = (uint8_t)(m << 1);
    }
    return m;
}

static void lcd_pins_init(void) {
    uint8_t pf[7] = { 0, 0, 0, 0, 0, 0, 0 };

    for (uint8_t i = 0; i < LCD_SEG_COUNT; i++) {
        uint8_t seg = (uint8_t)(LCD_SEG_FIRST + i);
        if (seg >= 4u && seg <= 50u) {
            pf[seg >> 3] |= bit8((uint8_t)(seg & 7u));
        }
    }

    /* Disable digital Schmitt trigger input buffers on VL3/P125 and CAPL/P126, CAPH/P127 */
    ISCLCD = 0x00u;

    /* Ensure no pull-ups interfere with LCD drive voltages */
    PU0 = 0x00u;
    PU1 = 0x00u;
    PU3 = 0x00u;
    PU5 = 0x00u;
    PU7 = 0x00u;

    /* Route the selected 32 segment pins to the LCD controller */
    PFSEG0 = (uint8_t)(pf[0] & 0xF0u);
    PFSEG1 = pf[1];
    PFSEG2 = pf[2];
    PFSEG3 = pf[3];
    PFSEG4 = pf[4];
    PFSEG5 = pf[5];
    PFSEG6 = (uint8_t)(pf[6] & 0x07u);
}

static void lcd_clear_all(void) {
    for (uint8_t i = 0; i < LCD_SEG_COUNT; i++) {
        SEG_RAM[LCD_SEG_FIRST + i] = 0x00u;
    }
}

static void lcd_fill_all(uint8_t pattern) {
    for (uint8_t i = 0; i < LCD_SEG_COUNT; i++) {
        SEG_RAM[LCD_SEG_FIRST + i] = pattern;
    }
}

/*
 * Initialize the RL78/L13 LCD controller for 8:1 multiplex (COM0..COM7, 1/4 bias).
 * Follows the exact RL78/L13 Hardware User's Manual (R01UH0382EJ) Chapter 20 sequence.
 */
static void lcd_init_8x32(void) {
    /* 1. Stop LCD display and voltage circuit before changing configuration */
    LCDM1 = 0x00u;
    LCDM0 = 0x00u;

    /* 2. Configure segment pins (SEG4..SEG35) and VL3/CAPL/CAPH analog pins */
    lcd_pins_init();

    /* 3. Clear all display RAM bytes before enabling outputs */
    lcd_clear_all();

    /* 4. Configure LCD source clock (fLCD) and frame divider (LCDC0) */
#if LCD_USE_XT1
    /* Enable 32.768 kHz XT1 sub-clock oscillator (standard oscillation mode) */
    CMC  = 0x10u;       /* EXCLKS=0, OSCSELS=1 -> XT1 crystal mode */
    CSC &= (uint8_t)~(1u << 6); /* XTSTOP = 0 (start XT1) */
    OSMC = 0x00u;       /* WUTMMCK0 = 0 -> fSUB (32.768 kHz) drives LCD */
    delay_ms(500u);     /* Wait for XT1 oscillation stabilization */
    /* fLCD = 32768 Hz -> LCDC0 = 0x05 (fLCD/64 = 512 Hz) -> 512 / 8 = 64.0 Hz frame */
    LCDC0 = 0x05u;
#else
    /* Use internal 15 kHz low-speed oscillator fIL (no external crystal required) */
    OSMC = OSMC_WUTMMCK0_FIL;
    /* fLCD = 15000 Hz -> LCDC0 = 0x04 (fLCD/32 = 468.75 Hz) -> 468.75 / 8 = 58.6 Hz frame */
    LCDC0 = 0x04u;
#endif

    /* 5. Configure LCDM0: voltage generation mode + A-waveform + 8-time slice + 1/4 bias */
#if LCD_VOLTAGE_MODE == 1u
    /* Internal voltage boosting requires VLCD set BEFORE MDSET = 01 */
    VLCD = (uint8_t)(LCD_VLCD & 0x1Fu);
    LCDM0 = (uint8_t)(LCDM0_MDSET_BOOST | LCDM0_LWAVE_A |
                      LCDM0_LDTY_8SLICE | LCDM0_LBAS_1_4);
    /* Wait >= 5 ms after setting MDSET=01 before enabling VLCON */
    delay_ms(10u);
    /* Set LCDVLM and start internal boost circuit (BLON=0, LCDSEL=0 required for 8-COM) */
    LCDM1 = (uint8_t)(LCDM1_VLCON | (LCD_VLM_LOW_VDD ? LCDM1_LCDVLM : 0u));
    /* Wait >= 500 ms for VL1..VL4 reference capacitors to charge and stabilize */
    delay_ms(500u);
#elif LCD_VOLTAGE_MODE == 2u
    LCDM0 = (uint8_t)(LCDM0_MDSET_CAP_SPLIT | LCDM0_LWAVE_A |
                      LCDM0_LDTY_8SLICE | LCDM0_LBAS_1_4);
    LCDM1 = LCDM1_VLCON;
    /* Wait >= 100 ms for capacitor-split voltages to stabilize */
    delay_ms(100u);
#else
    /* External resistance division (MDSET = 00, VLCON = 0) */
    LCDM0 = (uint8_t)(LCDM0_MDSET_EXT_RES | LCDM0_LWAVE_A |
                      LCDM0_LDTY_8SLICE | LCDM0_LBAS_1_4);
    LCDM1 = 0x00u;
#endif

    /* 6. Enable COM/SEG waveform output (SCOC=1) and turn display ON (LCDON=1) */
    LCDM1 |= (uint8_t)(LCDM1_SCOC | LCDM1_LCDON);
}

/* Light exactly one element at (com in 0..7, seg_idx in 0..31 -> SEG4..SEG35). */
static void lcd_set_single_element(uint8_t com, uint8_t seg_idx) {
    SEG_RAM[LCD_SEG_FIRST + seg_idx] = bit8(com);
}

static void lcd_clear_segment(uint8_t seg_idx) {
    SEG_RAM[LCD_SEG_FIRST + seg_idx] = 0x00u;
}

int main(void) {
    leds_init();
    lcd_init_8x32();

    for (;;) {
#if LCD_ALL_ON_MS > 0u
        /* Full-panel sanity check: turn on all 256 elements, then blank briefly */
        led2_set(1u);
        lcd_fill_all(0xFFu);
        delay_ms(LCD_ALL_ON_MS);
        led2_set(0u);
        lcd_clear_all();
        delay_ms(300u);
#endif

        /* Walk every element (8 backplanes x 32 segments = 256 elements) one-by-one */
#if LCD_SCAN_SEG_FIRST
        for (uint8_t seg = 0; seg < LCD_SEG_COUNT; seg++) {
            /* Pulse LED2 at the start of every 4th segment group */
            led2_set((seg & 3u) == 0u ? 1u : 0u);
            for (uint8_t com = 0; com < LCD_COM_COUNT; com++) {
                lcd_set_single_element(com, seg);
                led1_toggle();
                delay_ms(LCD_STEP_MS);
            }
            lcd_clear_segment(seg);
        }
#else
        for (uint8_t com = 0; com < LCD_COM_COUNT; com++) {
            /* Indicate start of each new backplane (COM0..COM7) on LED2 */
            led2_set(1u);
            for (uint8_t seg = 0; seg < LCD_SEG_COUNT; seg++) {
                if (seg == 1u) {
                    led2_set(0u);
                }
                lcd_set_single_element(com, seg);
                led1_toggle();
                delay_ms(LCD_STEP_MS);
                lcd_clear_segment(seg);
            }
        }
#endif
    }
}
