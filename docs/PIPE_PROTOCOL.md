# BTGW Pipe Protocol v2 — Service Discovery & Subscription Firewall

This document specifies the transport-agnostic **message firewall, service discovery, and subscription standard** shared across every BTGW communication pipe:

- **HTTP WebSocket** (`/ws`)
- **BLE Peripheral Nordic UART Service** (BLE NUS)
- **USB Serial** (RP2 USB CDC-ACM, ESP32 USB-Serial-JTAG) and **Hardware UART**
- **mDNS Peer Forwarding** (`peer_fwd`)
- **Future low-throughput / low-duty-cycle links** (LoRa / Meshtastic, smartwatches, battery-powered MCUs)

---

## 1. Why Default-Deny?

Earlier BTGW builds broadcast live events (board telemetry, BLE notifications, USB meter streams, Anker telemetry, logs) to every connected transport by default. That works on LAN Wi-Fi, but fails on constrained links:

1. **Low-throughput & sleepy links** (UART, long-interval BLE, Pebble/smartwatches, LoRa/Meshtastic) are immediately overwhelmed if rapid-fire telemetry is pushed before the master asks for it.
2. **Head-of-line stalls & wasted CPU**: Serializing high-rate JSON (such as 3 KB Anker telemetry or 1 kSPS USB meter streams) for idle or uninterested pipes wastes firmware CPU and fills TX queues.
3. **Cross-client leakage**: Asynchronous completions triggered by one client's RPC (`gatt.read`, `usb_meter.log_query`, `wifi.scan`, `swd.job`, etc.) should never leak onto another connected device.

Pipe Protocol v2 solves all three with four hard rules:

1. **Default-Deny Egress (`0x0000`)**: A newly opened pipe emits **zero unsolicited bytes** from core services or PEX modules until the master explicitly subscribes via `sys.sub`.
2. **Strict Originating-Pipe Async Routing**: RPC-triggered async completions carry `"rid": <rpc_id>` and are routed **exclusively** to the originating `(kind, slot, epoch)` pipe — never broadcast, and silently dropped if that pipe closed or recycled.
3. **Discoverable Services & Event Catalog**: Any master can query `sys.services` (full or compact low-MTU mode) to discover every core domain and loaded PEX module along with its declared event topics and rate classes.
4. **Per-Pipe Firewall, Per-Topic Filtering & Rate Limiting**: Each pipe holds a fixed-size `pipe_sub_t` allowlist covering core domains, per-PEX-module slots, per-message-type bitmasks, and an optional `min_interval_ms` throttle for telemetry. State transitions and Class 1/2 replies are **never** throttled.

---

## 2. Connection Lifecycle Walkthrough

A standard Pipe Protocol v2 client follows this flow on **any** transport (WebSocket, BLE NUS, USB Serial, UART, or peer-forwarded):

```text
Client (Browser / CLI / Watch / MCU)                 BTGW Board
  │                                                      │
  ├── 1. Open pipe (WS / BLE NUS CCCD / Serial RPC) ────►│ pipe_sub_t = 0x0000
  │      (zero unsolicited events emitted)               │ (all core & PEX events blocked)
  │                                                      │
  ├── 2. {"id":1,"op":"sys.services","params":{}} ──────►│
  │◄──── {"id":1,"ok":true,"result":{"proto":2,"rev":3,  │
  │       "core":[...],"pex":[{"slot":0,"name":...}]}} ──┤
  │                                                      │
  ├── 3. {"id":2,"op":"sys.sub","params":{               │
  │       "mode":"replace",                              │
  │       "core":["sys","pex_meta"],                     │
  │       "pex":{"usb_meter":["usb_meter.readout"]}}} ──►│ pipe_sub_t updated
  │◄──── {"id":2,"ok":true,"result":{...}} ──────────────┤
  │                                                      │
  │◄──── {"evt":"usb_meter.readout","data":{...}} ───────┤ PASS (subscribed)
  │      (tel.sample, anker, swd, logs, gatt_raw...)  ✕  │ BLOCKED by firewall
  │                                                      │
  ├── 4. {"id":3,"op":"usb_meter.log_query",...} ───────►│ captures caller (kind,slot,epoch,rid=3)
  │◄──── {"id":3,"ok":true,"result":{"query_id":1}} ─────┤ Class 1 reply (origin only)
  │◄──── {"evt":"usb_meter.log_chunk","rid":3,...} ──────┤ Class 2 async reply (origin only)
  │                                                      │
  │      (Later: new PEX module loaded, e.g. rl78_tool0) │ rev increments (3 -> 4)
  │◄──── {"evt":"pex.changed","data":{...}} ─────────────┤ PASS (pex_meta subscribed)
  ├── 5. Re-query sys.services & send updated sys.sub ──►│ binds newly loaded module slot
  │                                                      │
  ├── 6. {"id":4,"op":"sys.unsub","params":{"all":true}}►│ returns to 0x0000 (silent)
```

---

## 3. Three-Class Egress Traffic Model

Every JSON frame attempting to leave a BTGW pipe falls into one of three classes:

| Class | Wire Envelope | Default Policy | Routing Rule |
|---|---|---|---|
| **Class 1: Direct RPC Reply** | `{"id":N,"ok":true,"result":...}` or `{"id":N,"ok":false,"error":...}` | **Allowed** | Strictly to the originating pipe. Never throttled. |
| **Class 2: RPC-Triggered Async Reply** | `{"evt":"<topic>","rid":N,"data":...}` | **Allowed (originating pipe only)** | Strictly to the originating `(kind, slot, epoch)` pipe while active. Never broadcast to other pipes. Dropped if the pipe closed or was recycled (`epoch` mismatch). Never throttled. |
| **Class 3: Unsolicited / Streaming / State Event** | `{"evt":"<topic>","data":...}` | **Blocked (Default Deny)** | Passes **only** if the pipe's `pipe_sub_t` explicitly allows the core domain or `(pex_module, event_id)` and passes `min_interval_ms`. |

### 3.1 Class 2 (Originating-Pipe Async Completions)

| Invoking RPC | Async Completion Event(s) |
|---|---|
| `gatt.read` | `char.value` (`source:"read"`), `gatt.op_failed` |
| `gatt.write` | `gatt.op_failed` |
| `gatt.mtu` | `gatt.mtu` |
| `gatt.subscribe` | `gatt.op_failed`, subsequent `char.value` (`notify`/`indicate`) for that client's subscription |
| `dev.connect` | `dev.connected`, `dev.connect_failed`, `gatt.discovered`, `gatt.failed` |
| `scan.start` | `scan.device`, `scan.done` |
| `bond.pair` / `anker.pair` | `security.*`, `profile.anker.pair_prompt`, `profile.anker.pair_done` |
| `wifi.scan` | `wifi.scan_done` |
| `net.ping` | `net.ping` |
| `fs.stat` (batch) / `fs.job` | `fs.stated`, `fs.job` |
| `sd.format` / `sd.bench` | `sd.progress` |
| `ota.*` | `ota.progress` |
| `pex.load` (from `sd:/`) | `pex.sd_done` |
| `usb_meter.log_query` / `pd_query` | `usb_meter.log_chunk`, `usb_meter.pd_chunk` |
| `km001.*` async control | `usb_meter.ctrl_result` |
| `anker.history` / `anker.screensaver` | `profile.anker.history`, `profile.anker.screensaver` |
| `swd.job` | `swd.job.step`, `swd.job.done` |

### 3.2 Class 3 Core Domains (14 Bits, Blocked Until Subscribed)

| Bit | Name | Alias(es) | Rate Class | Events |
|---:|---|---|---|---|
| 0 | `sys` | — | `state` | `sys.rebooting`, `dev.connected`, `dev.disconnected`, `dev.link_params`, `launch.skipped`, `launch.stopped` |
| 1 | `tel` | — | `high` | `tel.sample` (1 Hz board telemetry) |
| 2 | `scan` | — | `high` | `scan.device`, `scan.done` (broadcast / third-party scans) |
| 3 | `gatt` | — | `high` | `gatt.discovered`, `gatt.failed`, `char.value` (non-PEX links) |
| 4 | `security` | `sec`, `bond`, `pair` | `state` | Unprompted/incoming `security.*` pairing prompts & completions |
| 5 | `profile` | — | `med` | Lua `bus.emit` `profile.*` events |
| 6 | `fs` | `sd` | `state` | `fs.changed`, `sd.state` |
| 7 | `pex_meta` | `pex`, `ui` | `state` | `pex.changed`, `pex.autostart_skipped`, `ui.added`, `ui.removed`, `ui.reload` |
| 8 | `mdns` | `peer` | `state` | `mdns.peer` |
| 9 | `net` | `wifi`, `eth`, `wg`, `uplink` | `state` | `wifi.state`, `eth.state`, `wg.state`, `uplink.state` |
| 10 | `log` | `console` | `high` | `log` (including ESP32 `ESP_LOG*` mirrored in JSON-RPC mode) |
| 11 | `script` | `lua` | `state` | `script.changed`, `script.error`, `script.wake`, `script.vm_restarted` |
| 12 | `classic` | — | `high` | `classic.device`, `classic.state`, `classic.rx`, `classic.pin/passkey/confirm` |
| 13 | `gatt_raw` | — | `burst` | Debug/sniffer `char.value` notifications from BLE links owned by PEX drivers (e.g., Anker, Pinecil) |

> **Important**: Subscribing to `pex_meta` (bit 7) delivers module lifecycle and UI announcements (`pex.changed`, `ui.added`, `ui.removed`, `ui.reload`), **never** PEX module data streams. Likewise, subscribing to `gatt` (bit 3) does **not** leak raw BLE notifications from PEX-owned devices — open the **GATT Events** window (or subscribe `gatt_raw`, bit 13) to inspect those.

### 3.3 Class 3 PEX Module Events (Per-Module & Per-Topic Allowlist)

Every PEX module emitting via `pex_bus_emit(topic, json)` is attributed automatically via `pex_self()` to its producer slot (`0..15`, up to 8 event IDs per module).

- **Reload-safe name binding**: Each pipe stores up to 8 FNV-1a hashes of subscribed module names (`mod_hashes[]`) alongside the resolved slot bitmask. If an already-allowed module is stopped, unloaded, and reloaded into a different slot, the host rebinds the pipe automatically. Unrelated newly loaded modules remain **blocked by default**.
- **Legacy `.pex` compatibility**: Older `.pex` binaries that do not call `pex_bus_declare_events()` are still firewalled per module; any topic they emit is auto-observed into the `sys.services` catalog (and bumps `rev`).
- **Producer short-circuiting**: High-rate PEX drivers check `pex_bus_has_subs(topic)` before allocating or serializing JSON, eliminating wasted CPU when no pipe is subscribed.

#### Built-in PEX Modules & Declared Event Catalog

| PEX Module | Declared Class 3 Topics | Rate Class | Class 2 (`pex_bus_emit_to`) | Short-Circuits When Unsubscribed |
|---|---|---|---|---|
| `usb_meter` | `usb_meter.readout`, `usb_meter.adc`, `usb_meter.pd`, `usb_meter.roster`, `usb_meter.warn` | `high`, `burst`, `burst`, `state`, `state` | `usb_meter.log_chunk`, `usb_meter.pd_chunk` | Yes (`readout`, `adc`, `pd`) |
| `km001` | `usb_meter.ctrl_result` | `state` | `usb_meter.ctrl_result` (RPC-triggered) | — |
| `anker` | `profile.anker.telemetry`, `profile.anker.gone`, `profile.anker.devices`, `profile.anker.pair_prompt`, `profile.anker.pair_done` | `med`, `state`, `state`, `state`, `state` | `profile.anker.history`, `profile.anker.screensaver`, `profile.anker.pair_done` (RPC) | Yes (skips ~3 KB JSON build; state still updates) |
| `pinecil` | `profile.pinecil.telemetry`, `profile.pinecil.gone` | `med`, `state` | — | Yes (`telemetry`) |
| `ws2812` | `profile.ws2812.state` | `state` | — | Yes (`state`) |
| `anker_sim` | `anker_sim.frame`, `anker_sim.state`, `anker_sim.mark` | `high`, `state`, `state` | — | — |
| `swd` (`swd_*`) | `swd.rtt.attached`, `swd.rtt.up`, `swd.rtt.log`, `swd.job.step`, `swd.job.done` | `state`, `burst`, `high`, `med`, `state` | `swd.job.step`, `swd.job.done` | — |
| `mcumgr_ble` | `mcumgr.ready`, `mcumgr.down`, `mcumgr.rsp`, `mcumgr.progress`, `mcumgr.chunk.done`, `mcumgr.done` | `state`, `state`, `med`, `med`, `med`, `state` | — | — |
| `esp_flasher` | `esp_flasher.progress`, `esp_flasher.event` | `med`, `state` | — | — |
| `rl78` (`rl78_tool0`) | `rl78.progress`, `rl78.done` | `med`, `state` | — | — |

---

## 4. Wire Protocol Reference

### 4.1 Discovery: `sys.services`

#### Full Mode
```json
-> {"id":1,"op":"sys.services","params":{}}
<- {
     "id": 1,
     "ok": true,
     "result": {
       "proto": 2,
       "rev": 3,
       "core": [
         {"id": 0, "name": "sys", "rate": "state"},
         {"id": 1, "name": "tel", "rate": "high"},
         ...
         {"id": 13, "name": "gatt_raw", "rate": "burst"}
       ],
       "pex": [
         {
           "slot": 0,
           "name": "usb_meter",
           "events": [
             {"id": 0, "topic": "usb_meter.readout", "rate": "high"},
             {"id": 1, "topic": "usb_meter.adc",     "rate": "burst"},
             {"id": 2, "topic": "usb_meter.pd",      "rate": "burst"},
             {"id": 3, "topic": "usb_meter.roster",  "rate": "state"},
             {"id": 4, "topic": "usb_meter.warn",    "rate": "state"}
           ]
         }
       ]
     }
   }
```

#### Compact Mode (Low-MTU BLE / UART / LoRa / Smartwatch)
```json
-> {"id":1,"op":"sys.services","params":{"compact":true}}
<- {
     "id": 1,
     "ok": true,
     "result": {
       "proto": 2,
       "rev": 3,
       "c": ["sys","tel","scan","gatt","security","profile","fs","pex_meta","mdns","net","log","script","classic","gatt_raw"],
       "p": [[0,"usb_meter",["usb_meter.readout","usb_meter.adc","usb_meter.pd","usb_meter.roster","usb_meter.warn"]]]
     }
   }
```

- **`rev`**: Monotonic catalog revision counter. Increments whenever a PEX module loads, unloads, declares events, or auto-observes a new event topic.
- **Caching**: `rev` is also included in `sys.ping` and `sys.info` replies, allowing low-duty-cycle or sleepy clients to cache the catalog and re-fetch `sys.services` only when `rev` changes.

### 4.2 Subscription Control: `sys.sub` & `sys.unsub`

#### Named v2 Format
```json
-> {
     "id": 2,
     "op": "sys.sub",
     "params": {
       "mode": "replace",
       "core": ["sys", "pex_meta"],
       "pex": {
         "usb_meter": ["usb_meter.readout", "usb_meter.warn"],
         "anker": "*"
       },
       "min_interval_ms": 500
     }
   }
<- {
     "id": 2,
     "ok": true,
     "result": {
       "core": ["sys", "pex_meta"],
       "pex": {
         "usb_meter": ["usb_meter.readout", "usb_meter.warn"],
         "anker": "*"
       },
       "min_interval_ms": 500,
       "mask": 129,
       "rev": 3
     }
   }
```

Parameters:
- **`mode`**: `"replace"` (default — overwrites full pipe filter), `"add"` (unions listed domains/modules/topics), or `"remove"` (subtracts listed domains/modules/topics). Legacy booleans `add: true` / `replace: true` are also accepted.
- **`core`**: Array of core domain names or aliases (see Section 3.2).
- **`pex`**: Object mapping `"<module_name>"` to:
  - `"*"` — allow all declared and observed events from that module (`0xFF`),
  - `["topic1", "topic2"]` — explicit topic allowlist for that module, or
  - `[]` / `false` — deny all events from that module.
- **`min_interval_ms`**: Optional `uint16_t` per-pipe minimum spacing (in milliseconds) between `med`, `high`, or `burst` telemetry events (`0` = unthrottled). **`state` events and Class 1/2 replies are never throttled.**
- **`sys.unsub`**: Removes listed `core` / `pex` entries, or resets the entire pipe to `0x0000` when `{"all": true}` is passed.

#### Compact Numeric Format (LoRa / Smartwatch / Tiny BLE Writes)
```json
-> {"id":3,"op":"sys.sub","params":{"cm":1,"pm":[[0,1]],"ms":1000}}
```
- **`cm`**: `uint16_t` core domain bitmask (`1 << bit`, e.g. `1` = `sys`, `129` = `sys | pex_meta`).
- **`pm`**: Array of `[slot, ev_bitmask]` tuples from `sys.services` (`ev_bitmask = 255` = wildcard `*`, `1` = event ID 0 only).
- **`ms`**: `min_interval_ms` (`0..65535`).

#### Legacy Compatibility
- `{"mask": N}` and `{"topics": [...]}` continue to work and map to `core_mask`.
- On HTTP WebSocket only, connecting to `/ws?sub=legacy` pre-enables legacy default core domains for unmodified debug scripts. Bare `/ws`, BLE NUS, USB CDC/USJ, Hardware UART, and `peer_fwd` always start strictly at `0x0000`.

---

## 5. PEX Module Developer Guide (`bus` v1.3)

PEX Host API `bus` v1.3 adds five functions in `pex/host_api.json` (generated into `pex/sdk/include/pex.h`). Always import them weakly with `PEX_WEAK_IMPORT` and guard with `pex_avail(...)` so your `.pex` binary still loads cleanly on older hosts.

### 5.1 Declaring Events for `sys.services` Discovery

Declare your module's event topics during `PEX_APP_RUN` (or `PEX_INIT`) so masters can discover them before any event is ever emitted:

```c
#include "pex.h"

PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_bus_has_subs);
PEX_WEAK_IMPORT(pex_bus_caller);
PEX_WEAK_IMPORT(pex_bus_caller_id);
PEX_WEAK_IMPORT(pex_bus_emit_to);

static const pex_ev_desc_t k_events[] = {
    { "sensor.reading", PEX_EV_HIGH  },  /* throttled by min_interval_ms */
    { "sensor.state",   PEX_EV_STATE },  /* never throttled */
};

static void register_events(void) {
    if (pex_avail(pex_bus_declare_events)) {
        pex_bus_declare_events(k_events, 2);
    }
}
```

Rate constants (`pex_ev_rate_t`):
- `PEX_EV_STATE` (`0`) — state transitions; never throttled by `min_interval_ms`.
- `PEX_EV_MED` (`1`) — medium-rate updates (~0.5–2 Hz).
- `PEX_EV_HIGH` (`2`) — high-rate updates (~2–30 Hz).
- `PEX_EV_BURST` (`3`) — burst/bulk streams (e.g., 1 kSPS ADC, USB-PD capture, RTT logs).

### 5.2 Short-Circuiting High-Rate Serialization (`pex_bus_has_subs`)

Before building large JSON telemetry payloads, check whether **any** active pipe is subscribed to the topic:

```c
static void emit_telemetry(const sensor_state_t *st) {
    /* Still update internal state/logging even when no UI is watching! */
    if (pex_avail(pex_bus_has_subs) && !pex_bus_has_subs("sensor.reading")) {
        return; /* zero JSON work when nobody is subscribed */
    }
    char buf[512];
    /* ... format JSON ... */
    pex_bus_emit("sensor.reading", buf);
}
```

`pex_bus_has_subs(topic)` checks all active WS, BLE NUS, Serial, and `peer_fwd` pipes in O(active pipes) and returns `1` if at least one pipe allows `(self, topic)`, or `0` otherwise.

### 5.3 Routing Async RPC Completions to the Originating Pipe (Class 2)

If an RPC starts an asynchronous job (SD query, BLE transfer, flash operation, history fetch), capture the caller handle and RPC ID **inside the synchronous op handler**, then emit progress/chunks strictly to that caller:

```c
typedef struct {
    uint64_t caller;
    int32_t  rid;
    int      active;
} my_job_t;

static my_job_t s_job;

static int op_fetch_history(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    s_job.caller = pex_avail(pex_bus_caller)    ? pex_bus_caller()    : 0;
    s_job.rid    = pex_avail(pex_bus_caller_id) ? pex_bus_caller_id() : 0;
    s_job.active = 1;
    /* schedule async work... */
    return snprintf(reply, cap, "{\"started\":true}");
}

static void on_chunk_ready(const char *chunk_json) {
    if (s_job.caller && pex_avail(pex_bus_emit_to)) {
        /* Delivers {"evt":"sensor.chunk","rid":<rid>,"data":...} ONLY to caller.
         * Silently dropped if caller disconnected or epoch changed! */
        pex_bus_emit_to(s_job.caller, s_job.rid, "sensor.chunk", chunk_json);
    } else {
        /* Fallback for hosts older than bus v1.3 */
        pex_bus_emit("sensor.chunk", chunk_json);
    }
}
```

---

## 6. Webapp & PEX UI Developer Guide

The browser client (`web/js/wsapi.js`) manages Pipe Protocol v2 automatically across WebSocket, Web Serial, Web Bluetooth (BLE NUS), and `NodeView` peer-forwarded boards.

### 6.1 How Automatic Subscriptions Work

1. **Listening drives subscription**: Calling `ws.on('usb_meter.readout', fn)` or `bus.on('profile.anker.telemetry', fn)` (without `{ passive: true }`) automatically registers interest in that topic.
2. **Service discovery & dynamic resolution**: `WsApi` queries `sys.services` on connect (and automatically re-queries on `pex.changed` when a new PEX module loads, such as `swd_rp2350` or `rl78_tool0`). It matches every active listener pattern against both the live `sys.services` catalog and built-in static fallbacks (`profile.*`, `mcumgr.*`, `rl78.*`, `<mod>.*`) to construct the exact `core` + `pex` allowlist in `sys.sub` v2.
3. **Zero-race FIFO ordering**:
   - On connect, `WsApi` sends `sys.services` and `sys.sub` **before** emitting `_open`, so `_open` handlers (e.g., `anker.snapshot`, `usb_meter.status`) never race ahead of default-deny.
   - Before sending any non-control RPC in `ws.call(op, params)`, `WsApi` flushes any pending debounced `sys.sub` immediately so the pipe filter is active before the board executes the RPC.
4. **Cleanup on close/hide**: Removing listeners (or calling `bus.owner().dispose()` when a window/tab closes) automatically removes the topic from `sys.sub`, stopping unwanted stream traffic immediately.

### 6.2 Rules for Webapp & PEX UI Authors

- **Normal event listeners**: Just use `ws.on('my_mod.event', fn)` or `bus.on('my_mod.event', fn)` — `WsApi` automatically subscribes the pipe to `my_mod`.
- **Passive listeners**: Pass `{ passive: true }` (e.g., `ws.on('log', fn, { passive: true })`) only when you want to observe an event *if* another window already subscribed to it, without requesting it yourself.
- **Window-scoped core interests**: Use `ws.setInterest(ownerId, ['gatt', 'gatt_raw'])` in `onShow()` and `ws.setInterest(ownerId, [])` in `onHide()` when a window wants high-rate core streams only while visible (see `web/js/windows/gattevents.js`, `web/js/windows/console.js`, `web/js/windows/hardware.js`).
- **Dynamic module names**: If your PEX binary name differs from its event prefix (for example, `swd_rp2350` emitting `swd.rtt.up`, or `rl78_tool0` emitting `rl78.progress`), **declare your events in C with `pex_bus_declare_events()`** and keep `pex_meta` subscribed (the core shell does this automatically). When the module loads, `pex.changed` triggers `WsApi.refreshServices()`, which resolves `swd.*` → `swd_rp2350` and pushes `sys.sub` automatically.
- **Peer boards (`NodeView`)**: `api.node(name)` mirrors the exact same `sys.services` + `sys.sub` v2 lifecycle to remote peers through `peer_fwd`.

---

## 7. CLI & Low-Throughput Client Guide

### 7.1 `tools/wsapi.py --sub`

`tools/wsapi.py` starts at `0x0000` like every other client. Pass `--sub` to subscribe to core domains and/or PEX modules before calling ops or listening:

```bash
# Discover all core domains and loaded PEX modules + their declared events:
python3 tools/wsapi.py --host 10.255.255.32 sys.services
python3 tools/wsapi.py --serial /dev/ttyACM0 sys.services '{"compact":true}'

# Subscribe to board telemetry (core) and listen for 10 seconds over Wi-Fi:
python3 tools/wsapi.py --host 10.255.255.32 --sub tel --listen 10

# Subscribe to USB meter readout ONLY (blocking 1 kSPS ADC/PD bursts) over BLE NUS:
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 \
  --sub usb_meter:usb_meter.readout --listen 15

# Subscribe to multiple core domains + wildcard Anker PEX module over USB Serial:
python3 tools/wsapi.py --serial /dev/ttyACM0 \
  --sub "sys,log,anker:*" --listen 30

# Raw JSON sys.sub v2 params with min_interval_ms throttling (1 Hz cap):
python3 tools/wsapi.py --host 10.255.255.32 \
  --sub '{"core":["sys"],"pex":{"usb_meter":["usb_meter.readout"]},"min_interval_ms":1000}' \
  --listen 20
```

### 7.2 Low-Throughput / Smartwatch / LoRa Byte-Budget Example

A constrained master (e.g., Pebble watch over BLE NUS, UART microcontroller, or LoRa/Meshtastic bridge) can discover and subscribe in **under 180 bytes total**:

1. **Discover (compact)**:
   ```json
   {"id":1,"op":"sys.services","params":{"compact":true}}
   ```
   Reply (~140 bytes):
   ```json
   {"id":1,"ok":true,"result":{"proto":2,"rev":2,"c":["sys","tel",...],"p":[[0,"usb_meter",["usb_meter.readout","usb_meter.adc"]]]}}
   ```
2. **Subscribe to `sys` (`bit 0 = 1`) + `usb_meter.readout` (`slot 0, bit 0 = 1`) capped at 0.5 Hz (`2000 ms`)**:
   ```json
   {"id":2,"op":"sys.sub","params":{"cm":1,"pm":[[0,1]],"ms":2000}}
   ```
   *(61 bytes!)*
3. **Sleep & poll cheaply**: On wakeup, call `{"id":3,"op":"sys.ping"}` and compare `result.rev` against cached `rev`. Re-run `sys.services` only if `rev` changed.

---

## 8. Transport-Specific Rules & Isolation

- **HTTP WebSocket (`/ws`)**: Opens at `0x0000`. `web/js/wsapi.js` sends `sys.services` + `sys.sub` v2 immediately in `onopen` before `_open`. `/ws?sub=legacy` is available as an explicit opt-in for legacy debug scripts.
- **BLE NUS**: Enabling NUS TX CCCD (`0x0001`) marks the pipe active with `pipe_sub_t = 0x0000` (zero unsolicited notifications). Dead/stalled BLE pipes are isolated via TX stall & RX idle watchdogs so a dropped phone never stalls other clients.
- **USB CDC-ACM / USB-Serial-JTAG & Hardware UART**: Entering JSON-RPC mode starts at `0x0000`. On ESP32 USB-Serial-JTAG (`esp32c5/main/serial_cli.c`), plain-text `ESP_LOG*` output is enabled only in interactive CLI mode and suppressed automatically upon entering JSON-RPC or SMP mode unless `core: ["log"]` is explicitly subscribed.
- **`peer_fwd` (mDNS Peer Forwarding)**: Both RP2350 (`src/net/peer_fwd.c`) and ESP32-C5/C6 (`esp32c5/main/peer_fwd.c`) compute upstream `sys.sub` strictly as the union of local clients' peer `pipe_sub_t` filters (idle peer = `0x0000` upstream) and route Class 2 `"rid"` replies strictly back to the exact originating local pipe.

---

## 9. Verification & Regression Tests

All firewall invariants are verified by automated host C and JavaScript test suites:

```bash
# Shared pipe_sub_t engine, Serial, BLE NUS, WS, pipe isolation, peer_fwd, PEX host & USB meter:
python3 tools/run_tests.py

# Webapp WsApi v2 + end-to-end strict default-deny firewall across all 10 PEX modules & UIs:
node --test web/tests/unit/wsapi.test.js web/tests/unit/wsapi-firewall.test.js
```
