"""Offline checks: the ESP32-C5 mDNS packet, then a loopback fake board.

No network and no real board. Direct mode must serve a static file itself,
proxy GET /api and a WebSocket text op, and LAN mode must forward a frame
that starts with node (without that field) and hand the reply back.
"""

import base64
import gzip
import hashlib
import io
import json
import os
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from http.client import HTTPConnection, HTTPSConnection

if __package__ in (None, ""):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    __package__ = "host"

from . import anker_cloud
from . import server as server_mod
from .assets import AssetStore
from .mdns import Browser, _encode_name
from .server import (
    ConfigError,
    HostHTTPServer,
    ThreadingHTTPSServer,
    build_config,
    ensure_tls_cert,
    is_loopback_client,
    is_target_allowed,
    parse_board,
    parse_mount,
    parse_target,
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
            self._http(conn, method, target, headers)
        except OSError:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _http(self, conn, method, target, req_headers=None):
        req_headers = req_headers or {}
        path = target.split("?", 1)[0]
        if path == "/api/range":
            payload = b"0123456789abcdefghijklmnopqrstuvwxyz"
            rng = req_headers.get("range", "")
            if rng.startswith("bytes="):
                spec = rng[6:].split(",", 1)[0]
                lo_s, _, hi_s = spec.partition("-")
                lo = int(lo_s) if lo_s else 0
                hi = int(hi_s) if hi_s else len(payload) - 1
                if lo >= len(payload) or lo > hi:
                    self._respond(
                        conn, 416, b"", "application/octet-stream",
                        extra={"Accept-Ranges": "bytes", "Content-Range": f"bytes */{len(payload)}"},
                    )
                    return
                hi = min(hi, len(payload) - 1)
                part = payload[lo:hi + 1]
                self._respond(
                    conn, 206, part, "application/octet-stream",
                    extra={
                        "Accept-Ranges": "bytes",
                        "Content-Range": f"bytes {lo}-{hi}/{len(payload)}",
                    },
                )
                return
            self._respond(
                conn, 200, payload, "application/octet-stream",
                extra={"Accept-Ranges": "bytes"},
            )
            return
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
        reason = {
            200: "OK",
            204: "No Content",
            206: "Partial Content",
            404: "Not Found",
            416: "Range Not Satisfiable",
        }.get(status, "OK")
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
        "cache": resp.getheader("Cache-Control"),
        "cors": resp.getheader("Access-Control-Allow-Origin"),
        "cors_headers": resp.getheader("Access-Control-Allow-Headers"),
        "cors_expose": resp.getheader("Access-Control-Expose-Headers"),
        "content_range": resp.getheader("Content-Range"),
        "accept_ranges": resp.getheader("Accept-Ranges"),
        "vary": resp.getheader("Vary"),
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


def test_packs_and_hosted(fake, root):
    hosted_web = os.path.join(root, "hosted-web")
    packs_dir = os.path.join(root, "packs")
    ver_dir = os.path.join(packs_dir, "1.0.29")
    os.makedirs(os.path.join(ver_dir, "p"))
    os.makedirs(hosted_web)
    with open(os.path.join(hosted_web, "index.html"), "w", encoding="utf-8") as handle:
        handle.write("<!doctype html><html><head><title>btgw</title></head><body>ok</body></html>\n")
    idx_data = {
        "latest": "1.0.29",
        "versions": {
            "1.0.29": {
                "path": "1.0.29",
                "core": "pack.json",
                "v": "deadbeef01234567",
                "features": ["ble"],
            }
        },
    }
    with open(os.path.join(packs_dir, "index.json"), "w", encoding="utf-8") as handle:
        json.dump(idx_data, handle)
    core_json = b'{"v":"deadbeef01234567","entry":"js/app.js","appVersion":"1.0.29"}'
    ble_json = b'{"v":"cafebabe01234567","id":"ble","modules":[]}'
    pack_html = b"<!doctype html><html><head></head><body>pack</body></html>"
    with open(os.path.join(ver_dir, "pack.json.gz"), "wb") as handle:
        handle.write(gzip.compress(core_json))
    with open(os.path.join(ver_dir, "p", "ble.json.gz"), "wb") as handle:
        handle.write(gzip.compress(ble_json))
    with open(os.path.join(ver_dir, "index.html.gz"), "wb") as handle:
        handle.write(gzip.compress(pack_html))

    cfg = build_config(hosted_web, [], None, None, quiet=True, packs=packs_dir)
    httpd, port = _start(cfg)
    try:
        idx_res = _http(port, "GET", "/packs/index.json")
        assert idx_res["status"] == 200, idx_res
        assert idx_res["type"].startswith("application/json"), idx_res
        assert idx_res["cache"] == "no-store", idx_res
        assert json.loads(idx_res["body"].decode()) == idx_data

        core_res = _http(port, "GET", "/packs/1.0.29/pack.json?v=deadbeef01234567")
        assert core_res["status"] == 200, core_res
        assert core_res["encoding"] == "gzip", core_res
        assert core_res["type"].startswith("application/json"), core_res
        assert core_res["cache"] == "public, max-age=31536000, immutable", core_res
        assert gzip.decompress(core_res["body"]) == core_json

        ble_res = _http(port, "GET", "/packs/1.0.29/p/ble.json?v=cafebabe01234567")
        assert ble_res["status"] == 200, ble_res
        assert ble_res["encoding"] == "gzip", ble_res
        assert ble_res["cache"] == "public, max-age=31536000, immutable", ble_res
        assert gzip.decompress(ble_res["body"]) == ble_json

        phtml = _http(port, "GET", "/packs/1.0.29/index.html", headers={"Accept-Encoding": "gzip"})
        assert phtml["status"] == 200, phtml
        assert phtml["encoding"] == "gzip", phtml
        assert phtml["type"].startswith("text/html"), phtml
        assert phtml["cache"] == "no-store", phtml
        phtml_body = gzip.decompress(phtml["body"]).decode("utf-8")
        assert '<meta name="btgw-hosted" content="1">' in phtml_body, phtml_body
        assert '<meta name="btgw-packs" content="/packs/index.json">' in phtml_body, phtml_body
        assert "<body>pack</body>" in phtml_body, phtml_body

        assert _http(port, "GET", "/packs/../marker.txt")["status"] == 400
        assert _http(port, "GET", "/packs/%2e%2e/secret")["status"] == 400

        home = _http(port, "GET", "/")
        assert home["status"] == 200, home
        assert home["cache"] == "no-store", home
        home_text = home["body"].decode("utf-8")
        assert '<meta name="btgw-hosted" content="1">' in home_text, home_text
        assert '<meta name="btgw-packs" content="/packs/index.json">' in home_text, home_text
        assert home_text.index('name="btgw-hosted"') < home_text.index("</head>"), home_text
    finally:
        stop_httpd(httpd)

    # Hosted mode without --packs injects btgw-hosted only.
    cfg_no_packs = build_config(hosted_web, [], None, None, quiet=True)
    httpd2, port2 = _start(cfg_no_packs)
    try:
        home2 = _http(port2, "GET", "/")["body"].decode("utf-8")
        assert '<meta name="btgw-hosted" content="1">' in home2, home2
        assert "btgw-packs" not in home2, home2
    finally:
        stop_httpd(httpd2)

    # Direct mode does not inject btgw-hosted.
    cfg_direct = build_config(hosted_web, [], ("127.0.0.1", fake.port), None, quiet=True)
    httpd3, port3 = _start(cfg_direct)
    try:
        home3 = _http(port3, "GET", "/")["body"].decode("utf-8")
        assert "btgw-hosted" not in home3, home3
    finally:
        stop_httpd(httpd3)


def test_dynamic_target_and_ssrf(fake, root):
    assert parse_target("192.168.1.205") == ("192.168.1.205", 80)
    assert parse_target("127.0.0.1:8080") == ("127.0.0.1", 8080)
    for ok_host in (
        "10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.1.205",
        "100.64.0.1", "100.127.255.254", "169.254.1.1", "127.0.0.1",
        "localhost", "esp32c5.local", "fw13-rocky.tail88a79.ts.net",
    ):
        assert is_target_allowed(ok_host), ok_host
    for bad_host in (
        "8.8.8.8", "1.1.1.1", "172.32.0.1", "100.128.0.1",
        "0.0.0.0", "example.com", ".local", "evil.ts.net.com",
    ):
        assert not is_target_allowed(bad_host), bad_host
    assert is_target_allowed("8.8.8.8", allow_all=True)

    cfg = build_config(os.path.join(root, "web"), [], None, None, quiet=True)
    httpd, port = _start(cfg)
    try:
        with fake.lock:
            fake.hits.clear()
            fake.bodies.clear()
            fake.ws_text.clear()
            fake.ws_bin.clear()

        res = _http(port, "GET", f"/api/target/127.0.0.1:{fake.port}/api/fs/x?y=1")
        assert res["status"] == 200, res
        assert res["body"] == b'{"ok":true,"from":"board"}'
        assert res["encoding"] == "gzip"
        with fake.lock:
            assert ("GET", "/api/fs/x?y=1") in fake.hits, fake.hits

        fs_root = _http(port, "GET", f"/api/target/127.0.0.1:{fake.port}/api/fs/")
        assert fs_root["status"] == 404, fs_root
        with fake.lock:
            assert ("GET", "/api/fs/") in fake.hits, fake.hits

        posted = _http(
            port, "POST", f"/api/target/127.0.0.1:{fake.port}/api/echo",
            body=b"dyn-body", headers={"Content-Type": "text/plain"},
        )
        assert posted["status"] == 200 and posted["body"] == b"echo-ok", posted
        with fake.lock:
            assert ("/api/echo", b"dyn-body") in fake.bodies, fake.bodies

        ws = WsClient(port, f"/ws/target/127.0.0.1:{fake.port}")
        try:
            ws.send(2, b"\xde\xad\xbe\xef")
            _fin, op, payload = ws.recv()
            assert op == 2 and payload == b"\xde\xad\xbe\xef"
            ws.send(1, b'{"id":42,"op":"sys.info"}')
            reply = ws.recv_text()
            evt = ws.recv_text()
            assert reply["id"] == 42 and reply["ok"] is True, reply
            assert reply["result"]["board"] == "fake"
            assert evt.get("evt") == "log", evt
        finally:
            ws.close()

        # SSRF guard: reject public IPs & external domains with 403.
        for blocked_path in (
            "/api/target/8.8.8.8/api/fs/",
            "/api/target/1.1.1.1:80/api/fs/",
            "/api/target/example.com/api/fs/",
            "/ws/target/8.8.8.8",
        ):
            blocked = _http(port, "GET", blocked_path)
            assert blocked["status"] == 403, (blocked_path, blocked)
    finally:
        cfg.links.close_all()
        stop_httpd(httpd)


def test_range_and_local_libs(fake, root):
    web_libs = os.path.join(root, "web-libs")
    os.makedirs(os.path.join(web_libs, "js", "libs"))
    os.makedirs(os.path.join(web_libs, "apps", "graph-viewer"))
    with open(os.path.join(web_libs, "index.html"), "w", encoding="utf-8") as handle:
        handle.write("<!doctype html><html><head></head><body>ok</body></html>\n")
    tsgraph_src = b"export const TSGRAPH = 'local-host-copy';\n"
    with open(os.path.join(web_libs, "js", "libs", "tsgraph.js"), "wb") as handle:
        handle.write(tsgraph_src)
    with open(os.path.join(web_libs, "js", "libs", "tsgraph.js.gz"), "wb") as handle:
        handle.write(gzip.compress(tsgraph_src))
    gz_only_src = b"export const GZ_ONLY = true;\n"
    with open(os.path.join(web_libs, "js", "libs", "onlygz.js.gz"), "wb") as handle:
        handle.write(gzip.compress(gz_only_src))
    with open(os.path.join(web_libs, "apps", "graph-viewer", "index.html"), "wb") as handle:
        handle.write(b"<!doctype html><title>tsgraph</title>\n")

    # 1. Direct proxy Range / Content-Range / Accept-Ranges forwarding + local /js/libs/tsgraph.js
    cfg_direct = build_config(web_libs, [], ("127.0.0.1", fake.port), None, quiet=True)
    httpd, port = _start(cfg_direct)
    try:
        full_r = _http(port, "GET", "/api/range")
        assert full_r["status"] == 200, full_r
        assert full_r["accept_ranges"] == "bytes", full_r
        assert full_r["body"] == b"0123456789abcdefghijklmnopqrstuvwxyz", full_r
        assert "Range" in (full_r["cors_headers"] or ""), full_r
        assert "Content-Range" in (full_r["cors_expose"] or ""), full_r

        part_r = _http(port, "GET", "/api/range", headers={"Range": "bytes=10-15"})
        assert part_r["status"] == 206, part_r
        assert part_r["body"] == b"abcdef", part_r
        assert part_r["content_range"] == "bytes 10-15/36", part_r
        assert part_r["accept_ranges"] == "bytes", part_r

        oor_r = _http(port, "GET", "/api/range", headers={"Range": "bytes=999-1000"})
        assert oor_r["status"] == 416, oor_r
        assert oor_r["content_range"] == "bytes */36", oor_r

        # Local /js/libs/tsgraph.js plain & gzipped, plus .gz-only fallback
        with fake.lock:
            hits_before = len(fake.hits)
        lib_plain = _http(port, "GET", "/js/libs/tsgraph.js")
        assert lib_plain["status"] == 200, lib_plain
        assert lib_plain["encoding"] is None, lib_plain
        assert lib_plain["type"].startswith("text/javascript"), lib_plain
        assert lib_plain["body"] == tsgraph_src, lib_plain

        lib_gz = _http(port, "GET", "/js/libs/tsgraph.js", headers={"Accept-Encoding": "gzip"})
        assert lib_gz["status"] == 200, lib_gz
        assert lib_gz["encoding"] == "gzip", lib_gz
        assert lib_gz["vary"] == "Accept-Encoding", lib_gz
        assert lib_gz["type"].startswith("text/javascript"), lib_gz
        assert gzip.decompress(lib_gz["body"]) == tsgraph_src, lib_gz

        gz_only_gz = _http(port, "GET", "/js/libs/onlygz.js", headers={"Accept-Encoding": "gzip"})
        assert gz_only_gz["status"] == 200 and gz_only_gz["encoding"] == "gzip", gz_only_gz
        assert gzip.decompress(gz_only_gz["body"]) == gz_only_src, gz_only_gz

        gz_only_plain = _http(port, "GET", "/js/libs/onlygz.js")
        assert gz_only_plain["status"] == 200 and gz_only_plain["encoding"] is None, gz_only_plain
        assert gz_only_plain["body"] == gz_only_src, gz_only_plain

        gv = _http(port, "GET", "/apps/graph-viewer/")
        assert gv["status"] == 200 and b"tsgraph" in gv["body"], gv
        with fake.lock:
            assert len(fake.hits) == hits_before, "local libs & graph-viewer must not hit the board"
    finally:
        stop_httpd(httpd)

    # 2. Dynamic target proxy Range forwarding in hosted mode
    cfg_hosted = build_config(web_libs, [], None, None, quiet=True)
    httpd2, port2 = _start(cfg_hosted)
    try:
        t_part = _http(
            port2, "GET", f"/api/target/127.0.0.1:{fake.port}/api/range",
            headers={"Range": "bytes=0-9"},
        )
        assert t_part["status"] == 206, t_part
        assert t_part["body"] == b"0123456789", t_part
        assert t_part["content_range"] == "bytes 0-9/36", t_part
        assert t_part["accept_ranges"] == "bytes", t_part
    finally:
        cfg_hosted.links.close_all()
        stop_httpd(httpd2)


def test_https(root):
    tls_dir = os.path.join(root, "tls-cache")
    cert, key = ensure_tls_cert([], cache_dir=tls_dir)
    assert cert.is_file() and key.is_file()
    x509_txt = subprocess.check_output(
        ["openssl", "x509", "-in", str(cert), "-noout", "-text"], text=True,
    )
    assert "CA:FALSE" in x509_txt, x509_txt
    assert "TLS Web Server Authentication" in x509_txt, x509_txt
    assert "DNS:localhost" in x509_txt and "IP Address:127.0.0.1" in x509_txt, x509_txt

    hosted_web = os.path.join(root, "hosted-web")
    cfg = build_config(hosted_web, [], None, None, quiet=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
    httpsd = ThreadingHTTPSServer(("127.0.0.1", 0), cfg, ctx)
    serve_background(httpsd)
    https_port = httpsd.server_address[1]
    stalled = socket.create_connection(("127.0.0.1", https_port), timeout=2)
    try:
        # Stalled raw client above must not block a real TLS request.
        cctx = ssl._create_unverified_context()
        conn = HTTPSConnection("127.0.0.1", https_port, timeout=5, context=cctx)
        conn.request("GET", "/")
        resp = conn.getresponse()
        body = resp.read().decode("utf-8")
        conn.close()
        assert resp.status == 200, resp.status
        assert '<meta name="btgw-hosted" content="1">' in body, body
    finally:
        try:
            stalled.close()
        except OSError:
            pass
        stop_httpd(httpsd)


def test_no_lan_mdns(root):
    web = os.path.join(root, "web")
    cfg = build_config(web, [], None, None, quiet=True)
    assert cfg.browser is None and cfg.peers_enabled is False, (cfg.browser, cfg.peers_enabled)
    httpd, port = _start(cfg)
    try:
        client = WsClient(port)
        try:
            client.send(1, b'{"id":1,"op":"mdns.peers"}')
            r1 = client.recv_text()
            assert r1["id"] == 1 and r1["ok"] is True, r1
            assert r1["result"] == {"enabled": False, "peers": []}, r1

            client.send(1, b'{"id":2,"op":"mdns.browse"}')
            r2 = client.recv_text()
            assert r2["id"] == 2 and r2["ok"] is True, r2
            assert r2["result"] == {"enabled": False, "peers": []}, r2

            client.send(1, b'{"id":3,"op":"mdns.peers_config","params":{"enabled":true}}')
            r3 = client.recv_text()
            assert r3["id"] == 3 and r3["ok"] is True, r3
            assert r3["result"] == {"enabled": False}, r3
        finally:
            client.close()
    finally:
        stop_httpd(httpd)

    # Verify run_server() defaults to lan_mdns=False (never instantiates Browser / UDP 5353),
    # and only creates/starts Browser when lan_mdns=True.
    created = []

    class StubBrowser:
        def __init__(self):
            self.started = False
            self.stopped = False
            self.enabled = True
            created.append(self)

        def start(self):
            self.started = True

        def stop(self):
            self.stopped = True

    orig_browser = server_mod.Browser
    orig_serve = HostHTTPServer.serve_forever
    imports_dir = os.path.join(root, "selftest-imports")
    os.makedirs(imports_dir, exist_ok=True)
    server_mod.Browser = StubBrowser
    HostHTTPServer.serve_forever = lambda self: None
    try:
        out_buf = io.StringIO()
        orig_py_stdout = server_mod.sys.stdout
        server_mod.sys.stdout = out_buf
        try:
            server_mod.run_server(web, "127.0.0.1", 0, [], None, quiet=True, imports=imports_dir)
            assert created == [], f"Browser should not start by default: {created}"
            assert "(hosted static/packs — no LAN mDNS)" in out_buf.getvalue(), out_buf.getvalue()

            out_buf2 = io.StringIO()
            server_mod.sys.stdout = out_buf2
            server_mod.run_server(web, "127.0.0.1", 0, [], None, quiet=True, imports=imports_dir, lan_mdns=True)
            assert len(created) == 1 and created[0].started and created[0].stopped, created
            assert "(LAN mDNS _btgw._tcp)" in out_buf2.getvalue(), out_buf2.getvalue()
        finally:
            server_mod.sys.stdout = orig_py_stdout
    finally:
        server_mod.Browser = orig_browser
        HostHTTPServer.serve_forever = orig_serve


def test_anker_crypto():
    # NIST FIPS-197 Appendix C.3 (AES-256 single block)
    key = bytes.fromhex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")
    pt = bytes.fromhex("00112233445566778899aabbccddeeff")
    expected = bytes.fromhex("8ea2b7ca516745bfeafc49904b496089")
    assert anker_cloud.aes256_encrypt_block(key, pt) == expected

    # NIST SP 800-38A Section F.2.5 (AES-256-CBC, 4 blocks unpadded)
    cbc_key = bytes.fromhex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4")
    cbc_iv = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
    cbc_pt = bytes.fromhex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710"
    )
    cbc_expected = bytes.fromhex(
        "f58c4c04d6e5f1ba779eabfb5f7bfbd6"
        "9cfc4e967edb808d679f777bc6702c7d"
        "39f23369a9d9bacfa530e26304231461"
        "b2eb05e2c39be9fcda6c19078c6a9d1b"
    )
    assert anker_cloud.aes256_cbc_encrypt(cbc_key, cbc_iv, cbc_pt, pad=False) == cbc_expected

    # NIST SP 800-56A / CAVP P-256 ECDH known-answer test vector
    da = 0xC88F01F510D9AC3F70A292DAA2316DE544E9AAB8AFE84049C62A9C57862D1433
    qa_x = 0xDAD0B65394221CF9B051E1FECA5787D098DFE637FC90B9EF945D0C3772581180
    qa_y = 0x5271A0461CDB8252D61F1C456FA3E59AB1F45B33ACCF5F58389E0577B8990BB3
    db = 0xC6EF9C5D78AE012A011164ACB397CE2088685D8F06BF9BE0B283AB46476BEE53
    qb_x = 0xD12DFB5289C8D4F81208B70270398C342296970A0BCCB74C736FC7554494BF63
    qb_y = 0x56FBF3CA366CC23E8157854C13C58D6AAC23F046ADA30F8353E74F33039872AB
    expected_z = bytes.fromhex("D6840F6B42F6EDAFD13116E0E12565202FEF8E9ECE7DCE03812464D04B9442DE")

    qa_hex = anker_cloud.p256_public_key_hex(da)
    qb_hex = anker_cloud.p256_public_key_hex(db)
    assert qa_hex == anker_cloud.p256_encode_public_key((qa_x, qa_y))
    assert qb_hex == anker_cloud.p256_encode_public_key((qb_x, qb_y))
    assert anker_cloud.p256_ecdh(da, qb_hex) == expected_z
    assert anker_cloud.p256_ecdh(db, qa_hex) == expected_z

    # Verify Anker SERVER_PUBLIC_KEY is on secp256r1 and password encryption decrypts via OpenSSL
    srv_x, srv_y = anker_cloud.p256_decode_public_key(anker_cloud.SERVER_PUBLIC_KEY)
    assert anker_cloud.p256_is_on_curve(srv_x, srv_y)
    client_pub, enc_b64 = anker_cloud.encrypt_login_password("correct-horse-battery", priv_int=da)
    assert client_pub == qa_hex
    shared = anker_cloud.p256_ecdh(da, anker_cloud.SERVER_PUBLIC_KEY)
    dec = subprocess.check_output(
        ["openssl", "enc", "-aes-256-cbc", "-d", "-K", shared.hex(), "-iv", shared[:16].hex()],
        input=base64.b64decode(enc_b64),
    )
    assert dec == b"correct-horse-battery", dec

    # Local key & guest UUIDv4 helpers
    k1 = anker_cloud.generate_local_private_key()
    k2 = anker_cloud.generate_local_private_key()
    assert len(k1) == 64 and k1 != k2 and anker_cloud.is_valid_private_key_hex(k1)
    assert not anker_cloud.is_valid_private_key_hex("0" * 64)
    assert not anker_cloud.is_valid_private_key_hex(f"{anker_cloud.P256_N:064x}")
    gid = anker_cloud.generate_guest_user_id()
    assert len(gid) == 36 and gid[14] == "4"


def test_anker_cloud_login_and_host(root):
    # 1. Mocked successful login + bound device discovery; verify gtoken & non-leakage
    calls = []

    def mock_success(url, payload, headers):
        calls.append((url, payload, headers))
        if url.endswith("/passport/login"):
            assert payload["email"] == "alice@example.com"
            assert payload["ab"] == "DE"
            assert len(payload["client_secret_info"]["public_key"]) == 130
            assert payload["password"] != "s3cret!"
            return {
                "code": 0,
                "msg": "success!",
                "data": {
                    "user_id": "uid-12345-abc",
                    "auth_token": "tok-MUST-NEVER-LEAK",
                    "ab_code": "DE",
                    "domain": "ankerpower-api-eu.anker.com",
                },
            }
        if url.endswith("/power_service/v1/app/get_relate_and_bind_devices"):
            assert headers["x-auth-token"] == "tok-MUST-NEVER-LEAK"
            assert headers["gtoken"] == hashlib.md5(b"uid-12345-abc").hexdigest()
            return {
                "code": 0,
                "msg": "success!",
                "data": {
                    "data": [
                        {
                            "device_name": "SOLIX C1000",
                            "device_pn": "A1761",
                            "device_sn": "AZ1761TEST0001",
                            "bt_ble_mac": "aabbccddeeff",
                            "secret_extra": "drop-me",
                        },
                    ],
                },
            }
        raise AssertionError(f"unexpected URL {url}")

    ok_res = anker_cloud.login_and_discover(
        "alice@example.com", "s3cret!", country="DE", tz_offset_sec=3600, _post=mock_success,
    )
    assert ok_res["ok"] is True, ok_res
    assert ok_res["user_id"] == "uid-12345-abc"
    assert ok_res["region"] == "EU" and ok_res["country"] == "DE"
    assert ok_res["devices"] == [{
        "name": "SOLIX C1000",
        "sku": "A1761",
        "sn": "AZ1761TEST0001",
        "mac": "AA:BB:CC:DD:EE:FF",
    }], ok_res
    dumped = json.dumps(ok_res)
    for forbidden in ("auth_token", "tok-MUST-NEVER-LEAK", "gtoken", "s3cret!", "alice@example.com", "secret_extra"):
        assert forbidden not in dumped, (forbidden, dumped)
    assert len(calls) == 2

    # 2. CAPTCHA (100032): must NOT retry or bypass
    cap_calls = []

    def mock_captcha(url, payload, headers):
        cap_calls.append(url)
        return {"code": 100032, "msg": "captcha required", "data": {"captcha_id": "cap-1"}}

    cap_res = anker_cloud.login_and_discover("a@b.com", "pw", _post=mock_captcha)
    assert cap_res["ok"] is False and cap_res["code"] == "captcha" and cap_res["anker_code"] == 100032, cap_res
    assert len(cap_calls) == 1, cap_calls

    # 3. MFA / need_verify_code (26052 and code=0 with need_verify_code=True): must NOT retry
    mfa_calls = []

    def mock_mfa_26052(url, payload, headers):
        mfa_calls.append(url)
        return {"code": 26052, "msg": "need verify code", "data": {}}

    mfa_res = anker_cloud.login_and_discover("a@b.com", "pw", _post=mock_mfa_26052)
    assert mfa_res["ok"] is False and mfa_res["code"] == "mfa" and mfa_res["anker_code"] == 26052, mfa_res
    assert len(mfa_calls) == 1

    mfa_calls2 = []

    def mock_mfa_flag(url, payload, headers):
        mfa_calls2.append(url)
        return {"code": 0, "msg": "ok", "data": {"need_verify_code": True}}

    mfa_res2 = anker_cloud.login_and_discover("a@b.com", "pw", _post=mock_mfa_flag)
    assert mfa_res2["ok"] is False and mfa_res2["code"] == "mfa", mfa_res2
    assert len(mfa_calls2) == 1

    # 4. Loopback helper & HTTP endpoints (/api/host/anker/status & /api/host/anker/login)
    assert is_loopback_client("127.0.0.1")
    assert is_loopback_client("::1")
    assert is_loopback_client("::ffff:127.0.0.1")
    assert not is_loopback_client("192.168.1.50")
    assert not is_loopback_client("10.0.0.5")
    assert not is_loopback_client("8.8.8.8")

    cfg = build_config(os.path.join(root, "web"), [], None, None, quiet=True)
    httpd, port = _start(cfg)
    orig_login = anker_cloud.login_and_discover
    orig_loopback = server_mod.is_loopback_client
    try:
        st = _http(port, "GET", "/api/host/anker/status")
        assert st["status"] == 200 and st["cache"] == "no-store", st
        assert json.loads(st["body"].decode()) == {"ok": True, "available": True}

        def stub_login(email, password, **kwargs):
            return {
                "ok": True,
                "user_id": "uid-host-99",
                "region": "US",
                "country": "US",
                "devices": [{"name": "Prime 250W", "sku": "A2345", "sn": "SN1", "mac": "11:22:33:44:55:66"}],
                "auth_token": "should-be-stripped-by-server",
                "gtoken": "should-be-stripped-too",
            }

        anker_cloud.login_and_discover = stub_login
        body = json.dumps({"email": "u@example.com", "password": "pw", "country": "US"}).encode()
        ok_http = _http(port, "POST", "/api/host/anker/login", body=body, headers={"Content-Type": "application/json"})
        assert ok_http["status"] == 200 and ok_http["cache"] == "no-store", ok_http
        ok_json = json.loads(ok_http["body"].decode())
        assert ok_json["ok"] is True and ok_json["user_id"] == "uid-host-99", ok_json
        assert "auth_token" not in ok_json and "gtoken" not in ok_json, ok_json

        # Simulate non-loopback client IP -> must reject with 403 and Cache-Control: no-store
        called_remote = []

        def fail_if_called(*args, **kwargs):
            called_remote.append(True)
            return stub_login(*args, **kwargs)

        anker_cloud.login_and_discover = fail_if_called
        server_mod.is_loopback_client = lambda _addr: False
        denied = _http(port, "POST", "/api/host/anker/login", body=body, headers={"Content-Type": "application/json"})
        assert denied["status"] == 403 and denied["cache"] == "no-store", denied
        assert not called_remote, "non-loopback request must not invoke login_and_discover"

        # With explicit allow_remote_anker_login=True, remote client is permitted
        cfg.allow_remote_anker_login = True
        allowed = _http(port, "POST", "/api/host/anker/login", body=body, headers={"Content-Type": "application/json"})
        assert allowed["status"] == 200 and allowed["cache"] == "no-store", allowed
        assert called_remote == [True]
    finally:
        anker_cloud.login_and_discover = orig_login
        server_mod.is_loopback_client = orig_loopback
        stop_httpd(httpd)


def self_test():
    test_mdns()
    test_config_parse()
    test_anker_crypto()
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
        test_no_lan_mdns(root)
        test_assets(fake)
        test_packs_and_hosted(fake, root)
        test_dynamic_target_and_ssrf(fake, root)
        test_range_and_local_libs(fake, root)
        test_https(root)
        test_anker_cloud_login_and_host(root)
    finally:
        fake.close()
        shutil.rmtree(root, ignore_errors=True)
    print("host self-test ok")


if __name__ == "__main__":
    self_test()
