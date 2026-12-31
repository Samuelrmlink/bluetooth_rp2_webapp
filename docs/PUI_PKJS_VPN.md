# Multi-Board WireGuard VPN PebbleKit JS (PKJS) Relay & Low-Power Pipe v2 / PUI v1 Transport

This specification defines the **Multi-Board WireGuard VPN PebbleKit JS (PKJS) Relay** and the **low-power Pipe Protocol v2 / PUI v1 transport controls** enabling any Pebble smartwatch (stock PebbleOS or `wristla/ble-central`) to monitor and control **1..N BTGW boards** simultaneously over the phone's WireGuard VPN (`10.255.255.0/24`) with minimal watch, phone, and board battery/bandwidth overhead.

Companion specifications:
- [PUI_PROTOCOL.md](PUI_PROTOCOL.md) — Core PUI v1 manifests, canvases, graphs, icons, and BLE Central GATT channel.
- [PIPE_PROTOCOL.md](PIPE_PROTOCOL.md) — Pipe Protocol v2 default-deny egress firewall, service catalog, and throttling.

---

## 1. Architecture: PKJS Virtual PUI v1 Aggregator

Inside the Core Devices Pebble mobile app, the PKJS runtime (`pebble/src/pkjs/`) acts as a **Virtual PUI v1 Gateway** that aggregates `1..N` remote BTGW boards reachable across the phone's WireGuard tunnel (`10.255.255.0/24`) or local LAN into a single standard PUI v1 session over Pebble AppMessage:

```text
┌───────────────────────────────┐        ┌───────────────────────────────────────────┐
│   Pebble Watchapp (C Client)  │        │  Phone: Core Devices Pebble App (PKJS)    │
│  pebble/src/c/                │        │  pebble/src/pkjs/ (Pure ES5)              │
│                               │        │                                           │
│  • Auto (4s BLE -> VPN)       │ AppMsg │  ┌─────────────────────────────────────┐  │
│  • PUI_CTL: pause/resume/     │◄──────►│  │ WatchBridge (index.js)              │  │
│    idle/wake/retry/bye        │  1024B │  │ • Standby until resume (1.5s grace) │  │
│  • 1-slot deferred 1ms inbox  │        │  │ • 3x NACK auto-pause                │  │
│  • 30s button/touch idle      │        │  │ • lastSent dedup & graph-append b64 │  │
│  • PUI_W_PATH_CAP = 28 (64KB) │        │  │   coalescing                        │  │
└───────────────────────────────┘        │  │ • Local /sys id:99 diag absorption  │  │
                                         │  └──────────────────┬──────────────────┘  │
                                         │                     ▼                     │
                                         │  ┌─────────────────────────────────────┐  │
                                         │  │ PuiAggregator (aggregator.js)       │  │
                                         │  │ • 1 board: 0-prefix pass-through    │  │
                                         │  │ • N>=2: /<idx> & <idx>:<mod>        │  │
                                         │  │ • Merged "/" (flat<=8 / grouped>8)  │  │
                                         │  │ • Merged Home Deck (<948 B 3-pass)  │  │
                                         │  │ • Cross-board pui.icons RAM cache   │  │
                                         │  └──────┬───────────────────────┬──────┘  │
                                         │         │                       │         │
                                         │   BoardClient[0]          BoardClient[1]  │
                                         │   (board_client.js)       (board_client)  │
                                         └─────────┼───────────────────────┼─────────┘
                                                   │ WireGuard 10.255.255.0/24
                                     ┌─────────────┴───────────┐           │
                                     ▼                         ▼           ▼
                         ┌───────────────────────┐   ┌───────────────────────┐
                         │ BTGW Board 0 (.32)    │   │ BTGW Board 1 (.33)    │
                         │ • HTTP POST /api/op   │   │ • HTTP POST /api/op   │
                         │ • Focused WS /ws (*)  │   │ • (0 WS when idle)    │
                         └───────────────────────┘   └───────────────────────┘
                         (*) At most ONE focused WebSocket /ws open across all boards.
```

All PKJS modules (`settings.js`, `board_client.js`, `aggregator.js`, `index.js`) are written in **pure ES5** (`var`, `function`, `XMLHttpRequest`, `WebSocket`, `localStorage`, zero `fetch` or ES2020+ syntax) to guarantee compatibility with the Core Devices Pebble mobile app JavaScript engine.

---

## 2. Hybrid Transport Strategy

Holding persistent WebSockets to multiple BTGW boards over a mobile WireGuard tunnel consumes scarce embedded lwIP sockets (`HTTP_CONNS = 8` on RP2350, `4` on RP2040), breaks silently during Wi-Fi ↔ cellular roaming, and drains phone battery. PKJS eliminates this via a **hybrid stateless HTTP + single focused WebSocket** design (`pebble/src/pkjs/board_client.js`):

| View / Operation | Wire Transport | Persistent Sockets | Behavior |
|---|---|---|---|
| **Home Deck (`pui.home`)** | Stateless HTTP `POST /api/op` (`XMLHttpRequest`, `4 s` timeout, `stream: false`) | **0** | Parallel poll across enabled boards on power-profile cadence; diff-suppressed so unchanged widgets emit zero AppMessages. |
| **Root `"/"` & Static Menus** (`/<idx>`, `.../menu`, `.../sessions`) | Stateless HTTP `POST /api/op` (`stream: false`) | **0** | One-shot pull on open; **0 B/s** while resting on menu. |
| **Icons (`pui.icons`) & Catalog (`pui.widgets`)** | Stateless HTTP `POST /api/op` | **0** | Content-addressed RAM cache on phone avoids repeat fetches. |
| **Active Device / Live Graph / Detail Screen** | **Single on-demand focused `WebSocket /ws`** (only to the viewed board) | **1** | Subscribes with watch Pipe v2 profile (`core: []`, `pebble_ui` events, `burst: 4`). Immediately sends `pui.close` and closes WS on unfocus, board switch, return to Home/Root, or pause. |

---

## 3. Multi-Board Path & Widget Namespacing

To fit safely within 64 KB watch buffers (Basalt, Chalk, Diorite, Flint), `PUI_W_PATH_CAP` and `PUI_EL_TO_CAP` are sized to **28 bytes** in `pebble/src/c/pui_proto.h`, cleanly holding the longest multi-board path (e.g. `/0/meter/m_0/sessions/p1` = 24 bytes).

### 3.1 Single-Board Pass-Through (`N = 1`)
When exactly one enabled board is configured, `PuiAggregator` applies **zero prefixing**:
- Screen paths remain untouched (`/`, `/sys`, `/meter/m_0`, `/anker/c1000_0`).
- Widget module IDs remain untouched (`["meter", "m_0"]`, `["anker", "c1000_0"]`).

### 3.2 Multi-Board Namespacing (`N >= 2`)
For `N >= 2` enabled boards (indexed `0 .. N-1` in user settings order):
- **Screen paths**: prefixed with `/<idx>` (e.g., `/0/meter/m_0`, `/1/anker/c1000_0/graph/opts`, `/0/sys`). Navigation targets pointing to `"/"` stay `"/"` so Back/Root always reaches the merged Root.
- **Widget IDs**: module name prefixed with `<idx>:` (e.g., `["0:meter", "m_0"]`, `["1:anker", "c1000_0"]`, `["0:sys", "status"]`).
- **Response rewriting**: PKJS rewrites `path`, `p`, menu row `open`/`to`/`lo`/`lopen`, canvas `btn.{sel,up,dn,lsel}`, element `to`/`opt`, modal `path`/`gpath`, act reply `open`/`patch.p`, and widget `mod`/`target`/`w`. Board submenus (`/<idx>`) title themselves with the owning board's name.
- **Request stripping**: PKJS strips `/<idx>` from `pui.open`, `pui.act` (`path` and `gpath`), `pui.close`, and generic pass-through RPCs (`graph.*`, `usb_meter.*`, `anker.*` via `path`, `mod`, or `board`), and strips `<idx>:` from `pui.home` `have` cache tuples before forwarding to board `<idx>`. All error replies preserve the watch's original JSON-RPC `id`.
- **Board tags**: Each board has a 1–4 character tag (e.g. `FJ`, `RP2`, `C5`, `C6`) shown as a badge or title/subtitle prefix on merged Root rows and Home Deck widgets. Default settings presets include `.32` (`Fruit Jam` / `FJ`), `.23` (`RP2 Webapp` / `RP2`), `.33` (`C5`), `.34` (`C6`), and `Emulator`, with `https://` preservation and one-tap **Test All**.

### 3.6 Watch-Side Direct BLE Multi-Board (Emery / Gabbro, 128 KB RAM)
Because PebbleOS `wristla/ble-central` maintains a single active BLE GATT link at a time, 128 KB BLE-capable watches (`emery`, `gabbro`) also maintain a persistent multi-board registry directly in watch flash (`PUI_MULTI_BLE_BOARDS = 1`):
- **Saved Board Registry (`PUI_PERSIST_BOARDS = 0x0003`)**: Stores up to `PUI_MAX_BOARDS = 6` BTGW boards (`mac`, `addr_type`, `flags`, `last_seen`, `name`, auto-disambiguated 1–4 char `tag`, and `active_idx`, compact `220 B` <= `256 B` Pebble persist limit). Legacy single-board `target_mac` configs auto-migrate into slot `0`.
- **Per-Board Cached Roots (`PUI_PERSIST_BROOT_BASE = 0x3000..0x3005`)**: Stores up to `PUI_BOARD_MAX_DEVS = 6` cached device rows per board (`248 B` <= `256 B`), auto-populated whenever `"/"` or `pui.home` loads on that board.
- **Unified `"All Boards"` Root & Auto-Switch**: When `>= 2` BLE boards are saved, opening Root `"/"` in Direct BLE mode merges all saved boards' cached devices with board-tag badges (green for the live board, cobalt for inactive boards; grouped by board if total rows exceed `PUI_MAX_MENU_ROWS`). Selecting a device on a different board (`/1/anker/c1000_0`) cleanly closes the current BLE channel, switches the BLE connection to that board, and automatically opens the target device screen once `PUI_LINK_READY` completes.
- **On-Watch Board Management**: Hold Select on Home -> **BTGW Boards** lists saved boards (short-select to connect/switch, long-select to remove) plus **+ Add Board** (BLE scan with `SAVED` / `ADD` badges). On startup auto-scan, if the active board is out of range, the watch connects to the strongest-RSSI saved board seen before falling back to PKJS/VPN in `Auto` mode.
- **64 KB Platforms (`basalt`, `chalk`, `diorite`, `flint`)**: Use PKJS/VPN aggregation for multi-board control (zero extra watch RAM overhead); `flint` retains its BLE scanner to pick between nearby BLE boards.

### 3.3 Merged Root `"/"`
- **Flat mode (`total_mounts <= 8`)**: Single `"BTGW Root"` menu listing all boards' mounted rows directly with board tags and `/<idx>...` paths. Offline boards show a single `OFF` badge row.
- **Grouped mode (`total_mounts > 8`)**: Top-level `"BTGW Root"` lists one row per board (`open: "/<idx>"`, subtitle `"<k> items"` or `"Offline"`). Selecting a board opens its prefixed submenu `/<idx>`.
- Both modes compute a deterministic FNV-1a `hash` so watch `have` cache hits omit the schema.

### 3.4 Merged Home Deck & 3-Pass `< 948 B` Budgeter
- Cross-board pin order is persisted in PKJS `localStorage["btgw-pui-deck"]` on `pui.home_set` (empty `[]` restores automatic attached-only mode across all boards, falling back to `0:sys/status` when zero devices are attached).
- Merged `pui.home` responses pass through the same **3-pass `< 948 B` wire budgeter** as `pui_core.c`:
  1. **Pass 1** (`<= 920 B`): Full schemas + sparklines.
  2. **Pass 2** (`<= 948 B`): Strip `"g"` sparklines from cold-boot widget values.
  3. **Pass 3** (`< 948 B`): Omit schemas on overflow non-hit items and cap item count so serialized JSON is always valid and strictly `< 948 B`.

### 3.5 Cross-Board `pui.icons` Hash Routing & RAM Cache
Custom 24×24 1-bit icon hashes (`>= 256`) are content-addressed FNV-1a digests. Whenever PKJS rewrites a root menu, screen, or widget from board `i`, it records `iconOwner[hash] = i`. On `pui.icons`:
1. Hits in the phone's RAM `iconCache` are served immediately (0 HTTP calls).
2. Misses are grouped by `iconOwner[hash]` (or fanned out if unknown), fetched via stateless HTTP `POST /api/op pui.icons`, cached in RAM, and returned in a single merged `{ icons: [...] }` reply.

---

## 4. Strict Transport Coexistence (`PUI_CTL` & `PUI_CFG_MODE`)

Two AppMessage keys in `pebble/package.json` coordinate direct BLE Central and PKJS/VPN so the two transports **never run concurrently**:

| Key | Direction | Values | Purpose |
|---|---|---|---|
| `PUI_CTL` | Watch → PKJS | `"pause"`, `"resume"`, `"idle"`, `"wake"`, `"retry"`, `"bye"` | Authoritative lifecycle & radio duty-cycling signal from watch. |
| `PUI_CFG_MODE` | PKJS → Watch | `"auto"`, `"ble"`, `"pkjs"` | Pushes transport mode chosen in phone Settings UI to watch. |

### Transport Modes
- **`Auto` (default)**: Watch runs a fast **4 s** BLE scan (`SCAN_MS = 4000`) while sending `PUI_CTL: "pause"` so PKJS stays at 0 sockets / 0 timers. If no matching BTGW is found (or BLE is off / fails after 1 quick 1.5 s retry), the watch closes BLE, switches to `PUI_XPORT_APPMESSAGE`, and sends `PUI_CTL: "resume"`.
- **`BLE` (Direct BLE Only)**: Watch never fails over to PKJS and continuously keeps PKJS paused (`PUI_CTL: "pause"`). Any stray AppMessage payload arriving while BLE is active is dropped and triggers a fresh `"pause"`.
- **`PKJS/VPN` (PKJS Only)**: Watch skips BLE completely and immediately sends `PUI_CTL: "resume"`.

### Standby, Teardown & Stack Safety
- On PKJS `ready`, `WatchBridge` enters **Standby** (0 sockets, 0 timers) waiting for `PUI_CTL: "resume"`. A **1.5 s legacy grace timer** auto-resumes only if an older watchapp sends neither `"pause"` nor `"resume"`.
- `PUI_CTL: "pause"`, `"bye"` (sent from watch `deinit()`), or **3 consecutive AppMessage NACKs** immediately tear down all WebSockets (sending `pui.close`), abort in-flight XHRs, and cancel all timers.
- On the watch (`pebble/src/c/pui_transport.c`), `prv_inbox_received()` never parses JSON or calls `ble_central_*` directly on the AppMessage stack; it copies payloads into a 1-slot staging buffer and dispatches via a `1 ms` `AppTimer`.

---

## 5. Pipe Protocol v2 & PUI v1 Battery / Bandwidth Budget

### 5.1 Watch / Mobile `sys.sub` Profile & Multi-Widget Burst Window
Both the watchapp (`pui_transport.c`) and focused PKJS WebSockets (`board_client.js`) subscribe strictly to:
```json
{
  "id": 1,
  "op": "sys.sub",
  "params": {
    "mode": "replace",
    "core": [],
    "pex": {
      "pebble_ui": ["pui.patch", "pui.tree", "pui.replace", "pui.modal", "pui.toast", "pui.vibe"]
    },
    "min_interval_ms": 1000,
    "burst": 4
  }
}
```
- **`core: []`**: Eliminates all `sys`, `pex_meta`, telemetry, and log floods.
- **`burst: 4`** (compact `"b": 1..8` in `src/api/pipe_sub.c`): Fixes multi-widget Home Deck starvation under `min_interval_ms > 0` by allowing up to `burst` throttled events within each `min_interval_ms` window (so 2–4 Home Deck widgets emitted in the same millisecond tick all pass cleanly while strictly capping average rate).

### 5.2 Server-Side Focus Lease (`stream: false` & `ttl_s`), Hash Dedup & Meter Deadband
Without adding any new bus op (staying within `BUS_OPS=32`), `pex/modules/pebble_ui/pui_core.c` extends `pui.open` and `pui.home` parameters:
- **`"stream": false`**: One-shot stateless pull (used by HTTP `POST /api/op` polls) that returns full screen/home data **without** arming push streaming or overwriting an active BLE viewer's `active_path`.
- **`"ttl_s"` (default `60 s`)**: Arms a server-side focus lease (`focus_expire_ms`), refreshed on any watch RPC or `sys.ping`. If the lease expires and no direct BLE peer is connected, `pui_core_tick()` emits **zero frames**. Explicit `pui.close` stops streaming immediately even with BLE connected.
- **`last_patch_hash` (FNV-1a)**: Stored per screen and per Home Deck widget so identical consecutive patches are suppressed at the source.
- **Meter deadband**: Live USB meter pushes require `|ΔVBUS| >= 20 mV`, `|ΔIBUS| >= 10 mA`, or a **`5 s` heartbeat** (while the internal 1 Hz RAM history ring continues recording uninterrupted).

### 5.3 PKJS Outbound Dedup, Graph-Append Coalescing & Diag Absorption
- **`lastSent` dedup**: Drops identical non-append `pui.patch` frames before touching the watch BLE link.
- **Graph-append base64 coalescing**: When multiple graph-append `pui.patch` frames arrive for the same screen/widget while an AppMessage is in flight, PKJS concatenates their decoded sample bytes and re-encodes into a single queued frame so bursts never stall AppMessage or lose samples.
- **Local `/sys` `id: 99` diag absorption**: Routine zero-error watch telemetry pings (`ep=0, et=0, eto=0, err=""`) are ACKed locally inside PKJS (zero VPN round-trip); reports containing any error counter or message are forwarded to BTGW.

### 5.4 Radio Duty-Cycling States

| State | Trigger | Watch → Phone | Phone → Boards | Effective Cadence |
|---|---|---|---|---|
| **Closed / BLE-Active** | `PUI_CTL: "pause"` / `"bye"` / 3× NACK | `0 B/s` | `0 B/s` (0 WS, 0 timers) | Off |
| **Home Deck** | `pui.home` active | Diff patches only | HTTP `POST /api/op` (`stream: false`) | `eco: 6 s` / `balanced: 4 s` / `live: 2 s` |
| **Static Menu** | `/`, `/<idx>`, `.../menu`, `.../sessions` | `0 B/s` | `0 B/s` (0 WS, 0 poll) | On-demand tap only |
| **Active Graph / Detail** | Live device screen open | Coalesced patches | 1 focused `WS /ws` (`min_interval_ms`) | `eco: 2 s` / `balanced: 1.5 s` / `live: 1 s` |
| **30 s Idle Dim** | 30 s no watch button/touch (`PUI_CTL: "idle"`) | Slowed diff patches | Home poll & focused WS `min_interval_ms` slowed | `10–15 s` (`eco: 15 s`, `bal: 12 s`, `live: 10 s`); instant snap-back on `"wake"` |
| **Offline Backoff** | HTTP timeout / WS close | Status update only | Exponential retry ladder | `2 s → 5 s → 15 s → 30 s` (reset on `"retry"` or `"wake"`) |
