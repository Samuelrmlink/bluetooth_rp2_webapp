"""Offline checks: the ESP32-C5 mDNS packet, then a loopback fake board.

No network and no real board. Direct mode must serve a static file itself,
proxy GET /api and a WebSocket text op, and LAN mode must forward a frame
that starts with node (without that field) and hand the reply back.
"""

import io
import json
import os
import shutil
import socket
import struct
import tempfile
import threading
import time
import zipfile
from http.client import HTTPConnection

from . import server as server_mod
from .assets import AssetStore
from .mdns import Browser, _encode_name
from .server import (
    ConfigError,
    HostHTTPServer,
    build_config,
    parse_board,
    parse_mount,
    serve_background,
    stop_httpd,
)
from .wsutil import SockReader, read_frame, read_http_head, write_frame, ws_accept


def _mdns_packet():
    """One uncompressed announcement, the shape esp32c5/main/mdns_adv.c sends."""
    def nm(text):
        return _encode_name(text)

    inst = "ESP32C5-aabbccddeeff._btgw._tcp.local"
    host = "ESP32C5-aabbccddeeff.local"
    body = bytearray()

    def rr(name, typ, rdata):
        body.extend(nm(name))
        body.extend(struct.pack("!HHIH", typ, 0x8001, 10, len(rdata)))
        body.extend(rdata)

    rr("_btgw._tcp.local", 12, nm(inst))
    srv = struct.pack("!HHH", 0, 0, 80) + nm(host)
    rr(inst, 33, srv)
    txt = b""
    for item in (b"board=esp32c5", b"ws=/ws", b"api=/api", b"assets=0"):
        txt += bytes([len(item)]) + item
    rr(inst, 16, txt)
    rr(host, 1, socket.inet_aton("10.42.0.100"))
    return struct.pack("!HHHHHH", 0, 0x8400, 0, 4, 0, 0) + bytes(body)


def test_mdns():
    browser = Browser()
    browser._ingest(_mdns_packet())
    # An A record that is not a _btgw host must not become a peer.
    other = _encode_name("printer.local") + struct.pack("!HHIH", 1, 0x8001, 10, 4)
    other += socket.inet_aton("10.9.9.9")
    browser._ingest(struct.pack("!HHHHHH", 0, 0x8400, 0, 1, 0, 0) + other)
    snap = browser.snapshot()
    peers = snap["peers"]
    assert len(peers) == 1, peers
    peer = peers[0]
    assert peer["name"] == "ESP32C5-aabbccddeeff", peer
    assert peer["ip"] == "10.42.0.100", peer
    assert peer["port"] == 80, peer
    assert peer["board"] == "esp32c5", peer
    assert peer["assets"] == 0, peer
    assert browser.endpoint("esp32c5-aabbccddeeff") == ("10.42.0.100", 80)
    assert browser.endpoint("missing") is None
    assert browser.lookup("ESP32C5-AABBCCDDEEFF")[0] == "ESP32C5-aabbccddeeff"


def test_config_parse():
    host, port = parse_board("192.168.8.1")
    assert (host, port) == ("192.168.8.1", 80)
    assert parse_board("192.168.8.1:8080") == ("192.168.8.1", 8080)
    try:
        parse_mount("/api=/tmp")
        raise AssertionError("mount on /api was accepted")
    except ConfigError:
        pass
    try:
        parse_mount("/ws/sock=/tmp")
        raise AssertionError("mount on /ws was accepted")
    except ConfigError:
        pass


class FakeBoard:
    def __init__(self):
        self.lock = threading.Lock()
        self.hits = []
        self.bodies = []
        self.ws_text = []
        self.ws_bin = []
        self.ws_ping = []
        self.hold = threading.Event()
        self.hold_entered = threading.Event()
        self.hold_count = 0
        self.block = threading.Event()
        self.block_entered = threading.Event()
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(32)
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.thread = threading.Thread(target=self._accept, name="fake-board", daemon=True)
        self.thread.start()

    def close(self):
        self.stop.set()
        self.hold.set()
        self.block.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)

    def _accept(self):
        while not self.stop.is_set():
            try:
                conn, _addr = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle, args=(conn,), daemon=True).start()

    def _handle(self, conn):
        try:
            conn.settimeout(8)
            head, rest = read_http_head(conn)
            lines = head.decode("latin1", "replace").split("\r\n")
            method, target, _ver = lines[0].split(" ", 2)
            headers = {}
            for line in lines[1:]:
                if ":" in line:
                    key, val = line.split(":", 1)
                    headers[key.strip().lower()] = val.strip()
            length = int(headers.get("content-length") or 0)
            body = bytearray(rest)
            while len(body) < length:
                chunk = conn.recv(length - len(body))
                if not chunk:
                    break
                body += chunk
            body = bytes(body[:length])
            with self.lock:
                self.hits.append((method, target))
                if method in ("POST", "PUT"):
                    self.bodies.append((target, body))
            if headers.get("upgrade", "").lower() == "websocket":
                # Bytes past the header are a frame, not an HTTP body.
                self._ws(conn, headers, rest)
                return
            self._http(conn, method, target)
        except OSError:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _http(self, conn, method, target):
        path = target.split("?", 1)[0]
        if path == "/api/block":
            self.block_entered.set()
            self.block.wait(timeout=3)
            self._respond(conn, 200, b"blocked", "text/plain")
            return
        if path == "/api/hold":
            with self.lock:
                self.hold_count += 1
                count = self.hold_count
            if count == 1:
                self.hold_entered.set()
                self.hold.wait(timeout=3)
            self._respond(conn, 200, b"held", "text/plain")
            return
        if path == "/api/fs/x":
            self._respond(
                conn, 200, b'{"ok":true,"from":"board"}', "application/json",
                extra={"Content-Encoding": "gzip"},
            )
            return
        if path == "/api/echo":
            self._respond(conn, 200, b"echo-ok", "text/plain")
            return
        self._respond(conn, 404, b'{"ok":false,"error":"not found"}', "application/json")

    def _respond(self, conn, status, body, content_type, extra=None):
        reason = {200: "OK", 204: "No Content", 404: "Not Found"}.get(status, "OK")
        headers = [
            f"HTTP/1.1 {status} {reason}",
            f"Content-Type: {content_type}",
            f"Content-Length: {len(body)}",
            "Connection: close",
        ]
        if extra:
            for key, val in extra.items():
                headers.append(f"{key}: {val}")
        raw = ("\r\n".join(headers) + "\r\n\r\n").encode()
        if body and status != 204:
            raw += body
        conn.sendall(raw)

    def _ws(self, conn, headers, pre):
        key = headers.get("sec-websocket-key", "")
        accept = ws_accept(key)
        conn.sendall(
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n".encode()
        )
        reader = SockReader(conn, pre)
        while True:
            frame = read_frame(reader)
            if frame is None:
                return
            _fin, opcode, payload = frame
            if opcode == 8:
                write_frame(conn, 8, payload[:125], mask=False)
                return
            if opcode == 9:
                with self.lock:
                    self.ws_ping.append(payload)
                write_frame(conn, 10, payload, mask=False)
                continue
            if opcode == 2:
                with self.lock:
                    self.ws_bin.append(payload)
                write_frame(conn, 2, payload, mask=False)
                continue
            if opcode != 1:
                continue
            with self.lock:
                self.ws_text.append(payload)
            msg = json.loads(payload.decode())
            reply = {"id": msg.get("id"), "ok": True, "result": {"board": "fake"}}
            write_frame(conn, 1, json.dumps(reply).encode(), mask=False)
            if msg.get("op") == "sys.info":
                evt = {"evt": "log", "data": {"from": "board"}}
                write_frame(conn, 1, json.dumps(evt).encode(), mask=False)


def _http(port, method, path, body=None, headers=None):
    conn = HTTPConnection("127.0.0.1", port, timeout=5)
    conn.request(method, path, body=body, headers=headers or {})
    resp = conn.getresponse()
    data = resp.read()
    info = {
        "status": resp.status,
        "type": resp.getheader("Content-Type"),
        "encoding": resp.getheader("Content-Encoding"),
        "cors": resp.getheader("Access-Control-Allow-Origin"),
        "body": data,
    }
    conn.close()
    return info


def _start(cfg):
    httpd = HostHTTPServer(("127.0.0.1", 0), cfg)
    serve_background(httpd)
    return httpd, httpd.server_address[1]


class WsClient:
    def __init__(self, port, path="/ws"):
        sock = socket.create_connection(("127.0.0.1", port), timeout=3)
        sock.settimeout(3)
        key = "dGhlIHNhbXBsZSBub25jZQ=="
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: 127.0.0.1:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        )
        sock.sendall(req.encode())
        head, rest = read_http_head(sock)
        if not head.startswith(b"HTTP/1.1 101"):
            raise AssertionError(head[:200])
        text = head.decode("latin1")
        accept = None
        for line in text.split("\r\n")[1:]:
            if line.lower().startswith("sec-websocket-accept:"):
                accept = line.split(":", 1)[1].strip()
        if accept != ws_accept(key):
            raise AssertionError(f"accept {accept}")
        self.sock = sock
        self.reader = SockReader(sock, rest)
        self.key = key

    def send(self, opcode, payload):
        write_frame(self.sock, opcode, payload, mask=True)

    def recv(self):
        frame = read_frame(self.reader)
        if frame is None:
            raise AssertionError("websocket closed")
        return frame

    def recv_text(self):
        while True:
            _fin, opcode, payload = self.recv()
            if opcode == 1:
                return json.loads(payload.decode())

    def close(self):
        try:
            write_frame(self.sock, 8, b"", mask=True)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


def test_direct(fake, root):
    mounts = [parse_mount(f"/printer={os.path.join(root, 'printer')}")]
    cfg = build_config(os.path.join(root, "web"), mounts, ("127.0.0.1", fake.port), None, quiet=True)
    httpd, port = _start(cfg)
    try:
        static = _http(port, "GET", "/marker.txt")
        assert static["status"] == 200, static
        assert static["body"] == b"static-not-from-board\n", static["body"]
        assert static["cors"] == "*"
        assert static["type"].startswith("text/plain"), static["type"]
        with fake.lock:
            assert fake.hits == [], fake.hits
        blob = _http(port, "GET", "/blob.bin")
        assert blob["status"] == 200 and blob["body"] == b"\x00\x01"
        assert blob["type"] == "application/octet-stream"
        api = _http(port, "GET", "/api/fs/x")
        assert api["status"] == 200, api
        assert api["body"] == b'{"ok":true,"from":"board"}', api["body"]
        assert api["type"].startswith("application/json")
        assert api["encoding"] == "gzip"
        assert api["cors"] == "*"
        with fake.lock:
            assert ("GET", "/api/fs/x") in fake.hits, fake.hits
        posted = _http(port, "POST", "/api/echo", body=b"abc", headers={"Content-Type": "text/plain"})
        assert posted["status"] == 200 and posted["body"] == b"echo-ok"
        with fake.lock:
            assert ("/api/echo", b"abc") in fake.bodies, fake.bodies
        opt = _http(port, "OPTIONS", "/api/fs/x")
        assert opt["status"] == 200
        with fake.lock:
            assert ("OPTIONS", "/api/fs/x") in fake.hits
        head = _http(port, "HEAD", "/api/fs/x")
        assert head["status"] == 200 and head["body"] == b""
        assert head["encoding"] == "gzip"
        bad = _http(port, "GET", "/printer/../marker.txt")
        assert bad["status"] == 400, bad
        host_miss = _http(port, "GET", "/api/host/apps")
        assert host_miss["status"] == 404, host_miss
        with fake.lock:
            assert not any(hit[1].startswith("/api/host") for hit in fake.hits), fake.hits
        printer = _http(port, "GET", "/printer")
        assert printer["status"] == 200 and printer["body"] == b"printer-index\n"
        printer_slash = _http(port, "GET", "/printer/")
        assert printer_slash["body"] == b"printer-index\n"
        app = _http(port, "GET", "/printer/app.js")
        assert app["status"] == 200 and app["body"] == b"printer-js\n"
        assert app["type"].startswith("text/javascript")
        put = _http(port, "PUT", "/api/echo", body=b"zz", headers={"Content-Type": "text/plain"})
        assert put["status"] == 200, put
        deleted = _http(port, "DELETE", "/api/fs/x")
        assert deleted["status"] == 200, deleted
        with fake.lock:
            assert ("PUT", "/api/echo") in fake.hits
            assert ("/api/echo", b"zz") in fake.bodies
            assert ("DELETE", "/api/fs/x") in fake.hits
        opt_static = _http(port, "OPTIONS", "/marker.txt")
        assert opt_static["status"] == 204, opt_static
        assert opt_static["cors"] == "*"

        box1 = []
        first = threading.Thread(target=lambda: box1.append(_http(port, "GET", "/api/hold")))
        first.start()
        assert fake.hold_entered.wait(timeout=3)
        box2 = []
        second = threading.Thread(target=lambda: box2.append(_http(port, "GET", "/api/hold")))
        second.start()
        time.sleep(0.3)
        assert fake.hold_count == 1, fake.hold_count
        fake.hold.set()
        first.join(timeout=3)
        second.join(timeout=3)
        assert fake.hold_count == 2, fake.hold_count
        assert box1 and box1[0]["body"] == b"held", box1
        assert box2 and box2[0]["body"] == b"held", box2

        saved_queue = server_mod.HTTP_QUEUE
        server_mod.HTTP_QUEUE = 1
        fake.block.clear()
        fake.block_entered.clear()
        blocked = []
        holder = threading.Thread(target=lambda: blocked.append(_http(port, "GET", "/api/block")))
        holder.start()
        try:
            assert fake.block_entered.wait(timeout=3)
            busy = _http(port, "GET", "/api/block")
            assert busy["status"] == 409, busy
            assert json.loads(busy["body"].decode())["error"] == "proxy busy"
        finally:
            fake.block.set()
            holder.join(timeout=4)
            server_mod.HTTP_QUEUE = saved_queue

        client = WsClient(port)
        try:
            client.send(9, b"abc")
            fin, opcode, payload = client.recv()
            assert opcode == 10 and payload == b"abc", (opcode, payload)
            with fake.lock:
                assert fake.ws_ping == [b"abc"]
            client.send(2, b"\x00\x01\xff")
            _fin, opcode, payload = client.recv()
            assert opcode == 2 and payload == b"\x00\x01\xff"
            sent = b'{"id":1,"op":"sys.info"}'
            client.send(1, sent)
            reply = client.recv_text()
            assert reply["id"] == 1 and reply["ok"] is True, reply
            assert reply["result"]["board"] == "fake"
            event = client.recv_text()
            assert event.get("evt") == "log" and "node" not in event, event
            with fake.lock:
                assert sent in fake.ws_text, fake.ws_text
        finally:
            client.close()
    finally:
        stop_httpd(httpd)


def test_lan(fake, root):
    browser = Browser()
    browser._note("fakeboard", ip="127.0.0.1", port=fake.port, board="fake", assets=0)
    cfg = build_config(os.path.join(root, "web"), [], None, browser, quiet=True)
    httpd, port = _start(cfg)
    try:
        with fake.lock:
            fake.hits.clear()
            fake.ws_text.clear()
        proxied = _http(port, "GET", "/api/peer/fakeboard/api/fs/x?y=1")
        assert proxied["status"] == 200, proxied
        assert proxied["body"] == b'{"ok":true,"from":"board"}'
        with fake.lock:
            assert ("GET", "/api/fs/x?y=1") in fake.hits, fake.hits
        missing = _http(port, "GET", "/api/peer/missing/api/fs/x")
        assert missing["status"] == 404, missing
        err = json.loads(missing["body"].decode())
        assert err["ok"] is False and "not on this network" in err["error"]
        local = _http(port, "GET", "/api/fs/x")
        assert local["status"] == 404
        static = _http(port, "GET", "/marker.txt")
        assert static["body"] == b"static-not-from-board\n"
        with fake.lock:
            assert not any(path.startswith("/marker") for _m, path in fake.hits)

        peer_ws = WsClient(port, "/ws/peer/fakeboard")
        try:
            peer_ws.send(1, b'{"id":11,"op":"sys.info"}')
            peer_reply = peer_ws.recv_text()
            peer_event = peer_ws.recv_text()
            assert peer_reply["id"] == 11 and peer_reply["ok"] is True, peer_reply
            assert "node" not in peer_reply and "node" not in peer_event, (peer_reply, peer_event)
        finally:
            peer_ws.close()
        with fake.lock:
            upgrades = [hit for hit in fake.hits if hit == ("GET", "/ws")]
            assert len(upgrades) == 1, fake.hits
            fake.ws_text.clear()

        client = WsClient(port)
        try:
            client.send(1, b'{"id":7,"op":"mdns.peers"}')
            peers = client.recv_text()
            assert peers["id"] == 7 and peers["ok"] is True, peers
            names = [row["name"] for row in peers["result"]["peers"]]
            assert names == ["fakeboard"], peers
            client.send(1, b'{"id":8,"op":"mdns.browse"}')
            browsed = client.recv_text()
            assert browsed["id"] == 8 and browsed["ok"] is True, browsed
            assert [row["name"] for row in browsed["result"]["peers"]] == ["fakeboard"]
            row = peers["result"]["peers"][0]
            assert row["ip"] == "127.0.0.1" and row["port"] == fake.port
            assert row["board"] == "fake" and row["assets"] == 0
            sent = {"node": "fakeboard", "id": 3, "op": "sys.info"}
            client.send(1, json.dumps(sent).encode())
            reply = client.recv_text()
            event = client.recv_text()
            assert reply["id"] == 3 and reply["ok"] is True, reply
            assert reply.get("node") == "fakeboard", reply
            assert event.get("evt") == "log" and event.get("node") == "fakeboard", event
            client.send(1, json.dumps({"node": "fakeboard", "id": 6, "op": "sys.info"}).encode())
            reply2 = client.recv_text()
            event2 = client.recv_text()
            assert reply2["id"] == 6 and reply2["ok"] is True, reply2
            assert event2.get("node") == "fakeboard"
            with fake.lock:
                forwarded = [json.loads(raw.decode()) for raw in fake.ws_text]
                upgrades = [hit for hit in fake.hits if hit == ("GET", "/ws")]
            # The /ws/peer shuttle above used the one socket, then this page
            # socket reused a single board socket for both node ops.
            assert len(upgrades) == 2, fake.hits
            assert forwarded, "board saw no websocket text"
            assert all("node" not in msg for msg in forwarded), forwarded
            assert any(msg.get("op") == "sys.info" and msg.get("id") == 3 for msg in forwarded), forwarded
            assert any(msg.get("op") == "sys.info" and msg.get("id") == 6 for msg in forwarded), forwarded
            client.send(1, b'{"id":4,"op":"sys.info"}')
            denied = client.recv_text()
            assert denied["id"] == 4 and denied["ok"] is False, denied
            assert denied["error"]["message"] == "not supported on this host"
            client.send(1, b'{"node":"missing","id":5,"op":"sys.info"}')
            unknown = client.recv_text()
            assert unknown["id"] == 5 and unknown["ok"] is False, unknown
            assert "not on this network" in unknown["error"]["message"]
        finally:
            client.close()
    finally:
        cfg.links.close_all()
        stop_httpd(httpd)


def _zip(files, symlink=None):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as zf:
        for name, data in files.items():
            zf.writestr(name, data)
        if symlink:
            info = zipfile.ZipInfo(symlink)
            info.external_attr = (0o120777) << 16
            info.compress_type = zipfile.ZIP_STORED
            zf.writestr(info, "target")
    return buf.getvalue()


def test_assets(fake):
    root = tempfile.mkdtemp(prefix="btgw-assets-")
    try:
        web = os.path.join(root, "web")
        embedded = os.path.join(root, "embedded")
        imports = os.path.join(root, "imports")
        os.makedirs(os.path.join(embedded, "printer"))
        os.makedirs(web)
        with open(os.path.join(web, "index.html"), "w", encoding="utf-8") as handle:
            handle.write("gateway\n")
        with open(os.path.join(embedded, "printer", "index.html"), "wb") as handle:
            handle.write(b"printer-embedded\n")
        with open(os.path.join(embedded, "printer", "app.json"), "w", encoding="utf-8") as handle:
            handle.write('{"label":"Printer"}\n')
        store = AssetStore(embedded, imports)
        with fake.lock:
            hits_at = len(fake.hits)
        cfg = build_config(web, [], ("127.0.0.1", fake.port), None, quiet=True, assets=store)
        httpd, port = _start(cfg)
        try:
            listed = json.loads(_http(port, "GET", "/api/host/apps")["body"])
            assert listed["ok"] is True
            assert listed["apps"][0]["id"] == "printer"
            assert listed["apps"][0]["source"] == "embedded"
            assert listed["apps"][0]["alias"] == "/printer/"
            assert _http(port, "GET", "/apps/printer/")["body"] == b"printer-embedded\n"
            assert _http(port, "GET", "/printer/")["body"] == b"printer-embedded\n"

            gauge = _zip({
                "index.html": b"gauge-page\n",
                "app.json": b'{"id":"gauge","label":"Gauge"}\n',
                "plot.js": b"plot\n",
            })
            added = _http(
                port, "POST", "/api/host/apps?name=ignored.zip", body=gauge,
                headers={"Content-Type": "application/zip"},
            )
            assert added["status"] == 200, added["body"]
            got = json.loads(added["body"])
            assert got["id"] == "gauge" and got["label"] == "Gauge", got
            assert _http(port, "GET", "/apps/gauge/plot.js")["body"] == b"plot\n"

            wrapped = _zip({"demo/index.html": b"demo-page\n", "demo/app.js": b"demo-js\n"})
            wrapped_res = _http(port, "POST", "/api/host/apps?name=packet.zip", body=wrapped)
            assert wrapped_res["status"] == 200, wrapped_res["body"]
            assert json.loads(wrapped_res["body"])["id"] == "demo"
            assert _http(port, "GET", "/apps/demo/app.js")["body"] == b"demo-js\n"
            assert os.path.isfile(os.path.join(imports, "demo", "app.json"))

            slip = _http(port, "POST", "/api/host/apps?name=evil.zip", body=_zip({
                "../secret.txt": b"nope\n",
                "index.html": b"x\n",
            }))
            assert slip["status"] == 400, slip["body"]
            assert not os.path.exists(os.path.join(root, "secret.txt"))
            assert not os.path.exists(os.path.join(imports, "secret.txt"))

            linked = _http(port, "POST", "/api/host/apps?name=link.zip", body=_zip(
                {"index.html": b"x\n"}, symlink="escape",
            ))
            assert linked["status"] == 400, linked["body"]

            unnamed = _http(port, "POST", "/api/host/apps?name=my%20app.zip", body=_zip({
                "index.html": b"x\n",
            }))
            assert unnamed["status"] == 400, unnamed["body"]

            override = _http(port, "POST", "/api/host/apps?name=printer.zip", body=_zip({
                "index.html": b"printer-imported\n",
            }))
            assert override["status"] == 200, override["body"]
            assert _http(port, "GET", "/printer/")["body"] == b"printer-imported\n"
            assert _http(port, "GET", "/apps/printer/")["body"] == b"printer-imported\n"
            removed = _http(port, "DELETE", "/api/host/apps/printer")
            assert removed["status"] == 200, removed["body"]
            assert _http(port, "GET", "/printer/")["body"] == b"printer-embedded\n"
            stuck = _http(port, "DELETE", "/api/host/apps/printer")
            assert stuck["status"] == 404, stuck["body"]
            with fake.lock:
                assert fake.hits[hits_at:] == [], fake.hits[hits_at:]
        finally:
            stop_httpd(httpd)
    finally:
        shutil.rmtree(root, ignore_errors=True)


def self_test():
    test_mdns()
    test_config_parse()
    root = tempfile.mkdtemp(prefix="btgw-host-")
    web = os.path.join(root, "web")
    printer = os.path.join(root, "printer")
    os.makedirs(web)
    os.makedirs(printer)
    with open(os.path.join(web, "index.html"), "w", encoding="utf-8") as handle:
        handle.write("<!doctype html><title>btgw</title>\n")
    with open(os.path.join(web, "marker.txt"), "wb") as handle:
        handle.write(b"static-not-from-board\n")
    with open(os.path.join(web, "blob.bin"), "wb") as handle:
        handle.write(b"\x00\x01")
    with open(os.path.join(printer, "index.html"), "wb") as handle:
        handle.write(b"printer-index\n")
    with open(os.path.join(printer, "app.js"), "wb") as handle:
        handle.write(b"printer-js\n")
    fake = FakeBoard()
    try:
        test_direct(fake, root)
        test_lan(fake, root)
        test_assets(fake)
    finally:
        fake.close()
        shutil.rmtree(root, ignore_errors=True)
    print("host self-test ok")
