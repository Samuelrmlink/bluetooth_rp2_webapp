# `mcu_commander` — Centralized MCU Commander, Flasher, RTT & Target Peripheral Extension

`mcu_commander` (`pex/modules/mcu_commander/`) is a standalone BTGW PEX module that provides a single standardized control plane across all target MCU backends (`swd_rp2040`, `swd_rp2350`, `swd_efr32mg21`, `swd_efr32mg24`, `swd_samd21`, and `mcumgr_ble`).

## Capabilities & Architecture

- **Backend Module Launcher (`bus` 1.1)**: Uses `pex_bus_mod_launch` / `pex_bus_mod_stop` / `pex_bus_mod_state` to auto-start any installed target driver PEX module on demand (stopping competing SWD drivers so SWD pins and `swd.*` bus ops never conflict).
- **Capability Normalization**: Abstracts differences across MCUs (flash base/size, RAM bounds for RTT, DCI support, LittleFS support, BLE OTA, RISC-V cores, and silicon GPIO register layouts).
- **SD / LittleFS / PSRAM Cache `.tar` & `.bin` Flashing**: Flashes `.tar` provisioning bundles or raw `.bin` files from `psram:/` (when external PSRAM is populated), `sd:/` (when mounted), or `lfs:/`, delegating to `swd.job`, `rl78.flash`, or `mcumgr.upload`. Also supports listing, pinning, deleting, and flashing PSRAM-cached images by name (auto-selecting the target backend from cache metadata) plus the `mcu_cmd_flash_cached()` C `PEX_EXPORT` for standalone GPIO-button triggers (see [pex-psram.md](pex-psram.md)).
- **Target MCU as Main-MCU Hardware Extension (GPIO / SPI / I2C)**:
  - **WebSocket integration**: Existing BTGW I/O ops (`gpio.set`, `gpio.get`, `spi.xfer`, `i2c.scan`, `i2c.xfer`) accept `"target": "mcu"` (or a family/backend name such as `"efr32mg24"` / `"rp2350"`) and delegate seamlessly to `mcu.io`.
  - **C `PEX_EXPORT` ABI (`mcu_commander.h`)**: Sibling PEX modules or Lua scripts running on BTGW can call `mcu_cmd_select`, `mcu_cmd_mem_read32/write32`, `mcu_cmd_gpio_*`, `mcu_cmd_spi_xfer`, `mcu_cmd_i2c_xfer`, and `mcu_cmd_rtt_*` directly.
- **Dynamic Hierarchical Webapp Editor UI (`pex/modules/mcu_commander/web/index.js` -> installed on device at `js/pexui/mcu_commander/index.js`)**:
  - Registers via PEX Group `ui` (`pex_ui_register("mcu_commander", "MCU Commander", "js/pexui/mcu_commander/index.js")`) when enabled, and tears down cleanly on `ui.removed`.
  - Adds a hierarchical **`MCU Commander ▸`** submenu directly inside the Editor's **`PEX`** dropdown menu, opening dedicated virtual Editor tabs (`pex://*`) that stay live across tab switches and split views:
    - **`MCU Flasher…`** (`pex://mcu-flasher`): Works with any flash-capable installed backend (`swd_rp2040`, `swd_rp2350`, `swd_efr32mg21`, `swd_efr32mg24`, `swd_samd21`, `mcumgr_ble`), auto-launching & connecting the selected backend, browsing `lfs:/` or `sd:/` `.tar` / `.bin` images, and flashing with Verify/Reset/Test options and live progress.
    - **`RTT Console…`** (`pex://mcu-rtt`): Universal SEGGER RTT console for any RTT-capable SWD backend with automatic target RAM bounds (plus optional manual override), channel mask & poll interval controls, live ANSI-stripped output, and interactive command input with history.
    - **`Memory Inspector…`** (`pex://mcu-memory`): Target-aware memory region quick-jumps, arbitrary 32-bit Read/Write with interactive clickable 32-bit bitfield (`31..0`), arbitrary block Hex + ASCII dump, and arbitrary block hex write.
    - **`Target Peripherals (GPIO / SPI / I2C)…`** (`pex://mcu-io`): Direct target GPIO (`PA07`, `GP17`, or index), Target SPI Master, and Target I2C Master (`scan` + `xfer`).

## Standardized Bus Ops (`mcu.*`)

| Op | Actions / Fields | Description |
|---|---|---|
| `mcu.backends` | `{}` | Lists known target backends, install/run state, capabilities, and SD/LFS media status. |
| `mcu.target` | `select`, `connect`, `disconnect`, `status`, `caps`, `halt`, `resume`, `reset`, `stop` | Auto-launches installed backend modules and controls target execution. |
| `mcu.flash` | `start` (`path`: `psram:/...`, `sd:/...`, or `lfs:/...`, or `cache`: `<name>`), `cache_list`, `cache_flash`, `cache_delete`, `cache_pin`, `status`, `abort`, `media` | Unified flashing across SWD `.tar`/`.bin`, RL78, and BLE MCUmgr OTA, plus PSRAM cache management. |
| `mcu.mem` | `read32`, `write32`, `read`, `write` | Standardized target memory inspection and poking. |
| `mcu.io` | `kind`: `gpio` (`set`/`get`/`dir`/`pulls`), `spi` (`xfer`), `i2c` (`scan`/`xfer`) | Unified target GPIO (`PA07`, `GP17`, or index), SPI master, and I2C master. |
| `mcu.rtt` | `start`, `stop`, `status`, `write`, `read` | Standardized SEGGER RTT session with automatic target RAM scan bounds. |
