# `anker_sim` — Multi-Product Anker SOLIX / Prime BLE Simulator & Active MITM PEX Module

`anker_sim` (`pex/modules/anker_sim/`) is an **optional, standalone, relocatable BTGW PEX application module** built for **RP2350 (`m33`)**, **ESP32-C5 (`c5`)**, and **ESP32-C6 (`c6`)**.

It turns any BTGW board into a BLE reverse-engineering workbench for discovering undocumented BLE opcodes, TLV tags, and feature surfaces on Anker power products — including the **SOLIX C1000 (`A1761`)**, **SOLIX F3800 Plus (`A1790P`)**, **SOLIX F3800 (`A1790`)**, **C1000 Gen 2**, **F3000**, **F2600**, **C800**, **C300**, **Solarbank 2**, **Everfrost 2**, **Prime 160W (`A2687`)**, and arbitrary future Anker products via runtime `GENERIC` overrides.

It is **never required** by base firmware or the regular `anker` driver, never hardcodes any private keys, and runs side-by-side with other PEX apps (such as `usb_meter` / `km003c`).

---

## Architecture

```
                         Standalone Simulator (mode: "sim")
  ┌─────────────────────┐          BLE GATT (8c850001)          ┌───────────────────────┐
  │ Anker Android App   │ <===================================> │ BTGW + anker_sim.pex  │
  │ (driven via ADB)    │  ECDH P-256 + AES-256-CBC / GCM128    │ • Built-in profiles   │
  └─────────────────────┘                                       │ • Auto-ACK unknown op │
                                                                │ • Live WS / SD JSONL  │
                                                                └───────────────────────┘

                        Active Session-Terminating MITM (mode: "mitm")
  ┌─────────────────────┐     BLE Leg A (K_phone)     ┌───────────────────┐     BLE Leg B (K_dev)     ┌────────────────────┐
  │ Anker Android App   │ <=========================> │ BTGW anker_sim    │ <=======================> │ Real Anker Device  │
  │ (driven via ADB)    │  0x0021 / 0x0821 rewritten  │ • Plaintext log   │  Independent ECDH secret  │ (C1000 / F3800+ …) │
  └─────────────────────┘                             │ • TLV + unk flags │                           └────────────────────┘
                                                      │ • Frame injector  │
                                                      └───────────────────┘
```

### Key Design Properties

- **Portable across RP2350 (`m33`), ESP32-C5 (`c5`), and ESP32-C6 (`c6`)**:
  - Uses host `PEX_GROUP_CODEC` (group 13) when present (`crypto_source: "host"`), and weak-imports it with a built-in pure-C fallback (`anker_frame` / `anker_tlv` / `anker_crypto` + `tiny-AES-c` + `uECC`, `crypto_source: "builtin"`) so it also runs on firmwares built without `CONFIG_PROTO_ANKER=y` (such as Fruit Jam) with zero firmware reflashing.
  - Static RW footprint is `< 850 bytes` (`data + bss`). Runtime state and the 256-slot capture ring are placed in external PSRAM (`pex_psram_alloc`) when available, and adaptively downsized (`20` or `8` slots, lazy SD logger) for non-PSRAM boards like ESP32-C6.
- **No hardcoded secrets**: Loads `priv_key` / `user_id` at runtime from `cfg/anker.json` via `pex_sys_secret("anker", ...)` or `anker_sim.config`, falling back to per-board ephemeral P-256 scalars (`key_source: "secret" | "config" | "ephemeral"`).
- **Wire-accurate BLE GATT & FF09 fragmentation**:
  - Exposes Anker GATT service `8c850001-0302-41c5-b46e-cf057c562025`, CMD `8c850002-...` (Write + Write Without Response), and TEL `8c850003-...` (Notify + Read).
  - Builds valid `0xFF09` + `0xFFFF` Anker manufacturer advertisements matching the gateway's static random BLE MAC (`pex_bt_set_addr`), or clones a scanned real Anker device's manufacturer payload with its embedded MAC rewritten.
  - Automatically splits outbound frames larger than `min(MTU - 3, 244)` into valid Anker FF09 fragments (`0x80` header + `(idx << 4) | count`).

---

## Built-In Product Profiles

Select any profile at runtime via `anker_sim.config` (`profile` code or alias) — or let `auto_profile: true` detect it automatically from the real device's advertisement in `mitm` mode:

| Profile Code | Aliases | `product_type` | Cipher | Product | Discovery Behavior |
|---|---|---|---|---|---|
| `A1761` | `C1000`, `C1000X` | `B105` | CBC256 | SOLIX C1000(X) | Full C1000 telemetry + known `0x0042`–`0x0052` setters; flags unknown opcodes & tags |
| `A1790P` | `F3800+`, `F3800P` | `B112` | CBC256 | SOLIX F3800 Plus | Baseline poll/switches known; flags all F3800+-specific opcodes (240V/NEMA/HPP/TOU) & tags as `[NEW]` |
| `A1790` | `F3800` | `B106` | CBC256 | SOLIX F3800 | Same F3800 discovery baseline (`1800W` AC charge / `6000W` out) |
| `A1763` | `C1000G2` | `B118` | CBC256 | SOLIX C1000 Gen 2 | C1000 baseline + flags Gen 2 additions |
| `A1782` | `F3000` | `B110` | CBC256 | SOLIX F3000 | F3800-class discovery baseline |
| `A1781` | `F2600` | `B101` | CBC256 | SOLIX F2600 | SOLIX PPS baseline |
| `A1753` | `C800`, `C800X` | `B103` | CBC256 | SOLIX C800(P/X) | SOLIX PPS baseline |
| `A1722` | `C300`, `C300X` | `B109` | CBC256 | SOLIX C300(X) AC | SOLIX PPS baseline |
| `A17C1` | `SOLARBANK2` | `B006` | CBC256 | SOLIX Solarbank 2 Pro | Flags all non-ZX opcodes & tags as `[NEW]` |
| `A17A4` | `EVERFROST2` | `B116` | CBC256 | SOLIX Everfrost 2 40L | Minimal telemetry; flags all non-ZX opcodes as `[NEW]` |
| `A2687` | `PRIME160` | `B405` | GCM128 | Anker Prime 160W Charger | `capability=0x04` (`gcm_hint`), `0x0200`/`0x0A00` + known A2687 opcodes |
| `GENERIC` | `CUSTOM` | *any 4 hex* | CBC/GCM | Any future Anker product | Flags every non-ZX opcode & tag; override `product_type`, `sku`, `adv_name`, `fam_gcm` at runtime |

---

## Building

### Multi-Architecture PEX Build (`m33`, `c5`, `c6`)

```bash
# Build all available targets (m33 + c5 + c6)
cmake -S pex/modules/anker_sim -B /tmp/build-anker-sim -G Ninja
cmake --build /tmp/build-anker-sim
# Outputs:
#   /tmp/build-anker-sim/pex-anker-sim/anker_sim.m33.pex  (RP2350)
#   /tmp/build-anker-sim/pex-anker-sim/anker_sim.c5.pex   (ESP32-C5)
#   /tmp/build-anker-sim/pex-anker-sim/anker_sim.c6.pex   (ESP32-C6)

# Or build a single target:
cmake -S pex/modules/anker_sim -B /tmp/build-anker-sim-c5 -G Ninja -DANKER_SIM_TARGETS=c5
cmake --build /tmp/build-anker-sim-c5
```

### Host C Unit Tests

```bash
UECC=$HOME/.pico-sdk/sdk/2.3.0/lib/btstack/3rd-party/micro-ecc
gcc -O1 -Wall -Wextra -Wno-unused-parameter \
    -Isrc -Itest/host -Ithird_party/tiny-AES-c -Ipex/modules/anker_sim -Ipex/modules/drivers -I"$UECC" \
    -o /tmp/host_test_anker_sim \
    pex/modules/anker_sim/host_test_anker_sim.c \
    pex/modules/anker_sim/anker_sim_proto.c \
    pex/modules/anker_sim/anker_sim_profiles.c \
    pex/modules/drivers/anker_adv.c \
    src/codec/anker_frame.c src/codec/anker_tlv.c \
    src/crypto/ghash.c src/crypto/anker_crypto.c src/crypto/sha256.c \
    third_party/tiny-AES-c/aes.c "$UECC/uECC.c" -lm
/tmp/host_test_anker_sim
```

---

## Installing on a BTGW Board

> **Prerequisite**: Ensure BLE peripheral advertising is permitted in **Settings → BLE Peripheral** (or via `bt.discoverable` / `cfg/bt.json`).

```bash
# 1. Upload the optional PEX Web UI pane to LittleFS
curl -X PUT --data-binary @pex/modules/anker_sim/web/index.js \
    http://<BOARD_IP>/api/fs/js/pexui/anker_sim/index.js

# 2. Install the matching architecture .pex (m33, c5, or c6)
curl -X POST --data-binary @/tmp/build-anker-sim/pex-anker-sim/anker_sim.m33.pex \
    http://<BOARD_IP>/api/pex/install

# 3. Start the module (via Web UI PEX Manager or WebSocket op pex.run)
#    Once running, the "Anker Sim / MITM" window appears automatically in the webapp.
```

---

## WebSocket Bus API

| Operation | Params | Description |
|---|---|---|
| `anker_sim.profiles` | `{}` | List all built-in Anker product profiles (`code`, `product_type`, `name`, `fam_gcm`, limits). |
| `anker_sim.status` | `{}` | Current arch, `crypto_source`, active profile, BLE links, negotiated ciphers, counters, and simulated state. |
| `anker_sim.config` | `{profile, product_type, mode, target_addr, adv_name, adv_mac, serial, fw_ver, sku, bound, auto_ack, clone_adv, auto_profile, push_telemetry_ms, sd_log_path, priv_key, priv_key_dev, user_id, capability, fam_gcm}` | Configure simulator/MITM parameters at runtime. |
| `anker_sim.start` | *(optional inline config fields)* | Register local Anker GATT service, start advertising, and (in `mitm`/`passthrough`) scan & connect to the real device. |
| `anker_sim.stop` | `{}` | Stop advertising, reset local GATT, disconnect phone & device links, and close any SD log handle. |
| `anker_sim.scan` | `{duration_ms}` | Scan and list nearby Anker BLE devices with decoded `product_type`, matched `profile`, `sku`, `bound`, `gcm_hint`, and `mfg_hex`. |
| `anker_sim.set_state` | `{battery_pct, ac_input_w, ac_output_w, solar_input_w, pd1_w, ac_charge_power_w, ac_output_enabled, car_output_enabled, screen_enabled, ambient_light, bms_temp_c, auto_ack, push}` | Mutate simulated device telemetry and optionally push an immediate telemetry report. |
| `anker_sim.inject` | `{target:"dev"\|"phone", ft, op, encrypt, body_hex}` | Inject an arbitrary FF09 frame (auto-encrypted with the target leg's active session cipher when `encrypt: true`). |
| `anker_sim.frames` | `{since_seq, limit, unknown_only}` | Read captured frames & marks from the on-board capture ring. |
| `anker_sim.catalog` | `{}` | Return deduplicated `(dir, ft, op)` discovery catalog with hit counts, seen tags, unknown tags, and plaintext samples. |
| `anker_sim.mark` | `{label}` | Insert a timestamped UI/ADB action marker into the ring, WebSocket stream, and SD JSONL log. |
| `anker_sim.clear` | `{}` | Clear the capture ring and opcode discovery catalog. |

### Emitted Bus Events

- `anker_sim.frame` — Decrypted frame (`seq`, `ts_ms`, `profile`, `product_type`, `dir`, `ft`, `op`, `op_hex`, `op_name`, `known`, `enc`, `cipher`, `status`, `unknown_tags`, `mark`, `pt_hex`, `tlvs[]`).
- `anker_sim.state` — Snapshot of `anker_sim.status` on link, mode, profile, or cipher transitions.
- `anker_sim.mark` — `{seq, ts_ms, is_mark:true, label, profile, product_type}`.

---

## Companion CLI & ADB Reverse-Engineering Workflow (`tools/anker_mitm_adb.py`)

Zero external Python dependencies (uses a built-in RFC 6455 WebSocket client).

```bash
# 1. List available product profiles on the board
python3 tools/anker_mitm_adb.py --host 10.255.255.32 profiles

# 2a. Standalone simulator mode (e.g. C1000 or F3800 Plus — no physical power station needed)
python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode sim --profile C1000
python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode sim --profile F3800+

# 2b. Active MITM mode against a real C1000 or F3800 Plus (auto-detects profile from adv)
python3 tools/anker_mitm_adb.py --host 10.255.255.32 scan
python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode mitm --target AA:BB:CC:DD:EE:FF

# 2c. Probe an unknown/future Anker product by its 4-hex product_type
python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode sim \
    --profile GENERIC --product-type B312 --adv-name "SOLIX E10"

# 3. Live capture to terminal + JSONL + Markdown discovery report on Ctrl+C
python3 tools/anker_mitm_adb.py --host 10.255.255.32 capture \
    --out f3800p.jsonl --report f3800p_api.md

# 4. Inspect clickable Android controls in the Anker app via ADB
python3 tools/anker_mitm_adb.py adb-dump

# 5. Mark, tap a control by text over ADB, and correlate triggered BLE opcodes
python3 tools/anker_mitm_adb.py --host 10.255.255.32 adb-tap-text "AC Recharge" \
    --label ac_recharge --out f3800p.jsonl

# 6. Run a scripted multi-screen sweep plan JSON and emit a full Markdown API report
python3 tools/anker_mitm_adb.py --host 10.255.255.32 adb-sweep plan.json \
    --out sweep.jsonl --report api_discovery.md

# 7. Regenerate a Markdown report offline from any saved JSONL capture
python3 tools/anker_mitm_adb.py report sweep.jsonl --out api_discovery.md
```

### Example Sweep Plan JSON (`plan.json`)

```json
{
  "steps": [
    { "label": "open_settings", "action": "tap_text", "text": "Settings", "wait": 2.0 },
    { "label": "toggle_ultra_fast", "action": "tap_text", "text": "UltraFast", "wait": 1.5 },
    { "label": "scroll_down", "action": "swipe", "x1": 540, "y1": 1600, "x2": 540, "y2": 600, "wait": 1.0 },
    { "label": "toggle_power_saving", "action": "tap_text", "text": "Power-Saving", "wait": 1.5 },
    { "label": "push_high_solar", "action": "sim_state", "state": { "solar_input_w": 550, "battery_pct": 42 }, "wait": 1.5 },
    { "label": "back_home", "action": "back", "wait": 1.0 }
  ]
}
```
