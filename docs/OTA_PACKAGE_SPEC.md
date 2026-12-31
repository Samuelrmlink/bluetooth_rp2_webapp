# BTGW Sequenced OTA Package Specification (`BTGW-OTA` v1 / `.ota.tar`)

> **Status:** Draft v1.0 (supersedes binary `BTGB` v1 in [ota-bundle.md](ota-bundle.md) as the canonical single-file OTA standard; `BTGB` v1 remains supported by `img_mgmt.c` during transition).

---

## 1. Design Goals & Scope

Deploying a full BTGW update (host firmware, optional RF co-processor firmware, web assets, PEX modules, and device configuration) previously required multiple sequential uploads and manual steps. This specification defines a **single-file, inspectable POSIX ustar `.tar` package standard** (`.ota.tar`) that:

1. **Works with one file across every transport**:
   - **HTTP streaming** (`POST /api/ota` — fastest over Wi-Fi, USB-NCM, or Ethernet).
   - **SD card staging** (`PUT /api/sd/files/ota/<pkg>.ota.tar` + `ota.apply`, or automatic SD staging inside `POST /api/ota` when an SD card is mounted).
   - **MCUmgr / SMP** over **BLE**, **UDP**, **Pipe Protocol (`smp.call` over WebSocket / BLE NUS / Serial)**, and **USB CDC / UART Serial** — including **unmodified nRF Connect / Device Manager** and **`smpmgr`** via a standard MCUboot outer envelope (`.ota.mcuboot.bin`).
2. **Adapts automatically to board hardware capabilities**:
   - **Mode A (SD-Staged — preferred)**: Boards with a mounted SD card (e.g., Fruit Jam, Pico 2 W + SD, ESP32-C5/C6 + SD) save the single `.ota.tar` to `sd:/ota/`, verify it in-place, and execute every pre- and post-reboot step directly from the `.tar` without duplicating files.
   - **Mode B (Zero-Staging Streaming)**: Boards with **no SD card and no PSRAM** (e.g., bare Pico 2 W, Pico W, ESP32-C5/C6 without SD) apply the exact same `.ota.tar` in a single streaming pass by ordering tar members so small configs and file deltas stage to LittleFS while the host firmware streams directly into the inactive flash slot (never touching LittleFS).
   - **Mode C (Multi-Stage Orchestrated)**: Low-flash boards with no staging and no small delta available chain multiple `.ota.tar` stages explicitly declared via `stage` / `requires` metadata.
3. **Provides manifest-driven Self-TBYB (Try-Before-You-Buy) with automatic config, firmware, and RF module rollback**:
   - New network configs (`cfg/wifi.json`, `cfg/wireguard.json`, etc.) are snapshotted before trial boot and **automatically restored** if TBYB verification fails, crashes, or times out — preventing a bad network config or firmware build from stranding a remote device.
   - RF co-processor updates (`coproc_flash`, e.g., Fruit Jam ESP32-C6 or CYW43439 partition) default to **`pre_confirm`** — flashed **after** booting into the new host firmware image and **before** `ota_buy()` confirmation, with coordinated rollback of both host firmware and RF module on any flash, health, TBYB gate, abort, or hard-crash failure.
   - Destructive/in-place LittleFS asset deltas and PEX installations are deferred until **after** the new firmware slot (and RF module) are permanently confirmed (`ota_buy()`).
4. **Reports structured progress over the Pipe Protocol (`ota.*`)** across every phase (upload, verification, flashing, reboot, TBYB probing, confirmation, post-buy delta application, PEX install, co-processor flash, completion/rollback).
5. **Unifies OTA packages and Factory Provisioning Images**:
   - The exact same manifest + payload set can compile into a single-file **factory provisioning image** (RP2350/RP2040 `.uf2` with baked partition table + firmware + CYW43 blob + **pre-built LittleFS** + optional **PEX partition**; or ESP32 merged `.bin` + `flasher_args.json`) consumable by `picotool`, `esptool`, and BTGW's browser `web_installer`.

---

## 2. Archive Format & Canonical Member Ordering

A `BTGW-OTA` v1 package is an **uncompressed POSIX ustar `.tar`** archive (`512`-byte header blocks, `"ustar"` magic at offset `257`, zero-padded payload blocks, terminated by two all-zero `512`-byte blocks).

- **No outer `.tar.gz` compression on the archive itself**: individual members MAY be compressed (`.gz` web assets, zlib-compressed co-processor images, `BTGD` binary deltas), keeping the outer tar 100% seekable on SD and streamable with zero decompression heap via `src/fs/fs_untar.c`.
- **Standard tooling compatible**: any package can be inspected on a PC with `tar -tvf release.ota.tar` or extracted with `tar -xf`.
- **Path rules**: relative POSIX paths only, no leading `/`, no `..`, max `127` characters (`FS_UNTAR_PATH_MAX`), regular files (`typeflag '0'` or `'\0'`) and optional directory entries (`'5'`).

### 2.1 Canonical Member Ordering (Mandatory for Streamable Packages)

To support single-pass **Mode B (Zero-Staging Streaming)** without seeking, producers **MUST** emit members in the following strict order (skipping absent categories):

| Order | Archive Path | Required | Destination During Ingest (Mode B) |
|------:|--------------|:--------:|------------------------------------|
| 1 | `manifest.json` | **Yes** | Buffered in RAM (`<= 8192 B`), parsed before any flash/FS write |
| 2 | `manifest.sig` | **Release: Yes** *(Dev: opt for non-FW)* | Verified immediately in RAM (`ECDSA P-256` over `SHA-256(manifest.json)`) |
| 3 | `cfg/<path>` | No | Snapshot existing `lfs:/cfg/<path>` → `lfs:/ota/bak/cfg/<path>`; stage new file → `lfs:/ota/stage/cfg/<path>` |
| 4 | `assets/<path>` or `assets/<path>.btgd` | No | Full file staged → `lfs:/ota/stage/files/<idx>.bin`, or compact `BTGD` delta staged → `lfs:/ota/stage/deltas/<idx>.btgd` (applied **after** TBYB buy; unlinked one-by-one) |
| 5 | `pex/<name>.<arch>.pex` or `.btgd` | No | Full `.pex` or `BTGD` binary delta staged to `sd:/ota/` (Mode A) or `lfs:/ota/stage/deltas/<idx>.btgd` (Mode B), reconstructed & installed via cooperative `pex.install` **after** TBYB buy |
| 6 | `coproc/<file>` | No | Staged → `lfs:/fw/c6/pending.bin(.z)` (or `lfs:/fw/cyw43/pending.bin(.z)` for `target: "cyw43439"`), promoted & flashed during **`pre_confirm`** (after booting into new host firmware, **before** `ota_buy()`, with coordinated rollback; or `post_confirm` if explicitly specified) |
| 7 | `fw/<file>` | No | Streamed **directly into inactive firmware flash slot** (never LittleFS); sector 0 (`4096 B`) held in RAM until all hashes + ECDSA verify |

> **Why `fw/*` is last:** If a network/BLE/serial stream drops mid-transfer, the inactive slot's sector 0 is never committed and `ota/state.json` is never armed; cleanup simply removes `lfs:/ota/stage/` on abort or next boot.
>
> **Mode A (SD-Staged) relaxation:** When staged on SD (`sd:/ota/<pkg>.ota.tar`), the device may still accept any valid ustar archive whose `manifest.json` (and `manifest.sig`) appear first, and reads subsequent members by indexed byte offset directly from the `.tar` on SD without extracting them.

### 2.2 MCUboot / MCUmgr Transport Envelope (`.ota.mcuboot.bin`)

For unmodified MCUmgr clients (**nRF Connect / Device Manager**, **`smpmgr`**, **`tools/ota_delta.py`**), the `.ota.tar` is wrapped in the standard MCUboot v1 envelope already parsed by `src/ota/img_mgmt.c`:

```text
MCUboot Header (32 B, magic 0x96f3b83d, ih_img_size = len(ota_tar))
|| Raw .ota.tar bytes (POSIX ustar, "ustar" at offset 257)
|| MCUboot Protected/Unprotected TLV Info (0x6907)
|| IMAGE_TLV_SHA256 (32 B SHA-256 over Header || .ota.tar)
```

- `img_mgmt.c` auto-detects the payload format right after the 32-byte MCUboot header (or at offset 0 for unwrapped uploads):
  - Offset `0..3 == "BTGB"` → legacy `BTGB` v1 decoder (backward compatibility).
  - Offset `0..3 == "BTGD"` → single-image `BTGD` delta decoder.
  - Offset `257..261 == "ustar"` → **`BTGW-OTA` v1 `.tar` engine**.
  - Otherwise → raw signed firmware image (`btgw.bin || sig`).
- `ota/slotN.rec` records the outer MCUboot `IMAGE_TLV_SHA256` hash so standard MCUmgr `image state-read` / `image state-write --hash <tlv_sha>` / `image state-write --confirm` work unchanged.

---

## 3. Cryptographic Trust & Signature Policy

Every `BTGW-OTA` v1 package uses a **two-layer trust model**:

1. **Manifest Signature (`manifest.sig`, 64 bytes raw `r || s`)**:
   - Computed as `ECDSA-P256-Sign(OTA_PRIVKEY, SHA-256(raw_manifest_json_bytes))` using the same keypair as firmware signing (`src/ota/ota_pubkey.h` / `~/.config/btgw/ota-signing.pem`).
   - Verified **immediately** after `manifest.sig` finishes streaming — **before** erasing any flash sector, snapshotting configs, or writing any file to LittleFS.
   - Because `manifest.json` contains the exact `size` and `sha256` of every member in the archive, signing `manifest.json` cryptographically binds the entire package (configs, deltas, web assets, PEX modules, co-processor, firmware, and TBYB rules) with a single signature check.
2. **Firmware Inner Signature (`fw/*`)**:
   - Every host firmware payload (full `btgw.bin || sig` or reconstructed `BTGD` target) MUST STILL carry a valid 64-byte ECDSA P-256 signature verified against `OTA_PUBKEY` before sector 0 is written.
3. **Development Bypass (`CONFIG_PEX_ALLOW_UNSIGNED=y`)**:
   - Production builds (`CONFIG_PEX_ALLOW_UNSIGNED=n`): **strictly require** a valid `manifest.sig` for every `.ota.tar` package (zero exceptions).
   - Development builds (`CONFIG_PEX_ALLOW_UNSIGNED=y`): may accept an unsigned `manifest.json` (no `manifest.sig`) **ONLY** for non-firmware updates (`cfg`, `assets`, `pex`) when the client explicitly passes `allow_unsigned=true`. Packages containing `fw/*` or `coproc/*`, or overriding `tbyb` security rules, **always** require valid cryptographic verification.

---

## 4. Manifest Schema (`manifest.json`)

`manifest.json` MUST be valid UTF-8 JSON, `<= 8192` bytes, and appear as the **first** member of the `.ota.tar`.

### 4.1 Complete Annotated Example

```json
{
  "schema": "btgw.ota.v1",
  "pkg_id": "20261231-fruitjam-2.0.4920",
  "version": "2.0.4920",
  "created_utc": "2026-12-31T15:30:00Z",

  "target": {
    "board": "adafruit_fruit_jam",
    "arch": "rp2350-riscv",
    "pex_arch": "h3",
    "min_fw_version": "2.0.4800",
    "base_fw_sha256": "077872d0b52ab676fd429717347693119e70b0f053e9c03308146a8985a2cd3a"
  },

  "staging": {
    "prefer": "sd",
    "allow_streaming": true,
    "min_lfs_free_bytes": 49152,
    "min_sd_free_bytes": 2097152
  },

  "stage_chain": {
    "index": 1,
    "total": 1,
    "requires_pkg_id": ""
  },

  "tbyb": {
    "mode": "auto",
    "timeout_s": 180,
    "min_uptime_s": 10,
    "revert_configs_on_fail": true,
    "gates": [
      { "type": "uplink", "interface": "wifi", "timeout_s": 45 },
      { "type": "icmp_ping", "host": "10.255.255.1", "count": 2, "timeout_s": 60 },
      { "type": "ble_ready", "timeout_s": 30 }
    ],
    "manual_channels": ["pipe", "mcumgr_ble", "mcumgr_udp"]
  },

  "steps": [
    {
      "id": "cfg-wifi",
      "phase": "pre_reboot",
      "op": "cfg_put",
      "file": "cfg/wifi.json",
      "dst": "cfg/wifi.json",
      "encoding": "raw",
      "size": 210,
      "sha256": "...",
      "backup": true,
      "optional": false
    },
    {
      "id": "cfg-wg",
      "phase": "pre_reboot",
      "op": "cfg_put",
      "file": "cfg/wireguard.json",
      "dst": "cfg/wireguard.json",
      "encoding": "raw",
      "size": 384,
      "sha256": "...",
      "backup": true
    },
    {
      "id": "web-app-js",
      "phase": "post_confirm",
      "op": "file_delta",
      "file": "assets/js/app.js.gz.btgd",
      "dst": "web/js/app.js.gz",
      "encoding": "btgd",
      "size": 3412,
      "sha256": "...",
      "base_sha256": "...",
      "target_sha256": "...",
      "target_size": 28410
    },
    {
      "id": "web-index",
      "phase": "post_confirm",
      "op": "file_put",
      "file": "assets/index.html.gz",
      "dst": "web/index.html.gz",
      "encoding": "raw",
      "size": 1920,
      "sha256": "..."
    },
    {
      "id": "web-prune-old",
      "phase": "post_confirm",
      "op": "file_delete",
      "dst": "web/js/obsolete.js.gz",
      "optional": true
    },
    {
      "id": "pex-pebble-ui",
      "phase": "post_confirm",
      "op": "pex_install",
      "file": "pex/pebble_ui.h3.pex",
      "name": "pebble_ui",
      "encoding": "raw",
      "size": 70772,
      "sha256": "...",
      "start_after": true,
      "autostart": false
    },
    {
      "id": "coproc-c6",
      "phase": "pre_confirm",
      "op": "coproc_flash",
      "target": "esp32c6",
      "file": "coproc/btgw-c6-2.0.4920.bin.z",
      "encoding": "zlib",
      "size": 312400,
      "sha256": "...",
      "uncomp_size": 786432
    },
    {
      "id": "fw-host",
      "phase": "flash_slot",
      "op": "fw_flash",
      "file": "fw/btgw-2.0.4920.btgd",
      "encoding": "btgd",
      "size": 261713,
      "sha256": "...",
      "base_sha256": "077872d0b52ab676fd429717347693119e70b0f053e9c03308146a8985a2cd3a",
      "target_sha256": "...",
      "target_size": 1314244,
      "arm": true,
      "reboot": true
    }
  ]
}
```

### 4.2 Field Definitions

#### Top-Level & `target`
| Field | Type | Required | Description |
|---|---|:-:|---|
| `schema` | string | Yes | Must be `"btgw.ota.v1"`. |
| `pkg_id` | string | Yes | Unique package ID (`<= 48` chars, `[A-Za-z0-9._-]`), persisted in `lfs:/ota/state.json` and reported in all `ota.*` events. |
| `version` | string | Yes | Target release version (e.g., `"2.0.4920"`). |
| `target.board` | string | No | Board identifier (`adafruit_fruit_jam`, `pico2_w`, `pico_w`, `esp32c5`, etc.); empty = any board. Reject before writing if mismatched. |
| `target.arch` | string | No | CPU/ABI (`rp2350-riscv`, `rp2350-arm`, `rp2040-arm`, `esp32c5`, `esp32c6`). |
| `target.pex_arch` | string | No | Expected PEX architecture (`h3`, `m33`, `m0`, `c5`, `c6`). |
| `target.min_fw_version` | string | No | Minimum currently running firmware version required to apply this package. |
| `target.base_fw_sha256` | hex64 | Cond | Required when `fw_flash` uses `encoding: "btgd"`. Must match the running slot's SHA-256 (verified before erasing inactive slot). |

#### `staging` & `stage_chain`
| Field | Type | Default | Description |
|---|---|---|---|
| `staging.prefer` | `"sd"` \| `"stream"` | `"sd"` | Preferred execution mode when SD card is mounted. |
| `staging.allow_streaming` | bool | `true` | If `false`, device rejects upload when no SD card is mounted (for packages too large to stream without SD). |
| `staging.min_lfs_free_bytes` | uint32 | `0` | Pre-flight LittleFS headroom check (verified before writing any files in Mode B). |
| `staging.min_sd_free_bytes` | uint32 | `0` | Pre-flight SD headroom check in Mode A. |
| `stage_chain.index` / `total` | uint8 | `1` / `1` | Multi-stage sequence metadata for Mode C (tight-flash boards without SD/delta). |
| `stage_chain.requires_pkg_id` | string | `""` | If set, refuses to run unless `lfs:/ota/last_completed.json` matches `requires_pkg_id`. |

#### `steps[]` Operations
| `op` | Allowed `phase` | `encoding` | Behavior |
|---|---|---|---|
| `cfg_put` | `pre_reboot` or `post_confirm` | `raw`, `btgd` | Writes a config file under `cfg/`. If `phase: "pre_reboot"` and `backup: true` (default `true`), saves existing file to `lfs:/ota/bak/<dst>` (or records absence tombstone if file didn't exist) so TBYB revert restores exact prior state. |
| `file_put` | `pre_reboot` or `post_confirm` | `raw` | Writes a LittleFS file (e.g., `web/...`, `lua/...`) via atomic `.tmp` + `fs_replace()`. In `post_confirm`, staged in Mode B under `lfs:/ota/stage/` (or left in `.tar` on SD in Mode A) and moved into place only after `ota_buy()`. |
| `file_delta` | `post_confirm` | `btgd` | Applies a `BTGD` v1 binary delta against existing `lfs:/<dst>` (verifying `base_sha256` before patching and `target_sha256` before atomic `fs_replace()`). **Mode B stages only the small `.btgd` delta in `lfs:/ota/stage/`**, applying it cooperatively after `ota_buy()`. |
| `file_delete` | `post_confirm` | — | Deletes an obsolete LittleFS file after `ota_buy()`. |
| `pex_install` | `post_confirm` | `raw`, `btgd` | Stops/unloads existing module (if running), runs cooperative non-blocking `pex.install` (≤1 sector per main-loop tick), optionally updates `cfg/launch.json` (`autostart`), and loads/starts (`start_after`) **after** `ota_buy()`. When `encoding: "btgd"`, patches the existing base `.pex` binary (`base_path`, default `pex/<name>.<arch>.pex`, verifying `base_sha256` **pre-commit** and `target_sha256` before installing), then immediately deletes the `.btgd` delta. |
| `pex_uninstall` | `post_confirm` | — | Stops, unloads, and uninstalls an obsolete PEX module after `ota_buy()`. |
| `coproc_flash` | `pre_confirm` (default) or `post_confirm` | `raw`, `zlib` | Updates an RF module/co-processor identified by `target`: `"esp32c6"` (default, Fruit Jam) or `"cyw43439"` (Pico 2 W / Pico W / Waveshare RP2350B Plus W). In default `pre_confirm` phase, runs **after** booting into the new host firmware and **before** `ota_buy()`, holding confirmation until host TBYB gates pass and rolling back the RF module on any failure or crash. Explicit `post_confirm` remains accepted for backward compatibility. |
| `fw_flash` | `flash_slot` | `raw`, `btgd` | Streams full signed image (`btgw.bin\|\|sig`) or `BTGD` delta directly into the inactive A/B firmware slot. Holds sector 0 in RAM until all prior members verify, then commits sector 0 and arms slot (`arm: true`, `reboot: true`). |

> **RF Module Targets (`coproc_flash.target`):**
> - **`"esp32c6"` (default — Adafruit Fruit Jam)**: Staged to `fw/c6/pending.bin(.z)` (Mode B) or read directly from `sd:/ota/<pkg>.ota.tar` (Mode A). In `pre_confirm`, `ota_tbyb` promotes the image to `fw/c6/update.bin(.z)` and launches `esp_flasher.pex` with `{"auto_check":true,"auto_stop":false,"hold_confirm":true}`: `esp_flasher` backs up `sd:/fw/c6/active.bin` → `sd:/fw/c6/prev.bin`, flashes the ESP32-C6 over PIO UART SLIP, runs the `c6.health` stability soak (3 s monotonic uptime), and then holds `sd:/fw/c6/state.json` in `"testing"` (`phase: "verified"`) until host TBYB either calls `esp_flasher.confirm` (after `ota_buy()`) or `esp_flasher.rollback` (on failure/abort/crash).
> - **`"cyw43439"` (Pico 2 W / Pico W / Waveshare RP2350B Plus W)**: Targets the dedicated `cyw43-firmware` flash partition loaded at startup by `cyw43_arch_init()` (RP2350 partition table family `cyw43-firmware`; RP2040 `RP2040_CYW43_OFF`), allowing in-field Wi-Fi/BLE radio blob updates or reprovisioning without a factory UF2 reflash. Uses the exact same `coproc_flash` step schema and `ota_tbyb` pre-confirm / rollback hooks: optional `base_sha256` pre-flight check against the existing partition, backup of the existing partition to `sd:/fw/cyw43/prev.bin` (when SD is present), cooperative ≤1 flash sector (4 KB) per tick programming, reboot/re-init to validate the new CYW43439 blob under TBYB (`uplink` + `ble_ready`) before `ota_buy()`, and coordinated restore from `sd:/fw/cyw43/prev.bin` on TBYB failure or hard-crash boot recovery.
>
> **Ordering & Pre-Commit Base-Checksum Invariant:**
> 1. **All-or-nothing delta pre-flight**: Every delta step (`fw_flash`, `file_delta`, and `pex_install` with `encoding: "btgd"`) MUST declare `base_sha256` and `target_sha256`. Before committing firmware sector 0, applying `pre_reboot` configs, arming the inactive slot, or rebooting, the device **MUST verify `base_sha256`** against every target base file/slot on flash. If any single base file is missing or differs by even one byte, the entire package is rejected cleanly with zero mutations (no partial deltas, no wasted reboot).
> 2. **Reboot & confirmation boundaries**: If a package contains `fw_flash`, all `pre_reboot` steps MUST execute before `fw_flash` arms/reboots, all `pre_confirm` steps (`coproc_flash`) execute on the newly booted trial firmware **before** TBYB confirmation (`ota_buy()`), and all `post_confirm` steps (`file_delta`, `file_put`, `file_delete`, `pex_install`, `pex_uninstall`, or explicit `post_confirm` `coproc_flash`) MUST wait until `ota_buy()` succeeds on the new firmware. If a package contains **no** `fw_flash`, `pre_reboot`, `pre_confirm`, and `post_confirm` steps execute in order without rebooting (still obeying config backup and RF rollback if `tbyb` probe or `pre_confirm` `coproc_flash` is present).

---

## 5. Self-TBYB Policy & Automatic Rollback

### 5.1 Manifest `tbyb` Modes

| `tbyb.mode` | Confirmation Rule |
|---|---|
| `"auto"` | Firmware evaluates all entries in `tbyb.gates[]` after `min_uptime_s`. When **every** gate passes, firmware calls `ota_buy()` automatically and advances immediately to `post_confirm` steps. If `timeout_s` expires first, firmware triggers automatic rollback. |
| `"manual"` | Firmware waits up to `timeout_s` for an explicit confirm command on one of `manual_channels` (`"pipe"` = WS/Serial/BLE-NUS `ota.confirm`, `"mcumgr_ble"` = MCUmgr over BLE, `"mcumgr_udp"` = MCUmgr over UDP). Never self-confirms. |
| `"hybrid"` | Evaluates all `tbyb.gates[]` AND requires an explicit manual confirm (or allows manual confirm to override/short-circuit only after required health gates pass, controlled by `"require_gates_for_manual": true`). |

### 5.2 Supported Automated TBYB Gates (`tbyb.gates[]`)

| Gate `type` | Parameters | Pass Condition |
|---|---|---|
| `uplink` | `interface`: `"wifi"` \| `"wireguard"` \| `"eth"` \| `"usb_ncm"` \| `"any"`, `timeout_s` | Selected interface acquires link + valid IP (or WireGuard handshake established). |
| `icmp_ping` | `host` (IPv4 literal, e.g. `"10.255.255.1"`), `count` (default `2`), `interval_ms` (default `2000`), `timeout_s` | Receives `count` valid ICMP Echo Replies from `host` via lwIP raw ICMP (reusing existing `uplink.c` ICMP probe infrastructure). |
| `tcp_connect` | `host`, `port`, `timeout_s` | Completes a TCP 3-way handshake to `host:port` and cleanly closes. |
| `http_probe` | `url`, `expect_status` (default `200`), `timeout_s` | HTTP(S) GET returns `expect_status`. |
| `ble_ready` | `timeout_s` | `bt_is_ready()` is `true` and (if `CONFIG_BT_PERIPHERAL`) peripheral advertising is active. |
| `c6_ready` | `timeout_s` | ESP32-C6 co-processor responds healthy over SPI (`wifi_up` + `hci_ok`). |
| `pipe_client` | `transport`: `"any"` \| `"ws"` \| `"ble_nus"` \| `"serial"`, `timeout_s` | At least one active Pipe Protocol client connects and completes a `sys.ping` / RPC. |

### 5.3 Persistent Checkpoint & Crash-Safe Config Rollback (`lfs:/ota/state.json`)

State survives reboots and power cuts via a compact JSON checkpoint file `lfs:/ota/state.json` written atomically via `fs_replace()`:

```json
{
  "schema": "btgw.ota.state.v1",
  "pkg_id": "20261231-fruitjam-2.0.4920",
  "mode": "sd",
  "tar_path": "sd:/ota/20261231-fruitjam-2.0.4920.ota.tar",
  "manifest_sha256": "...",
  "phase": "trial_boot",
  "next_step": 2,
  "armed_slot": 1,
  "prev_slot": 0,
  "has_fw_flash": true,
  "coproc_flashed": false,
  "coproc_rollback_needed": false,
  "coproc_target": "esp32c6",
  "cfg_backed_up": ["cfg/wifi.json", "cfg/wireguard.json"],
  "cfg_created": [],
  "tbyb_deadline_ms": 180000,
  "error": ""
}
```

#### Rollback Guarantees (Zero-Brick Invariant)
1. **Before rebooting into trial firmware**:
   - Original `cfg/*` files are copied to `lfs:/ota/bak/cfg/*` (and newly created config paths are listed in `cfg_created[]`).
   - Staged `cfg/*` files are moved into place **only after** `lfs:/ota/bak/` is flushed and `lfs:/ota/state.json` records `phase: "armed"`.
2. **During trial boot (`ota_buy_pending() == true`)**:
   - Firmware advances `state.json` to `phase: "trial_boot"`, boots with the new configs, feeds the hardware watchdog, and checks for any `pre_confirm` `coproc_flash` step:
     - If present (and `!coproc_flashed`): enters `phase: "flashing_coproc"` (`coproc_rollback_needed: true`, dedicated 120 s timeout), promotes the RF image, invokes `esp_flasher` with `hold_confirm: true`, and polls cooperatively (emitting `ota.progress`). Once verified (`phase: "verified"`), marks `coproc_flashed: true`, resets the TBYB timer (`start_ms = now_ms`) so RF flashing never eats into the TBYB probing window, and advances to `probing_tbyb` / `awaiting_confirm`.
   - Runs the TBYB timer (`tbyb.timeout_s`, capped by `CONFIG_OTA_TBYB_REVERT_S` safety max).
   - **If TBYB passes / is confirmed**:
     1. Calls `ota_buy()` (RP2350 `rom_explicit_buy()`, RP2040 trailer confirm, or ESP-IDF `esp_ota_mark_app_valid_cancel_rollback()`).
     2. If `coproc_flashed`, calls `coproc_confirm()` (`esp_flasher.confirm`, promoting `update.bin` → `active.bin` and transitioning `sd:/fw/c6/state.json` to `"idle"`) and clears `coproc_rollback_needed: false`.
     3. Deletes `lfs:/ota/bak/` (new configs are now permanent).
     4. Advances cooperatively through all `post_confirm` steps (`file_delta`, `file_put`, `file_delete`, `pex_install`, `pex_uninstall`, and any explicit `post_confirm` `coproc_flash`).
     5. Cleans up `lfs:/ota/stage/`, records `lfs:/ota/last_completed.json`, sets `state.json` `phase: "complete"`, and emits `ota.done`.
   - **Coordinated Rollback Cases (Host + RF Co-Processor)**:
     - **Case 1 — RF flash or `c6.health` soak fails during `flashing_coproc`**:
       `esp_flasher.pex` automatically reflashes `sd:/fw/c6/prev.bin` and quarantines the bad image (`failed.bin`). `ota_tbyb` sees `OTA_COPROC_ROLLED_BACK` / `OTA_COPROC_FAILED` (or 120 s timeout), restores every file in `cfg_backed_up[]` from `lfs:/ota/bak/`, deletes `cfg_created[]` and `lfs:/ota/stage/`, marks `phase: "reverted"` (`"coproc_flash_failed"`), emits `ota.done`, and calls `ota_reboot(false)` to boot the previous RP2350 slot.
     - **Case 2 — RF flash succeeds (`hold_confirm: true` keeps `sd:/fw/c6/state.json` in `"testing"`), THEN a TBYB gate fails / times out / operator calls `ota.abort`**:
       `ota_tbyb` enters `phase: "rolling_back_coproc"` (`coproc_rollback_needed: true`), invokes `esp_flasher.rollback` to reflash `sd:/fw/c6/prev.bin`, and polls cooperatively (bounded by 90 s timeout, emitting `ota.progress`). Once the RF rollback finishes, `ota_tbyb` restores `cfg/*`, deletes `cfg_created[]` and `lfs:/ota/stage/`, marks `phase: "reverted"`, emits `ota.done`, and calls `ota_reboot(false)` back to the previous RP2350 slot.
     - **Case 3 — Hard crash / watchdog reset / power loss on the new RP2350 AFTER RF flash started or succeeded (before `ota_buy()`)**:
       1. Boot ROM / watchdog automatically boots the **previous known-good RP2350 slot** (`ota_buy_pending() == false`).
       2. Early in boot (**before** `wifi_init()` / `wg_init()`!), `ota_tbyb_boot_recover()` inspects `lfs:/ota/state.json`: seeing a trial phase (`armed`, `trial_boot`, `flashing_coproc`, `probing_tbyb`, `awaiting_confirm`, `reverting`, `rolling_back_coproc`) while `!ota_buy_pending()`, it **immediately restores `lfs:/ota/bak/cfg/*`**, removes `cfg_created[]` and `lfs:/ota/stage/`.
       3. If no RF co-processor was touched, it marks `phase: "reverted"` (`"crash_or_watchdog"`), emits `ota.done`, and normal boot brings up networking with the restored configs.
       4. If `coproc_flashed || coproc_rollback_needed || phase == "flashing_coproc"`, it preserves `phase: "rolling_back_coproc"` with `coproc_rollback_needed: true` and `has_fw_flash: false`. When `ota_tbyb_init()` + `ota_tbyb_poll()` run later in boot on the recovered previous RP2350 slot, it invokes `esp_flasher.rollback` to restore `sd:/fw/c6/prev.bin` (matching `coproc_target`), waits cooperatively, and finishes as `phase: "reverted"` (`"crash_or_watchdog"`) **without** rebooting the RP2350 again!

> **Config-Only Trial (No Firmware Swap):** When a package updates network configs (`cfg/wifi.json`, `cfg/wireguard.json`) with `fw_flash` absent and `tbyb` gates present, the same backup/probe/rollback engine runs in-place without flashing a slot: apply configs → reconnect → probe gates → commit (delete backup) or auto-restore old configs after `timeout_s`!

---

## 6. Execution Modes by Hardware Profile

### 6.1 Mode A — SD-Staged (Preferred whenever SD is mounted)
*Applies to: Fruit Jam (RP2350B + 8 MB PSRAM + SDIO SD), Pico 2 W + SD, ESP32-C5/C6 + SD.*

1. Host uploads single `.ota.tar` to `sd:/ota/<pkg_id>.ota.tar`:
   - **Fastest**: `POST /api/ota` (auto-stages to `sd:/ota/incoming.ota.tar` when SD is mounted and `stage != "stream"`, then atomically renames to `sd:/ota/<pkg_id>.ota.tar`) OR `PUT /api/sd/files/ota/<pkg_id>.ota.tar` + `ota.apply`.
   - **MCUmgr / nRF Connect**: `img_mgmt.c` streams incoming MCUboot-wrapped `.ota.tar` straight to `sd:/ota/incoming.ota.tar` via async SD writer when SD is mounted.
2. Cooperative SD sequencer indexes the `.tar` headers in-place (zero extraction, zero duplicate storage), verifies `manifest.json` + `manifest.sig` + SHA-256 of every referenced member directly from SD.
3. Executes `pre_reboot` steps (`cfg_put` with backup) and `flash_slot` (`fw_flash` streaming from SD into inactive flash slot, ≤1 sector per main-loop turn so BLE/Wi-Fi/USB meters keep running uninterrupted).
4. Arms inactive slot, writes `lfs:/ota/state.json` referencing `sd:/ota/<pkg_id>.ota.tar`, reboots.
5. After TBYB approval + `ota_buy()`, resumes directly from `sd:/ota/<pkg_id>.ota.tar` to apply `post_confirm` steps (`file_delta`, `file_put`, `pex_install`, `coproc_flash`) cooperatively.
6. Optionally retains `sd:/ota/<pkg_id>.ota.tar` (or prunes older packages keeping last N) for offline rollback/audit.

### 6.2 Mode B — Zero-Staging Streaming (No SD Card, No PSRAM)
*Applies to: Bare Pico 2 W (4 MB flash, 1.2 MB LittleFS), Pico W (2 MB flash, 336 KB LittleFS), bare ESP32-C5/C6.*

Relies on **canonical member ordering** (Section 2.1) and **compact `BTGD` file deltas** computed by the PC/web-installer against the known base release on disk:

1. Stream `manifest.json` + `manifest.sig` → verify ECDSA signature, board/arch match, `base_fw_sha256`, `min_lfs_free_bytes`, **and `base_sha256` of every `file_delta` web asset and `btgd` binary PEX module** before mutating flash or configs.
2. Stream `cfg/*` → backup existing `cfg/*` to `lfs:/ota/bak/`, stage new configs in `lfs:/ota/stage/cfg/`.
3. Stream `assets/*` and `pex/*` (preferring compact `BTGD` binary deltas for both web assets and `.pex` modules) → write individual delta files to `lfs:/ota/stage/deltas/<idx>.btgd` (and full files to `lfs:/ota/stage/files/<idx>.bin`), verifying each member's SHA-256 as it finishes.
   - *Why individual delta files instead of a truncated `.tar` on LittleFS?* In LittleFS v2 (`4 KB` blocks), small deltas (`<= ~1 KB`) pack **inline inside directory metadata blocks** with near-zero slack (often tighter than 512 B tar headers), while larger deltas (`> 1 KB`) can be **unlinked immediately one-by-one** after applying so 4 KB blocks are reclaimed progressively. LittleFS cannot truncate from the front of a `.tar` file, which would pin 100% of delta space until the final file completes. (On SD cards with 32 KB FAT32/exFAT clusters, Mode A keeps the single `.ota.tar` intact and seeks by offset to avoid cluster slack.)
4. Stream `coproc/*` (if any) → write to `lfs:/fw/c6/pending.bin(.z)`.
5. Stream `fw/*` (full or `BTGD` delta against the running slot) → decode & program **directly into the inactive flash slot** (never written to LittleFS!), holding sector 0 (`4096 B`) in RAM.
6. After `.tar` EOF + outer MCUboot TLV (if wrapped) + firmware ECDSA verify + all delta `base_sha256` checks pass:
   - Program sector 0 of inactive slot.
   - Move `lfs:/ota/stage/cfg/*` into `lfs:/cfg/*`.
   - Write `lfs:/ota/state.json` (`mode: "stream"`, `phase: "armed"`).
   - Arm inactive slot and reboot.
7. Boot into new TBYB firmware → bring up Wi-Fi/WireGuard/Ethernet/USB-NCM using applied configs → run manifest `tbyb` gates (`icmp_ping`, `uplink`, `ble_ready`, or manual confirm).
8. On TBYB approval: call `ota_buy()`, delete `lfs:/ota/bak/`, then cooperatively apply each staged delta in `lfs:/ota/stage/deltas/` to its target web asset or binary PEX module (patch via `delta.c` streaming into `<dst>.tmp` + verify `target_sha256` + atomic `fs_replace()`, then **immediately unlink `<idx>.btgd`** to reclaim LittleFS blocks before moving to the next file!).
9. Install any staged/reconstructed PEX modules cooperatively, emit final `ota.done` over Pipe Protocol, and remove `lfs:/ota/stage/`.

### 6.3 Mode C — Multi-Stage Orchestrated Update (No Staging & No Small Delta)
When a board lacks SD/PSRAM **and** the LittleFS free space cannot hold all deltas/new assets at once (e.g., jumping across many versions or migrating a full webapp on a 2 MB Pico W with 336 KB LittleFS):

- The packer (`tools/ota_pack.py`) or `web_installer` splits the update into `N` sequential `.ota.tar` packages linked by `stage_chain: { "index": k, "total": N, "requires_pkg_id": "..." }`:
  - **Stage 1**: `file_delete` obsolete assets + `cfg_put` + `fw_flash` (firmware delta/full) + TBYB confirm.
  - **Stage 2..N**: `assets/*` and `pex/*` batches sized to fit `min_lfs_free_bytes`, applied immediately without additional reboots (`fw_flash` omitted).
- The host tool / `web_installer` tracks `ota.done` and automatically uploads Stage `k+1` as soon as Stage `k` completes.

### 6.4 PC Full-Tar Release Archive Cache & Auto-Delta Generation
To keep Mode B/Mode C updates tiny without ever pushing redundant full releases to target boards, the build PC retains full `.ota.tar` release snapshots locally and synthesizes version-matched delta `.ota.tar` packages on demand:

1. **Full-Tar Release Cache (`~/.cache/btgw/ota-releases/`)**:
   - Overridable via the `BTGW_OTA_TAR_CACHE` environment variable or `--cache-dir <dir>`.
   - Every full (non-delta) build produced by `tools/ota_pack.py pack` automatically archives a copy as `<board>__<arch>__<version>.full.ota.tar` (unless `--no-cache` is passed) and updates `index.json` mapping `(board, arch, version)`, `pkg_id`, and `fw_sha256` (raw firmware, RP2350 canonical body hash, and signed `.smp.bin` hash) to the cached full archive.
2. **In-Memory Full-Tar Diff (`tools/ota_pack.py diff-tar`)**:
   - `python3 tools/ota_pack.py diff-tar <base-full.ota.tar> <target-full.ota.tar> -o <delta.ota.tar> [--key ...] [--mcuboot]`
   - Reads both full archives completely in memory (zero temp directory clutter) and emits a minimal signed delta `.ota.tar`:
     - `fw/*`: `BTGD` v1 firmware delta (`base_fw_sha256` + `target_sha256`, with automatic RP2350 `base_body` support) when smaller than full firmware.
     - `assets/*`: `file_delta` (`BTGD` with exact `base_sha256` & `target_sha256`) when smaller, `file_put` for brand-new/incompressible files, **omits unchanged identical assets completely (0 bytes)**, and emits `file_delete` for assets removed between base and target.
     - `pex/*`: `pex_install` (`encoding: "btgd"` with `base_sha256` & `target_sha256`) when smaller, **omits identical unchanged PEX modules**, or emits raw `pex_install` for new modules.
     - Carries forward `cfg/*`, `coproc/*`, `tbyb`, `staging`, and `target` metadata from `<target-full.ota.tar>`, recomputes `min_lfs_free_bytes` / `min_sd_free_bytes`, signs `manifest.json` → `manifest.sig`, and optionally wraps `--mcuboot`.
3. **Automatic Version-Matched Delta in `tools/ota_pack.py deploy`**:
   - When `deploy` is given a **full** `.ota.tar` (and `--no-auto-delta` is not set), it queries `sys.info` and `ota.status` on the target board to read its running `(board, arch, version)` plus `pkg_id` / `running_fw_sha256`.
   - It looks up the matching full `.ota.tar` in the PC release cache, runs `diff_ota_tars()` in memory when the target version differs from the running version, and pushes **only the signed delta `.ota.tar`** to the board — transparently falling back to pushing the full `.ota.tar` if no matching base release is cached.

---

## 7. Transport Bindings & Endpoints

| Transport | Endpoint / Method | Notes |
|---|---|---|
| **HTTP Streaming** | `POST /api/ota[?stage=auto\|sd\|stream&arm=1&reboot=1&allow_unsigned=0]` | Fastest (100–400 KB/s over Wi-Fi/USB-NCM/Eth). `stage=auto` saves to `sd:/ota/` if SD is mounted (and kicks off cooperative SD verify+apply), else streams directly (Mode B). Emits the exact same `ota.progress` / `ota.state` / `ota.done` Pipe Protocol events (including per-file `phase: "verifying"` progress!) to all subscribed WS/Pipe clients, and returns structured JSON `{"ok":true,"pkg_id":"...","mode":"sd\|stream","phase":"...","verified_files":N}` (or on mismatch, HTTP `409 Conflict` with `{"ok":false,"error":"base_mismatch","step_id":"...","dst":"..."}`). |
| **HTTP SD Upload + RPC** | `PUT /api/sd/files/ota/<pkg>.ota.tar` then `{"op":"ota.apply","params":{"path":"sd:/ota/<pkg>.ota.tar"}}` | Explicit two-call variant when caching multiple packages on SD or triggering updates offline. |
| **MCUmgr / SMP (BLE, UDP, Serial)** | Group 1 `ImageUploadWrite` + `ImageStateWrite` + Group 0 `Reset` | Accepts MCUboot-wrapped `.ota.mcuboot.bin` from unmodified nRF Connect, `smpmgr`, or `tools/ota_delta.py`. |
| **Pipe Protocol (`smp.call` / `ota.*`)** | `smp.call` over WebSocket, BLE NUS, or USB CDC Serial; plus control RPCs `ota.apply`, `ota.status`, `ota.confirm`, `ota.abort` | Works over any existing Pipe Protocol link (including peer forwarding via `node`). |

---

## 8. Pipe Protocol Status & Control Events

All OTA stages report live status via the Pipe Protocol ([PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)) on the `ota` service namespace (subscribable via `sys.sub` with `{"events":["ota.progress","ota.state","ota.done"]}`):

### 8.1 Events

1. **`ota.progress`** (throttled to `<= 4 Hz` or emitted immediately on every step/phase/file-verification transition, regardless of whether the upload arrived via Pipe, MCUmgr, SD, or HTTP `POST /api/ota`):
   ```json
   {
     "ev": "ota.progress",
     "pkg_id": "20261231-fruitjam-2.0.4920",
     "mode": "sd",
     "phase": "verifying",
     "step": 2,
     "step_count": 8,
     "step_id": "web-app-js",
     "step_op": "verify_base",
     "dst": "web/js/app.js.gz",
     "bytes_done": 28410,
     "bytes_total": 28410,
     "pct": 100
   }
   ```
   - During `phase: "verifying"`, `step_op` reports `"verify_sig"` (manifest ECDSA check), `"verify_base"` (pre-commit `base_sha256` verification of each delta target web asset, binary PEX module, or firmware slot), and `"verify_member"` (member payload SHA-256 verification). Clients initiating an OTA over Pipe automatically receive `ota.*` events (and any subscribed WS/BLE-NUS/Serial client receives them during and after an HTTP `POST /api/ota` upload).
2. **`ota.state`** (emitted on every phase transition and TBYB gate update, and returned by `ota.status` RPC so clients reconnecting after reboot catch up immediately):
   ```json
   {
     "ev": "ota.state",
     "pkg_id": "20261231-fruitjam-2.0.4920",
     "phase": "probing_tbyb",
     "tbyb_mode": "auto",
     "tbyb_remaining_s": 142,
     "gates": [
       {"type": "uplink", "interface": "wifi", "state": "pass"},
       {"type": "icmp_ping", "host": "10.255.255.1", "state": "probing", "ok": 1, "need": 2},
       {"type": "ble_ready", "state": "pass"}
     ]
   }
   ```
3. **`ota.done`** (terminal event — emitted on `complete`, `reverted`, or `error`, and persisted in `lfs:/ota/state.json` until acknowledged/superseded):
   ```json
   {
     "ev": "ota.done",
     "ok": true,
     "pkg_id": "20261231-fruitjam-2.0.4920",
     "phase": "complete",
     "version": "2.0.4920",
     "steps_done": 8,
     "elapsed_ms": 14230,
     "error": ""
   }
   ```

### 8.2 Canonical Phase Enum
`idle` → `receiving` → `verifying` → `staging_cfg` → `staging_files` → `flashing_fw` → `arming` → `armed` → `rebooting` → `trial_boot` → `applying_cfg` → `flashing_coproc` *(pre-confirm, default)* → `probing_tbyb` → `awaiting_confirm` → `confirming` → `applying_deltas` → `installing_pex` → `[flashing_coproc]` *(if explicit post-confirm)* → `complete` *(or `rolling_back_coproc` → `reverting` → `reverted` / `error`)*.

### 8.3 Cooperative Non-Starvation Contract
Every OTA step (SD read, tar parse, SHA-256, `BTGD` patch, LittleFS write, flash slot erase/program, `pex.install`, ICMP probe) **MUST** run cooperatively from the main loop with **≤ 1 flash sector (4 KB) erase/program per tick**, yielding to Wi-Fi/SPI/CYW43/BTstack/USB between sectors. Host regression tests enforce this invariant.

---

## 9. Factory / New-Device Provisioning Images

When provisioning a brand-new board (or recovering a blank/wiped flash), generating a single pre-baked factory image avoids post-boot file uploads altogether. The packer (`tools/ota_pack.py factory`) consumes the **exact same release inputs** (firmware + web assets + optional configs + optional PEX modules) and emits:

### 9.1 RP2350 / RP2040 Single-File Factory UF2 (`btgw-<board>-<ver>-factory.uf2`)
Combines all regions with absolute UF2 addresses read from `partitions.json` / `partitions_fruit_jam.json` / `rp2040_map.h`:
1. Partition table (`0x10000000`, RP2350) or Stage-2 boot selector (`0x10000000`, RP2040).
2. Non-TBYB host firmware in **Main A / Slot 0**.
3. CYW43439 Wi-Fi firmware blob partition (Pico 2 W / Pico W).
4. **Pre-built LittleFS partition image** (matching exact `FS_FLASH_OFF`, `FS_SIZE`, block size `4096`, `prog=256`, `read=256`, `block_cycles=500`) pre-populated with:
   - `web/*` (gzipped web assets)
   - Optional `cfg/wifi.json`, `cfg/wireguard.json`, `cfg/hostname.json`, `cfg/launch.json`
   - Optional `lua/*` scripts
   - `ota/last_completed.json` (recording exact release `pkg_id` & file manifest SHA-256 so future OTA updates know the exact base state for zero-staging deltas!)
5. Optional **pre-built PEX XIP partition image** (matching `FS_PEX_OFF`, `FS_PEX_SIZE`) containing pre-installed PEX modules (e.g., `usb_meter`, `km003c`, `km001`, `pebble_ui`, or `anker`) ready to execute on first boot!

### 9.2 ESP32-C5 / ESP32-C6 Factory Image (`btgw-<board>-<ver>-factory.bin`)
Combines ESP-IDF partitions from `esp32c5/partitions.csv` into a single merged flashable binary (at `0x0`) plus `flasher_args.json` (compatible with `esptool.py`, Espressif Launchpad, and `web_installer/js/esp_flasher.js`):
1. Bootloader + partition table + `ota_data` (initial `ota_0` confirmed).
2. Application binary (`ota_0`).
3. **Pre-built LittleFS partition image** (`web/*`, optional `cfg/*`, `ota/last_completed.json`).
4. Optional **pre-built PEX partition image**.

---

## 10. Web Flasher (`web_installer/`) Integration

`web_installer/` (currently on `feat/web-installer`) will be updated to support `BTGW-OTA` v1 end-to-end in the browser:

1. **OTA Update Mode (Live Device)**:
   - Accept either a **prebuilt `.ota.tar` / `.ota.mcuboot.bin`** (drag-and-drop or release feed) OR **compose a `.ota.tar` in-browser** using `web_installer/js/tar.js` (combining release firmware, web assets, optional PEX modules, and user Wi-Fi/WireGuard/TBYB settings from `config.js`).
   - Query `sys.info`, `sd.status`, and `ota.status` to pick the fastest path automatically:
     - **HTTP `POST /api/ota`** (when reachable over Wi-Fi/USB-NCM/Eth — stages to SD if mounted, else streams).
     - **WebSocket / WebSerial / WebBluetooth Pipe (`smp.call` / MCUmgr)** when connected over USB Serial or BLE.
   - Render a live multi-stage progress UI driven by `ota.progress` / `ota.state` / `ota.done` events, surviving device reboot and exposing a **Confirm / Revert** action when `tbyb.mode` is `manual` or `hybrid`.
2. **Factory Provisioning Mode (Fresh Board over USB BOOTSEL / ESP ROM)**:
   - Support downloading pre-baked factory UF2 / ESP merged images from the release feed **and** injecting user `cfg/wifi.json` / `cfg/wireguard.json` / `cfg/hostname.json` into the LittleFS partition image in-browser before flashing via `picoboot.js` (RP2) or `esp_flasher.js` (ESP32), eliminating the post-flash USB/serial setup step.

---

## 11. Size, Memory & Security Constraints Summary

| Constraint | Value / Rule |
|---|---|
| Max `manifest.json` size | `8192 B` (parsed incrementally / in scratch buffer; zero heap) |
| Max `manifest.sig` size | `64 B` raw ECDSA P-256 `(r \|\| s)` |
| Max tar member path | `127 B` (`FS_UNTAR_PATH_MAX`) |
| Max steps per package | `32` (`OTA_PKG_MAX_STEPS`) |
| Max flash work per loop tick | `<= 1` sector erase + `<= 1` sector program (4 KB) |
| Config rollback safety | Dual-protected: restored on software TBYB timeout/abort AND on previous-slot boot recovery after hard crash/watchdog/power loss |
| Backward compatibility | `img_mgmt.c` continues accepting raw `btgw.bin\|\|sig`, `BTGD` v1, and `BTGB` v1 alongside `.ota.tar` / `.ota.mcuboot.bin` |
