# Web assets: features, packs and layouts

The web app is split into **features** (`web/features.json`). Each device
carries only the features its firmware can use, in one of two **layouts**:

| Layout | What is on the device | When |
|---|---|---|
| `pack` | `index.html`, `pack.json` (core), `p/<feature>.json` per feature, all `.gz` | LittleFS boards: few files, few blocks, few requests |
| `files` | the source tree as it is (`index.html`, `css/`, `js/...`), the chosen features only, plus a `features.json` naming them, all `.gz` | a PC, an SD card, or work in progress: one change is one small upload |

The page code is the same for both (`js/features.js`). Build either with:

```sh
node tools/make_pack.mjs --profile esp32c6-noble                 # packed, into web-dist/
node tools/make_pack.mjs --profile full --layout files           # separate files
node tools/make_pack.mjs --features files,pex,wifi --out /tmp/x  # ad hoc
node tools/make_pack.mjs --kconfig build/.config                 # from a firmware build
python3 tools/upload_fw_assets.py --base http://<board> --sync   # upload web-dist/*.gz
```

## Features

`web/features.json` lists, per feature: its files (every `js/` file is in
exactly one), the windows and Settings sections it adds, what it requires,
and `needs`, the `sys.info` modules/transports that make it useful. `kconfig`
names the symbols behind those modules (`src/api/ops.c` registers each op
module under one).

| Feature | Brings | Needs | ~gz |
|---|---|---|---|
| core | shell, window manager, connection, Console, Hardware, Settings (UI, Firmware, Startup, System) | — | 104 KB |
| files | the Editor: file tree, text editor, JSON highlighting, vim, transfers, archives, PEX partition view | `fs` | 80 KB |
| lua | Run / Stop / Stage / Commit / Revert, arena markers, Lua highlighting | `script` | 3 KB |
| pex | build from source (pexcc), link, Pexfile projects, driver manifests | `pex` | 21 KB |
| ble | Scanner, GATT, GATT Events, pairing, Bluetooth settings | `bt` | 27 KB |
| nap | Phone network settings (Classic PAN) | `bnep` transport | 3 KB |
| devices, dev-* | device windows from driver telemetry; one feature per plugin family | `bt` / `io` | 7 + 19 KB |
| peers | other boards' tools | `mdns` | 4 KB |
| sd, wifi, ethernet, wireguard | their Settings sections | `sd`, `wifi`, `eth`/`uplink`, `wg` | 1–4 KB each |

Profiles (`web/profiles/*.json`) are named feature lists: `full` (the RP2350), `host` (the page the BTGW host serves: full plus its Web assets section and /api/host/apps),
`esp32c6-noble` (the C6 without BLE: 5 files, 213 KB, about 55 blocks), `esp32-ble` (the C5 or C6 BLE image).

## Loading

Core loads first: the page is usable (Console, Settings, the window frame)
before anything else arrives. The other features then load one at a time,
the ones with a window on screen first. A window whose feature has not
arrived holds its place and shows a progress bar (`js/lazywin.js`); the
toolbar shows overall progress. A feature's Settings sections appear in
their usual order when it lands.

Packed, modules are not merged: each keeps its own scope. The loader in
`index.html` (`web/dev/pack-loader.js`) gives each a `blob:` URL; core
modules are named in an import map under both `@btgw/js/x.js` and
`./js/x.js`, so code outside the pack (`js/ext/`, a PEX pane) that imports
`../../controls/kit.js` shares the page's instance. Feature modules are
linked by the loader in dependency order. Every pack is cached in IndexedDB
under its hash: a reload with nothing changed is one request, and a changed
feature refetches only its own pack.

## Requests

| | First load | Reload |
|---|---|---|
| before (separate files) | ~110 GETs, one TCP connection each | the same (no-cache, no validator) |
| packed | 2 + one per feature (5 for the C6) | 1 (`index.html`) |

The app itself also lists the root once (`GET /api/fs/`); the Editor's tree
and the startup scans for `js/ext/` and `apps/` share that listing, and skip
the folders it does not show. On the XIAO ESP32-C6 (fw 1.0.5) a fresh load
is 6 requests, the last pack in at about 0.85 s; a reload is `/` and `/api/fs/`.

## Firmware requests

Wanted from the firmware, RP2 and ESP32 alike. The page works without all of
them; each removes a fallback.

1. **ETag / 304 on static files.** `ETag` from size + mtime (or a CRC), and
   `If-None-Match` → `304 Not Modified`. Then a reload costs ~0 bytes. A
   request with a `?v=` query names immutable content: answer it with
   `Cache-Control: max-age=31536000, immutable`, and the browser's own cache
   keeps the packs even where IndexedDB is unavailable.
2. **`fs.df` over the WebSocket**: `{total, used, free, block}` for LittleFS
   (and the card with `sd/`). The Editor measures free space today by
   running a Lua chunk (`script.eval`), so a board without Lua cannot check
   before a copy.
3. **File management over the WebSocket**, so webapps stop using `/api/fs`
   (HTTP stays for CLI tools):
   - `fs.list {path}` → the `/api/fs/<dir>/` listing shape
   - `fs.remove {paths: [...]}` (files and empty folders; as `POST /api/fs/remove`)
   - `fs.rename {from, to}`
   - `fs.mkdir {path}`
   - the same ops taking `sd/...` paths for the card, as `/api/fs` does
4. **Binary WebSocket frames for `fs.read` / `fs.write`.** Base64 in JSON costs
   a third more on the wire and a copy on both sides. Proposal: a binary frame
   is `u32 LE request id` + bytes. `fs.read {..., binary: true}` replies with
   the JSON result (`size`, `eof`, no `data`) followed by one binary frame;
   `fs.write {..., binary: true, len}` is followed by one binary frame
   carrying the bytes.
5. **Keep-alive** on the static server (lower priority now that a load is a
   handful of requests).
