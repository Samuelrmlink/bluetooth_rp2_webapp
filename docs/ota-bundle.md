# Multi-Image MCUmgr OTA Bundle (`BTGB` v1)

`BTGB` v1 packages multiple firmware and filesystem images — for example, both the **RP2350 host firmware** and the **ESP32-C6 RF co-processor firmware** (plus optional LittleFS files/PEX modules) — into a **single standard MCUmgr / MCUboot-deployable image**.

Unmodified MCUmgr clients (**nRF Connect / Device Manager**, **`smpmgr`**, **`tools/ota_delta.py`**, and the BTGW Web UI) upload, test, reset, and confirm the bundle in one step over BLE, UDP, WebSocket, or USB Serial.

## Wire Format (Little-Endian)

Outer envelope (standard MCUboot v1, `img_mgmt.c` also accepts raw unwrapped `BTGB`):

```
MCUboot Header (32 B, magic 0x96f3b83d, img_size = len(BTGB))
|| BTGB Header (128 B)
|| BTGB Entry Table (entry_count * 96 B)
|| Entry 0 Payload || Entry 1 Payload || ... || Entry N-1 Payload
|| MCUboot TLV (0x6907 + IMAGE_TLV_SHA256 over Header || BTGB)
```

### Fixed Header (`128` bytes)

| Offset | Size | Field | Description |
|-------:|-----:|-------|-------------|
| `0` | 4 | `magic` | `"BTGB"` |
| `4` | 1 | `version` | `1` |
| `5` | 1 | `flags` | Bit `0` (`0x01`): `BTGB_F_SIGNED` (required by `img_mgmt.c`) |
| `6` | 1 | `entry_count` | `1..8` |
| `7` | 1 | `reserved` | `0` |
| `8` | 4 | `manifest_size` | `128 + entry_count * 96` |
| `12` | 4 | `bundle_flags` | Reserved (`0`) |
| `16` | 16 | `board` | Optional NUL-padded board filter (e.g. `"fruit_jam"`, `""` = any) |
| `32` | 32 | `reserved` | Zeros |
| `64` | 64 | `sig` | ECDSA P-256 (`r\|\|s`) over `SHA-256(header[0..64] \|\| entry_table)` |

### Entry Descriptor (`96` bytes each)

| Offset | Size | Field | Description |
|-------:|-----:|-------|-------------|
| `0` | 1 | `kind` | `1` = `HOST_FW` (RP2350 A/B slot: full `btgw.bin\|\|sig` or `BTGD` delta), `2` = `COPROC_FW` (RF co-processor staged for `esp_flasher`), `3` = `LFS_FILE` |
| `1` | 1 | `flags` | `0x01` `DELTA`, `0x02` `ZLIB`, `0x04` `OPTIONAL` (skip if unsupported) |
| `2` | 2 | `reserved` | `0` |
| `4` | 4 | `payload_len` | Exact payload byte length in the bundle stream |
| `8` | 4 | `uncomp_len` | Uncompressed/reconstructed target length (`0` if same/unknown) |
| `12` | 4 | `target_off` | Target flash offset metadata for `COPROC_FW` (e.g. `0x0`) |
| `16` | 32 | `payload_sha256` | SHA-256 of the raw payload bytes in the bundle |
| `48` | 48 | `path` | NUL-terminated LittleFS target path (default for `COPROC_FW`: `fw/c6/update.bin` or `fw/c6/update.bin.z`) |

## Atomic Verification & Update Flow

1. **Pre-flash signature gate**: As soon as the manifest (`128 + N*96` bytes) arrives, `img_mgmt.c` verifies `sig` against the compiled-in `OTA_PUBKEY` and checks the `board` filter **before** erasing flash or creating any files.
2. **Zero-heap streaming**:
   - `HOST_FW` streams directly into the inactive RP2350 slot (accepting either full `btgw.bin || sig` or a `BTGD` sparse-extent delta), holding back sector 0 (`4096 B`) in RAM.
   - `COPROC_FW` and `LFS_FILE` stream into `<path>.tmp` on LittleFS while verifying per-entry SHA-256.
3. **Atomic commit**: Only after every entry's SHA-256, `HOST_FW`'s own ECDSA signature, and the outer MCUboot SHA-256 TLV verify:
   - RP2350 sector 0 is programmed and `ota/slotN.rec` records the outer MCUboot TLV hash (so standard `image state-write --hash <tlv_sha>` works unchanged).
   - Every `<path>.tmp` is atomically renamed into place via `fs_replace()`.
4. **Safe confirm-first co-processor sequencing**:
   - Whenever a bundle (or sequence) updates **both** `HOST_FW` and `COPROC_FW`, `COPROC_FW` is staged at `lfs:/fw/c6/pending.bin(.z)` instead of `update.bin(.z)`.
   - After `os reset`, RP2350 boots into the new test slot with the existing working C6 still untouched — Wi-Fi, BLE, and WireGuard come up immediately without C6 quiesce interrupting confirmation.
   - As soon as the new RP2350 image is confirmed (`image state-write --confirm` over MCUmgr or `ota.confirm` over WS), `ota_buy()` commits the RP2350 slot, atomically promotes `fw/c6/pending.bin(.z)` → `fw/c6/update.bin(.z)`, and launches `esp_flasher` to flash the C6 with full SD A/B backup + `c6.health` soak + rollback.
   - If RP2350 fails to boot or reverts before confirmation, the C6 is never touched.

## Streaming HTTP OTA & SD Card / LittleFS Sequencing

All three ingestion paths share the exact same streaming `img_mgmt_stream_*` engine (zero intermediate copy):

### 1. Direct HTTP Streaming (`POST /api/ota`)

Accepts any raw signed image, `BTGD` delta, MCUboot-wrapped image, or `BTGB` bundle directly from an HTTP stream:

```bash
curl -X POST --data-binary @build-fruit-jam/btgw-fruitjam-2.0.4202.delta-bundle.bin \
  "http://10.255.255.32/api/ota?arm=1&reboot=1"
```

Query parameters: `arm=1|0` (default `1`), `reboot=1|0` (default `0`). After reboot, confirm via `ota.confirm` over WebSocket (or MCUmgr `image state-write --confirm`), which commits RP2350 and triggers any deferred C6 co-processor flash.

### 2. SD Card or LittleFS Sequencer (`ota.apply` / `ota.confirm` / `ota.arm` / `ota.abort`)

Stream a single image or `BTGB` bundle directly off the SD card (async via `sd_xfer_*`, safe alongside live `usb_meter` logging) or LittleFS:

```json
{"id":1,"op":"ota.apply","params":{"path":"sd:/fw/btgw-fruitjam-2.0.4202.bundle.bin","arm":true,"reboot":true}}
```

Or sequence multiple separate files from an SD/LFS `.json` manifest (`"path": "sd:/fw/ota.json"`) or inline `"steps"`:

```json
{
  "id": 1,
  "op": "ota.apply",
  "params": {
    "steps": [
      {"type": "image",  "path": "sd:/fw/btgw-2.0.4202.smp.bin"},
      {"type": "coproc", "path": "sd:/fw/btgw-c6-2.0.4202.bin.z"},
      {"type": "file",   "path": "sd:/pex/anker_sim.m33.pex", "dst": "pex/anker_sim.m33.pex"}
    ],
    "arm": true,
    "reboot": true
  }
}
```

Subscribe to `ota.progress` (or poll `ota.status`, which includes `seq`) for live step/byte progress. After reboot, call `{"op":"ota.confirm"}` to confirm the RP2350 slot and launch the deferred C6 update.

## Building, Inspecting & Deploying Bundles

### 1. Pack a standalone MCUboot bundle (for nRF Connect, `smpmgr`, or `ota_delta.py`)

```bash
# Full RP2350 + auto-merged zlib-compressed ESP32-C6 co-processor:
python3 tools/ota_delta.py bundle \
  --host build-fruit-jam/btgw.bin \
  --c6-build-dir esp32c6_coproc/build-fruitjam \
  --board fruit_jam \
  -o build-fruit-jam/btgw-fruitjam-2.0.4202.bundle.bin

# Compact delta RP2350 + zlib-compressed ESP32-C6:
python3 tools/ota_delta.py bundle \
  --host build-fruit-jam/btgw.bin \
  --host-base build-fruit-jam/btgw-2.0.4201.smp.bin \
  --c6-build-dir esp32c6_coproc/build-fruitjam \
  --board fruit_jam \
  -o build-fruit-jam/btgw-fruitjam-2.0.4202.delta-bundle.bin
```

### 2. Inspect & verify an existing bundle

```bash
python3 tools/ota_delta.py bundle --inspect build-fruit-jam/btgw-fruitjam-2.0.4202.bundle.bin
```

### 3. Deploy in one command over WebSocket, UDP, BLE, or Serial

```bash
# Upload a prebuilt bundle directly (auto-detected):
python3 tools/ota_delta.py ota --ws 10.255.255.32 build-fruit-jam/btgw-fruitjam-2.0.4202.bundle.bin

# Or build (delta RP2350 + zlib C6) and deploy on the fly:
python3 tools/ota_delta.py ota --ws 10.255.255.32 \
  build-fruit-jam/btgw.bin \
  --c6-build-dir esp32c6_coproc/build-fruitjam \
  --board fruit_jam
```
