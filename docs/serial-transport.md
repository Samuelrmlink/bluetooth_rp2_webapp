# Unified SMP (`smp.call`) & Multiplexed Serial Transport

BTGW provides full-parity device control, LittleFS file management, and firmware OTA (full, MCUboot, and BTGD binary delta) across **WebSocket (LAN & peer-forwarded)**, **BLE (NUS + optional native GATT SMP)**, and **Serial (USB CDC-ACM / UART / Web Serial)**.

This document specifies:
1. The **multiplexed serial wire protocol** combining JSON-RPC, Zephyr MCUmgr SMP, and raw console/CLI text on a single byte stream.
2. The **`smp.call` JSON-RPC tunnel** for running MCUmgr SMP over WebSocket, BLE NUS, and peer-forwarded links.
3. Platform behavior on **ESP32 (USB-Serial/JTAG)** and **RP2 (USB CDC-ACM / UART)**, Kconfig gates, **Web Serial** usage, and **Python CLI** examples.

---

## 1. Multiplexed Serial Wire Protocol (USB CDC-ACM / UART)

A single serial byte stream is line-delimited by LF (`0x0A`, `\n`), with optional preceding CR (`0x0D`, `\r`) stripped on receive. Every complete line is classified by its leading bytes:

| Leading Bytes | Protocol | Direction | Handling |
| :--- | :--- | :--- | :--- |
| `0x06 0x09` | **MCUmgr SMP Start** | Bidirectional | First chunk of a base64-encoded SMP packet |
| `0x04 0x14` | **MCUmgr SMP Continuation** | Bidirectional | Subsequent chunk(s) of an in-flight SMP packet |
| `{` (after optional spaces/tabs) | **BTGW JSON-RPC** | Bidirectional | RPC request, reply, or async event (e.g. `{"evt":"log",...}`) |
| Anything else | **CLI / Raw Logs** | Bidirectional | Interactive CLI commands (host -> board) or raw console logs (board -> host, forwarded to `onRawLog`) |

Because all three streams are strictly line-framed and start with mutually exclusive prefixes, JSON-RPC events (such as `{"evt":"log","data":{...}}`), raw log lines, and multi-line MCUmgr packets can be interleaved cleanly on the same port without corrupting each other.

### 1.1 Byte-Level MCUmgr Serial Framing

MCUmgr serial packets follow the standard Zephyr / `mcumgr` / `smpmgr` serial framing format:

```
Logical Packet (before base64 slicing):
+-------------------+-----------------------------------+-------------------+
|  total_len (be16) |     raw SMP v2 frame (N bytes)    |  crc16 (be16)     |
+-------------------+-----------------------------------+-------------------+
|     2 bytes       |     8-byte SMP hdr + CBOR body    |     2 bytes       |
+-------------------+-----------------------------------+-------------------+
                    |<----------- total_len = N + 2 bytes ----------------->|

Raw SMP v2 Frame (N bytes, N >= 8):
+-------+-------+-----------+------------+-------+-------+------------------+
| ver|op| flags |  len(be16)| group(be16)|  seq  |  id   | CBOR payload ... |
+-------+-------+-----------+------------+-------+-------+------------------+
  byte 0  byte 1  bytes 2-3   bytes 4-5   byte 6  byte 7   bytes 8..(8+len-1)

Serial Line Slicing (<= 90 raw bytes per line -> <= 123 wire bytes <= 127 B limit):
Line 0 (start):
+------+------+--------------------------------------------+------+
| 0x06 | 0x09 | base64(wire[0 .. min(90, wire_len)])       | 0x0A |
+------+------+--------------------------------------------+------+

Line k >= 1 (continuation):
+------+------+--------------------------------------------+------+
| 0x04 | 0x14 | base64(wire[90*k .. min(90*(k+1), len)])   | 0x0A |
+------+------+--------------------------------------------+------+
```

#### Chunk Sizing Rule
- Wire payload length is `wire_len = 2 + N + 2` bytes (`total_len` + `smp_frame` + `crc16`).
- Transmitters slice `wire` into chunks of at most **`SMP_SERIAL_LINE_RAW_MAX = 90`** raw bytes per line.
- 90 raw bytes base64-encode to `120` ASCII bytes; adding the 2-byte prefix (`0x06 0x09` or `0x04 0x14`) and 1-byte `\n` yields **`123` bytes <= `127` bytes**, fitting comfortably inside Zephyr's 127-byte serial line limit.
- A maximum 1600-byte SMP frame produces `wire_len = 1604` bytes -> `ceil(1604 / 90) = 18` lines (1 start line + 17 continuation lines).

#### CRC-16/XMODEM Specification
- **Algorithm**: CRC-16/XMODEM (ITU-T / CCITT-0)
- **Polynomial**: `0x1021` (MSB-first)
- **Initial value**: `0x0000`
- **Reflection**: none (`refin = false`, `refout = false`)
- **Final XOR**: `0x0000`
- **Coverage**: Computed over the **raw `smp_frame` bytes ONLY** (does **not** include the 2-byte `total_len` prefix or the 2-byte CRC trailer).
- **Encoding**: Big-endian 16-bit unsigned integer appended immediately after `smp_frame`.
- **Standard Check Vector**: `crc16_xmodem("123456789") == 0x31C3`.

#### Receiver Validation Rules (`src/ota/smp_serial.c` & `web/js/serial_link.js`)
- A start line (`0x06 0x09`) resets any previous partial reassembly state and starts a new packet.
- A continuation line (`0x04 0x14`) received when no start line is active is rejected immediately.
- Once the first 2 decoded bytes arrive, `total_len` must satisfy `10 <= total_len <= SMP_BUF + 2` (minimum 8-byte SMP header + 2-byte CRC).
- Invalid base64, length overflow (`rx_len > 2 + total_len`), or CRC mismatch discards the packet and resets RX state so the next valid start line recovers cleanly.

### 1.2 Byte-Level JSON-RPC Framing

JSON-RPC messages are single-line UTF-8 JSON objects terminated by `\n`:

```
Host -> Board (request):
{"id":1,"op":"sys.info","params":{}}\n

Board -> Host (reply):
{"id":1,"ok":true,"result":{"firmware":"1.98","smp_max":1600,...}}\n

Board -> Host (async event — only emitted after subscribing via `sys.sub`; see [PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)):
{"evt":"log","data":{"src":"wifi","message":"connected"}}\n
```

> **Default-Deny Subscription Firewall**: Entering JSON-RPC or SMP mode on USB CDC-ACM, ESP32 USB-Serial-JTAG, or Hardware UART starts with `pipe_sub_t = 0x0000` (zero unsolicited events, and plain-text `ESP_LOG*` output is suppressed on ESP32 until `core: ["log"]` is subscribed). Call `sys.services` to discover core domains and loaded PEX modules, then `sys.sub` to allow specific streams. See **[PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)**.

### 1.3 Serial Control Signals (`DTR` / `RTS`)

**CRITICAL**: Host tools (`web/js/serial_link.js`, `tools/wsapi.py`, `tools/ota_delta.py`) MUST open serial ports with:

```
DTR = true
RTS = false
```

- **Why `DTR = true`**: Signals active host connection to both ESP32's native USB-Serial/JTAG controller and RP2's TinyUSB CDC-ACM stack.
- **Why `RTS = false`**: Standard ESP32 DevKit auto-reset circuits pull `EN` low when `DTR=false, RTS=true` and `IO0` low when `DTR=true, RTS=false` transitions incorrectly; setting `dtr = True` and `rts = False` *before* opening the port avoids spurious resets on both USB-Serial/JTAG and CP210x/CH340 bridges.

---

## 2. Unified SMP Tunneling over JSON-RPC (`smp.call`)

To support OTA and LittleFS file management over **WebSocket**, **BLE NUS**, and **mDNS Peer Forwarding** without needing UDP port 1337 or a separate native GATT SMP service, raw MCUmgr SMP v2 frames are tunneled through the `smp.call` JSON-RPC op:

### 2.1 Request & Reply Format

```json
// Request (local board):
{"id": 42, "op": "smp.call", "params": {"frame": "<base64 raw SMP header+CBOR>"}}

// Request (peer-forwarded through another BTGW board — `node` MUST be first key):
{"node": "btgw-remote", "id": 42, "op": "smp.call", "params": {"frame": "<base64 raw SMP header+CBOR>"}}

// Reply:
{"id": 42, "ok": true, "result": {"frame": "<base64 raw SMP response>"}}
```

- `frame` is standard RFC 4648 base64 of the **raw SMP v2 frame** (`8-byte header + CBOR body`, without serial `0x06 0x09` framing or CRC-16).
- Because `smp.call` is an ordinary JSON-RPC op, existing peer-forwarding (`node` prefixing) automatically gives every board full remote OTA and LittleFS access across the local network.

### 2.2 Frame Size Negotiation (`sys.info.smp_max`)

Boards advertise their maximum raw SMP frame size in `sys.info`:

| Platform | `sys.info.smp_max` | Recommended Upload Headroom | Max Upload Chunk Data |
| :--- | :---: | :---: | :---: |
| **ESP32-C5 / C6** | `1600` B | `~100–120` B (SMP hdr + CBOR keys) | `~1480` B |
| **RP2350 / RP2040** | `700` B | `~100–120` B (SMP hdr + CBOR keys) | `~580` B |

Clients (`SmpClient` in `web/js/smp.js` and `WSSMPTransport` in `tools/ota_delta.py`) clamp upload chunks so that **every raw SMP frame is strictly `<= smp_max`**:
- `fsUpload`: `chunkMax = max(64, effectiveBufSize - max(100, 64 + remotePath.length))`
- `otaUpload`: `chunkMax = max(64, effectiveBufSize - (off == 0 ? 120 : 100))`

### 2.3 BLE Transport Selection (Prefer `smp.call` over NUS)

When the webapp connects to a board over Web Bluetooth:
1. If **NUS** is available and `sys.info.smp_max > 0` (or an on-demand `smp.call` probe succeeds when native GATT SMP is absent), the webapp automatically selects **`WsSmpAdapter` (`smp.call` over NUS)** for both LittleFS operations (`fs.js`) and Firmware OTA (`settings/firmware.js`).
2. On **older firmware** (no `smp_max` / `smp.call`) or **SMP-only BLE links** (NUS absent), the webapp automatically falls back to native GATT SMP (`BleSmpAdapter`, UUID `8d53dc1d-...` / `da2e7828-...`).

This allows new firmware builds to disable the standalone GATT SMP service (saving GATT table slots and RAM) while preserving full BLE OTA and Editor support in the webapp.

---

## 3. Platform Serial Details & Kconfig Gates

### 3.1 ESP32 USB-Serial/JTAG (`CLI` / `RPC` / `SMP`)

On ESP32-C5 / ESP32-C6 boards using the built-in USB-Serial/JTAG peripheral:
- **Mode Switching**: The serial handler starts in interactive **CLI** mode (`help`, `wifi status`, `wifi join`, `reboot`). Upon receiving a JSON-RPC line (`{...}`) or an MCUmgr serial start frame (`0x06 0x09`), it seamlessly handles **RPC** and **SMP** traffic on the same port without requiring a reboot or separate baud rate.
- **Log Handling**: While an RPC/Web Serial client is active, firmware logs are emitted as structured JSON-RPC events (`{"evt":"log","data":{...}}\n`) so they render cleanly in the webapp Console without breaking MCUmgr framing. Any raw `ESP_LOG` or interactive CLI text outside JSON/SMP prefixes is still tolerated by the host demultiplexer and routed to `onRawLog`.
- **Post-Reset Re-enumeration**: After MCUmgr OS Reset (`group=0, id=5`), the USB-Serial/JTAG device disconnects and re-enumerates on the host (typically 1.5–4 s). `tools/ota_delta.py --serial` automatically waits for the device node to reappear and confirms the newly booted firmware slot.

### 3.2 RP2 Dual USB CDC-ACM & UART

On RP2350 / RP2040 boards:
- TinyUSB exposes USB CDC-ACM serial (and optional hardware UART) carrying the same multiplexed line protocol (`0x06 0x09` / `0x04 0x14` MCUmgr serial + `{...}\n` JSON-RPC + logs).
- `sys.info` reports `"smp_max": 700` to keep JSON-RPC / base64 buffers compact within RP2's RAM budget.
- Opening the CDC port with `DTR=true, RTS=false` notifies TinyUSB (`tud_cdc_connected()`) that a host terminal/webapp is attached.

### 3.3 Kconfig Gates for Native GATT SMP

Because `smp.call` over NUS (and Serial / WebSocket) provides full SMP parity, the legacy standalone BLE GATT SMP service is independently gated:

| Platform | Kconfig Symbol | Purpose |
| :--- | :--- | :--- |
| **ESP32-C5 / C6** | `CONFIG_BTGW_BLE_GATT_SMP` | Enables/disables the standalone MCUmgr GATT service (`8d53dc1d-...`). Leave enabled for third-party apps like nRF Connect / Device Manager; disable to save GATT resources when using the BTGW webapp or `smp.call`. |
| **RP2350 / RP2040** | `CONFIG_BT_PERIPHERAL_SMP` | Enables/disables the standalone MCUmgr GATT service on the RP2 BLE peripheral stack. |

---

## 4. Web Serial Usage in the Webapp

1. Open the BTGW webapp in a Web Serial-capable browser (**Chrome**, **Edge**, or **Brave**) over `https://` or `http://localhost`.
2. Open the **Host…** connect modal (or click **Connect Serial** in the toolbar / append `?transport=serial` or `?serial=1` to the URL).
3. Under **USB / Serial (Web Serial)**, select the baud rate (`115200`, `460800`, or `921600`; USB CDC-ACM ignores baud rate while UART honors it) and click **Connect USB / Serial**.
4. Pick the board's serial port in the browser dialog. The toolbar status pill updates to **`Connected (Serial)`**.
5. Every webapp feature works over the single USB cable:
   - **Console**: Displays both structured `{"evt":"log",...}` events and raw serial console output (`onRawLog`).
   - **Editor**: Lists, opens (including transparent gzip decompression), saves, uploads, downloads, renames, and deletes LittleFS files via MCUmgr SMP; progress indicators show **`Serial`** (vs **`BLE`** or **`HTTP`**).
   - **Settings -> Firmware**: Shows active/inactive slot state (falling back to SMP `otaStateRead` if `ota.status` is absent), delta base info, and performs full or BTGD delta OTA upload, arm, confirm, and OS reset.
   - **Disconnect**: Clicking **Disconnect Serial** (or unplugging USB) cleanly tears down all board-loaded PEX UI panes, extensions, and blob module caches.

---

## 5. Python CLI Examples

### 5.1 JSON-RPC Client (`tools/wsapi.py`)

```bash
# Query sys.info over USB CDC-ACM / UART serial:
python3 tools/wsapi.py --serial /dev/ttyACM0 sys.info

# Discover services and subscribe to logs + Anker PEX events over USB Serial:
python3 tools/wsapi.py --serial /dev/ttyACM0 sys.services '{"compact":true}'
python3 tools/wsapi.py --serial /dev/ttyACM0 --sub "log,anker:*" --listen 10

# Query at 921600 baud over UART and stream telemetry events for 10 seconds:
python3 tools/wsapi.py --serial /dev/ttyUSB0 --baud 921600 --sub tel wifi.status --listen 10

# Forward an RPC op to a peer board over LAN WebSocket:
python3 tools/wsapi.py --host 192.168.1.205 --node btgw-rp2 sys.info

# Query over BLE NUS:
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 sys.info
```

### 5.2 Delta/Full OTA & File Management (`tools/ota_delta.py`)

```bash
# Smart delta OTA over USB Serial (auto-waits for USB re-enumeration & confirms):
python3 tools/ota_delta.py ota --serial /dev/ttyACM0 esp32c5/build-xiao-c6/btgw-esp32c6.bin

# Force full image OTA over UART at 460800 baud:
python3 tools/ota_delta.py ota --serial /dev/ttyUSB0 --baud 460800 --full firmware.bin

# Smart delta OTA over LAN WebSocket (smp.call):
python3 tools/ota_delta.py ota --ws 192.168.1.205 esp32c5/build-xiao-c6/btgw-esp32c6.bin

# Smart delta OTA to a remote peer board forwarded through a gateway WebSocket:
python3 tools/ota_delta.py ota --ws 192.168.1.205 --node btgw-rp2 build/btgw.bin

# LittleFS file management over Serial or WebSocket:
python3 tools/ota_delta.py fs --serial /dev/ttyACM0 ls
python3 tools/ota_delta.py fs --serial /dev/ttyACM0 put local.lua lua/main.lua
python3 tools/ota_delta.py fs --ws 192.168.1.205 --node btgw-rp2 ls pex
python3 tools/ota_delta.py fs --ws 192.168.1.205 get cfg/bt.json /tmp/bt.json
```

---

## 6. Verification & Self-Tests

```bash
# JavaScript unit tests (CRC-16/XMODEM, SerialSmpAdapter, WsSmpAdapter, gzip FS, BLE hosted):
node --test web/tests/unit/serial_smp.test.js web/tests/unit/ble_hosted.test.js web/tests/unit/livereload.test.js

# Python BTGD + MCUmgr serial CRC-16/framing self-check:
python3 tools/ota_delta.py --self-check

# Host C test for src/ota/smp_serial.c (via tier 0 runner):
python3 tools/run_tests.py
```
