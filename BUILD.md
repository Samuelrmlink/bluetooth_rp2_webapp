# Building & Deploying BTGW

This guide covers building **BTGW** firmware for RP2350, RP2040, ESP32-C5, and ESP32-C6 targets, packaging and uploading web assets, compiling PEX modules, signing OTA releases, and running tests.

---

## Prerequisites

- **RP2350 / RP2040**: Pico SDK 2.x (`PICO_SDK_PATH`), ARM GCC (`PICO_TOOLCHAIN_PATH`), CMake, Ninja
- **ESP32-C5 / ESP32-C6**: ESP-IDF 6.0+ (`IDF_PATH` / `export.sh`)
- **Web assets & tooling**: Node.js 20+ (with `web/node_modules` installed via `npm --prefix web install`), Python 3.10+, OpenSSL (for ECDSA P-256 OTA/PEX signing)

### Signing Key

OTA firmware images and signed PEX modules use an ECDSA P-256 private key stored outside the repository at `~/.config/btgw/ota-signing.pem` (or `$BTGW_OTA_KEY`). Generate one with `python3 tools/ota_keygen.py`.

---

## 1. Building RP2350 & RP2040 Firmware

Each target is defined by a defconfig under `configs/`:

| Defconfig | Board / Chip | Notes |
|---|---|---|
| `configs/fruit_jam_defconfig` | Adafruit Fruit Jam (RP2350B) | ESP32-C6 SPI Wi-Fi 6 + BLE 5.3, 8 MB PSRAM, 4-bit SDIO SD, PIO-USB Host |
| `configs/pico2w_sd_defconfig` | Pico 2 W (RP2350A) | CYW43439 Wi-Fi + BLE, SD card, W5500 Ethernet, Lua, PEX, WireGuard |
| `configs/pico2w_sd_classic_spp_defconfig` | Pico 2 W (RP2350A) | Same as above + Bluetooth Classic SPP |
| `configs/pico2w_defconfig` | Pico 2 W (RP2350A) | Standard Wi-Fi + BLE image (no SD) |
| `configs/waveshare_rp2350b_w_defconfig` | Waveshare RP2350B-Plus-W (PSRAM) | RP2350B + RM2 CYW43439, QSPI PSRAM, 48 GPIOs |
| `configs/waveshare_rp2350b_w_nopsram_defconfig` | Waveshare RP2350B-Plus-W (non-PSRAM) | Same as above without QSPI PSRAM |
| `configs/pico2_defconfig` | Pico 2 (RP2350A) | No radio; USB-NCM / W5500 Ethernet |
| `configs/picow_defconfig` | Pico W (RP2040) | Compact PEX + BLE + dual-slot `CONFIG_OTA_RP2040` |
| `configs/pico_defconfig` | Pico (RP2040) | No radio; USB-NCM + CDC-ACM + PEX `m0p` |
| `configs/feather_rp2040_usbh_defconfig` | Feather RP2040 USB Host | No radio; PIO-USB Host + USB-NCM + PEX `m0p` |
| `configs/feather_rp2040_usbh_wifi_defconfig` | Feather RP2040 USB Host (Wi-Fi) | PIO-USB Host + external CYW43439 |

### Configure, Build & Sign (RP2350)

```sh
export PICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.3.0
export PICO_TOOLCHAIN_PATH=$HOME/.pico-sdk/toolchain/15_2_Rel1

cmake -S . -B build-fruit-jam -G Ninja \
  -DAPP_DEFCONFIG=configs/fruit_jam_defconfig \
  -DBTGW_VERSION_DEV=1
cmake --build build-fruit-jam -j

python3 tools/ota_release.py build-fruit-jam/btgw.bin
```

`ota_release.py` writes `build-fruit-jam/btgw-<version>.smp.bin` (raw firmware image + 64-byte ECDSA P-256 signature).

- **Unified versioning**: `cmake/btgw_version.cmake` computes `2.0.<(git_count - epoch) * 10 + dev>`. Pass `-DBTGW_VERSION_DEV=0..9` (or explicit `-DBTGW_VERSION=X.Y.Z`) to bump dev builds cleanly.
- **Initial provisioning (blank board)**: Build with `-DBTGW_TBYB=OFF` and flash via `tools/provision.sh` or `tools/make_provision_uf2.sh`. Release OTA images keep `BTGW_TBYB=ON` so the RP2350 boot ROM reverts automatically if an update is not confirmed.

### RP2040 Dual-Slot OTA (`picow_defconfig`)

RP2040 XIP flash has no address translation, so `CONFIG_OTA_RP2040` builds two static slot images (`0x10008000` and `0x10098000`) plus a second-stage selector:

```sh
tools/build_rp2040_ota.sh
```

See [docs/flash-layout.md](docs/flash-layout.md) for the 2 MB / 4 MB / 16 MB partition maps.

---

## 2. Building ESP32-C5 & ESP32-C6 Firmware

ESP32 targets live in `esp32c5/` with per-board profiles under `esp32c5/boards/`:

- `xiao-c5` — Seeed XIAO ESP32-C5 (8 MB flash, 8 MB PSRAM, dual-band Wi-Fi 6 + BLE 5.3)
- `generic-c5-psram` — Generic ESP32-C5 with 8 MB flash + PSRAM (dual-band Wi-Fi 6 + BLE 5.3)
- `waveshare-c5-mini` — Waveshare ESP32-C5-MINI (4 MB flash, no PSRAM, W5500 Ethernet)
- `generic-c5` — Generic ESP32-C5 (4 MB flash, no PSRAM, dual-band Wi-Fi 6 + BLE 5.3)
- `xiao-c6` — Seeed XIAO ESP32-C6 (4 MB flash, no PSRAM, RF antenna switch)
- `generic-c6` — Generic ESP32-C6 (4 MB flash, no PSRAM, no RF switch)

### Build & Sign

```sh
IDF_EXPORT=$HOME/esp/esp-idf/export.sh \
  tools/esp_build.sh xiao-c5 --dev 1 build

python3 tools/ota_release.py esp32c5/build-xiao-c5/btgw-esp32c5.bin
```

Each board uses an isolated build directory (`esp32c5/build-<board>/`). Delete that directory after editing `boards/<board>/sdkconfig.defaults` so ESP-IDF regenerates `sdkconfig` from the updated fragment.

On 8 MB PSRAM boards (`xiao-c5`), `CONFIG_BTGW_BUFS_IN_PSRAM=y` moves WebSocket buffers and event queues to PSRAM while keeping internal SRAM free for Wi-Fi and NimBLE; `CONFIG_BTGW_PEX_POOL_IN_PSRAM=y` can optionally place the PEX execution pool in PSRAM as well.

### Fruit Jam ESP32-C6 RF Co-Processor (`esp32c6_coproc/`)

Adafruit Fruit Jam runs custom ESP32-C6 SPI co-processor firmware from [`esp32c6_coproc/`](esp32c6_coproc/) (providing Wi-Fi 6 L2 + BLE 5.3 HCI over SPI1):

```sh
. $HOME/esp/esp-idf/export.sh
idf.py -C esp32c6_coproc -B esp32c6_coproc/build-fruitjam -DIDF_TARGET=esp32c6 build
```

The built co-processor image can be flashed directly from the Fruit Jam RP2350 host using the [`esp_flasher`](pex/modules/esp_flasher/) PEX module (or packaged with the host image via `tools/ota_delta.py` bundles — see [docs/ota-bundle.md](docs/ota-bundle.md)).

---

## 3. Applying OTA Updates

Signed `.smp.bin` images can be flashed over:

- **HTTP streaming OTA**: `POST http://<addr>/api/ota?arm=1&reboot=1` with the `.smp.bin` body
- **MCUmgr UDP SMP (port `1337`)**: `smpmgr --ip <addr>` or `python3 tools/ota_delta.py ota --ip <addr> <image.smp.bin>` (automatically sends compact `BTGD` binary deltas when the base image is cached)
- **BLE MCUmgr SMP**: `python3 tools/ota_delta.py ota --ble <MAC/NAME> <image.smp.bin>`, nRF Connect / Device Manager, or the BTGW webapp's **Settings → Firmware** over Web Bluetooth

After booting a try-before-you-buy / pending-verify image, confirm it (`ota.confirm` over WebSocket, or SMP `image state-write --confirm`) so it does not auto-revert. See [OTA.md](OTA.md) for the full state machine.

---

## 4. Building & Deploying Web Assets

Web assets are stored **unminified and gzipped (`.gz`)** in LittleFS. The firmware HTTP server automatically serves `<name>.gz` with `Content-Encoding: gzip`, and non-HTTP transports (WebSocket, USB Serial, BLE NUS) decompress `.gz` chunks in the browser.

### Build Web Packs

```sh
# Full pack (RP2350, ESP32-C5, boards with ample LittleFS)
node tools/make_pack.mjs --profile full --out /tmp/btgw-web-dist

# Compact pack for 4 MB ESP32-C6 (384 KB LittleFS)
node tools/make_pack.mjs --profile esp32c6-noble --out /tmp/btgw-web-dist-c6

# PC Host pack (includes standalone graph-viewer & shared libs)
node tools/make_pack.mjs --profile host --out /tmp/btgw-web-dist-host

# Minimal redirect stub for Lite boards
node tools/make_pack.mjs --profile lite --hosted-url https://<host>/ --out /tmp/btgw-web-dist-lite
```

### Build Optional Shared & PEX UI Bundles

```sh
# Standalone tsgraph library (web/js/libs/tsgraph.js + .gz)
node web/js/libs/tsgraph/build.mjs

# Modular USB Meter PEX UI (dist/index.js.gz, lazy dist/graph.js.gz, lazy dist/sqlite.js.gz)
node pex/modules/drivers/usb_meter/web/build.mjs
```

### Upload Assets to a Running Board (No Reflash)

`tools/upload_fw_assets.py` hashes files against the board's manifest and streams only changed `.gz` files in a single `POST /api/fs/tar` request:

```sh
python3 tools/upload_fw_assets.py --src /tmp/btgw-web-dist --base http://<addr>

# Include optional shared library and PEX UI assets:
python3 tools/upload_fw_assets.py --src /tmp/btgw-web-dist --base http://<addr> \
  --file web/js/libs/tsgraph.js.gz:js/libs/tsgraph.js.gz \
  --file pex/modules/drivers/usb_meter/web/dist/index.js.gz:js/pexui/usb_meter/index.js.gz \
  --file pex/modules/drivers/usb_meter/web/dist/graph.js.gz:js/pexui/usb_meter/graph.js.gz \
  --file pex/modules/drivers/usb_meter/web/dist/sqlite.js.gz:js/pexui/usb_meter/sqlite.js.gz \
  --gzip-file pex/modules/drivers/usb_meter/web_lite/adv/index.js:js/pexui/usb_meter_adv/index.js \
  --gzip-file pex/modules/drivers/usb_meter/web_lite/km003c/index.js:js/pexui/usb_meter_km003c/index.js
```

> **Note**: Avoid `--sync` on boards with board-specific PEX UIs or custom files in LittleFS you want to preserve. On 4 MB ESP32-C6 (`384 KB` LittleFS), omit `tsgraph.js.gz` — the webapp automatically fetches it from LAN peers on demand.

### Running the PC Host Webapp Server

To serve the full webapp from a PC (supporting WebSocket proxy, USB Serial, Web Bluetooth, and offline `/apps/graph-viewer/`):

```sh
python3 -m host --addr 0.0.0.0 --port 8765
```

---

## 5. Building & Signing PEX Modules

A firmware build with `CONFIG_PEX=y` automatically builds unsigned driver modules into `<build>/pex-drivers/`. To build standalone PEX modules:

```sh
# Anker, Pinecil, and WS2812 drivers (set -DPEX_DRIVER_TARGETS=c5 or c6 for ESP32)
cmake -S pex/modules/drivers -B /tmp/pex-drivers -G Ninja
cmake --build /tmp/pex-drivers

# Sign a module with the OTA key
python3 pex/tools/pexlink.py sign \
  /tmp/pex-drivers/pex-drivers/anker.m33.pex -o /tmp/anker.m33.pex
```

- Upload signed `.pex` files to LittleFS as `pex/<name>.<arch>.pex` (`m33`, `m0p`, `c5`, or `c6`), then run `pex.install`, `pex.load`, and `pex.start` (from the webapp Editor or WebSocket).
- Development images default to `CONFIG_PEX_ALLOW_UNSIGNED=y` (allowing unsigned `.pex` binaries, including those built on-board via `pexcc` on SD). Set `CONFIG_PEX_ALLOW_UNSIGNED=n` for locked release builds.
- New modules are declared with `pex_add_module()` — see [pex/sdk/cmake/pex.cmake](pex/sdk/cmake/pex.cmake) and [docs/pex-api-guide.md](docs/pex-api-guide.md).

---

## 6. Default Addresses & Endpoints

| Service | Address / Endpoint |
|---|---|
| Webapp & static assets | `http://<addr>/` (TCP port `80`) |
| JSON-RPC WebSocket | `ws://<addr>/ws` |
| One-shot RPC | `POST http://<addr>/api/op` |
| Filesystem REST & tar upload | `/api/fs/<path>` (`GET` with `Range`, `PUT`, `DELETE`), `POST /api/fs/tar` |
| Streaming HTTP OTA | `POST /api/ota?arm=1&reboot=1` |
| MCUmgr SMP over UDP | UDP port `1337` (`smpmgr --ip <addr>`) |
| USB-NCM interface | `192.168.8.1` |
| mDNS hostname | `<CONFIG_NET_HOSTNAME>.local` |

---

## 7. Running Tests

```sh
# C host unit tests (OTA delta, HTTP Range, WS link, PEX UI, SD stack, BLE, WireGuard, etc.)
python3 tools/run_tests.py

# Webapp & USB meter JavaScript unit tests
npm --prefix web run test:unit
node --test pex/modules/drivers/usb_meter/web/tests/*.test.js

# PC Host server self-test
python3 -m host.selftest

# Live multi-client non-starvation stress test against a running board
python3 tools/test_non_starvation.py --host <addr> --path js/libs/tsgraph.js.gz --mode both
```
