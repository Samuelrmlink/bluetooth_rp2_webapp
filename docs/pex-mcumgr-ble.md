# `mcumgr_ble` — BLE MCUmgr SMP OTA Flasher PEX Module

`mcumgr_ble` (`pex/modules/mcumgr_ble/`) is a standalone, relocatable BTGW PEX application module that turns a BTGW board into a **Bluetooth LE MCUmgr SMP OTA central** for Zephyr / Mynewt peripherals (such as the Seeed Studio XIAO EFR32MG24).

It runs side-by-side with `swd_*` PEX modules on RP2350 (e.g. `swd_efr32mg24.m33.pex` + `mcumgr_ble.m33.pex`), allowing wireless BLE OTA updates followed immediately by live SWD / SEGGER RTT inspection from the same BTGW board.

---

## Building

```bash
cmake -S pex/modules/mcumgr_ble -B /tmp/build-mcumgr-ble -G Ninja \
    -DPEX_GCC=/path/to/arm-none-eabi-gcc
cmake --build /tmp/build-mcumgr-ble
# Outputs:
#   /tmp/build-mcumgr-ble/pex-mcumgr/mcumgr_ble.m33.pex
#   /tmp/build-mcumgr-ble/pex-mcumgr/mcumgr_ble.m0p.pex
```

---

## Protocol Details

- **SMP Service UUID**: `8d53dc1d-1db7-4cd3-868b-8a527460aa84`
- **SMP Characteristic UUID**: `da2e7828-fbce-4e01-ae9e-261174997c48` (Write Without Response + Notify)
- **Radio coexistence**: Automatically acquires a `pex_bt_quiet()` slot while connected (extending periodically during uploads and releasing on disconnect/unload) so other modules' background BLE scans do not starve OTA throughput.
- **Framing & reliability**:
  - Auto-sizes SMP `ImageUploadWrite` packets to fit inside a single BLE GATT write (`min(MTU - 3, 252)`) whenever `MTU >= 103`, and transparently fragments across GATT writes if a peer negotiates a smaller MTU.
  - Reassembles multi-notification SMP responses (e.g. multi-slot `image list`).
  - Retries unanswered SMP requests every `1.5 s` (up to 6 retries) and follows the target's returned `off` for automatic resume.
  - Computes SHA-256 on-board for autonomous `sd:/` / `lfs:/` uploads when `sha256` is not supplied.

---

## WebSocket Bus API

| Operation | Params | Description |
|---|---|---|
| `mcumgr.scan` | `{"action":"start"\|"stop"\|"list", "duration_ms":5000, "name_prefix":"", "smp_only":true}` | Scan and list BLE peripherals advertising the MCUmgr SMP service UUID. |
| `mcumgr.ctl` | `{"action":"status"\|"connect"\|"disconnect", "addr":"AA:BB:CC:DD:EE:FF", "name":"Xiao"}` | Connect by BLE MAC or advertising name prefix; emits `mcumgr.ready` or `mcumgr.down`. |
| `mcumgr.cmd` | `{"op":"echo"\|"params"\|"list"\|"test"\|"confirm"\|"reset", "data":"...", "hash":"<64hex>"}` | Run interactive SMP OS/Image commands; emits `mcumgr.rsp`. |
| `mcumgr.upload` *(file)* | `{"action":"start", "path":"sd:/fw.bin", "image":0, "test":true, "confirm":false, "reset":true}` | Autonomous on-board OTA from `sd:/` or `lfs:/`; emits `mcumgr.progress` and `mcumgr.done`. |
| `mcumgr.upload` *(stream)* | `{"action":"begin", "size":290012, "sha256":"<64hex>", "image":0}` followed by `{"action":"chunk", "off":0, "b64":"..."}` | Stream up to `640 B` raw per WebSocket chunk (fits inside BTGW's `1024 B` `WS_RX_MAX` frame limit; split into MTU-sized BLE SMP writes on-board); emits `mcumgr.chunk.done`. |
| `mcumgr.upload` *(ctl)* | `{"action":"status"\|"abort"}` | Query or abort active upload. |

---

## Webapp Editor UI (`pex/modules/mcumgr_ble/web/index.js`)

When `mcumgr_ble` is running on BTGW firmware with PEX Group `ui` (`17`), it calls `pex_ui_register("mcumgr_ble", "MCUmgr BLE Flasher", "js/pexui/mcumgr_ble/index.js")` automatically. The webapp loads `js/pexui/mcumgr_ble/index.js`, adds **`MCUmgr BLE Flasher…`** under the Editor's **`PEX`** dropdown, and opens a dedicated **`pex://mcumgr-ble`** virtual Editor tab providing:
- BLE SMP peripheral scanner (`mcumgr.scan` + `scan.list` fallback) and Connect / Disconnect controls
- Interactive SMP Echo, Parameters, MCUboot Slot List, Mark Test, Confirm, and OS Reset actions
- Firmware flashing from either BTGW `sd:/` / `lfs:/` `.bin` files or a local browser `.bin` file streamed over WebSocket (`600 B` raw / `800 B` base64 chunks within `WS_RX_MAX`) with live progress & KiB/s telemetry.

---

## Companion CLI (`tools/mcumgr_ble_ota.py`)

```bash
# Scan for SMP BLE peripherals via BTGW
python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --scan

# Inspect echo, SMP buffer params, and MCUboot image slots
python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --name "Xiao" --info

# Upload zephyr.signed.bin over BLE, mark Test, reset, reconnect & confirm
python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --name "Xiao" \
    --file ~/zephyrproject/build/Xiao_test/zephyr/zephyr.signed.bin \
    --test --reset --wait-confirm
```
