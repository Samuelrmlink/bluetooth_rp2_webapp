# EFR32 Series 2 SWD Provisioning Manifest & DCI Reference

This document describes the autonomous `.tar` provisioning manifest format, per-step error handling (`on_error`), Silicon Labs Series 2 HSE Debug Challenge Interface (`AP #1` DCI) operations, and the PC packing tool (`tools/pack_efr32_security_tar.py`) supported by the `swd_efr32mg21` and `swd_efr32mg24` PEX modules.

> **Security note:** Never commit `.tar` archives containing real keys, `.pem` files, or key binaries into git. Store private provisioning archives under `keys/` (already listed in `.gitignore`).

---

## 1. Archive Layout (`.tar`)

Provisioning archives are standard uncompressed POSIX **ustar** `.tar` files containing:

1. `manifest.json` (or `swd.json`) — JSON object with a `"steps"` array executed sequentially by `swd_job.c`.
2. Referenced binary payloads (e.g., `firmware.bin`, `cmd_pubkey.bin`, `sign_pubkey.bin`, `aes128_key.bin`, `otp_config.bin`).

The BTGW PEX module indexes the `.tar` headers in-place (`swd_tar.c`) and streams payloads directly from LittleFS (`lfs:/...`) or SD (`sd:/...`) **without extracting files**, avoiding duplicate flash usage.

When a BTGW board does not have an SD card and its internal LittleFS partition lacks space for a large firmware `.tar`, a host script can read the exact same `.tar` archive, stream `write_sectors` payloads over WebSocket as pipelined `write_data` chunks (up to `max_inflight` concurrent jobs), and execute the remaining manifest steps directly via `swd.job`.

---

## 2. Manifest Schema & Error Policy (`on_error`)

```json
{
  "target": "efr32mg21",
  "steps": [
    { "op": "dci_se_status" },
    { "op": "reset", "halt": true },
    { "op": "erase_sectors", "addr": "0x00000000", "size": 425984, "finish": false },
    { "op": "write_sectors", "file": "firmware.bin", "offset": 0, "size": 425984, "addr": "0x00000000", "finish": true },
    { "op": "verify_crc32", "addr": "0x00000000", "size": 425984, "crc32": "0xe5ea40e0" },
    { "op": "dci_write_pubkey", "slot": "command", "file": "cmd_pubkey.bin", "confirm": true, "verify": true, "on_error": "continue" },
    { "op": "dci_write_pubkey", "slot": "sign", "file": "sign_pubkey.bin", "confirm": true, "verify": true, "on_error": "continue" },
    { "op": "dci_write_aes_key", "file": "aes128_key.bin", "confirm": true, "on_error": "continue" },
    { "op": "dci_write_otp_config", "file": "otp_config.bin", "confirm": true, "verify": true, "on_error": "continue" },
    { "op": "reset", "halt": false },
    { "op": "delay_ms", "ms": 300 },
    { "op": "dci_se_status" },
    { "op": "dci_disable_device_erase", "confirm": true, "on_error": "continue" },
    { "op": "dci_lock_debug", "confirm": true, "on_error": "continue" },
    { "op": "dci_se_status" }
  ]
}
```

### Per-Step `"on_error"` Field

Every step accepts an optional `"on_error"` field:

| Value | Behavior |
|---|---|
| `"halt"` *(default)* | Abort the job immediately on any error (`rc < 0`) and emit `swd.job.done` with the failing `rc` and `step`. |
| `"continue"` | Record the failure in `swd.job.done.results`, emit a `swd.job.step` progress event with the error `rc`, and proceed to the next step. |

When a step fails with `"on_error": "continue"`, an entry is appended to `swd.job.done.results`:

```json
{
  "step": 5,
  "op": "dci_write_pubkey",
  "rc": -12,
  "se_status": 7,
  "continued": true
}
```

- `se_status` is included for DCI steps (for example, `7` / `0x0007` = `SE_RESPONSE_ABORT` when an OTP public key or OTP config slot has already been burned on the device).
- Invalid `"on_error"` strings or missing `"confirm": true` safety guards always halt the job with `PEX_EINVAL` (`-1`).

### Important Ordering Rules

1. **Reset before flashing**: Use `{"op": "reset", "halt": true}` before `erase_sectors` / `write_sectors` so any running firmware's MPU (`XN` on SRAM), watchdogs, or peripheral state are reset cleanly. (`efr32s2_flash.c` also clears `MPU_CTRL` and forces `MSP`/`PRIMASK=1` before running SRAM stubs.)
2. **Reset BEFORE `dci_lock_debug`**: `reset` uses `AP #0` (`AIRCR.SYSRESETREQ`), which becomes inaccessible once debug is locked. Always place `{"op": "reset", "halt": false}` + `{"op": "delay_ms", "ms": 300}` **before** `dci_disable_device_erase` and `dci_lock_debug`.
3. **Post-lock status**: `AP #1` DCI (`dci_se_status`) remains reachable even after `dci_lock_debug` locks `AP #0`, allowing a final `dci_se_status` check in the manifest.

---

## 3. Supported Manifest Operations

### Core Control, Timing & Register Ops

| `op` | Fields | Notes |
|---|---|---|
| `halt` | — | Halt Cortex-M33 via `DHCSR`. |
| `resume` | `detach` *(bool, opt)* | Resume target execution. |
| `step` | — | Single-step one instruction. |
| `reset` | `halt` *(bool)*, `nreset` *(bool, opt)* | `AIRCR.SYSRESETREQ` (with `VC_CORERESET` when `halt: true`). |
| `delay_ms` | `ms` *(u32)* | Cooperative non-blocking delay. |
| `read_u32` | `addr` *(u32/hex)* | Reads 32-bit word; appends `{"step", "val"}` to `results`. |
| `write_u32` | `addr`, `val` | Writes 32-bit word via `AP #0`. |
| `rmw_u32` | `addr`, `clear`, `set` | Read-modify-write 32-bit word. |
| `poll_mask` | `addr`, `mask`, `expect`, `timeout_ms`, `interval_ms` | Polls until `(val & mask) == expect`. |

### Flash Ops

| `op` | Fields | Notes |
|---|---|---|
| `erase_chip` | — | MSC `ERASEMAIN0` mass erase (keeps `SW-DP` active; may be ignored if MSC mass-erase is blocked). |
| `erase_sectors` | `addr`, `size`, `finish` *(bool, opt)* | MSC `ERASEPAGE` on 8 KiB sectors. |
| `write_sectors` | `file`, `addr`, `offset` *(opt)*, `size` *(opt)*, `finish` *(opt)* | Programs from `.tar` member using 4 KiB MSC SRAM stub bursts (or DAP fallback with `flasher_stub: false`). |
| `write_data` | `addr`, `b64` or `hex`, `finish` *(opt)* | Inline flash write (auto-coalesced up to 4 KiB). |
| `flash_finish` | — | Flushes coalesced writes and relocks MSC (`WRITECTRL=0`, `MSC_LOCK=0`). |
| `verify` | `file`, `addr`, `offset` *(opt)*, `size` *(opt)* | Computes IEEE CRC32 of `.tar` member and verifies against target flash. |
| `verify_crc32` | `addr`, `size`, `crc32` | Verifies target flash IEEE CRC32 via SRAM CRC32 stub (or DAP readback fallback). |

### EFR32 Series 2 HSE DCI Ops (`AP #1`)

All mutating DCI operations **require `"confirm": true`** or the step is rejected with `PEX_EINVAL`.

| `op` | Fields | Payload Format & Notes |
|---|---|---|
| `dci_se_status` | — | `READ_SE_STATUS` (`0xFE010000`). Appends `{"step", "se_fw", "otp_init", "secure_boot"}` to `results`. |
| `dci_write_pubkey` | `slot` (`"command"` or `"sign"`), `file` or `hex`, `confirm: true`, `verify` *(bool, default `true`)* | **64 bytes** raw uncompressed ECDSA-P256 `X(32) \|\| Y(32)`. One-time OTP burn with 32-bit XOR parity. |
| `dci_write_aes_key` | `file` or `hex`, `confirm: true` | **16 bytes** AES-128 key (`0xFF0B0501`). Write-only one-time OTP burn (cannot be read back). |
| `dci_write_otp_config` | `file` or `hex`, `confirm: true`, `verify` *(bool, default `true`)* | **24 bytes** (6 little-endian `uint32` words: `cfg[0]` = MCU flags where bit 16 `0x00010000` enables Secure Boot; `cfg[1..5]` = tamper levels & filter flags). One-time OTP burn. |
| `dci_disable_device_erase` | `confirm: true` | `0x430D0000`. **Irreversible** — permanently disables mass-erase debug unlock. |
| `dci_lock_debug` | `confirm: true` | `0x430C0000`. Locks `AP #0` SWD debug access. |
| `dci_erase_device` | `confirm: true` | `0x430F0000`. Mass-erases main flash and unlocks debug (unless device erase was disabled). Resets the target and drops `SW-DP` power-up. |

---

## 4. Direct WebSocket `swd.dci` API

When `swd_efr32mg21` or `swd_efr32mg24` is loaded (`swd.ctl caps` reports `"features": {"dci": true}`), interactive DCI calls are also available over WebSocket:

- Read-only:
  - `{"op":"swd.dci","params":{"action":"se_status"}}`
  - `{"op":"swd.dci","params":{"action":"se_serial"}}`
  - `{"op":"swd.dci","params":{"action":"read_otp_config"}}`
  - `{"op":"swd.dci","params":{"action":"read_pubkey","slot":"sign"}}` (or `"command"`)
- Guarded mutations (all require `"confirm": true`):
  - `write_pubkey` (`slot`, `hex`, `confirm`, optional `verify`)
  - `write_aes_key` (`hex`, `confirm`)
  - `write_otp_config` (`hex`, `confirm`, optional `verify`)
  - `disable_device_erase` (`confirm`)
  - `lock_debug` (`confirm`)
  - `erase_device` (`confirm`)

---

## 5. Building Archives with `tools/pack_efr32_security_tar.py`

### Safe read-only check archive
```bash
python3 tools/pack_efr32_security_tar.py \
    --target efr32mg21 \
    --read-only-check \
    --out /tmp/efr32_ro_check.tar
```

### Full idempotent provisioning archive (Firmware + Keys + Secure Boot + Reset + Lock)
```bash
python3 tools/pack_efr32_security_tar.py \
    --target efr32mg21 \
    --fw bootloader.s37 \
    --fw application.s37 \
    --command-pubkey keys/cmd_pub.pem \
    --sign-pubkey keys/sign_pub.pem \
    --aes-key keys/aes128.bin \
    --secure-boot \
    --tamper-words 0x40440400,0x04040004,0x00000000,0x40040004,0x00000000 \
    --otp-on-error continue \
    --reset-after \
    --disable-device-erase \
    --lock-debug \
    --out keys/efr32mg21_full_provision.tar
```

### Input formats supported by `pack_efr32_security_tar.py`
- `--fw` (repeatable): raw `.bin` (optional `:0xADDR` suffix), Motorola S-Record (`.s37`/`.srec`/`.mot`), or Intel HEX (`.hex`/`.ihex`). Defaults to `0x00000000` on `efr32mg21` and `0x08000000` on `efr32mg24`.
- `--command-pubkey` / `--sign-pubkey`: 64-byte raw `.bin` (`X||Y`), 65-byte uncompressed point (`04||X||Y`), ECDSA P-256 `.pem`/`.der` SubjectPublicKeyInfo, or 128-char hex string.
- `--aes-key`: 16-byte raw `.bin`, Simplicity Commander token text file (`TOKEN_MFG_SECURE_BOOTLOADER_KEY: ...`), or 32-char hex string.
- `--otp-config` or flags (`--secure-boot`, `--verify-cert`, `--anti-rollback`, `--page-lock-narrow`, `--page-lock-full`, `--mcu-flags`, `--tamper-words`).
- `--otp-on-error continue`: sets `"on_error": "continue"` on all OTP/lock DCI steps so re-running the archive on a partially or previously provisioned board skips already-burned OTP slots cleanly while still flashing firmware, resetting, and completing remaining lock steps.

---

## 6. Executing Archives with `tools/swd_efr32_provision.py`

Use `tools/swd_efr32_provision.py` to run any archive built by `pack_efr32_security_tar.py` against a BTGW board running `swd_efr32mg21.m33.pex` or `swd_efr32mg24.m33.pex`:

```bash
# 1. Read-only inspection of SE FW version, serial, OTP config, lock state, and pubkeys
python3 tools/swd_efr32_provision.py \
    --host 192.168.1.192 \
    --status-only

# 2. Run a combined firmware + security provisioning archive (auto-selects sd:/, lfs:/, or stream)
python3 tools/swd_efr32_provision.py \
    --host 192.168.1.192 \
    --tar keys/efr32mg21_full_provision.tar
```

### Transport Modes (`--mode`)
- `auto` *(default)*: Uses `sd:/` if an SD card is mounted on the BTGW board, `lfs:/` for small archives (`<= 64 KiB`), or `stream` when no SD card is present and the archive includes a large firmware binary.
- `sd`: Uploads the `.tar` to `/api/sd/files/...`, runs `swd.job` from `sd:/...`, and deletes the temporary copy after completion.
- `lfs`: Uploads the `.tar` to `/api/fs/...`, runs `swd.job` from `lfs:/...`, and deletes it after completion.
- `stream`: Runs pre-steps (`dci_se_status`, `reset`, `erase_sectors`), streams `write_sectors` payloads via 16-in-flight pipelined `write_data` chunks, then executes `flash_finish` + `verify_crc32` + all DCI/reset/lock steps from a small autonomous tail `.tar` on `lfs:/`.

### Verified Live EFR32MG21 Reference Run
- Combined 15-step archive (`440,320 B`: `425,984 B` ECDSA-signed Gecko Bootloader + App, Command/Sign pubkeys, AES-128 key, Secure Boot + tamper OTP config, `reset`, `DISABLE_DEVICE_ERASE`, `LOCK_DEBUG`): **`27.34 s`** total over Wi-Fi (`4000 kHz` PIO + MSC/CRC32 SRAM stubs).
- On a board with previously burned OTP keys/config (`--otp-on-error continue`), each already-programmed OTP step returned `rc=-12` (`se_status=7` / `1`) with `"continued": true`, the freshly flashed image verified CRC32 and reset cleanly, and Phase 4 locked debug (`locked: true` on `AP #0`, `words[7]=0x00000027` on `AP #1` DCI).

---

## 7. Non-Destructive Secure Debug Unlock (`tools/efr32_secure_debug.py`)

When an EFR32 Series 2 device has **Debug Lock** applied with **Secure Debug enabled** (`se_status` `debug_lock_active: true`, `secure_debug_enabled: true`) and an OTP `command` ECDSA P-256 public key provisioned, `swd.dci` supports Silicon Labs' AN1190 / AN1303 challenge-response unlock without erasing flash or OTP:

| `swd.dci` Action | DCI Opcode | Description |
|---|---|---|
| `get_challenge` | `0xFD000001` | Reads the chip's active 16-byte challenge nonce (`challenge_hex`). |
| `roll_challenge` | `0xFD000101` | Invalidates the current challenge and generates a fresh 16-byte nonce. |
| `open_debug` | `0xFD010001` | Sends `unlock_bits` (default `0x0000003E`) + 220-byte `token_hex` (156 B signed Access Certificate + 64 B Challenge Signature) and re-probes AHB-AP #0 immediately. |
| `enable_secure_debug` | `0x430D0000` | Enables Secure Debug (requires `confirm: true`, before lock). |
| `disable_secure_debug` | `0x430E0000` | Disables Secure Debug (requires `confirm: true`). |

All ECDSA P-256 signing happens **locally on the host PC** via `tools/efr32_secure_debug.py` (the `command` private key never leaves the PC):

```bash
# Inspect SE status, debug lock flags, 16-byte challenge, and provisioned keys over CDC-NCM:
python3 tools/efr32_secure_debug.py --host 192.168.8.1 status

# Non-destructively unlock AHB-AP debug using the command private key PEM:
python3 tools/efr32_secure_debug.py --host 192.168.8.1 unlock \
    --command-key /path/to/command_key.pem --roll-after

# Or unlock using a pre-signed 156-byte Access Certificate + delegated cert key:
python3 tools/efr32_secure_debug.py --host 192.168.8.1 unlock \
    --cert access_certificate.bin --cert-key cert_key.pem

# Generate a signed 156-byte Access Certificate offline:
python3 tools/efr32_secure_debug.py gencert \
    --serial 0000000000000000540f57fffec9d9ae \
    --command-key /path/to/command_key.pem --out access_certificate.bin
```


