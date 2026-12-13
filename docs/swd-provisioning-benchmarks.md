# SWD Provisioning Benchmarks

This document records end-to-end provisioning benchmarks using the BTGW PEX SWD modules (`pex/modules/swd`) and the split image/archive tooling (`tools/pack_target_image.py` + `tools/swd_provision.py`).

## RP2040 Target via BTGW RP2350 Host (2026-12-13)

### Build & Version Metadata

- **Date**: 2026-12-13 (`2026-12-13T15:34:47Z` / `09:34 CST`)
- **Git Branch / Commit**: `feature/pex-swd` @ [`2d47cab6b4cdfc2bce08cacde8092f13b10fde95`](https://github.com/Samuelrmlink/bluetooth_rp2_webapp/commit/2d47cab6b4cdfc2bce08cacde8092f13b10fde95) (`2d47cab`)
- **BTGW Host Board**: Waveshare RP2350B-Plus-W (`configs/waveshare_rp2350b_w_defconfig`, mDNS `btgw-swdtest.local` -> `192.168.1.192`, Wi-Fi station uplink)
- **PEX Module**: `swd_rp2040.m33.pex` (`pex/modules/swd/configs/rp2040_defconfig`)
  - **Version**: `0.1.0` (`reloc` model, XIP installed at offset `8192`)
  - **Build ID**: `e41648c5cc4f128b1be489b07a8bba44`
  - **Module Size**: `60,320 B` (`text 44432`, `ro 2756`, `data 244`, `bss 18536`; `RO relocs 769`, `RW relocs 0`, `59 imports`, `9 exports`)
- **Target MCU**: Raspberry Pi RP2040 (Pico W board)
  - `DPIDR`: `197207159` (`0x0BC12477`), `CHIP_ID`: `536881447` (`0x20002927`)
  - Flash: `2,097,152 B`, RAM: `270,336 B`, `page_size`: `512 B`, `sector_size`: `4,096 B`
- **Target Firmware**: `btgw.bin` built from `configs/picow_classic_defconfig` (`789,440 B`)

### SWD & Transfer Configuration

- **SWD Pins**: `SWD_CLK = GP21`, `SWD_DATA = GP20`, `nRESET = -1` (2-wire SWD; target reset via Watchdog + PSM reset)
- **Driver / Clock**: `gpio` bit-bang at `4000 kHz`
- **Capabilities / Windowing**: `max_inflight = 8`, `max_inline_steps = 16`, `max_inline_bytes = 1024`, chunk size `512 B` Base64 over WebSocket
- **Host Storage Detected**: `sd_card = False` -> base tar streamed over WebSocket (`mode=stream`, `window=8`); small device tar uploaded to BTGW `lfs:/swd_dev.tar` and executed locally over SWD

### Packed Image Artifacts

| Artifact | Size | Notes |
| --- | ---: | --- |
| Target firmware (`btgw.bin`) | `789,440 B` | Raw firmware image |
| Pre-built LFS2 (`btgw-rp2040_lfs2.bin`) | `770,048 B` | `188 × 4096 B` blocks (`468,992 B` non-`0xFF`, `119` base `web-dist` assets, excluding `cfg/`) |
| Combined binary (`btgw-rp2040_with_LFS2.bin`) | `1,818,624 B` | Firmware + LFS2 partition image |
| Combined UF2 (`btgw-rp2040_with_LFS2.uf2`) | `2,464,768 B` | Sparse base UF2 (`web-dist` only) |
| Base provisioning archive (`btgw-rp2040_base.tar`) | `1,843,200 B` | `manifest.json` + firmware + trimmed non-`0xFF` LFS2 payload (`1,258,432 B` streamed across `2,458` chunks) |
| Device config archive (`btgw-rp2040_device.tar`) | `10,240 B` | Separate per-device manifest (`cfg/hostname.json`, `cfg/wifi.json`) |

*(Note: optional `--unified-uf2` output was verified separately in sandbox as `btgw-rp2040_unified_with_LFS2.uf2`, `2,467,840 B`, `121` assets including `cfg/`.)*

### Uninterrupted End-to-End Timing Results

| Phase | Duration (s) | Throughput / Details |
| --- | ---: | --- |
| PC image, LFS2, UF2 & `.tar` pack (`pack_target_image.py`) | `0.135` | Builds `_lfs2.bin`, `_with_LFS2.bin`, `_with_LFS2.uf2`, `_base.tar`, `_device.tar` locally in Linux |
| SWD connect + reset/halt | `0.022` | `gpio @ 4000 kHz`, clean reset-halt before BootROM flash prep |
| Manifest parse | `0.005` | `4.54 ms` |
| Flash erase (firmware + LFS2 regions) | `5.610` | `0xD8` 64 KiB block erase |
| Base image SWD stream (`window=8`) | `51.848` | `1,258,432 B` (`2,458` × `512 B` chunks), **`23.7 KiB/s`** sustained over Wi-Fi + WebSocket + SWD |
| `flash_finish` + CRC32 verification | `26.958` | Target XIP re-enabled + CRC32 checked across all flashed regions |
| Device tar upload (`lfs:/swd_dev.tar`) | `0.095` | `10,240 B` HTTP `PUT` to BTGW |
| Device tar SWD execution (6 steps) | `1.675` | Cooperative target LFS2 mount + lookahead pre-scan, `mkdir cfg`, write `cfg/wifi.json` & `cfg/hostname.json`, unmount, reset |
| Target boot + Wi-Fi join + mDNS + HTTP verification | `18.083` | Verified `HTTP 200` on `/`, `/api/fs/`, `/api/fs/cfg/hostname.json`, `/api/fs/cfg/wifi.json` at `http://btgw-rp2040-prov.local` |
| **Combined `swd_provision.py` runtime** | **`104.392`** | Connect + base flash + device apply + live HTTP verification (~`1m 44.4s`) |
| **Total end-to-end (PC pack + provision + verify)** | **`104.643`** | Uninterrupted script runtime including subprocess startup (`104.507 s` wrapper provision call + `0.135 s` pack) |

### Host Verification Suite Status (at `2d47cab`)

All host verification checks passed prior to committing `2d47cab`:

- `t_pex_swd`: passed (`samd21 + rp2040 + rp2350 + efr32mg21 + efr32mg24 + lfs all passed`)
- `t_pex_host`: passed (`0 failed; xip 24976/24976 checks passed`)
- `t_scan_sched`: passed (`74 checks, 0 failed`)
- `t_pex_lua_unload`: passed (`88 checks, 0 failed`)
- Cooperative `lfs_mount_step` read-count test (`LFS_COOPERATIVE_MOUNT`): passed (`160` mount steps, `max_step_bytes = 8192`, `mkdir("cfg") = 3,328 B` read, `write cfg/hostname.json = 4,608 B` read)

### Reproducing

```bash
# 1. Pack split base & device images/tars (excludes cfg/ from base unless --unified-uf2 is used)
python3 tools/pack_target_image.py \
    --fw /tmp/build-picow-swd/btgw.bin \
    --out-dir /tmp/prov-live \
    --name btgw-rp2040 \
    --wifi-ssid "<SSID>" \
    --wifi-psk "<PSK>" \
    --hostname btgw-rp2040-prov

# 2. Stream base tar + apply device tar + verify HTTP endpoints over SWD
python3 tools/swd_provision.py \
    --base http://btgw-swdtest.local \
    --base-tar /tmp/prov-live/btgw-rp2040_base.tar \
    --device-tar /tmp/prov-live/btgw-rp2040_device.tar \
    --driver gpio \
    --khz 4000 \
    --disconnect \
    --verify-host btgw-rp2040-prov.local \
    --verify-timeout 40
```

---

## RP2040 Target via BTGW RP2350 Host — Target-CPU SRAM Stubs (2026-12-13)

### Build & Version Metadata

- **Date**: 2026-12-13 (`2026-12-13T17:01:09Z` / `11:01 CST`)
- **Git Branch / Commit**: `feature/pex-swd` @ [`3ed77df`](https://github.com/Samuelrmlink/bluetooth_rp2_webapp/commit/3ed77df) (target-CPU SRAM stub acceleration; default enabled, gated by `--no-flasher-stub` / `flasher_stub: false` / `CONFIG_SWD_FLASHER_STUB`)
- **BTGW Host Board**: Waveshare RP2350B-Plus-W (`configs/waveshare_rp2350b_w_defconfig`, mDNS `btgw-swdtest.local` -> `192.168.1.192`, Wi-Fi station uplink)
- **PEX Module**: `swd_rp2040.m33.pex` (`pex/modules/swd/configs/rp2040_defconfig`)
  - **Version**: `0.1.0` (`reloc` model, XIP installed at offset `8192`)
  - **Build ID**: `39778b6353d657bca323fe924459ece8`
  - **Module Size**: `84,856 B` (`text 50024`, `ro 20820`, `data 244`, `bss 35144`; `RO relocs 846`, `RW relocs 0`, `59 imports`, `9 exports`)
  - **Embedded Target Thumb-1 LFS2 Stub**: `17,812 B` text (`0 B` data, `1,372 B` BSS at `0x20002000..0x20006af0`, `4 KiB` mailbox buffer at `0x20000200`)
  - **Sibling Target Builds (same tree)**: `swd_samd21.m33.pex` (`34,072 B`), `swd_rp2350.m33.pex` (`84,856 B`), `swd_efr32mg21.m33.pex` (`36,624 B`), `swd_efr32mg24.m33.pex` (`36,624 B`)
- **Target MCU**: Raspberry Pi RP2040 (Pico W board)
  - Flash: `2,097,152 B`, RAM: `270,336 B`, `page_size`: `4,096 B` (`512 B` under `--no-flasher-stub`), `sector_size`: `4,096 B`
- **Target Firmware**: `btgw.bin` built from `configs/picow_classic_defconfig` (`789,440 B`)

### Optimizations Enabled by Default

- **RP2040 Target Clock Boost (`rp2040_boost_clk`)**: Switches cold-reset RP2040 from `~6 MHz` ROSC to `12 MHz XOSC -> 125 MHz PLL_SYS` (integer mode `DSMPD=1`) before BootROM flash and SRAM stub execution.
- **4 KiB Coalesced Programming**: Coalesces consecutive `512 B` WebSocket stream chunks into `4,096 B` BootROM `flash_range_program` calls (`RP2_MAX_PROG = 4096`).
- **Async Target-CPU Thumb-1 CRC32 Stub (`ST_VERIFY_POLL`)**: Runs a `152 B` Thumb-1 256-entry LUT IEEE 802.3 CRC32 stub in target SRAM over full flashed regions, polled every `5 ms` from BTGW without blocking the PEX slice watchdog.
- **Async Target-CPU Thumb-1 LittleFS v2 Stub (`ST_LFS_POLL`)**: Uploads the `17,812 B` Thumb-1 LittleFS v2 stub into target SRAM to natively mount the pre-built LFS2 partition and write device-specific `cfg/` files (`cfg/hostname.json`, `cfg/wifi.json`).
- **SWD & Pipeline Tuning**: `gpio` driver at `8000 kHz`, `CONFIG_SWD_MAX_INFLIGHT = 16`, streaming `window = 10`, `TCP_NODELAY`, and `step_task` fast-drain capped at `< 4` job completions per tick to stay within lwIP `TCP_SND_BUF`.
- **Fallback Verification (`--no-flasher-stub`)**: Live smoke-tested on the same RP2040 (`connect` with `flasher_stub: false` reported `page_size = 512`, `verify_crc32` 4 KiB DAP readback passed).

### Uninterrupted End-to-End Timing & Speedup vs. `2d47cab` Baseline

| Phase | Baseline (`2d47cab`, s) | STUB Default (s) | Speedup / Delta | Notes |
| --- | ---: | ---: | ---: | --- |
| PC image, LFS2, UF2 & `.tar` pack | `0.135` | `0.134` | `1.01×` (`-0.001 s`) | `119` base assets + `2` device `cfg/` files |
| SWD connect + reset/halt | `0.022` | `0.018` | `1.22×` (`-0.004 s`) | `gpio @ 8000 kHz`, `flasher_stub=True` |
| Manifest parse | `0.005` | `0.004` | `1.02×` (`-0.000 s`) | `4.44 ms` |
| Flash erase (firmware + LFS2) | `5.610` | `5.797` | `0.97×` (`+0.187 s`) | `0xD8` 64 KiB block erase (flash-chip limited) |
| Base image SWD stream (`1,258,432 B`) | `51.848` | **`34.754`** | **`1.49×` (`-17.094 s`)** | **`35.4 KiB/s`** sustained (up from `23.7 KiB/s`), `2,458` chunks, `window=10`, 4 KiB coalesced writes |
| `flash_finish` + CRC32 verify | `26.958` | **`5.368`** | **`5.02×` (`-21.590 s`)** | Target SRAM Thumb-1 CRC32 stub @ `125 MHz` |
| Device tar upload (`lfs:/swd_dev.tar`) | `0.095` | `0.098` | `0.97×` (`+0.003 s`) | `10,240 B` HTTP `PUT` to BTGW |
| Device tar SWD exec (6 steps) | `1.675` | **`0.750`** | **`2.23×` (`-0.925 s`)** | Target SRAM Thumb-1 LFS2 stub mount + write `cfg/wifi.json` & `cfg/hostname.json` + reset |
| **SWD provisioning subtotal (excl. Wi-Fi boot)** | `86.309` | **`46.858`** | **`1.84×` (`-39.451 s`)** | Connect + erase + stream + verify + device tar |
| Target boot + Wi-Fi join + HTTP verify | `18.083` | `18.459` | `0.98×` (`+0.376 s`) | Verified `HTTP 200` on `/`, `/api/fs/`, `/api/fs/cfg/hostname.json`, `/api/fs/cfg/wifi.json` |
| **Combined `swd_provision.py` runtime** | `104.392` | **`65.317`** | **`1.60×` (`-39.075 s`)** | Wrapper subprocess time: `65.437 s` (down from `104.507 s`) |
| **Total end-to-end (PC pack + provision + verify)** | `104.643` | **`65.571`** | **`1.60×` (`-39.072 s`)** | Uninterrupted script runtime (~`1m 5.6s`) |

### Host Verification Suite Status

All 4 PEX host verification suites passed (including both default `flasher_stub=true` and `--no-flasher-stub` fallback paths for RP2040, RP2350, EFR32MG21, and EFR32MG24):

- `t_pex_swd`: passed (`samd21 + rp2040 + rp2350 + efr32mg21 + efr32mg24 + lfs all passed`)
- `t_pex_host`: passed (`0 failed; xip 24976/24976 checks passed`)
- `t_scan_sched`: passed (`74 checks, 0 failed`)
- `t_pex_lua_unload`: passed (`88 checks, 0 failed`)

### Reproducing

```bash
# Default fast STUB mode (gpio @ 8000 kHz, flasher_stub=True)
python3 tools/swd_provision.py \
    --base http://btgw-swdtest.local \
    --base-tar /tmp/prov-live/btgw-rp2040_base.tar \
    --device-tar /tmp/prov-live/btgw-rp2040_device.tar \
    --disconnect \
    --verify-host btgw-rp2040-prov.local \
    --verify-timeout 40

# Opt-out no-target-CPU fallback mode
python3 tools/swd_provision.py \
    --base http://btgw-swdtest.local \
    --base-tar /tmp/prov-live/btgw-rp2040_base.tar \
    --device-tar /tmp/prov-live/btgw-rp2040_device.tar \
    --no-flasher-stub \
    --disconnect \
    --verify-host btgw-rp2040-prov.local \
    --verify-timeout 40
```

---

## RP2350A Target (Pico 2 non-W) via BTGW RP2350 Host — ARM Cortex-M33 & Hazard3 RISC-V (2026-12-13)

### Build & Version Metadata

- **Date**: 2026-12-13 (ARM STUB benchmark `12:41 CST`; Hazard3 RISC-V live verification `15:58 CST`)
- **Git Branch**: `feature/pex-swd`
- **BTGW Host Board**: Waveshare RP2350B-Plus-W (`configs/waveshare_rp2350b_w_defconfig`, mDNS `btgw-swdtest.local` -> `192.168.1.192`, Wi-Fi station uplink)
- **PEX Module**: `swd_rp2350.m33.pex` (`pex/modules/swd/configs/rp2350_defconfig`)
  - **Version**: `0.1.0` (`reloc` model, XIP installed at offset `8192`)
  - **ARM Benchmark Build**: `85,648 B` (`build_id: 0e158932ad4fb15144e330ff98e8b370`)
  - **ARM + Hazard3 RISC-V Build**: `91,848 B` (`build_id: b5808814c079fed61775ae4e807fbefc`, `text 55904`, `ro 21004`, `data 244`, `bss 35344`; `RO relocs 878`, `RW relocs 0`, `59 imports`, `9 exports`)
- **Target MCU**: Raspberry Pi RP2350A (standard non-W Pico 2 board)
  - `DPIDR`: `1275147383` (`0x4C013477`, ADIv6 DPv3), `CHIP_ID`: `536889639` (`0x20004927`)
  - Flash: `4,194,304 B` (4 MiB), RAM: `532,480 B` (520 KiB), `page_size`: `4,096 B` (`512 B` under `--no-flasher-stub`), `sector_size`: `4,096 B`
- **Target Firmwares Verified Live**:
  1. **ARM Cortex-M33**: `btgw.bin` built from `configs/pico2_defconfig` (`660,992 B` / `646 KiB`, non-W Pico 2, `_SEGGER_RTT @ 0x2003fe40`, `LFS2 @ 0x250000`, `300 × 4 KiB` = `1,200 KiB`)
  2. **Hazard3 RISC-V**: `hazard3_demo.bin` built with Pico SDK 2.3.0 (`PICO_PLATFORM=rp2350-riscv`, `riscv32-pico-elf-gcc 16.1.0`, `23,632 B`, `crc32=0x31677d7e`, `_SEGGER_RTT @ 0x20002498`, PWM breathing on onboard `GP25` LED + SBA telemetry at `0x2007F000`)

### ARM Cortex-M33 Provisioning Benchmark (Default STUB Mode, `150 MHz PLL_SYS`)

- **SWD Configuration**: `SWD_CLK = GP21`, `SWD_DATA = GP20`, `nRESET = -1` (2-wire SWD), `gpio @ 8000 kHz`, `window = 10`, `flasher_stub = True`
- **Payload**: `1,129,900 B` streamed across `2,207 × 512 B` chunks (`btgw.bin` `646 KiB` + `119`-asset trimmed LFS2 @ `0x250000`), plus `10,240 B` `btgw-rp2350_device.tar` (`cfg/hostname.json`)

| Phase | Duration (s) | Throughput / Details |
| --- | ---: | --- |
| PC image, LFS2, UF2 & `.tar` pack (`pack_target_image.py`) | `0.147` | Builds `_lfs2.bin`, `_with_LFS2.bin`, `_with_LFS2.uf2`, `_base.tar`, `_device.tar` |
| SWD connect + reset/halt | `0.014` | ADIv6 DPv3 (`0x4C013477`), Secure AHB5-AP `CSW.SProt=0`, `gpio @ 8000 kHz` |
| Manifest parse | `0.006` | `5.8 ms` |
| Flash erase (firmware + LFS2 regions) | `1.056` | `0xD8` 64 KiB block erase |
| Base image SWD stream (`1,129,900 B`) | **`30.531`** | **`36.1 KiB/s`** sustained (`2,207` chunks, `window=10`, 4 KiB coalesced writes) |
| `flash_finish` + CRC32 verification | **`3.548`** | Target SRAM Thumb-1 CRC32 stub @ `150 MHz PLL_SYS` |
| Device tar upload (`lfs:/swd_dev.tar`) | `0.098` | `10,240 B` HTTP `PUT` to BTGW |
| Device tar SWD execution (5 steps) | **`0.461`** | Target SRAM Thumb-1 LFS2 stub mount + write `cfg/hostname.json` + Watchdog reset |
| **Combined `swd_provision.py` runtime** | **`35.775`** | Wrapper subprocess time: `35.920 s` |
| **Total end-to-end (PC pack + flash + device cfg + reset)** | **`36.066`** | Uninterrupted script runtime |

- **Post-Flash ARM Live Checks (all passed)**:
  - Direct-register hardware PWM breathing on onboard `GP25` LED verified visually.
  - Non-intrusive RTT attached to `_SEGGER_RTT @ 0x2003fe40` (`up: 3, down: 3`).
  - `swd.lfs` mounted `300 × 4 KiB @ 0x250000` and read back `/cfg/hostname.json` = `{"name":"btgw-rp2350-prov"}`.
  - `--no-flasher-stub` fallback (`flasher_stub: false`, `page_size = 512`, 4 KiB DAP readback CRC32) verified live.

### Hazard3 RISC-V Live Verification (2 Back-to-Back End-to-End Runs)

- **Debug Transport**: RISC-V Debug Module v0.13.2 behind ADIv6 APB-AP `0x0000A000` with System Bus Access (SBA) for non-intrusive memory/RTT reads and 2-word `PROGBUF` (`csrr`/`csrw` via `s0`) fallback for CSR access (`dpc`, `dcsr`, `misa`).
- **Seamless Dual-Architecture Flashing**:
  - Run 1 (from ARM Cortex-M33): flashed & CRC32-verified `23,632 B` `hazard3_demo.bin` in **`1.569 s`**, cleared `POWMAN_CHIP_RESET.RESCUE_FLAG`, and booted natively into Hazard3 via BootROM `PICOBIN IMAGE_DEF` using a 3 ms delayed Watchdog countdown.
  - Run 2 (starting directly from a live running Hazard3 core): `Pre-flash connect` auto-detected `core=hazard3`, switched cleanly to ARM Cortex-M33 via `RP-AP` rescue (`0x00080000`) with BootROM `MPU_CTRL=0` & `MSPLIM=0` init, re-flashed & CRC32-verified `hazard3_demo.bin` in **`1.391 s`**, and rebooted back into Hazard3 RISC-V with zero SW-DP lockups.
- **Verified Live Hazard3 Operations**:
  - Auto-detected `core = "hazard3"` (`DP_SELECT` + AHB5-AP `CSW.DeviceEn == 0` -> APB-AP `0xA000` + `OTP_ARCHSEL_STATUS`).
  - Non-intrusive SBA telemetry read at `0x2007F000`: `magic=0x48415a33`, `mhartid=0`, `misa=0x40901105`, `marchid=0x0000001b` (Hazard3), live incrementing `tick=2->3`.
  - Non-intrusive RTT streaming over SBA (`_SEGGER_RTT @ 0x20002498`, `swd.rtt.up`): captured live `"Hazard3 RISC-V alive! mhartid=0 misa=0x40901105 marchid=0x0000001b tick=1..3"` lines.
  - Core debug control: `halt`, `regs` (`core=hazard3`, `hart=0`, `dpc=0x10000c0e`, `dcsr=0x400006c3`, `misa=0x40901105`, `sp=0x20081fb0`, `ra=0x10000b98`, all 32 GPRs), `step` (`dpc 0x10000c0e -> 0x10000baa`), `resume` (`tick=3->5`), and interactive `set_arch arm` -> Watchdog reboot back to `hazard3`.
  - Onboard green `GP25` LED visually confirmed smoothly breathing under Hazard3 RISC-V firmware.
