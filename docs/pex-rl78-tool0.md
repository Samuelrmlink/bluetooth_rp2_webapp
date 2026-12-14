# `rl78_tool0` — Renesas RL78/L13 Bi-Directional `TOOL0` PIO Programmer

`rl78_tool0` (`pex/modules/rl78/`) is a standalone, relocatable BTGW PEX module for RP2350 (`rl78_tool0.m33.pex`) and RP2040 (`rl78_tool0.m0p.pex`) that programs **Renesas RL78/L13** (`R5F10W*`) microcontrollers over their single-wire bi-directional **`TOOL0`** pin using an RP2040/RP2350 **PIO half-duplex UART state machine**.

---

## Wiring & Voltage Warning

| BTGW Default Pin | RL78/L13 Pin | Notes |
|---|---|---|
| **`GP20`** (configurable via `tool0`) | **`TOOL0`** | Bi-directional 1-wire UART (PIO switches direction glitch-free, internal pull-up enabled; add a `1 kΩ–10 kΩ` pull-up to target `VDD` if wiring is long). |
| **`GP21`** (configurable via `reset`) | **`/RESET`** | Active-LOW open-drain reset by default (`reset_od: true`); drives LOW during entry/reset and releases to pull-up HIGH. |
| **`GND`** | **`VSS`** | Common ground required. |

> [!WARNING]
> **Voltage levels**: RP2040/RP2350 GPIOs are **3.3 V**. If your RL78/L13 board runs at **5.0 V**, use a fast bi-directional level shifter on `TOOL0` (e.g., BSS138 MOSFET or TXS0102) and pass `--vdd-mv 5000` so the RL78 boot firmware configures the correct operating voltage mode.

---

## PIO Half-Duplex 1-Wire Transceiver

- **20 PIO instructions** running at **8 PIO cycles/bit** (`115,200`, `250,000`, `500,000`, or `1,000,000` bps — exact integer/quarter-fractional dividers at 150 MHz and 125 MHz!).
- **Zero echo**: The PIO state machine transmits `8N2` (2 stop bits per Renesas `R01AN0815`), releases `TOOL0` back to pulled-up input, and immediately polls for the target's `8N1` start bit within 4 PIO cycles (`0.5` bit time) — never sampling its own transmitted bytes.
- **Entry sequence**: Drives `/RESET` LOW + `TOOL0` LOW (`5 ms`), releases `/RESET` HIGH (`2 ms`), releases `TOOL0` HIGH (`2 ms`), sends `0x3A` at `115,200` bps, negotiates target baud rate + `VDD` via `0x9A`, verifies sync via `0x00`, and reads the 22-byte Silicon Signature (`0xC0`).

---

## Building

```bash
cmake -S pex/modules/rl78 -B /tmp/build-rl78 -G Ninja \
    -DPEX_GCC=/path/to/arm-none-eabi-gcc
cmake --build /tmp/build-rl78
# Outputs:
#   /tmp/build-rl78/pex-rl78/rl78_tool0.m33.pex
#   /tmp/build-rl78/pex-rl78/rl78_tool0.m0p.pex
```

---

## WebSocket Bus API (`rl78.*`)

| Op | Actions / Params | Description |
|---|---|---|
| `rl78.ctl` | `connect` (`tool0`, `reset`, `baud`, `vdd_mv`, `reset_od`), `disconnect`, `status`, `signature`, `reset_run`, `security_get`, `security_set` (`confirm:true`, `hex`) | Session control, Silicon Signature (`0xC0`), Security Get/Set (`0xA1`/`0xA0`), and normal-boot reset. |
| `rl78.flash` | `erase` (`addr`, `size`), `blank_check`, `checksum`, `write_chunk` (`addr`, `b64`), `verify_chunk`, `start` (`path`: `sd:/...` or `lfs:/...`, `.tar`/`.bin`, `erase`, `verify`, `reset_run`), `status`, `abort` | 1 KiB block erase (`0x22`), blank check (`0x32`), programming (`0x40`), verify (`0x13`), 16-bit checksum (`0xB0`), and autonomous `.tar`/`.bin` flashing. |

`rl78_tool0` is also registered in **`mcu_commander`** (`family: "rl78_l13"`, `transport: "tool0"`) so RL78 `.tar` / `.bin` files on `lfs:/` or `sd:/` can be flashed directly from the webapp's **`PEX → MCU Commander → MCU Flasher`** Editor tab.

---

## Host CLI Scripts (`tools/rl78_flash.py` & `tools/pack_rl78_tar.py`)

```bash
# 1. Inspect connected RL78/L13 (Silicon Signature, flash sizes, security flags)
python3 tools/rl78_flash.py --host 192.168.8.1 info

# 2. Flash a Motorola S-Record (.mot), Intel HEX (.hex), or raw .bin directly over TOOL0
python3 tools/rl78_flash.py --host 192.168.8.1 flash app.mot --baud 500000 --vdd-mv 3300

# 3. Pack a multi-segment (Code Flash + Data Flash) autonomous .tar archive
python3 tools/pack_rl78_tar.py app.mot --out /tmp/rl78_app.tar --print-manifest

# 4. Flash autonomously via BTGW LittleFS or SD card
python3 tools/rl78_flash.py --host 192.168.8.1 flash /tmp/rl78_app.tar --mode lfs

# 5. Verify, blank-check, checksum, or boot user firmware
python3 tools/rl78_flash.py --host 192.168.8.1 verify app.mot
python3 tools/rl78_flash.py --host 192.168.8.1 checksum --addr 0x00000 --size 0x20000
python3 tools/rl78_flash.py --host 192.168.8.1 reset
```
