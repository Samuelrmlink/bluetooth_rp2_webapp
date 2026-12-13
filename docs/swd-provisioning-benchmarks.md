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
- **Git Branch**: `feature/pex-swd` (target-CPU SRAM stub acceleration; default enabled, gated by `--no-flasher-stub` / `flasher_stub: false` / `CONFIG_SWD_FLASHER_STUB`)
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
