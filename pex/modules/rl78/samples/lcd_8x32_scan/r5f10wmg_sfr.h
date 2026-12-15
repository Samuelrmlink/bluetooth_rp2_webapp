/*
 * Renesas RL78/L13 (R5F10WMG, 80-pin) minimal SFR definitions for LCD & GPIO.
 *
 * In RL78 16-bit near address space (__RL78_SMALL__), 16-bit pointers map to
 * 0xF0000..0xFFFFF:
 *   - 2nd SFR (extended SFR): 0xF0000..0xF07FF  -> near 0x0000..0x07FF
 *   - On-chip RAM (8 KiB):    0xFDF00..0xFFEFF  -> near 0xDF00..0xFEFF
 *   - 1st SFR:                0xFFF00..0xFFFFF  -> near 0xFF00..0xFFFF
 *
 * Register addresses per RL78/L13 Hardware User's Manual (R01UH0382EJ).
 */
#ifndef R5F10WMG_SFR_H
#define R5F10WMG_SFR_H

#include <stdint.h>

#define RL78_REG8(near_addr)  (*(volatile uint8_t *)(uintptr_t)(near_addr))

/* ---- 1st SFRs (0xFFF00..0xFFFFF -> near 0xFF00..0xFFFF) ---------------- */

/* Port output latches */
#define P0      RL78_REG8(0xFF00u)
#define P1      RL78_REG8(0xFF01u)
#define P2      RL78_REG8(0xFF02u)
#define P3      RL78_REG8(0xFF03u)
#define P4      RL78_REG8(0xFF04u)  /* QB-R5F10WMG-TB: P41=LED1, P42=LED2 (active low) */
#define P5      RL78_REG8(0xFF05u)
#define P6      RL78_REG8(0xFF06u)
#define P7      RL78_REG8(0xFF07u)
#define P12     RL78_REG8(0xFF0Cu)
#define P13     RL78_REG8(0xFF0Du)

/* Port mode registers (1 = input, 0 = output) */
#define PM0     RL78_REG8(0xFF20u)
#define PM1     RL78_REG8(0xFF21u)
#define PM2     RL78_REG8(0xFF22u)
#define PM3     RL78_REG8(0xFF23u)
#define PM4     RL78_REG8(0xFF24u)
#define PM5     RL78_REG8(0xFF25u)
#define PM6     RL78_REG8(0xFF26u)
#define PM7     RL78_REG8(0xFF27u)
#define PM12    RL78_REG8(0xFF2Cu)
#define PM13    RL78_REG8(0xFF2Du)  /* RL78/L13 P130/SEG28 port mode register */

/* LCD Controller/Driver 1st SFRs */
#define LCDM0   RL78_REG8(0xFF40u)  /* LCD mode register 0 */
#define LCDM1   RL78_REG8(0xFF41u)  /* LCD mode register 1 */
#define LCDC0   RL78_REG8(0xFF42u)  /* LCD clock control register 0 */
#define VLCD    RL78_REG8(0xFF43u)  /* LCD boost level control register */

/* Clock generator & WDT */
#define CMC     RL78_REG8(0xFFA0u)  /* Clock operation mode control */
#define CSC     RL78_REG8(0xFFA1u)  /* Clock operation status control */
#define CKC     RL78_REG8(0xFFA4u)  /* System clock control */
#define WDTE    RL78_REG8(0xFFABu)  /* Watchdog timer enable (write 0xAC to kick) */

/* ---- 2nd SFRs (0xF0000..0xF07FF -> near 0x0000..0x07FF) ---------------- */

/* Pull-up resistors (0 = off, 1 = on; reset = 0x00) */
#define PU0     RL78_REG8(0x0030u)
#define PU1     RL78_REG8(0x0031u)
#define PU2     RL78_REG8(0x0032u)
#define PU3     RL78_REG8(0x0033u)
#define PU4     RL78_REG8(0x0034u)
#define PU5     RL78_REG8(0x0035u)
#define PU7     RL78_REG8(0x0037u)
#define PU12    RL78_REG8(0x003Cu)

/* Port mode control & A/D port config (1 = analog ANI mode [reset=0xFF], 0 = digital/SEG) */
#define PMC1    RL78_REG8(0x0061u)  /* bit 0 = P10/ANI22/SEG35 */
#define PMC2    RL78_REG8(0x0062u)  /* bits 2..7 = P22..P27/ANI16..ANI21/SEG29..SEG34 */
#define ADPC    RL78_REG8(0x0076u)  /* 0x01 = all digital I/O */

/* Subsystem / low-speed clock routing */
#define PER0    RL78_REG8(0x00F0u)  /* Peripheral enable register 0 */
#define OSMC    RL78_REG8(0x00F3u)  /* Operation speed mode control (bit4=WUTMMCK0) */

/*
 * LCD Port Function Registers (1 = SEG output, 0 = GPIO/alternate port).
 *
 * RL78/L13 silicon quirk (R01UH0382EJ): PFSEG3 bit 2 is PFDEG (not a segment
 * bit; must be written 0). Every segment >= SEG26 is therefore shifted +1 bit
 * in PFSEG3..PFSEG6 (matching the 1-byte reserved hole at 0xF041A in SEG_RAM):
 *   PFSEG3: bit 0=SEG24, bit 1=SEG25, bit 2=PFDEG(0), bits 7..3=SEG30..SEG26
 *   PFSEG4: bits 7..0 = SEG38..SEG31
 *   PFSEG5: bits 7..0 = SEG46..SEG39
 *   PFSEG6: bits 3..0 = SEG50..SEG47
 */
#define PFSEG0  RL78_REG8(0x0300u)  /* bits 7..4 -> SEG7..SEG4 (bits 3..0 unused) */
#define PFSEG1  RL78_REG8(0x0301u)  /* bits 7..0 -> SEG15..SEG8 */
#define PFSEG2  RL78_REG8(0x0302u)  /* bits 7..0 -> SEG23..SEG16 */
#define PFSEG3  RL78_REG8(0x0303u)  /* bits 7..3=SEG30..SEG26, bit 2=PFDEG(0), bits 1..0=SEG25..SEG24 */
#define PFSEG4  RL78_REG8(0x0304u)  /* bits 7..0 -> SEG38..SEG31 */
#define PFSEG5  RL78_REG8(0x0305u)  /* bits 7..0 -> SEG46..SEG39 */
#define PFSEG6  RL78_REG8(0x0306u)  /* bits 3..0 -> SEG50..SEG47 */
#define ISCLCD  RL78_REG8(0x0308u)  /* bit 1=ISCVL3 (P125/VL3), bit 0=ISCCAP (P126/127) */

/*
 * LCD Display Data Memory: 0xF0400..0xF0433 (near 0x0400..0x0433).
 *
 * NOTE: 0xF041A (offset 26) is "Use prohibited" (matches PFSEG3.PFDEG):
 *   SEG0..SEG25  -> SEG_RAM[0..25]   (0xF0400..0xF0419)
 *   0xF041A      -> reserved / do not access
 *   SEG26..SEG50 -> SEG_RAM[27..51]  (0xF041B..0xF0433)
 *
 * In 8-time-slice (8-COM) mode (LCDM0.LDTY = 101b):
 *   - Pins SEG0..SEG3 are reassigned to COM4..COM7 (SEG_RAM[0..3] unused).
 *   - Each active segment byte holds 8 bits: bit 0=COM0 .. bit 7=COM7.
 */
#define SEG_RAM ((volatile uint8_t *)(uintptr_t)0x0400u)

/* ---- LCDM0 bit definitions --------------------------------------------- */
#define LCDM0_MDSET_EXT_RES    (0x00u << 6)  /* External resistance division */
#define LCDM0_MDSET_BOOST      (0x01u << 6)  /* Internal voltage boost */
#define LCDM0_MDSET_CAP_SPLIT  (0x02u << 6)  /* Capacitor split */

#define LCDM0_LWAVE_A          (0x00u << 5)  /* Waveform A */
#define LCDM0_LWAVE_B          (0x01u << 5)  /* Waveform B */

#define LCDM0_LDTY_STATIC      (0x00u << 2)
#define LCDM0_LDTY_2SLICE      (0x01u << 2)
#define LCDM0_LDTY_3SLICE      (0x02u << 2)
#define LCDM0_LDTY_4SLICE      (0x03u << 2)
#define LCDM0_LDTY_8SLICE      (0x05u << 2)  /* 8-time slice (COM0..COM7) */

#define LCDM0_LBAS_1_2         (0x00u)       /* 1/2 bias */
#define LCDM0_LBAS_1_3         (0x01u)       /* 1/3 bias */
#define LCDM0_LBAS_1_4         (0x02u)       /* 1/4 bias (required for 8-COM) */

/* ---- LCDM1 bit definitions --------------------------------------------- */
#define LCDM1_LCDON            (1u << 7)     /* Display on */
#define LCDM1_SCOC             (1u << 6)     /* Select COM/SEG waveform output (0=VSS) */
#define LCDM1_VLCON            (1u << 5)     /* Voltage boost / cap split enable */
#define LCDM1_BLON             (1u << 4)     /* Blink enable (must be 0 in 8-COM) */
#define LCDM1_LCDSEL           (1u << 3)     /* Pattern select (must be 0 in 8-COM) */
#define LCDM1_LCDVLM           (1u << 1)     /* 0: VDD >= 2.7V, 1: VDD <= 4.2V boost init */

/* ---- OSMC bit definitions ---------------------------------------------- */
#define OSMC_WUTMMCK0_FIL      (1u << 4)     /* Select fIL (15 kHz) for RTC/IT/LCD */

/* ---- ISCLCD bit definitions -------------------------------------------- */
#define ISCLCD_ISCVL3          (1u << 1)     /* 0: VL3 pin analog (disable digital input) */
#define ISCLCD_ISCCAP          (1u << 0)     /* 0: CAPL/CAPH pins analog */

#endif /* R5F10WMG_SFR_H */
