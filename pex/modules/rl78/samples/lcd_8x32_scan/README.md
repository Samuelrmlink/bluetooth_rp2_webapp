# RL78/L13 8×32 Multiplexed LCD Element Scan Test

Bare-metal test firmware for the **Renesas RL78/L13 `R5F10WMG`** (80-pin, e.g. **`QB-R5F10WMG-TB`** target board) that drives an **8:1 multiplexed LCD (8 backplanes × 32 segments = 256 elements)** one element at a time.

## Display Mapping

| Signal | Physical Pins (`R5F10WMG`) | Register / RAM |
|---|---|---|
| Backplanes (`COM0..COM3`) | Dedicated `COM0..COM3` | `LCDM0.LDTY = 101b` (8-time slice), `LBAS = 10b` (1/4 bias) |
| Backplanes (`COM4..COM7`) | Shared `SEG0..SEG3` pins | Automatically reassigned to `COM4..COM7` in 8-time-slice mode |
| Segments (`SEG4..SEG35`) | 32 multiplexed pins | `PFSEG0=0xF0`, `PFSEG1..2=0xFF`, `PFSEG3=0xFB` (`PFDEG=0`), `PFSEG4=0x1F`; RAM `0xF0404..0xF0419` + `0xF041B..0xF0424` (skips reserved `0xF041A`) |
| Status LEDs (`QB-R5F10WMG-TB`) | `P41` (`LED1`), `P42` (`LED2`) | `LED1` toggles each element; `LED2` pulses on each new backplane |

Each segment byte `SEG_RAM[4 + seg]` (`seg = 0..31`) maps directly to the 8 backplanes:
`bit 0 = COM0`, `bit 1 = COM1`, ..., `bit 7 = COM7`.

## Behavior

1. **All-ON check** (`ALL_ON_MS=1000` ms, then 300 ms blank) to verify contrast, bias, and wiring.
2. **One-by-one scan** across all 256 elements (`STEP_MS=250` ms per element):
   - Default `SCAN_ORDER=com`: `COM0 (SEG4..SEG35)` -> `COM1 (SEG4..SEG35)` -> ... -> `COM7 (SEG4..SEG35)`.
   - Optional `SCAN_ORDER=seg`: `SEG4 (COM0..COM7)` -> `SEG5 (COM0..COM7)` -> ... -> `SEG35 (COM0..COM7)`.

## Build & Flash

Requires **LLVM for Renesas RL78** (default path `~/.local/opt/llvm-for-renesas-rl78/bin`, override with `LLVM_RL78_BIN=...`).

```bash
# Default: internal voltage boost (1/4 bias, VLCD=0x06 -> 4.40V nom / ~4.15V loaded), fIL 15 kHz (~58.6 Hz)
make

# Continuous All-ON diagnostic mode (hold all 256 elements ON for probing)
make clean && make ALL_ON_ONLY=1

# Capacitor-split mode (VL1..VL4 caps, VL4 tied to VDD)
make clean && make VMODE=cap_split

# External resistor divider mode, SEG-major order, 150 ms/element, 32.768 kHz XT1 (64 Hz frame)
make clean && make VMODE=ext_res SCAN_ORDER=seg STEP_MS=150 USE_XT1=1

# Flash directly to RL78/L13 via BTGW TOOL0 (default HOST=192.168.8.1, GP21=TOOL0, GP20=/RESET)
make flash HOST=192.168.8.1 VDD_MV=3300
```

Outputs in `build/` (gitignored):
- `build/lcd_8x32_scan.mot` — Motorola S-Record (used by `tools/rl78_flash.py`)
- `build/lcd_8x32_scan.hex` — Intel HEX
- `build/lcd_8x32_scan.tar` — Autonomous BTGW flash package (for SD/LFS + Webapp MCU Flasher)
- `build/lcd_8x32_scan.lst` — Full RL78 disassembly
