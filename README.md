# BTGW

**BTGW** is a modular Bluetooth, Wi-Fi, USB, and hardware gateway firmware for **RP2350**, **RP2040**, **ESP32-C5**, and **ESP32-C6** microcontrollers. It combines an on-board (or PC-hosted) WebSocket/HTTP/BLE/Serial webapp, runtime-loadable native **PEX modules**, optional **Lua 5.4** scripting, **mDNS peer discovery** across multiple boards, and built-in **WireGuard** VPN connectivity.

For build prerequisites, defconfigs, signing, OTA flashing, and asset deployment, see **[BUILD.md](BUILD.md)**.

---

## How BTGW Works

BTGW is structured around a single **JSON-RPC + event bus** shared by every transport (HTTP/WebSocket `/ws`, BLE Nordic UART, USB Serial/UART, and mDNS LAN peer forwarding):

```text
Browser Webapp / CLI / Script
   │  JSON-RPC ops + live events  (WebSocket /ws, BLE NUS, USB Serial, or WireGuard)
   ▼
BTGW Firmware Core (Wi-Fi / BLE / USB Host / Ethernet / WireGuard / LittleFS / SD / OTA)
   ├── Built-in ops: sys.*, fs.*, wifi.*, wg.*, bt.*, ota.*, pex.*, ui.*
   ├── mDNS Peer Forwarder ──► forwards ops & assets to other BTGW boards on the LAN
   ├── Lua 5.4 VM (optional) ──► autonomous scripts & PEX orchestration
   └── PEX Runtime ──► native loadable C modules (.pex)
         ├── register custom RPC ops   (e.g. anker.*, usb_meter.*, swd.*)
         ├── emit async live events    (telemetry, PD packets, scan results)
         └── register on-demand Web UIs (js/pexui/<name>/index.js.gz)
```

- **Backend PEX over WebSocket**: When a PEX module loads, it plugs its own ops and event topics directly into the firmware's WebSocket router and announces any browser windows via `ui.list`. Connected webapps (or CLI tools) invoke module ops and receive streamed events over the same `/ws` socket — locally or transparently proxied to another BTGW board on the LAN — without reflashing the base firmware.
- **Default-deny Pipe Protocol v2 ([docs/PIPE_PROTOCOL.md](docs/PIPE_PROTOCOL.md))**: Every transport pipe — WebSocket (`/ws`), BLE Peripheral Nordic UART (NUS), USB Serial/UART, mDNS peer forwarding, and embedded Lua scripts — starts silent (`0x0000`). Clients discover core domains and loaded PEX topics via `sys.services` and subscribe via `sys.sub`, with strict originating-pipe routing for async RPC replies.
- **Headless operation**: Browser sessions are optional. Once configured, BTGW's networking, WireGuard tunnel, PEX drivers, SD logging, and Lua automations continue running autonomously with no client attached.

---

## Supported Boards & RF Options

BTGW targets **standard off-the-shelf boards** across multiple MCU families and RF radios — including Raspberry Pi's own CYW43439 boards, Seeed XIAO ESP32 boards, and **Adafruit Fruit Jam** (whose on-board ESP32-C6 RF co-processor runs custom SPI firmware in [`esp32c6_coproc/`](esp32c6_coproc/), flashable directly from the RP2350 host via the [`esp_flasher`](pex/modules/esp_flasher/) PEX module).

### Tested Boards

| Platform | Off-the-Shelf Board | Target / Config | RF & Networking | Highlights |
|---|---|---|---|---|
| **RP2350B + ESP32-C6** | **Adafruit Fruit Jam** | `BOARD_FRUIT_JAM` (`fruit_jam_defconfig`) | On-board **ESP32-C6** SPI co-processor ([`esp32c6_coproc/`](esp32c6_coproc/) — Wi-Fi 6 + BLE 5.3, flashed via [`esp_flasher`](pex/modules/esp_flasher/) PEX), WireGuard, USB-NCM | 16 MB flash, 8 MB PSRAM, 4-bit SDIO MicroSD, Dual-Role PIO-USB Host hub |
| **RP2350A** | **Raspberry Pi Pico 2 W** | `BOARD_PICO2_W` (`pico2w*_defconfig`) | On-board **CYW43439** (2.4 GHz Wi-Fi + BLE, optional Classic SPP/NAP), WireGuard, USB-NCM, optional W5500 Ethernet | 4 MB flash, 520 KB SRAM, optional SDIO/SPI MicroSD |
| **RP2350B** | **Waveshare RP2350B-Plus-W** | `BOARD_WAVESHARE_RP2350B_PLUS_W` (PSRAM / non-PSRAM) | **Raspberry Pi RM2 (CYW43439)** (2.4 GHz Wi-Fi + BLE), WireGuard | 48 GPIOs, 520 KB SRAM, optional QSPI PSRAM |
| **RP2350A** | **Raspberry Pi Pico 2** | `BOARD_PICO2` (`pico2_defconfig`) | No radio — USB-NCM, W5500 SPI Ethernet, USB Serial / UART | 4 MB flash, 520 KB SRAM |
| **RP2040** | **Raspberry Pi Pico W** | `BOARD_PICO_W` (`picow*_defconfig`) | On-board **CYW43439** (2.4 GHz Wi-Fi + BLE), optional W5500 Ethernet | 2 MB flash, 264 KB SRAM (compact PEX + BLE, optional dual-slot OTA) |
| **RP2040** | **Raspberry Pi Pico** | `BOARD_PICO` (`pico_defconfig`) | No radio — USB-NCM, USB Serial, PEX `m0p` | 2 MB flash, 264 KB SRAM |
| **RP2040** | **Adafruit Feather RP2040 USB Host** | `BOARD_FEATHER_RP2040_USBH` | Optional external **CYW43439** (custom SPI GPIOs) | 8 MB flash, 264 KB SRAM, PIO-USB Host |
| **ESP32-C5** | **Seeed XIAO / Generic ESP32-C5 (PSRAM)** | `esp32c5/` (`xiao-c5`, `generic-c5-psram`) | **Dual-band 2.4/5 GHz Wi-Fi 6** + **BLE 5.3** (NimBLE), WireGuard | 8 MB flash, 8 MB PSRAM, optional W5500 / MAX3421E USB Host / SPI SD |
| **ESP32-C5** | **Waveshare C5-MINI / Generic ESP32-C5** | `esp32c5/` (`waveshare-c5-mini`, `generic-c5`) | **Dual-band 2.4/5 GHz Wi-Fi 6** + **BLE 5.3** (NimBLE), optional W5500 Ethernet, WireGuard | 4 MB flash (no PSRAM) |
| **ESP32-C6** | **Seeed XIAO / Generic ESP32-C6** | `esp32c5/` (`xiao-c6`, `generic-c6`) | **2.4 GHz Wi-Fi 6** + **BLE 5.3** (NimBLE), XIAO GPIO antenna switch (on-board / U.FL), WireGuard | 4 MB flash (no PSRAM) |

All boards expose the same JSON-RPC API over **HTTP/WebSocket** (`:80`, `/ws`), **BLE Peripheral** (Nordic UART Service + MCUmgr SMP), **USB Serial / UART**, and **mDNS peer forwarding** — allowing one browser session to inspect and control every BTGW board on the LAN.

---

## PEX Modules

**PEX** (*Portable Executable Extension*) modules are freestanding, relocatable native C binaries (`.m33.pex`, `.m0p.pex`, `.h3.pex`, `.c5.pex`, `.c6.pex`) installed, loaded, started, or stopped at runtime **without reflashing BTGW**.

- **Dedicated Executable Partition**: Installed modules live in a **dedicated PEX flash partition** separate from LittleFS ([docs/flash-layout.md](docs/flash-layout.md)) for flash XIP execution (or run from RAM/PSRAM pools), with optional ECDSA P-256 signature verification. Partition updates/compaction program flash and may briefly pause execution or require stopping an active module first.
- **Staging & Caching**: `.pex` files are commonly cached on the **MicroSD card (`sd/pex/`, preferred when available)** or LittleFS (`pex/`), or streamed directly, and copied into the PEX partition before running.
- **Stable Host ABI & Dynamic Web UIs**: Modules call firmware services through the versioned Host API ([pex/sdk/include/pex.h](pex/sdk/include/pex.h)) and can register on-demand browser windows (`js/pexui/<name>/index.js.gz`) following [docs/PEX_UI_STANDARDS.md](docs/PEX_UI_STANDARDS.md).

### Included PEX Modules

| Module | Path | Description |
|---|---|---|
| **Anker** | `pex/modules/drivers/` | BLE driver for Anker SOLIX / Prime power stations & chargers (telemetry, controls, local & cloud key pairing, per-model UIs) |
| **USB Meter** (`usb_meter`, `km003c`, `km001`) | `pex/modules/drivers/usb_meter/` | USB Host power meter coordinator + POWER-Z KM003C & KM001 drivers (live readout, USB-PD sniffer & summary, protocol triggers, SD logging, on-demand LOD graphing, DFU flasher) |
| **Pebble UI (`pebble_ui`)** | `pex/modules/pebble_ui/` | Generic remote smartwatch UI & graph server over network (`pui.*`) and direct BLE peripheral GATT ([docs/PUI_PROTOCOL.md](docs/PUI_PROTOCOL.md)) |
| **Pinecil** | `pex/modules/drivers/` | Pinecil V2 BLE soldering iron telemetry & temperature control |
| **WS2812** | `pex/modules/drivers/` | PIO-driven WS2812B LED strip controller (`m33`) |
| **SWD** | `pex/modules/swd/` | SWD programmer/debugger (EFR32, RP2040, RP2350, SAMD21) with RTT console |
| **ESP Flasher** | `pex/modules/esp_flasher/` | UART ROM flasher for attached ESP32 targets |
| **RL78** | `pex/modules/rl78/` | Renesas RL78 TOOL0 flash programmer |
| **MCU Commander** | `pex/modules/mcu_commander/` | Multi-target MCU control & programming helper |
| **MCUmgr BLE** | `pex/modules/mcumgr_ble/` | BLE MCUmgr SMP client for updating remote BTGW/Zephyr boards over BLE |
| **BLE & Sim Helpers** | `pex/modules/ble_*`, `anker_sim` | BLE central/peripheral utilities, GATT server demo, and Anker BLE simulator |

---

## Remote Connectivity with WireGuard

BTGW includes an embedded **lwIP WireGuard** VPN tunnel (`CONFIG_NET_WIREGUARD` on RP2, `CONFIG_BTGW_WIREGUARD` on ESP32) for encrypted remote access without opening firewall ports:

- Configure keys, endpoint, allowed IPs, and tunnel address in the webapp (**Settings → WireGuard**) or via `sys.secret_put` (persisted in `cfg/wireguard.json` on LittleFS).
- Control and monitor the tunnel live via `wg.status`, `wg.up`, and `wg.down`.
- The tunnel never steals the default route, so local Wi-Fi, Ethernet, USB-NCM, and BLE remain accessible if the VPN endpoint is unreachable.
- Carries full WebSocket/HTTP webapp traffic, LAN peer proxying, and MCUmgr UDP SMP OTA (port `1337`).

---

## Lua Scripting

When built with `CONFIG_LUA_ENABLE`, BTGW embeds **Lua 5.4.8** for autonomous on-board automation that continues running after every browser disconnects:

- **Use cases**: GPIO/button triggers, periodic timers, HTTP/MQTT webhooks, custom telemetry rules, and controlling PEX modules — scripts can subscribe directly to Pipe Protocol v2 telemetry and invoke PEX ops via `bus.*` ([docs/lua-net-fs.md](docs/lua-net-fs.md)) or `require()` native PEX Lua modules (`CONFIG_PEX_LUA`).
- **Zero host toolchain**: Edit scripts directly in the webapp **Editor** (test immediately in RAM with **Run**, or **Save** to `lua/<name>.lua`) or upload via `PUT /api/fs/lua/<name>.lua` and launch with `script.start`.
- **Bytecode caching**: Imported Lua modules under `lua/` are compiled on-board and cached in `cache/<path>.luac`.

---

## Key Kconfig Options

RP2 boards configure options via `Kconfig` + `configs/*_defconfig`; ESP32-C5/C6 boards configure options via `esp32c5/main/Kconfig.projbuild` + `esp32c5/boards/<board>/sdkconfig.defaults`. See [BUILD.md](BUILD.md) for details.

### Board & Radio
- `BOARD_PICO2_W`, `BOARD_FRUIT_JAM`, `BOARD_WAVESHARE_RP2350B_PLUS_W`, `BOARD_PICO2`, `BOARD_PICO_W`, `BOARD_FEATHER_RP2040_USBH` — RP2 board target selection
- `RADIO_CYW43` / `RADIO_CYW43_CUSTOM_PINS` — On-board or externally wired CYW43439 Wi-Fi + BT
- `RADIO_ESP_C6` — ESP32-C6 SPI RF co-processor (Wi-Fi 6 + BLE 5.3, default on Fruit Jam)
- `C5_RADIO_WIFI` / `BTGW_BOARD_RF_SWITCH` — ESP32-C5/C6 Wi-Fi mode and GPIO antenna switch (e.g. XIAO C6)

### Networking, WireGuard & Transports
- `NET_WIFI` (`NET_WIFI_STA`, `NET_WIFI_AP`) — Wi-Fi station and SoftAP
- `NET_WIREGUARD` / `BTGW_WIREGUARD` — Built-in WireGuard VPN tunnel
- `NET_ETH_W5500` (`ETH_W5500_*`) — External W5500 SPI Ethernet
- `NET_USB_NCM`, `SERIAL_USB_CDC`, `SERIAL_UART` / `BTGW_SERIAL_UART` — USB-NCM IP link and Serial JSON-RPC/SMP transports
- `NET_HTTP_SERVER`, `NET_HTTP_CLIENT`, `NET_HTTP_TLS`, `NET_MDNS`, `NET_SNTP` — Web server/WebSocket, outbound HTTP(S), mDNS discovery, SNTP clock
- `NET_UPLINK`, `NET_GW_LAN`, `NET_NAT`, `NET_FORWARD` — Multi-uplink failover and LAN routing

### Bluetooth
- `BT_LE` / `C5_BLE` — BLE Central & Peripheral (BTstack on RP2, NimBLE on ESP32)
- `BT_PERIPHERAL`, `BT_PERIPHERAL_SMP` / `BTGW_BLE_GATT_SMP` — Composable GATT server, BLE NUS `/ws`, and MCUmgr SMP over BLE
- `BT_CLASSIC`, `BT_CLASSIC_NAP` — Optional Bluetooth Classic / NAP (RP2)

### PEX Modules & Lua
- `PEX`, `PEX_XIP`, `PEX_POOL_KB` / `BTGW_PEX_POOL_KB`, `BTGW_PEX_POOL_IN_PSRAM` — PEX runtime, flash XIP, and RAM/PSRAM execution pool
- `PEX_ALLOW_UNSIGNED` — Permit unsigned `.pex` modules during development (disable for locked release images)
- `PEX_LUA`, `LUA_ENABLE`, `LUA_HEAP_KB` — Embedded Lua 5.4 VM and Lua↔PEX bridge

### Storage, USB Host, Hardware I/O & OTA
- `SD` (`SD_BUS_SDIO` / `SD_BUS_SPI`), `SD_CRASHLOG` / `BTGW_SD_SPI` — FAT32/exFAT MicroSD storage & crash logs
- `USBH` (`USBH_BACKEND_NATIVE` / `USBH_BACKEND_PIO` / `USBH_BACKEND_MAX3421`), `PEX_USB` / `BTGW_USBH_MAX3421`, `BTGW_PEX_USB` — USB Host stack + PEX USB API (for USB power meters, etc.)
- `PSRAM` / `BTGW_BUFS_IN_PSRAM` — External PSRAM for larger buffers, PEX pools, and high-throughput networking
- `IO_GPIO`, `IO_ADC`, `IO_PWM`, `IO_I2C`, `IO_SPI`, `IO_UART`, `CAN` — Exposed hardware peripherals
- `OTA`, `OTA_RP2040`, `OTA_TBYB_REVERT_S` — Dual-slot signed OTA with try-before-you-buy rollback protection

---

## Documentation

- **[BUILD.md](BUILD.md)** — Building firmware (RP2 & ESP32), web asset packs, PEX modules, signing, and flashing
- **[OTA.md](OTA.md)** — Dual-slot OTA, try-before-you-buy confirmation, and delta updates
- **[docs/Capabilities.md](docs/Capabilities.md)** — Per-chip feature matrix
- **[docs/PIPE_PROTOCOL.md](docs/PIPE_PROTOCOL.md)** — Pipe Protocol v2 over WebSocket, BLE NUS, Serial, and Lua (`sys.services`, `sys.sub`, origin routing)
- **[docs/PEX_UI_STANDARDS.md](docs/PEX_UI_STANDARDS.md)** — PEX UI framework & graphing specification (`MenuBar`, `Grid`, `tsgraph`, keyboard nav, contextual hints)
- **[docs/PUI_PROTOCOL.md](docs/PUI_PROTOCOL.md)** — PUI (Pebble UI) protocol over network (`pui.*`) and direct BLE peripheral GATT
- **[docs/pex-api-guide.md](docs/pex-api-guide.md)** & **[docs/pex-format.md](docs/pex-format.md)** — Writing PEX modules, partition installation/caching, and binary format
- **[docs/flash-layout.md](docs/flash-layout.md)** — Flash partitioning (OTA slots, LittleFS, dedicated executable PEX partition)
- **[docs/lua-net-fs.md](docs/lua-net-fs.md)** — Lua runtime, `bus.*` Pipe Protocol control, native PEX bindings, networking, and filesystem API
- **[docs/network.md](docs/network.md)**, **[docs/sd.md](docs/sd.md)**, **[docs/serial-transport.md](docs/serial-transport.md)**, **[docs/Development.md](docs/Development.md)** — Architecture and subsystem guides
