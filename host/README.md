# BTGW host

The board keeps its own `/ws` and `/api`. This process serves the HTML, JS,
and CSS. A Pico has little flash for the page, and the RP2040 image only
has four HTTP connections (`HTTP_CONNS` is 4). A burst of browser fetches
makes that image answer 409. The host serves the files and keeps at most
one WebSocket and one HTTP request in flight to each board. Further HTTP
waits; if the queue is full the answer is `409` with `{"ok":false,"error":"proxy busy"}`.

Python 3.12, standard library only. Same code on Linux, Windows, and macOS.
There is no separate macOS build.

Run it from the repo root.

## Direct mode

One board, named with `--board HOST` or `--board HOST:PORT` (port defaults
to 80). Static files come from `--web` (default `web/`, the directory that
contains `index.html`). `/api/...` is proxied to that board, same path and
query. `/ws` is a WebSocket to the board's `/ws`: the browser's handshake
is answered here, the board does its own handshake, and then frames
(text, binary, ping, pong, close) are forwarded.

The live Pico W is reached at `192.168.8.1` over USB-NCM when Wi-Fi is
down. It may not be on mDNS.

```bash
python3 -m host --board 192.168.8.1 --web web --port 8080
```

```bat
py -3 -m host --board 192.168.8.1 --web web --port 8080
```

Open the URL the process prints. The default bind is `127.0.0.1`, so that
is a normal browser on this machine. `--addr 0.0.0.0` is how another
machine on the gateway LAN reaches the page.

macOS uses the same command as Linux (`python3 -m host ...`).

## LAN mode

Leave out `--board`. The process browses mDNS `_btgw._tcp` (UDP 5353) and
the page's `mdns.peers` / `mdns.browse` calls are answered from that table.
A WebSocket text frame whose first field is `node` is sent to that board's
`/ws` as `{id, op, params}` with `node` removed. The board is the target,
not a forwarder. Replies and events come back on the browser socket;
events are tagged with the board name so a peer window can route them.
`/api/peer/<name>/...` and `/ws/peer/<name>` proxy at that board (the
editor's `?peer=` filesystem calls). Anything else on `/ws` gets
`not supported on this host`.

```bash
python3 -m host --web web --port 8080
python3 -m host --addr 0.0.0.0 --port 8080
```

## Printer app

`--mount` is a URL prefix and a directory, and it can be repeated. It must
not cover `/api` or `/ws`. `/printer` and `/printer/` serve that tree's
`index.html`. `..` path segments are rejected.

```bash
python3 -m host --mount /printer=/home/samuel/Work/btgw_printer/web --port 8080
```

## Web apps

The host serves extra web apps at `/apps/<id>/`. `--apps DIR` is a directory
of embedded apps, one child folder each, and that folder needs `index.html`.
`app.json` may set `{"label":"Printer"}`. Imports are unpacked into
`~/.config/btgw/web-imports` (or `--imports DIR`). Settings → Web assets
uploads a zip. The zip has `index.html` at its root, or one folder that
does. `POST /api/host/apps?name=gauge.zip` with the zip body does the same.
An import replaces an embedded app with the same id until it is deleted.
`/api/host/` stays on this process and is not forwarded to a board. A
`printer` app is also served at `/printer/`.

## Check

```bash
python3 -m host --self-test
```

The self-test uses no network and no board. It checks the ESP32-C5 mDNS
announcement and a loopback fake board (static file, direct proxy, LAN
`node` forward).

## Android

`host/android/` packages this Python host into the APK with Chaquopy. A
foreground service serves `http://127.0.0.1:8080/`, and a WebView loads that
address. The gateway pages (`index.html`, `css/`, `js/`) are embedded, and
the printer UI is an embedded app at `/apps/printer/` and `/printer/` when
that tree is present at build time. Settings → Web assets imports a zip
into the app's private storage. The phone reaches boards over Wi-Fi, not
USB. Build and install notes are in `host/android/README.md`.
