# BTGW Pebble UI Protocol (PUI v1)

This document specifies the **BTGW Dynamic Pebble UI Protocol (PUI v1)** — a manifest-driven remote UI protocol that turns any Pebble smartwatch (or browser faceplate simulator) into a generic, zero-firmware-update display and controller for BTGW and its attached devices.

Every UUID, JSON-RPC operation, event topic, wire framing detail, cache rule, and interactive graph encoding below reflects the live implementation across:

- **BTGW PEX server module**: `pex/modules/pebble_ui/` (`pebble_ui_app.c`, `pui_core.c`, `pui_chan.c`, `pui_meter.c`)
- **Sibling PEX device providers**: e.g. `pex/modules/drivers/anker_pui.c` (SOLIX C1000 & Prime 160W) and `usb_meter.*`
- **Pebble watchapp client**: `pebble/src/c/` (`main.c`, `pui_transport.c`, `pui_json.c`, `pui_cache.c`, `pui_graph.c`, `pui_widgets.c`) and `pebble/src/pkjs/index.js`
- **Browser PEX UI & visual layout builder**: `pex/modules/pebble_ui/web/index.js` (served at `js/pexui/pebble_ui/index.js`)

---

## 1. Overview & Architecture

### 1.1 Manifest-Driven Generic Remote UI

PUI v1 separates **UI definition and live state** (owned by BTGW and its loaded PEX modules) from **rendering and local interaction** (owned by the Pebble watchapp or browser simulator):

```text
┌────────────────────────────────────────────────────────────────────────────┐
│                           BTGW Gateway Firmware                            │
│                                                                            │
│  ┌──────────────────┐  ┌──────────────────┐  ┌──────────────────────────┐  │
│  │ usb_meter.pex    │  │ anker.pex        │  │ Other PEX / Lua / Web UI │  │
│  │ (up to 4 meters) │  │ (C1000 / P160W)  │  │ (custom screens/widgets) │  │
│  └────────┬─────────┘  └────────┬─────────┘  └────────────┬─────────────┘  │
│           │ usb_meter.*         │ pui.mount/screen/widget │ pui.* RPC      │
│           ▼                     ▼                         ▼                │
│  ┌──────────────────────────────────────────────────────────────────────┐  │
│  │                 pebble_ui.pex  (pui_core + pui_chan)                 │  │
│  │  • Root UI Tree "/" (strict attached-only mounts)                    │  │
│  │  • Screen schemas + FNV-1a hashes + dynamic values                   │  │
│  │  • Relocatable Home Deck widgets (auto or cfg/pui_home.json)         │  │
│  │  • 24×24 1-bit custom icon registry                                  │  │
│  │  • Async SD MROL historical rollup reader                            │  │
│  └──────────────────┬───────────────────────────────────┬───────────────┘  │
│                     │ Pipe Protocol v2 Bus              │ Composable GATT  │
│                     │ (/ws, BLE NUS, Serial, WireGuard) │ Server (BLE)     │
└─────────────────────┼───────────────────────────────────┼──────────────────┘
                      │                                   │
         ┌────────────┴────────────┐                      │ Direct BLE
         ▼                         ▼                      │ (PUI_SVC_UUID)
┌─────────────────────┐  ┌─────────────────────┐          │
│ Browser PEX UI      │  │ Companion Phone     │          │
│ (Watch Simulator &  │  │ PKJS WebSocket Relay│          │
│  Visual UI Builder) │  │ (AppMessage bridge) │          │
└─────────────────────┘  └──────────┬──────────┘          │
                                    │ Scenario 2          │ Scenario 1
                                    │ (Pebble Peripheral) │ (Pebble Central)
                                    ▼                     ▼
                       ┌────────────────────────────────────┐
                       │    Generic Pebble Watchapp (PUI)   │
                       │  • Menu, Canvas, Graph, Modals     │
                       │  • 2-tier RAM+Flash Schema & Icon  │
                       │    caches (zero re-fetch on hit)   │
                       │  • Local Zoom/Pan + prefetch       │
                       └────────────────────────────────────┘
```

Key architectural properties:

- **Zero watchapp firmware changes for new devices**: BTGW and sibling PEX modules publish screen manifests (`menu` or `canvas`), relocatable Home Deck widgets, 24×24 1-bit icons, and compact differential patches over the bus. The watchapp renders any valid manifest natively.
- **Strict attached-only Root Tree (`"/"`) & Home Deck**: On a clean boot with no external hardware attached, only the built-in `sys` mount (`"/sys"`) and fallback `sys/status` Home Deck widget exist — zero placeholder or demo devices are shown.
- **Dynamic multi-device support**:
  - **USB Power Meters** (up to `PUI_MAX_METERS = 4`, e.g. Power-Z KM003C): dynamically mounted at `/meter/m_0` .. `/meter/m_3` with Home Deck mini-graph widgets `["meter", "m_0"]` .. `["meter", "m_3"]`. Duplicate models are automatically disambiguated (`KM003C`, `KM003C #2`, etc.). Detaching a meter cleanly unmounts its root entry, screens, and widget and emits `pui.tree`.
  - **Anker Power Devices** (up to `ANKER_PUI_MAX_DEVS = 4`, via `anker_pui.c`):
    - **SOLIX C1000 (A1761)**: mounted at `/anker/c1000_<slot>` (or legacy `/anker`) with dashboard, menu, USB ports, inverter & DC controls, charging, 1 Hz power graph, display/power, and system screens plus hero SoC Home Deck widget.
    - **Prime 160W (A2687)**: mounted at `/anker/p160_<slot>` with dashboard, port/settings menu, and 6-hour 5-minute multi-channel charging history graph.
  - **Any other PEX module, Lua script, or Browser UI Builder layout**: mounts arbitrary paths and widgets via `pui.mount`, `pui.screen`, `pui.widget`, and `pui.icon`.
- **Single wire vocabulary**: Every transport (direct BLE GATT channel, Pebble AppMessage/PKJS relay, WebSocket `/ws`, BLE NUS, USB Serial, WireGuard, mDNS peer forwarding) carries the exact same Pipe Protocol v2 JSON-RPC envelopes (`{"id":N,"op":...,"params":...}`, `{"id":N,"ok":true,"result":...}`, `{"evt":...,"data":...}`).

### 1.2 Resource Capacities

| Resource | BTGW Server (`pui_core.h`) | Watchapp — Emery / Gabbro (128 KB RAM) | Watchapp — Basalt / Chalk / Diorite / Flint (64 KB RAM) |
|---|---|---|---|
| Root mounts | `12` (`PUI_MAX_MOUNTS`) | `16` menu rows | `10` menu rows |
| Registered screens | `28` (`PUI_MAX_SCREENS`, `960 B` schema / `768 B` vals) | Active screen (`12` canvas elems) | Active screen (`9` canvas elems) |
| Registered widgets / Home Deck | `16` widgets / `8` deck slots (`512 B` schema / `320 B` vals) | `8` pinned (`3` mini-graphs, `16` catalog) | `8` pinned (`2` mini-graphs, `8` catalog) |
| Custom 24×24 icons | `12` (`72 B` raw / `96 B` b64) | `8` RAM LRU + `16` Flash slots | `4` RAM LRU + `16` Flash slots |
| Cached schemas on watch | — | `4` RAM LRU (`640 B`) + `6` Flash (`240 B`) | `1` RAM LRU (`520 B`) + `6` Flash (`240 B`) |
| Graph series / points / Y-lines | `5` series / `1024 s` RAM ring + SD MROL | `5` series / `128` pts / `8` Y-lines | `5` series / `40` pts / `4` Y-lines |
| Max BLE / AppMessage frame | `1024 B` (`PUI_CHAN_MAX_MSG`) | `1024 B` RX / `256 B` TX | `1024 B` RX / `200 B` TX |

---

## 2. Transport Bindings

### 2.1 Network / Pipe Protocol v2 (`pui.*` over `/ws`, BLE NUS, Serial, WireGuard)

`pebble_ui.pex` integrates with BTGW's Pipe Protocol v2 bus (see [PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)). Clients on any pipe subscribe to `pebble_ui` events via `sys.sub` and invoke `pui.*` JSON-RPC operations.

#### Registered JSON-RPC Operations (`K_PUI_OPS`)

`pebble_ui_app.c` registers up to **17 `pui.*` operations** via `pex_bus_op()`. The first 11 core operations are ordered first so sibling drivers still fit on builds with `BUS_OPS=32`; the remaining 6 extended operations register when `BUS_OPS >= 40` (e.g. `BUS_OPS=64`):

| # | Op | Tier | Direction / Caller | Purpose & Key Params |
|---|---|---|---|---|
| 1 | `pui.status` | Core | Watch / Web / CLI | Returns protocol version, BLE link/MTU/counters, mount/screen/widget/icon counts, `tree_rev`, active path, cache hit/miss stats, and latest `watch` diagnostics. |
| 2 | `pui.mount` | Core | PEX / Lua / Web | Mounts or updates a Root Tree (`"/"`) entry (`id`, `title`, `sub?`, `path?`, `icon?`, `badge?`, `bc?`). Emits `pui.tree`. |
| 3 | `pui.unmount` | Core | PEX / Lua / Web | Removes a Root Tree entry (`id`) and releases all widgets owned by `mod == id`. Emits `pui.tree`. |
| 4 | `pui.screen` | Core | PEX / Lua / Web | Registers/updates a screen (`path`, `s`, `v?`), updates values only (`path`, `v` — emits `pui.patch` if active), or deletes (`path`, `remove:true`). Emits `pui.replace` if schema changes while actively viewed. |
| 5 | `pui.widget` | Core | PEX / Lua / Web | Registers/updates a relocatable Home Deck widget (`mod`, `wid`, `title?`, `size?`, `icon?`, `target?`, `s`, `v?`), updates values only (`mod`, `wid`, `v` — emits `pui.patch` if pinned on active Home), or deletes (`remove:true`). |
| 6 | `pui.home` | Core | Watch / Web | Activates Home Deck view and returns the ordered deck (`deck`, `items`) with optional cache-hit elision via `have`. Budgeted to stay `< 948 B` for BLE/AppMessage. |
| 7 | `pui.open` | Core | Watch / Web | Opens `path` (default `"/"`) with optional client schema hash `have`. Returns `hit:true` (values only) or `hit:false` (full `s` + `v`). Triggers SD session refresh on `/meter/m_<k>/sessions`. |
| 8 | `pui.act` | Core | Watch / Web | Dispatches a user interaction (`path`, `id`, optional `act`, `val`, `ok`). Handles watch diagnostics (`/sys`, `id:99`), built-in meter actions (`id:20..25`, `30..39`, `91`), or forwards `/<mod>/...` to sibling `<mod>.pui_act`. |
| 9 | `pui.home_set` | Core | Watch / Web | Replaces the custom Home Deck order (`deck: [["mod","wid"], ...]`). Passing `deck: []` restores automatic attached-only mode. Persists to `cfg/pui_home.json` and emits `pui.tree`. |
| 10 | `pui.widgets` | Core | Watch / Web | Lists the catalog of all currently registered widgets (`mod`, `wid`, `title`, `target`, `icon`, `hash`) for the watch "Add Widget" picker and web manager. |
| 11 | `pui.toast` | Core | PEX / Lua / Web | Emits a `pui.toast` notification event (`{"t"|"text":..., "c"?:..., "ms"?:...}`). |
| 12 | `pui.replace` | Extended | PEX / Lua / Web | Same schema update semantics as `pui.screen`, plus unconditionally emits `pui.replace` to hot-swap the layout on connected clients in place. |
| 13 | `pui.icons` | Extended | Watch / Web | Batch-fetches custom 24×24 1-bit icons by hash (`hashes: [u32, ...]`; if omitted, returns all registered custom icons). |
| 14 | `pui.icon` | Extended | PEX / Lua / Web | Registers a custom 1-bit icon (`w` default 24, `h_px` default 24, `d` base64 1-bit MSB-first data) and returns its FNV-1a hash `{"h": <u32>}`. |
| 15 | `pui.close` | Extended | Watch / Web | Clears `active_path` (if matching `path` or omitted) and `home_active` to stop per-screen patch streaming. |
| 16 | `pui.patch` | Extended | PEX / Lua / Web | Emits an explicit differential `pui.patch` event directly to subscribed pipes and the active BLE watch. |
| 17 | `pui.vibe` | Extended | PEX / Lua / Web | Emits a `pui.vibe` haptic feedback event (`{"pat"|"p"|"pattern": "short"|"double"|"long"}`). |

> **Direct BLE channel compatibility ops**: When frames arrive over the dedicated BLE PUI GATT channel (`pui_core_handle_rpc_frame`), `pebble_ui` also handles `sys.sub` (returning `{"proto":2,"pui":true}`) and `sys.ping` (returning `{"rev":<tree_rev>}`) locally without requiring the full Pipe v2 WebSocket dispatcher.

#### Declared Pipe Protocol v2 Event Topics (`K_PUI_EVENTS`)

Registered via `pex_bus_declare_events()` in `pebble_ui_app.c`:

| Topic | Rate Class | Payload Shape | Description |
|---|---|---|---|
| `pui.patch` | `PEX_EV_HIGH` | `{"p":"<path>" \| "w":["<mod>","<wid>"], "t"?:..., "b"?:..., "r"?:..., "g"?:..., "y"?:..., "a"?:..., "gm"?:..., "gage"?:..., "gstr"?:..., "gtot"?:...}` | Differential live telemetry, graph append/window replace, Y-line, or alert updates. Subject to Pipe v2 `min_interval_ms` throttling. |
| `pui.tree` | `PEX_EV_STATE` | `{"rev": <u32>}` | Emitted whenever mounts, widgets, or Home Deck order change (device attach/detach, `pui.mount`/`pui.unmount`/`pui.home_set`). Watch re-fetches Home or `"/"` if open. |
| `pui.replace` | `PEX_EV_STATE` | `{"path":"<path>","hash":<u32>,"s":{...},"v":{...}}` | Hot-replaces a screen's manifest and values in place without closing the watch window. |
| `pui.modal` | `PEX_EV_STATE` | `{"kind":"adjust"\|"confirm", ...}` | Pushes an interactive numeric/preset/timer adjuster or confirmation dialog onto the watch. |
| `pui.toast` | `PEX_EV_STATE` | `{"t"\|"text":"...", "c"?:<gcolor8>, "ms"?:<u16>}` | Displays a temporary floating banner at the bottom of the watch screen (default `2000 ms`, clamped `400..10000 ms`). |
| `pui.vibe` | `PEX_EV_STATE` | `{"pat"\|"p"\|"pattern":"short"\|"double"\|"long"}` | Triggers a Pebble vibration pattern. |
| `pui.status` | `PEX_EV_STATE` | `{"ble_connected":true\|false}` or `{"watch":{...}}` | Emitted on direct BLE peer connect/disconnect and whenever a watch telemetry diagnostic report arrives. |

#### Browser PEX UI Connection (`js/pexui/pebble_ui/index.js`)

`pebble_ui_app.c` registers the web window via:

```c
pex_ui_register("pebble_ui", "Pebble UI", "js/pexui/pebble_ui/index.js");
```

The browser module uses zero external imports, consumes BTGW's boot-loaded `app.ui` shell over whatever pipe is active (LAN `/ws`, WireGuard, mDNS peer proxy, BLE NUS, or Web Serial), subscribes to `pui.patch`, `pui.tree`, `pui.modal`, `pui.toast`, `pui.vibe`, and `pui.status` (plus any live telemetry topics bound in the visual layout builder), renders a hardware-accurate interactive watch preview, and saves/loads/hot-pushes `cfg/pui_layout.json` (see [Section 4](#4-configuration--browser-ui-builder)).

---

### 2.2 Direct BLE Peripheral GATT Service (Watch ↔ BTGW)

When BTGW's BLE peripheral role is enabled (`PEX_BT_PERIPH_ENABLED`), `pebble_ui` registers a dedicated 128-bit GATT service via BTGW's composable GATT server (`pex_gatt_begin` / `pex_gatt_service` / `pex_gatt_characteristic` / `pex_gatt_commit`).

#### 128-Bit GATT Service & Characteristic UUIDs

Notice the embedded ASCII tag `5055-4900` (`"PUI\0"`) in the service base UUID:

| Role | Symbol | 128-Bit UUID (RFC 4122 BE) | GATT Properties | Access / Notes |
|---|---|---|---|---|
| **Service** | `PUI_SVC_UUID` | `b7600001-5055-4900-8000-00805f9b34fb` | Primary Service | Advertised via `pex_gatt_advertise_service(PUI_SVC_UUID, 1)`. On-air LE bytes: `fb 34 9b 5f 80 00 00 80 00 49 55 50 01 00 60 b7`. |
| **Watch → BTGW** | `PUI_TO_GW_UUID` | `b7600002-5055-4900-8000-00805f9b34fb` | `0x04 \| 0x08` (Write Without Response \| Write) | Unauthenticated. Receives length-prefixed JSON-RPC request chunks from the watch. |
| **BTGW → Watch** | `PUI_TO_WATCH_UUID` | `b7600003-5055-4900-8000-00805f9b34fb` | `0x10 \| 0x20` (Notify \| Indicate) | Unauthenticated. Delivers length-prefixed JSON-RPC replies and `{"evt":...}` pushes. |
| **Capabilities** | `PUI_CAPS_UUID` | `b7600004-5055-4900-8000-00805f9b34fb` | `0x02` (Read) | Unauthenticated. Dynamic read callback returns `{"pui":1,"max":1024,"rev":<tree_rev>}`. |

All three characteristics permit **open, unauthenticated access** to match `OrlovSA/PebbleOS` `wristla/ble-central`, which connects unencrypted.

*(For reference, the Pebble watchapp itself uses app UUID `b760a1e4-5055-4901-8b76-005055497631` in `pebble/package.json`.)*

#### Reliable Channel Framing & ATT MTU Chunking (`pui_chan`)

The wire framing on `PUI_TO_GW` and `PUI_TO_WATCH` matches PebbleOS `wristla/ble-central`'s native `ble_central_channel_open_with_max_length()` contract:

```text
Message Frame (2 + N bytes, 1 <= N <= 1024):
┌──────────────┬──────────────┬───────────────────────────────────────┐
│ len_hi (u8)  │ len_lo (u8)  │ UTF-8 JSON payload (N bytes, no NUL)  │
└──────────────┴──────────────┴───────────────────────────────────────┘
  └── uint16 big-endian length (1..1024)

Split across BLE GATT Writes / Indications / Notifications:
  chunk_max = clamp(ATT_MTU, 23, 247) - 3   →  20 .. 244 bytes/chunk
  Default ATT_MTU = 23                      →  20 bytes/chunk
```

Framing & flow-control rules (`pex/modules/pebble_ui/pui_chan.c` & `pebble_ui_app.c`):

1. **RX reassembly (`PUI_TO_GW`)**: Incoming write chunks are streamed into a 2-byte big-endian length header followed by `mlen` payload bytes (`1..1024`). If `mlen == 0` or `mlen > 1024`, `rx_errors` increments and the parser resets. Multiple small frames packed in a single write chunk are supported.
2. **TX queue & pacing (`PUI_TO_WATCH`)**:
   - Outbound queue holds `PUI_CHAN_TX_SLOTS = 4` complete frames (each up to `2 + 1024` bytes).
   - **Indicate mode (`s_sub_mode == 2`, used by `ble_central_channel`)**: Sends one `chunk_max`-byte indication and waits for `PEX_BT_LOCAL_IND_DONE` before advancing. If `pex_gatt_indicate` returns a transient error (`< 0`), a `15 ms` retry timer (`on_tx_retry`) re-kicks TX. A **5-second watchdog** in `on_tick` aborts and drops a stuck in-flight indication if no `IND_DONE` arrives.
   - **Notify mode (`s_sub_mode == 1`)**: Sends each chunk via `pex_gatt_notify` and immediately advances (`pui_chan_on_tx_done(0)`), retrying in `15 ms` on transient congestion.
3. **Patch backpressure**: In `on_core_emit()`, unsolicited `pui.patch` frames are dropped whenever `s_chan.tx_count >= 2` so 1 Hz telemetry never queues ahead of interactive RPC responses (`pui.open`, `pui.act`, `pui.icons`).

#### Dual Connection Roles (BLE Central vs. BLE Peripheral / Companion Relay)

The watchapp (`pebble/src/c/pui_transport.c`) supports two seamless transports controlled by the persisted preference `xport_pref` (`0 = Auto`, `1 = BLE`, `2 = AppMessage`):

| Mode | Watch Role | BTGW Role | Platforms | Wire Path & Handshake |
|---|---|---|---|---|
| **Scenario 1: Direct BLE** (`PUI_XPORT_BLE`) | **BLE Central** (`wristla/ble-central` API, FW `>= 4.48`) | **BLE Peripheral** (Composable GATT Server) | Emery, Gabbro, Flint (`PUI_HAS_BLE_CENTRAL = 1`) | No phone required. Watch scans `4 s` for connectable adverts containing `PUI_SVC_UUID` (AD types `0x06`/`0x07`) or GAP name prefix `BTGW`/`btgw` while pausing PKJS (`PUI_CTL: "pause"`), connects (`5 s` timeout), opens `ble_central_channel_open_with_max_length(&PUI_SVC_UUID, &PUI_TO_GW, &PUI_TO_WATCH, 1024)`, then sends `sys.sub` (`core: []`, `burst: 4`). On 128 KB platforms (Emery, Gabbro), persists up to `6` saved boards + per-board cached root device lists with Unified `"All Boards"` Root and automatic BLE board switching. |
| **Scenario 2: Companion Relay** (`PUI_XPORT_APPMESSAGE`) | **BLE Peripheral** (Standard Pebble AppMessage / PPoGATT to phone) | **Pipe v2 Server** (`/api/op` + focused `/ws` over LAN / WireGuard) | All platforms: Basalt, Chalk, Diorite, Emery, Flint, Gabbro (stock PebbleOS) | Watch opens AppMessage (`inbox <= 1024 B`, `outbox <= 320 B`) using keys `PUI_MSG`, `PUI_STATE`, `PUI_CFG_HOST`, `PUI_CTL`, `PUI_CFG_MODE`. Companion PKJS (`pebble/src/pkjs/`) aggregates `1..N` boards over WireGuard VPN with stateless HTTP polling and a single on-demand focused `/ws`. See **[PUI_PKJS_VPN.md](PUI_PKJS_VPN.md)** for full multi-board namespacing, coexistence, and battery/bandwidth specs. |

In **`Auto` mode** (default), the watch tries Scenario 1 first with a fast `4 s` BLE scan; if no BTGW is found (or BLE is unsupported/fails after 1 quick retry), it automatically fails over to Scenario 2 and sends `PUI_CTL: "resume"`. If `ble_central_open()` returns `BLECentralStatusNoConsent`, the watch displays `PERM` (`Allow BLE access`) and retries when `session_free` fires. For full multi-board WireGuard VPN aggregation, focus leases (`stream: false`, `ttl_s`), and radio duty-cycling, see **[docs/PUI_PKJS_VPN.md](PUI_PKJS_VPN.md)**.

#### Advertisement Lifecycle & Multi-Link Considerations

- **Registration lifecycle**: `pebble_ui` registers its GATT service on `PEX_APP_RUN` if `PEX_BT_PERIPH_ENABLED` is already set, or lazily upon receiving `PEX_BT_PERIPH_STATE` with `PEX_BT_PERIPH_ENABLED`. If peripheral mode is disabled or `pebble_ui` stops (`PEX_APP_STOP` / `PEX_DEINIT`), it calls `pex_gatt_reset()`, clearing its GATT attributes and advertising slot.
- **Layer-3 composable advertising (`src/bt/le/peripheral.c`)**: BTGW's advertising scheduler packs GAP Flags + Device Name + enabled 128-bit service UUIDs (MCUmgr SMP `8d53dc1d-...`, Nordic UART `6e400001-...`, and up to `ADV_SVC_MAX = 8` PEX-registered service UUIDs including `PUI_SVC_UUID`). Because a 31-byte legacy ADV packet fits one 128-bit UUID at a time, BTGW rotates cleanly across advertised 128-bit UUIDs every **1.5 seconds** (`ADV_ROTATE_MS = 1500`).
- **Discovery policy gating**: Advertising obeys BTGW's peripheral discovery policy (`never | always | wifi | wireguard | recent_boot`; default `recent_boot` = 5 minutes after boot). To allow a Pebble watch to reconnect at any time without rebooting, configure the board's BLE peripheral discovery mode to `always` (or `wifi`/`wireguard`).
- **Multi-link sharing**: BTGW shares its BLE link pool (`CONFIG_BT_MAX_LINKS = 4` by default) across concurrent Central connections (e.g. Anker SOLIX C1000, Anker Prime 160W) and Peripheral connections (e.g. Pebble Watch, phone BLE NUS). `pebble_ui` tracks one active watch peer (`s_peer_addr`, `s_sub_mode`) at a time and updates `s_chan.mtu` via `pex_bt_mtu()` on both `PEX_BT_LINK_UP` and `PEX_BT_LOCAL_SUB`.

---

## 3. Wire Protocol & Message Reference

### 3.1 Session Handshake & Capability Exchange

1. *(Optional, BLE Central)* Read `PUI_CAPS_UUID` (`b7600004-...`) to inspect protocol version, max frame size, and current tree revision:
   ```json
   {"pui":1,"max":1024,"rev":3}
   ```
2. **Pipe v2 subscription handshake** (sent immediately upon BLE channel open or PKJS `PUI_STATE: "connected"`):
   ```json
   {"id":1,"op":"sys.sub","params":{"mode":"replace","core":["sys","pex_meta"],"pex":{"pebble_ui":"*"},"min_interval_ms":1000}}
   ```
   Receiving the matching `{"id":1,"ok":true,...}` reply transitions the watch transport state from `SYNC` (`PUI_LINK_SUBSCRIBING`) to `LIVE` (`PUI_LINK_READY`).
3. **Initial view load**: On entering `READY`, the watch sends `pui.home` (if on Home Deck) or re-sends `pui.open` for `s_nav.want_path` (if reconnecting while on a screen).

### 3.2 Schema & UI-Tree Manifests with Hash Caching

BTGW hashes every screen and widget schema using **32-bit FNV-1a** (`offset = 2166136261`, `prime = 16777619`; server values `< 256` are shifted by `+256` so `0..255` remain reserved).

#### Opening Screens (`pui.open`)

**Request:**
```json
{"id":4,"op":"pui.open","params":{"path":"/meter/m_0","have":3184920112}}
```
- If the watch already cached the schema locally, it renders an **instant preview** before sending `pui.open` and passes the cached hash in `have` (`0` on cold miss).
- **Cache Hit** (`have == sc->hash`): BTGW omits `"s"` and returns only dynamic values `"v"`:
  ```json
  {"id":4,"ok":true,"result":{"hit":true,"path":"/meter/m_0","hash":3184920112,"v":{"t":[[0,"KM003C"],[1,"20.02V 1.85A"]],"gm":3,"gage":0,"gstr":1,"gtot":640,"g":[[2,0,"...",1],[2,1,"...",1]]}}}
  ```
- **Cache Miss** (`have == 0` or `have != sc->hash`): BTGW returns `"hit":false` with the full manifest `"s"` and `"v"`:
  ```json
  {"id":4,"ok":true,"result":{"hit":false,"path":"/sys","hash":2819401123,"s":{"kind":"canvas","title":"System","btn":{"sel":"/"},"el":[...]},"v":{...}}}
  ```
- **Root Menu (`path: "/"`)**: Built dynamically from all active `mounts[]` slots (`kind: "menu"`, `title: "BTGW Root"`, `icon_mode: "left"`), hashed on the fly, and supports identical `have` cache-hit checking.

#### Loading the Home Deck (`pui.home`)

**Request** (watch sends display geometry, color/round capabilities, cached hash, and optional local pins; browser/cached clients may also pass per-widget `have: [["mod","wid",hash], ...]`):
```json
{"id":2,"op":"pui.home","params":{"w":200,"h":228,"round":0,"color":1,"have":0}}
```

**Response:**
```json
{
  "id": 2, "ok": true,
  "result": {
    "deck": [["meter","m_0"], ["anker","c1000_0"]],
    "items": [
      {
        "mod": "meter", "wid": "m_0", "title": "KM003C", "target": "/meter/m_0",
        "icon": 1, "hash": 1948271625,
        "s": {"el":[{"type":"graph","series":[{"st":2,"c":240},{"st":3,"d":50,"fill":1,"c":207,"fc":199}]}]},
        "v": {"t":[[0,"20.02V 1.85A"],[1,"10m40s"],[2,"12.4Wh",252]],"g":[[1,0,"...",1],[1,1,"...",1]]}
      }
    ]
  }
}
```
When `have` contains a matching `["mod","wid",hash]` tuple, that item returns `"hit":true,"hash":<h>` and omits `"s"`.

**3-Pass Frame Budgeter (`pui_core.c`)**: To guarantee valid, untruncated JSON inside the 1024-byte BLE/AppMessage limit even when 4+ devices are attached simultaneously:
1. **Pass 1**: Full schemas + 10-point mini-graph sparklines if total `<= 920 B`.
2. **Pass 2**: Strips `,"g":[...]` sparklines from cold-boot `v` (filled on the next 1 Hz tick) if total `<= 948 B`.
3. **Pass 3**: Hard-budgeted (`<= 948 B`) fallback omitting schemas on overflow items while keeping valid JSON.

#### Watch-Side 2-Tier Cache (`pui_cache.c`)

| Cache | Tier 1 (RAM LRU) | Tier 2 (Pebble Persist Flash) | Persist Keys |
|---|---|---|---|
| **Schemas** | `4 × 640 B` (Emery/Gabbro) / `1 × 520 B` (others) | `6 × 250 B` (compact schemas `<= 240 B`, direct-mapped by `fnv1a(path) % 6`) | `0x2000..0x2005` |
| **Icons** | `8 × 72 B` (Emery/Gabbro) / `4 × 72 B` (others) | `16 × 76 B` (`hash` + `72 B` bitmap, direct-mapped by `hash % 16`) | `0x1000..0x100F` |
| **Settings** | In-memory `pui_settings_t` | Transport pref, last BLE target MAC/addr type/name | `0x0001` |
| **Home Pins** | In-memory `pui_home_pins_t` | Up to `8` pinned `"mod/wid"` strings | `0x0002` |

#### Screen Manifest Kinds & Elements

1. **Menu Screen (`"kind": "menu"`)**:
   - Top-level fields: `title` (`t`), `icon_mode?`, `rows: [...]`
   - Row object fields: `id` (int or string), `t`/`title`, `s`/`sub`, `b`/`badge`, `bc` (badge GColor8), `c` (icon GColor8), `icon` (`0`=none, `1..255`=built-in, `>=256`=custom hash; or legacy `ic`/`ih`), `open`/`to` (navigate to path on short `SELECT`), `act` (invoke `pui.act` on short `SELECT`), `lopen`/`lo` (navigate to path on long-press `SELECT`), `lact`/`la` (invoke `pui.act` with `act: "long"` on long-press `SELECT`), `dis` (disabled bool), `toggle` (bool).
2. **Canvas Screen (`"kind": "canvas"`)**:
   - Top-level fields: `title`, `bg` (GColor8), `btn: {"sel":..., "up":..., "dn":..., "lsel":...}` (each value starting with `"/"` opens a screen; otherwise invokes `pui.act`), `el` (or `els`/`elements`).
   - Element types (`type` / `k`):
     - `header` (`hdr`): colored top status bar (`bg`, `fg`/`c`, `t`, right badge `v`).
     - `text` (`txt`): styled label (`font`: `"sm"`/`"md"`/`"lg"`/`"xl"`/`"num"` or `0..6`; `align`: `"l"`/`"c"`/`"r"` or `0..2`; `fg`/`c`).
     - `bar` / `radial`: rounded fill bar or radial ring (`radial:1` or `st:1`, `v`/`pct` `0..100`, `warn_lo`/`lo`, `warn_hi`/`hi`, `label`, `fg`/`c`).
     - `card`: 1-up or 2-up stat tile (`span:"half"` or `col:1|2`, `label`, `v`, `s`, `fg`/`c`, `bg`).
     - `graph`: interactive multi-series graph (see [Section 3.5](#35-interactive-graphing-protocol)).
     - `kv`: key-value row (`k`/`label`, `v`, `fg`/`c`).
     - `divider` (`div`): horizontal separator rule.
     - `footer` (`ftr`): bottom hint bar (`t`, `fg`/`c`).
     - `alert`: conditional banner (`show`/`vis`, `t`, `bg`/`c`; hidden by default when `t` is empty).
     - `button` (`btn`/`toggle`/`switch`): focusable action/toggle pill (`t`, `v`/`on`, `act`/`to`, `fg`/`c`).
3. **Home Deck Widget Styles**:
   - `PUI_WSTYLE_DEFAULT` (`0`): icon + title + value + sub/sub2 or compact 6 px bar.
   - `PUI_WSTYLE_HERO_BAR` (`1`): triggered by `{"type":"bar","hero":1}` (or `radial:1`) — large bold value + 9 px fill bar + status subline (used by Anker C1000 SoC).
   - `PUI_WSTYLE_HERO_VAL` (`2`): triggered by `{"type":"text","hero":1}` — large bold primary metric + full-width subline (used by Anker Prime 160W).
   - `PUI_WSTYLE_GRAPH` (`3`): triggered by `{"type":"graph",...}` — title/value + live 2-series mini-graph (`16` pts) + elapsed/Wh footer (used by USB meters).
4. **Colors (`GColor8`)**: Accepts 8-bit ARGB2222 integer (`0xC0 | (r2<<4) | (g2<<2) | b2`, e.g. `192`=black, `255`=white, `240`=red, `204`=green, `207`=cyan, `252`=yellow, `244`=orange, `199`=cobalt, `193`=oxford, `213`=darkgray, `234`=lightgray), `"#RRGGBB"` hex strings, or named colors (`black`, `white`, `red`, `green`, `blue`, `cyan`, `yellow`, `orange`, `amber`, `gray`, `lightgray`, `darkgray`, `cobalt`, `oxford`, `purple`, `magenta`). On 1-bit B&W platforms (Diorite/Flint), colors automatically quantize cleanly to black/white.

---

### 3.3 24×24 1-Bit Icon Caching

- **Built-in vector icons**: IDs `1..24` on the Pebble watchapp (bolt, battery, plug, USB, sun, thermometer, Wi-Fi, Bluetooth, gauge, graph, gear, warning, check, clock, bulb, chip, cloud, rain, wind, home, folder/menu, sliders, signal, star; extended `1..31` in the browser simulator). Rendered locally with zero wire traffic.
- **Custom 24×24 1-bit icons**: Raw 72-byte row-major MSB-first bitmaps (`3 bytes/row × 24 rows`, bit `0x80 >> (x & 7)` lit), base64-encoded (`96` ASCII chars) and identified by their 32-bit FNV-1a hash (`>= 256`).
  - Built-in server custom icons seeded in `pui_core.c`: `ico_pulse` (24×24 pulse-graph) and `ico_radio` (24×24 BTGW radio-node).
  - Modules register additional icons via `pui.icon {"w":24,"h_px":24,"d":"<96-char b64>"}` → `{"h":<hash>}`.
- **Lazy batch fetch on cache miss (zero re-fetch on hit)**:
  1. When drawing any row/widget/element with `icon >= 256`, `pui_draw_icon()` checks RAM LRU then Flash Persist (`0x1000 + (hash % 16)`).
  2. On hit, it blits immediately with zero network traffic.
  3. On miss, it draws a subtle rounded placeholder box, records the hash into a deduplicated missing queue (up to 8 hashes), and arms a `40 ms` debounce timer.
  4. The timer sends a single batched RPC:
     ```json
     {"id":7,"op":"pui.icons","params":{"hashes":[2941827361,3819204412]}}
     ```
  5. BTGW replies:
     ```json
     {"id":7,"ok":true,"result":{"icons":[{"h":2941827361,"w":24,"h_px":24,"fmt":"1b","d":"<base64>"}]}}
     ```
  6. The watch decodes each 72-byte bitmap into RAM LRU + Flash Persist and redraws the active screen.

---

### 3.4 Live Telemetry Patches (`pui.patch` & `v` Payloads)

Live updates arrive either inside an unsolicited `{"evt":"pui.patch","data":{...}}` frame, inside `pui.open` / `pui.home` `"v"` objects, or inside a `pui.act` reply's `"patch"` object.

#### Target Filter

- Screen patch: `"p": "<path>"` (ignored if the watch is currently displaying a different screen).
- Home Deck widget patch: `"w": ["<mod>", "<wid>"]` (updates the matching pinned widget on Home).

#### Canonical Compact Tuple Operators

| Key | Tuple Format | Semantics |
|---|---|---|
| **`t`** | `[[el_id, text, col_or_sub?, sub?], ...]` | **Text / Header / Card / KV / Button / Footer**: Sets `el->t` (or `el->v` for `card`, `kv`, and labeled `button`, auto-updating `ON`/`OFF` toggle flag). If arg 3 is a number, sets color (for `header`, updates `bg_color` if `!= 255`); if string, sets `sub` (`el->v` for `header`, `el->s` otherwise). On Home widgets: `el_id=0` sets primary `val` (+ optional color/sub), `el_id=1` sets `sub`, `el_id=2` sets `sub2` (+ optional `sub2_color`). |
| **`b`** | `[[el_id, pct, fg_col?, val_str?], ...]` | **Bar / Radial Gauge**: Updates fill percentage (`0..100`), optional fill GColor8, and optional display label string (e.g. `"82%"`). |
| **`r`** | `[[row_idx, sub, badge?, badge_col?], ...]` | **Menu Row**: Updates row `row_idx` subtitle, optional right-hand badge text, and optional badge GColor8. |
| **`g`** | `[[el_id, series_idx, b64_pts, replace_flag?], ...]` | **Graph Append / Replace**: Base64-decodes `uint8_t` quantized samples (`0..255`, `0`=bottom, `255`=top) for `series_idx` (`0..4`). `replace_flag` omitted or `0` = append (shifting ring buffer when full); `replace_flag: 1` = replace series buffer (empty string + `replace_flag: 1` clears series). Paired with optional window/scale/style keys: `gm` (5-bit series mask), `gage` (right-edge age in raw samples), `gstr` (stride), `gtot` (total server history samples), `gview` (visible sample count), `gpan` (explicit pan offset), `ymin`/`ymax` (axis labels), `gsep` (`0`=shared Y-axis, `1`=separate per-channel Y-axes), `gy` (`[d_min, d_max]` shared Y-axis display range), `gq` (`[q_min, q_max]` shared quantization domain), `gsy` (`[[si, d_min, d_max, q_min?, q_max?], ...]` per-series Y-axis scale/domain updates), `gss` (`[[si, style, color, dash?, fill?, fill_col?], ...]` per-series line/dot pattern and color overrides). |
| **`y`** | `[[el_id, line_id, y_u8, style?, col?, lbl?, ax?, [on,gap]?], ...]` | **Dynamic Y-Axis Reference Line**: `line_id` (`0..7`). If `y_u8` is `0..254`, adds or moves the horizontal reference line (`style`: `1`/`2`=solid, `3`=dashed default `[4,3]`, `4`=dotted `[1,2]`; `col`=GColor8; `lbl`=edge label; `ax`=non-zero right-aligned; `[on,gap]`=custom dash interval). If **`y_u8 >= 255`**, **removes** the reference line. |
| **`a`** | `[[el_id, vis_0_1, text?, bg_col?], ...]` | **Conditional Alert Banner**: Shows (`vis=1`) or hides (`vis=0`) alert element `el_id`, optionally updating banner text and background GColor8. |

**Example 1 Hz live meter patch:**
```json
{"evt":"pui.patch","data":{"p":"/meter/m_0","t":[[1,"20.02V 1.85A",255]],"gtot":641,"g":[[2,0,"sg=="],[2,1,"Xg=="]]}}
```

**Example C1000 graph patch with dynamic Y-line and conditional alert:**
```json
{"p":"/anker/c1000_0/graph","t":[[1,"In 350W Out 120W",255]],"y":[[2,0,152,3,207,"1100W",1,[4,3]]],"a":[[3,0,"",240]]}
```

*(Note: Emery/Gabbro and the browser simulator also accept extended object/map forms in `pui.patch` / `v`, such as `{"ops":[...]}` and `{"<id>": value}`.)*

---

### 3.5 Interactive Graphing Protocol

PUI v1 embeds a ForecasWatch2 / WarnWeather superset graph renderer (`pebble/src/c/pui_graph.c`) supporting up to **5 simultaneous overlaid series**, **4 shaded vertical bands**, **8 dynamic Y-axis reference lines**, and **interactive timescale zoom, pan, and historical SD browsing**.

#### Graph Schema & Styling Codes

| Field | Description |
|---|---|
| `box` | Either `{"h_pct": 10..100}` (auto-width percentage of screen height, default `45`) or normalized `{"x":0..1000,"y":0..1000,"w":0..1000,"h":0..1000}`. |
| `grid` | `{"c": <gcolor8>, "d": [on, gap] \| u8, "nx": 4, "ny": 3}`. |
| `bands` | Up to 4 vertical shaded bands: `[[x0_pct, x1_pct, fill, color], ...]` or `{"x0":0..1000,"x1":0..1000,"f":fill,"c":color}`. |
| `series` | Up to 5 series objects: `{"st": 1..8, "d": [on,gap] \| u8, "fill": 0..5, "c": <col>, "fc": <fill_col>, "u"?: "<unit>", "dec"?: 0..2, "tag"?: "<1-3ch>", "q"?: [q_min, q_max], "y"?: [d_min, d_max], "p64"?: "<b64>"}`. |
| `y_lines` | Up to 8 reference lines: `{"id":..., "y":0..254 \| "v":<raw>, "st":1..4, "d":[on,gap], "c":<col>, "lbl":"...", "ax":0\|1}`. |
| `sep_y`, `y_unit`, `y_dec`, `q`, `y` | Graph-level Y-axis scaling metadata: `sep_y: 0\|1` toggles shared Y-axis (default `0`) vs. separate per-channel Y-axes (`1`); `y_unit` & `y_dec` (`0..2` fixed-point decimals) format shared numeric Y-axis bounds; `q: [q_min, q_max]` sets the shared quantization domain and `y: [d_min, d_max]` sets the shared display range. |
| `nav`, `view`, `mask`, `dt`, `opt`, `tot` | Interactive controls: `nav:1` enables Zoom/Pan; `view` sets initial visible sample window (`8..128`); `mask` sets 5-bit visible series bitmask (default `0x1F`); `dt` sets ms per raw sample (e.g. `1000` for 1 Hz meters, `300000` for Prime 160W 5-min history); `opt` is the options menu path opened on Long-Select. |

**Series Style (`st`) & Fill Pattern (`fill`) Codes:**

| `st` | Style | `fill` | Area / Band Fill Pattern |
|---|---|---|---|
| `1` | 1 px solid line | `0` | None |
| `2` | 2 px solid line | `1` | 50% checkerboard (`(x + y) & 1 == 0`) |
| `3` | Custom dashed line (`d = (on<<4) \| gap`) | `2` | 25% checkerboard (`(x & 1) == 0 && (y & 1) == 0`) |
| `4` | Dotted line (1 px on / 2 px gap) | `3` | Diagonal hatch (`((x + y) & 3) == 0`) |
| `5` | Scatter dots (3×3 markers) | `4` | Vertical hatch (`(x & 1) == 0`) |
| `6` | 1 px solid line + 3×3 markers | `5` | Solid color (auto-falls back to 50% checker on 1-bit B&W) |
| `7` | Vertical histogram bars | | |
| `8` | Step curve | | |

#### On-Watch Zoom, Pan, Follow-Live & Channel Controls

| Input | Physical Buttons | Touchscreen (`PBL_TOUCH`, e.g. Gabbro) |
|---|---|---|
| **Switch ZOOM ↔ PAN** | Short `SELECT` | Tap plot area |
| **Zoom In / Out** | `UP` / `DOWN` in `ZOOM` mode (repeating `80 ms`, 2× acceleration after 8 hold ticks) | Vertical drag (`PanAxis_Vertical`) |
| **Pan Older / Newer** | `UP` / `DOWN` in `PAN` mode (repeating `80 ms`, 2× acceleration) | Horizontal drag (`PanAxis_Horizontal`) |
| **Jump to LIVE** | Press `DOWN` while at `pan_offset == 0` and `buf_end_age > 0` | Tap top-right HUD pill (`-Xm >LIVE`) or drag right past edge (`overshoot < -15 px`) |
| **Graph Options (Channels / Follow Live / SD Captures)** | `LONG-SELECT` (`900 ms`) — saves current viewport and opens `opt_path` | Tap bottom footer bar (`y >= h - 28`) |
| **Back** | `BACK` | Tap top header bar (`y < 36`) |

#### Preemptive Batched Lookahead Windowing (`pui.act`, `id: 91`)

When zooming out past the local buffer span, zooming back in to a finer resolution, or panning near either edge of the cached buffer (`left_runway <= trig` or `pan_offset <= trig`), the watch sends a **single compact `pui.act`** (`id: 91`, `act: "view"`) with a 24-bit bit-packed integer `val`:

```text
Bit:  23   22   21..20   19..17             16..0
     ┌───┬────┬────────┬────────┬───────────────────────────┐
     │ 1 │hold│  dir   │ scode  │        req_end_age        │
     └───┴────┴────────┴────────┴───────────────────────────┘
       │   │      │        │                  └── 17-bit age behind LIVE (0..131,071 raw samples)
       │   │      │        └── 3-bit stride index into {1, 2, 4, 10, 30, 60, 300}
       │   │      └── 2-bit direction: 0 = zoom/neutral, 1 = pan older, 2 = pan newer
       │   └── 1 = continuous hold (server adds ±16 * stride lookahead bias)
       └── 1 = v2 extended encoding (bit 23 = 0 is legacy v1: 14-bit age, 2-bit stride {1,2,4,8}, 2-bit dir, bit 18 hold)
```

**Lookahead & Zero-Jump Stitch Behavior:**
1. **In-flight coalescing**: At most one window fetch is in flight at a time (`g_inflight`, `1.8 s` guard). Further user steps set `g_pending_refetch` and immediately chain the next fetch when the reply arrives; a `240 ms` settle timer (`graph_schedule_sync`) ensures the final resting viewport always fetches exact resolution.
2. **Adaptive points per channel** (`graph_pts_per_ch`): To stay within the 1024-byte frame budget, BTGW scales points per channel by the active channel mask count (`<=2 ch → up to 80 pts`, `3 ch → 56 pts`, `4 ch → 48 pts`, `5 ch → 40 pts`; cold `pui.open` uses `48/32/24/16`).
3. **Zero-jump viewport stitch**: When a replacement window (`replace_flag = 1` + `gage`/`gstr`) arrives, the watch recomputes `view_count` and `pan_offset` from `prev_abs_age` and `prev_abs_span` so the trace does not jump visually across stride transitions.
4. **Follow-Live sync**: While `buf_end_age == 0 && pan_offset == 0`, live 1 Hz samples append continuously; even when zoomed out (`stride > 1`), `live_accum` updates the rightmost point immediately and shifts the series every `stride` ticks. While paused in history (`buf_end_age > 0 || pan_offset > 0`), live ticks increment `buf_end_age` and `total_hist` without overwriting the pinned historical viewport.

#### Adjustable Y-Axis Scaling, Separate Per-Channel Y-Axes & Live Graph Preview

PUI v1 standardizes adjustable Y-axis scaling across **all** interactive graphs (USB meters, Anker SOLIX C1000, Anker Prime 160W, and future devices) so the watch app never requires device-specific code to configure scales:

1. **Two Y-Axis Modes (Overlaid Full-Height Plot)**:
   - **Default Shared Y-Axis (`sep_y: 0`, `gsep: 0`)**: All enabled channels share a single adjustable Y-axis range `[y_min, y_max]` (in fixed-point integer units scaled by `10^y_dec`) with left-edge min/max labels. On the main graph screen, short `SELECT` remains strictly the fast `ZOOM ↔ PAN` toggle.
   - **Separate Per-Channel Y-Axes (`sep_y: 1`, `gsep: 1`)**: Enabled channels remain **overlaid in the single full-height plot** (maximizing vertical pixels on small watch screens), while each channel `i` maps independently to its own adjustable `[d_min, d_max]` scale. The watch automatically renders **color-coded edge labels** (series #0 top-left/bottom-left, series #1 top-right/bottom-right below the HUD pill, series #2+ stacked cleanly on the left; prefixed with short `tag` on 1-bit B&W displays).
   - **Zero-Latency Watch Remapping**: Whenever a series' display range `[d_min, d_max]` differs from its quantization domain `[q_min, q_max]` (such as during live adjustment preview), the watch remaps each `uint8_t` sample locally in integer math:
     `val = q_min + (pt * (q_max - q_min) + 127) / 255`, then `y_norm = clamp(0..255, ((val - d_min) * 255) / (d_max - d_min))`.
     When committed to the backend, the server stores the new `[d_min, d_max]` and re-quantizes subsequent live samples and historical windows from full-precision raw storage (`uint16_t` mV/mA/10mW/W) for crisp full 8-bit precision across narrowed ranges.

2. **Canonical Graph Options & Scale Submenu Hierarchy**:
   - **Graph Options Menu (`opt_path`, opened via `LONG-SELECT` on graph)**:
     - **Channel rows (`0..N-1`)**:
       - Short `SELECT` (`act`): toggles channel visibility `ON` / `OFF` (always keeping `>= 1` channel enabled).
       - Long `SELECT` (`lopen` / `lo`): opens that channel's dedicated **Scale Options submenu** (e.g. `<base>/y0`..`<base>/y4`). Saving a per-channel scale automatically enables `Separate Y-Axes` if it was off.
     - Standard graph controls (`Follow Live`, details, SD captures, etc.).
     - **`Y-Axis Scale`** row (`open: "<base>/y"`): opens the shared Y-axis Scale Options submenu (for adjusting min/max in the default shared view).
     - **`Separate Y-Axes`** toggle row (at the **bottom** of the Graph Options page): toggles `sep_y` between `OFF` (shared axis) and `ON` (independent per-channel scales).
   - **Scale & Line Appearance Submenus (`<base>/y` for shared, `<base>/y<ch>` for per-channel)**:
     - **Shared Y-Axis Settings (`<base>/y`)**:
       - Row 0: **`Y Max`** — invokes `pui.act` returning a `kind: "graph_adjust"` modal (`bound: "max"`).
       - Row 1: **`Y Min`** — invokes `pui.act` returning a `kind: "graph_adjust"` modal (`bound: "min"`).
       - Rows 2..N+1: **`<Channel> Line`** (for each channel `0..N-1`, showing current color & pattern e.g. `Red · Solid 2px`) — opens `<base>/y<ch>` so **line color and dot pattern customization is directly reachable from Y-axis settings even while Y-axis scaling is shared (`sep_y: 0`)**.
       - Final row: **`Reset Default`** — restores default shared `[min, max]` and patches the submenu rows.
     - **Per-Channel Y-Axis Settings (`<base>/y<ch>`, opened via Long-Select on a channel row OR from `<base>/y`)**:
       - Row 0: **`Y Max`** — opens `kind: "graph_adjust"` (`bound: "max"`).
       - Row 1: **`Y Min`** — opens `kind: "graph_adjust"` (`bound: "min"`).
       - Row 2: **`Line Color`** — opens `kind: "graph_adjust"` (`bound: "color"`) to cycle curated high-contrast Pebble `GColor8` colors with live real-time graph preview (available even when `sep_y: 0`; saving does **not** force `sep_y: 1`).
       - Row 3: **`Line Style`** — opens `kind: "graph_adjust"` (`bound: "style"`) to cycle PUI line & dot patterns (`1`=Solid 1px, `2`=Solid 2px, `3`=Dashed, `4`=Dotted, `5`=Dots, `6`=Line+Dots, `7`=Bars, `8`=Step) with live real-time graph preview (available even when `sep_y: 0`; saving does **not** force `sep_y: 1`).
       - Row 4: **`Reset Default`** — restores default `[min, max]`, color, and line style for channel `ch`.

3. **Live Graph Preview Adjuster Modal (`kind: "graph_adjust"`)**:
   Instead of a numeric-only adjuster, Y-axis min/max adjustments use a dedicated **Live Graph Preview Modal** that shows the real graph data in real time while adjusting:
   ```json
   {
     "modal": {
       "kind": "graph_adjust",
       "path": "/meter/m_0/y0",
       "gpath": "/meter/m_0",
       "id": "max",
       "t": "VBUS Max",
       "ch": 0,
       "bound": "max",
       "sep": 1,
       "min": 0,
       "max": 500,
       "step": 5,
       "v": 280,
       "other": 0,
       "dec": 1,
       "unit": "V"
     }
   }
   ```
   | Field | Meaning |
   |---|---|
   | `kind` | `"graph_adjust"` |
   | `path`, `id` | Target `pui.act` path and ID invoked with `act: "set", val: <cur_val>` when the user presses `SELECT` to save. |
   | `gpath` | Graph screen path whose watch-side snapshot (`s_graph_snap`) is previewed using the **exact same viewport** (`view_count`, `pan_offset`, `stride`, `buf_end_age`, `series_mask`) active on the main graph screen. |
   | `t` / `title` | Clear adjustment label shown in the top banner alongside the live formatted value (e.g., `VBUS MAX: 20.0V`). |
   | `ch` | Series index (`0..4`) being adjusted, or `-1` for the shared Y-axis across all visible channels. |
   | `bound` | `"min"` (Y-axis minimum), `"max"` (Y-axis maximum), `"color"` (series `ch` `GColor8` line color), or `"style"` (series `ch` `st` `1..8` line/dot pattern). For `"min"`/`"max"`, the watch enforces `min <= other - step` and `max >= other + step`, and highlights the moving top/bottom edge on the graph. For `"color"`/`"style"`, the watch previews the live curve in the candidate color or dot/dash pattern in real time (using `presets` if supplied, or the built-in 10-color palette / styles `1..8`) without changing `sep_y`. |
   | `sep` | `0` (shared Y-axis preview) or `1` (separate per-channel Y-axes preview). |
   | `min`, `max`, `step`, `v`, `other` | Fixed-point integer adjustment bounds, step size, current value, and paired bound value (for `"color"`/`"style"`, `v` is the current `GColor8` byte or style code `1..8`, and optional `presets: [...]` selects the cycle order). |
   | `dec`, `unit` | Decimal places (`0..2`) and unit string (`"V"`, `"A"`, `"W"`, `""`) for formatting the top banner, `Was:` baseline, and live Y-axis edge labels. |

   - **Real-Time Live Data During Preview**: While the user is inside Graph Options, a Scale Submenu, or the `graph_adjust` preview modal, the backend continues streaming live 1 Hz `pui.patch` frames for `gpath` (when viewing live data). The watch applies incoming patches to its background `s_graph_snap` and redraws the preview graph immediately in real time.
   - **Save vs. Cancel & Return Flow**:
     - `UP` / `DOWN` (repeating `80 ms`, 2× acceleration on hold; vertical drag on touchscreens): adjusts the candidate value immediately with 0 ms preview redraw.
     - `SELECT`: commits the change via `pui.act(path, id, "set", val)`, updates the local graph snapshot in place, and pops back to the **Scale Options submenu** so the user can adjust another bound (`Y Min`/`Y Max`) immediately.
     - `BACK`: discards all unsaved edits (zero `pui.act` sent) and pops back to the **Scale Options submenu**.
     - From the Scale Options submenu, pressing `BACK` twice unwinds `Scale Submenu → Graph Options → Normal Graph View` (restoring the saved Zoom/Pan viewport with freshly quantized server data).

#### Live + SD-Card Historical Capture Browsing (USB Meters)

For each attached USB meter slot `k` (`0..3`), `pebble_ui` mounts four screens (plus dynamic Y-scale submenus) and one Home Deck widget:

| Path | Screen Kind | Purpose & Actions |
|---|---|---|
| `/meter/m_<k>` | `canvas` (graph) | Interactive 5-channel graph (`0`=VBUS `0..28V`, `1`=IBUS `0..5A`, `2`=CC1 `0..5V`, `3`=CC2 `0..5V`, `4`=Power `0..100W`; default `mask: 3` = VBUS+IBUS). Supports shared Y-axis (`sep_y: 0`, default `0..28`) and separate per-channel Y-axes (`sep_y: 1`), quantized from full-precision `uint16_t` mV/mA/10mW history. |
| `/meter/m_<k>/opts` | `menu` | Channel rows (`act: 20..24` short-press toggles ON/OFF keeping `>= 1` on; `lo: /meter/m_<k>/y0..y4` long-press opens per-channel Scale Submenu), Follow Live (`act: 25`), Meter Details (`open: /meter/m_<k>/info`), SD Captures (`open: /meter/m_<k>/sessions`), Y-Axis Scale (`open: /meter/m_<k>/y`), and Separate Y-Axes toggle (`act: 26`, at bottom). |
| `/meter/m_<k>/y`, `/meter/m_<k>/y0..y4` | `menu` (dynamic) | Shared or per-channel Scale Options submenu (`Y Max`, `Y Min`, `Reset Default`); selecting `Y Max` or `Y Min` returns a `kind: "graph_adjust"` live preview modal. |
| `/meter/m_<k>/info` | `canvas` | Live Energy (Wh), Power (W) & SPS, Charge (mAh), VBUS/IBUS, CC1/CC2, and total elapsed capture span. |
| `/meter/m_<k>/sessions` | `menu` | Row 0 (`act: 30`): **Live Capture**. Rows 1..6 (`act: 31..54`) + paginated `More Captures...` (`/sessions/p1..p3`): up to 24 archived SD captures for this meter's serial, ranked newest/most-relevant first, with background async MROL header probing (`SD_JOB_PROBE_SESS`) that patches exact durations into the menu live. |

**Tiered RAM + SD MROL Serving (`pebble_ui_app.c` & `pui_meter.c`):**
- On meter attach or session roll, `pebble_ui` queries `usb_meter.log_query` (`source:"ram", tier:"raw", fmt:1`) for the recent RAM tail and launches an async non-blocking SD backfill (`SD_JOB_BACKFILL_LIVE`) up to `1024 s` into its in-RAM ring.
- Requests within the `1024 s` RAM ring return **synchronously** inside the `pui.act` reply (`{"ok":true,"patch":{...}}`) with ~0 ms server latency.
- Requests older than RAM (or any archived SD capture) trigger `SD_JOB_FETCH_WINDOW` via non-blocking read-only `pex_fs_*` I/O against `sd:/meter_logs/<sanitized_serial>/<session_id><ext>`:
  - Tier selection (`pui_meter_pick_tier`): `stride_s >= 60` → `.m1m` (60 s buckets); `stride_s >= 10` → `.m10s` (10 s buckets); otherwise `.m1s` (1 s buckets).
  - Validates the 64-byte `MROL` v1 header (`magic = 0x4C4F524D`), seeks directly to `[rec_lo .. rec_hi]`, averages buckets into `n_out <= 80` points, and delivers the window asynchronously as a `pui.patch` event. Meanwhile `pui.act` immediately returns `{"ok":true,"loading":true}` so the watch displays `...` in the HUD (2 s timeout).

---

### 3.6 User Input, Actions, Modals & Watch Diagnostics

#### Action Requests & Responses (`pui.act`)

**Watch → BTGW:**
```json
{"id":12,"op":"pui.act","params":{"path":"/anker/c1000_0/inverter","id":101}}
```
Optional fields: `"act"` (e.g. `"tap"`, `"toggle"`, `"btn"`, `"set"`, `"confirm"`, `"view"`), `"val"` (int32 for adjusters or bit-packed graph window), `"ok"` (bool for confirm dialogs).

**Routing**: Built-in paths (`/sys` `id:99`, `/meter/m_<k>...`) are handled directly in `pui_core.c`. Any other path `/<mod>/...` extracts the first path segment `<mod>` and calls sibling `<mod>.pui_act` via `pex_bus_call()`.

**BTGW → Watch Action Result** (any combination of side effects may be returned inside `result`):
- `"toast"`: string or `{"t":"...", "c":<gcolor8>, "ms":<u16>}`
- `"vibe"`: `"short" | "double" | "long"` or `{"pat":"..."}`
- `"patch"`: inline `pui.patch` object applied immediately
- `"open"`: path string to push onto the navigation stack
- `"modal"`: interactive modal object (`kind: "adjust"` with `mode: "linear"|"presets"|"timer"`, `fmt: "num"|"dur_s"|"dur_min"`, `min`, `max`, `step`, `v`, `unit`, `presets: [...]`; `kind: "graph_adjust"` for live real-time graph Y-axis preview adjustment — see [Section 3.5](#35-interactive-graphing-protocol); or `kind: "confirm"` with `title`, `body`, `danger: true|false`)
- `"loading": true`: marks active graph as awaiting an async `pui.patch` window
- Full screen object (`rows`/`el`/`s`): hot-replaces the current screen

#### Navigation Stack & Stale-Open Guard

The watch maintains a `PUI_MAX_NAV_DEPTH = 6` navigation stack (`pui_nav_t`):
- `"/"` always anchors at depth 1; re-opening an existing ancestor unwinds cycles (`graph → opts → info → graph`).
- Only the `pui.open` reply matching `open_rpc_id` and `want_path` is accepted (`pui_nav_accept_open`), preventing out-of-order stale screens after rapid Back/Open presses.
- `pui.open` enforces a `4 s` timeout (`open_to`).

#### Watch-to-BTGW Latency & Error Diagnostics (`path: "/sys"`, `id: 99`)

The watch continuously collects RPC RTT, worst-case frame draw time, free heap, and transport/parser error counters, and reports them back to BTGW via `pui.act`:

```json
{
  "id": 42,
  "op": "pui.act",
  "params": {
    "path": "/sys", "id": 99,
    "ra": 48, "rx": 112, "rn": 14, "dm": 9, "hf": 41280,
    "ep": 0, "et": 0, "eto": 0, "tr": "ble", "err": ""
  }
}
```

| Field | Meaning |
|---|---|
| `ra`, `rx`, `rn` | Average RPC RTT (ms), max RPC RTT (ms), and sample count since last report (counters reset on send). |
| `dm` | Worst-case canvas/home frame draw time (ms) since last report. |
| `hf` | Watch free heap (`heap_bytes_free()`). |
| `ep`, `et`, `eto` | Cumulative parse+RX errors, TX errors, and timeout errors (`open_to` / `sd_timeout`). |
| `tr` | Active transport: `"ble"` (BLE Central) or `"am"` (AppMessage). |
| `err` | Last short error tag (up to 13 chars on watch): e.g. `ble_tx_err`, `ble_rx_err`, `ble_rx_ovf`, `ble_ch_cls`, `ble_disc`, `am_tx_fail`, `am_drop`, `tx_ovf`, `open_to`, `sd_timeout`, `rpc_err`, `parse_home`, `parse_scr`. |

**Reporting policy**:
- Periodic cadence: every **30 s** (`DIAG_PERIOD_MS`), only when `rn > 0` or an error counter changed.
- Urgent flush: **500 ms** after a new error, debounced to at most once every **5 s** (`DIAG_DEBOUNCE_MS`).
- Non-interference deferral: deferred by **2 s** (`DIAG_DEFER_MS`) while a graph fetch, button hold, or settle timer is active.
- Server handling (`on_watch_diag`): logs at `PEX_LOG_INFO` (elevated to `PEX_LOG_WARN` if any error count `> 0`, `last_err` is set, or `rtt_max_ms >= 800`), updates `pui.status.watch`, and emits `{"evt":"pui.status","data":{"watch":{...}}}`.

---

## 4. Configuration & Browser UI Builder

PUI v1 uses two distinct JSON configuration files on BTGW's flash filesystem:

### 4.1 Persisted Home Deck Order (`cfg/pui_home.json`)

Managed directly by `pebble_ui.pex` (`pebble_ui_app.c`):

- Written automatically on every `pui.home_set` call and loaded on `PEX_APP_RUN`.
- Format: JSON array of `["mod", "wid"]` tuples (up to `PUI_MAX_DECK = 8`):
  ```json
  [["meter","m_0"],["anker","c1000_0"],["anker","p160_1"]]
  ```
- Writing `[]` (via `pui.home_set {"deck":[]}`) clears custom ordering and restores automatic attached-only mode (showing all currently attached device widgets, or `["sys","status"]` when no devices are attached).
- Widgets pinned in `cfg/pui_home.json` that are currently detached are automatically filtered out of `pui.home` responses without deleting the saved preference.

### 4.2 Visual UI Builder Layout (`cfg/pui_layout.json`)

Managed by the browser PEX UI (`js/pexui/pebble_ui/index.js`):

- **Persistence**: `saveLayoutToBoard()` and `loadLayoutFromBoard()` read and write `cfg/pui_layout.json` in `512 B` base64 chunks using BTGW's `fs.write` (with `truncate: true` on offset `0`) and `fs.read` RPCs, plus local JSON import/export (`pui_layout.json`).
- **Faceplate Simulator**: Renders live watch previews across 5 Pebble targets (`emery` 200×228 color, `gabbro` 260×260 round color, `flint` 144×168 B&W, `basalt` 144×168 color, `chalk` 180×180 round color) with clickable watch buttons, live `pui.patch` / `pui.modal` / `pui.toast` handling, and inspector telemetry.
- **Layout Schema**:
  ```json
  {
    "version": 1,
    "name": "BTGW Pebble Layout",
    "deck": [["custom", "power_bar"]],
    "screens": [
      {
        "path": "/demo",
        "kind": "screen",
        "title": "Power Monitor",
        "bg": 192, "fg": 255,
        "elements": [
          {
            "id": "soc", "type": "bar", "label": "Battery", "pct": 82, "warn_lo": 20, "c": 204, "radial": true,
            "bind": {
              "topic": "profile.anker.telemetry", "field": "battery_pct",
              "scale": 1, "offset": 0, "unit": "%", "min": 0, "max": 100, "digits": 0
            }
          }
        ]
      }
    ],
    "widgets": [
      {
        "mod": "custom", "wid": "power_bar", "title": "Power Monitor",
        "size": "bar", "icon": 3, "target": "/demo",
        "elements": [ ... ]
      }
    ]
  }
  ```
- **Live Data-Source Bindings (`extractBoundValue`)**:
  - Any element (`text`, `bar`, `card`, `kv`, `row`, or individual `graph.series[i]`) can bind to a Pipe Protocol v2 event topic and dotted/indexed field path (e.g. `values[0]`, `battery_pct`, `temp_c`).
  - Applies linear scaling (`scaled = raw * scale + offset`), clamps percentage `0..100` and graph Y `0..254` against `[min, max]`, formats with `digits` and `unit`, and pushes live `pui.patch` updates.
  - Built-in presets cover `usb_meter.readout`, `profile.anker.telemetry`, `profile.pinecil.telemetry`, and `tel.sample`, and the builder also dynamically discovers additional event topics exposed by loaded PEX modules via `sys.services`.
- **Live Hot-Replacement (`pushLayoutLive()`)**:
  1. Compiles the layout via `compileLayoutToPui()` (assigning FNV-1a hashes to each screen and widget).
  2. Uploads every screen (`pui.screen`), every widget (`pui.widget`), and deck order (`pui.home_set`).
  3. Sends `pui.replace` for the active screen so connected watches hot-swap the UI immediately without rebooting or re-navigating.
  4. Rewires browser data-source subscriptions to stream live bound fields as `pui.patch` frames.
