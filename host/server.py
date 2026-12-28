"""HTTP and WebSocket front for one board (--board) or a LAN of boards.

Direct mode proxies /api and /ws at that board and serves files locally.
LAN mode answers mdns.peers / mdns.browse, forwards a text frame whose first
key is "node" to that board (the board is the target, not a forwarder), and
proxies /api/peer/<name> and /ws/peer/<name>. /api/host/ is always this
process: it lists and imports web apps and is never forwarded to a board.

Each board has one WebSocket and one HTTP request in flight. Further HTTP
waits. A full queue or a wait that expires is 409 {"ok":false,"error":"proxy busy"}.
"""

import gzip
import ipaddress
import json
import os
import pathlib
import re
import socket
import ssl
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlparse

from . import anker_cloud
from .assets import IMPORT_MAX, AssetError, default_imports, open_store
from .mdns import Browser
from .wsutil import (
    FRAME_MAX,
    Reassembler,
    encode_frame,
    read_frame,
    read_http_head,
    write_frame,
    ws_accept,
    ws_open,
)

FILE_MAX = 1024 * 1024
HTTP_WAIT_S = 120
HTTP_QUEUE = 16
WS_WAIT_S = 5
RESP_BUFFER_MAX = 32 * 1024 * 1024

MIME = {
    ".html": "text/html; charset=utf-8",
    ".htm": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".ico": "image/x-icon",
    ".woff2": "font/woff2",
    ".woff": "font/woff",
    ".map": "application/json",
    ".txt": "text/plain; charset=utf-8",
    ".webmanifest": "application/manifest+json",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".gif": "image/gif",
    ".webp": "image/webp",
    ".svgz": "image/svg+xml",
    ".wasm": "application/wasm",
    ".csv": "text/csv; charset=utf-8",
}

CORS_ORIGIN = "*"
CORS_METHODS = "GET, POST, PUT, DELETE, OPTIONS"
CORS_HEADERS = "Content-Type, Range"
CORS_EXPOSE = "Content-Range, Accept-Ranges, Content-Length"


class ConfigError(Exception):
    pass


class ProxyBusy(Exception):
    pass


def js(obj):
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False)


class HttpLane:
    """One HTTP request in flight. Callers wait; a stampede is 409."""

    def __init__(self):
        self.lock = threading.Lock()
        self.meta = threading.Lock()
        self.waiters = 0

    def run(self, fn):
        with self.meta:
            if self.waiters >= HTTP_QUEUE:
                raise ProxyBusy()
            self.waiters += 1
        held = False
        try:
            held = self.lock.acquire(timeout=HTTP_WAIT_S)
            if not held:
                raise ProxyBusy()
            return fn()
        finally:
            if held:
                self.lock.release()
            with self.meta:
                self.waiters -= 1


class ClientConn:
    """One browser WebSocket. Writes are serialized; frames must not interleave."""

    def __init__(self, wfile):
        self.wfile = wfile
        self.lock = threading.Lock()
        self.alive = True

    def send_frame(self, opcode, payload, fin=True):
        blob = encode_frame(opcode, payload, mask=False, fin=fin)
        with self.lock:
            if not self.alive:
                return False
            try:
                self.wfile.write(blob)
            except OSError:
                self.alive = False
                return False
        return True

    def send_text(self, text):
        if isinstance(text, str):
            text = text.encode()
        return self.send_frame(1, text)

    def send_json(self, obj):
        return self.send_text(js(obj))

    def close(self):
        with self.lock:
            self.alive = False


class ClientHub:
    def __init__(self):
        self.lock = threading.Lock()
        self.clients = set()

    def add(self, client):
        with self.lock:
            self.clients.add(client)

    def remove(self, client):
        with self.lock:
            self.clients.discard(client)

    def broadcast(self, obj):
        with self.lock:
            targets = list(self.clients)
        for client in targets:
            if not client.send_json(obj):
                self.remove(client)


class BoardLink:
    """One reused WebSocket plus one HTTP lane for a single board."""

    def __init__(self, name, ip, port, hub):
        self.name = name
        self.ip = ip
        self.port = port
        self.hub = hub
        self.http = HttpLane()
        self.state = threading.Lock()
        self.connect_lock = threading.Lock()
        self.write_lock = threading.Lock()
        self.sock = None
        self.pending = {}
        self.next_id = 1
        self.closed = False
        self.raw = False

    def close(self):
        with self.state:
            self.closed = True
            sock = self.sock
            self.sock = None
        if sock is not None:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass
        self._fail_pending("peer socket closed")

    def acquire_raw(self, timeout=WS_WAIT_S):
        """Hold the only WebSocket for a byte-for-byte /ws/peer shuttle."""
        if not self.connect_lock.acquire(timeout=timeout):
            return False
        with self.state:
            if self.sock is not None or self.closed:
                self.connect_lock.release()
                return False
            self.raw = True
        return True

    def release_raw(self):
        with self.state:
            self.raw = False
        self.connect_lock.release()

    def ensure(self):
        if not self.connect_lock.acquire(timeout=WS_WAIT_S):
            raise ProxyBusy()
        try:
            with self.state:
                if self.closed:
                    raise OSError("closed")
                if self.raw:
                    raise ProxyBusy()
                if self.sock is not None:
                    return
            sock, reader = ws_open(self.ip, self.port, "/ws")
            with self.state:
                if self.closed or self.raw:
                    try:
                        sock.close()
                    except OSError:
                        pass
                    raise OSError("closed")
                self.sock = sock
            threading.Thread(
                target=self._read_loop, args=(sock, reader),
                name=f"ws-{self.name}", daemon=True,
            ).start()
        finally:
            self.connect_lock.release()

    def forward(self, client, msg):
        """Send {id, op, params} with node removed. Reply is tagged later."""
        self.ensure()
        orig = msg.get("id")
        with self.state:
            if self.sock is None:
                raise OSError("peer socket closed")
            bid = self._alloc_locked(orig)
            self.pending[bid] = (client, orig, self.name)
            sock = self.sock
        out = {"id": bid}
        if "op" in msg:
            out["op"] = msg["op"]
        if "params" in msg:
            out["params"] = msg["params"]
        try:
            frame = encode_frame(1, js(out).encode(), mask=True)
            with self.write_lock:
                sock.sendall(frame)
        except OSError:
            with self.state:
                slot = self.pending.pop(bid, None)
            if slot is not None:
                raise

    def _alloc_locked(self, orig):
        # Preserve the browser id when it is free so one client sees the same
        # number on the board. A second client with that id gets a fresh one.
        if type(orig) is int and orig >= 0 and orig not in self.pending:
            return orig
        nid = self.next_id
        while nid in self.pending or nid == 0:
            nid += 1
            if nid > 0x7FFFFFFF:
                nid = 1
        self.next_id = nid + 1
        return nid

    def _fail_pending(self, message):
        with self.state:
            items = list(self.pending.values())
            self.pending.clear()
        for client, orig, name in items:
            client.send_json({
                "node": name,
                "id": orig,
                "ok": False,
                "error": {"code": "disconnected", "message": message},
            })

    def _read_loop(self, sock, reader):
        reasm = Reassembler(FRAME_MAX)
        try:
            while True:
                frame = read_frame(reader)
                if frame is None:
                    break
                fin, opcode, payload = frame
                if opcode == 9:
                    pong = encode_frame(10, payload, mask=True)
                    with self.write_lock:
                        sock.sendall(pong)
                    continue
                if opcode == 10:
                    continue
                if opcode == 8:
                    try:
                        close = encode_frame(8, payload[:125], mask=True)
                        with self.write_lock:
                            sock.sendall(close)
                    except OSError:
                        pass
                    break
                try:
                    done = reasm.push(fin, opcode, payload)
                except OverflowError:
                    break
                if not done or done[0] != 1:
                    continue
                self._on_text(done[1])
        except OSError:
            pass
        finally:
            with self.state:
                if self.sock is sock:
                    self.sock = None
            try:
                sock.close()
            except OSError:
                pass
            self._fail_pending("peer socket closed")

    def _on_text(self, data):
        try:
            msg = json.loads(data.decode())
        except (UnicodeError, json.JSONDecodeError):
            return
        if not isinstance(msg, dict):
            return
        # wsapi.js routes on msg.evt before msg.id, and a pinned socket drops
        # a reply that does not carry its node. Tag both.
        if "evt" in msg:
            tagged = {"node": self.name}
            for key, val in msg.items():
                if key != "node":
                    tagged[key] = val
            self.hub.broadcast(tagged)
            return
        if "id" not in msg:
            return
        with self.state:
            slot = self.pending.pop(msg["id"], None)
        if not slot:
            return
        client, orig, name = slot
        out = {"node": name}
        for key, val in msg.items():
            if key == "id":
                out["id"] = orig
            elif key != "node":
                out[key] = val
        client.send_json(out)


class LinkTable:
    def __init__(self, hub):
        self.hub = hub
        self.lock = threading.Lock()
        self.links = {}

    def get(self, name, ip, port):
        key = name.lower()
        old = None
        with self.lock:
            link = self.links.get(key)
            if link is not None and not link.closed and (link.ip, link.port) == (ip, port):
                return link
            old = link
            link = BoardLink(name, ip, port, self.hub)
            self.links[key] = link
        if old is not None:
            old.close()
        return link

    def close_all(self):
        with self.lock:
            links = list(self.links.values())
            self.links.clear()
        for link in links:
            link.close()


class Config:
    def __init__(self):
        self.web = ""
        self.mounts = []
        self.board = None
        self.browser = None
        self.lane = HttpLane()
        self.ws_lock = threading.Lock()
        self.hub = ClientHub()
        self.links = LinkTable(self.hub)
        self.quiet = False
        self.assets = None
        self.packs = None
        self.allow_targets = False
        self.allow_remote_anker_login = False
        self.peers_enabled = True

    @property
    def direct(self):
        return self.board is not None


_ALLOWED_NETS = (
    ipaddress.ip_network("10.0.0.0/8"),
    ipaddress.ip_network("172.16.0.0/12"),
    ipaddress.ip_network("192.168.0.0/16"),
    ipaddress.ip_network("100.64.0.0/10"),
    ipaddress.ip_network("169.254.0.0/16"),
    ipaddress.ip_network("127.0.0.0/8"),
)
_HOST_RE = re.compile(r"^[A-Za-z0-9._-]+$")
_HEAD_CLOSE_RE = re.compile(r"</head>", re.IGNORECASE)


def _inject_hosted_meta(raw, has_packs):
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw
    if not _HEAD_CLOSE_RE.search(text):
        return raw
    tags = []
    if 'name="btgw-hosted"' not in text:
        tags.append('<meta name="btgw-hosted" content="1">')
    if has_packs and 'name="btgw-packs"' not in text:
        tags.append('<meta name="btgw-packs" content="/packs/index.json">')
    if not tags:
        return raw
    inject = "\n".join(tags) + "\n</head>"
    text = _HEAD_CLOSE_RE.sub(lambda _m: inject, text, count=1)
    return text.encode("utf-8")


def parse_target(text):
    """Parse HOST or HOST:PORT for dynamic target proxy."""
    if not text or text.startswith("[") or "@" in text:
        raise ConfigError(f"bad target {text}")
    host, sep, port_s = text.rpartition(":")
    if sep:
        if not host or not port_s.isdigit():
            raise ConfigError(f"bad target {text}")
        port = int(port_s)
        if not (1 <= port <= 65535):
            raise ConfigError(f"bad target {text}")
    else:
        host = text
        port = 80
    if not _HOST_RE.match(host) or host in (".", "..") or ".." in host:
        raise ConfigError(f"bad target {text}")
    return host, port


def is_target_allowed(host, allow_all=False):
    """SSRF guard: allow private/CGNAT/link-local/loopback IPs and .local/.ts.net hosts."""
    if not host or not _HOST_RE.match(host) or host in (".", "..") or ".." in host:
        return False
    if allow_all:
        return True
    h = host.lower().rstrip(".")
    if not h or h.startswith("."):
        return False
    if h == "localhost":
        return True
    try:
        ip = ipaddress.ip_address(h)
    except ValueError:
        return (
            (h.endswith(".local") and len(h) > len(".local"))
            or (h.endswith(".ts.net") and len(h) > len(".ts.net"))
        )
    if isinstance(ip, ipaddress.IPv4Address):
        return any(ip in net for net in _ALLOWED_NETS)
    if ip.ipv4_mapped is not None:
        return any(ip.ipv4_mapped in net for net in _ALLOWED_NETS)
    return ip.is_loopback or ip.is_link_local or ip.is_private


def is_loopback_client(addr):
    """True only for IPv4 127.0.0.0/8, IPv6 ::1, or IPv4-mapped loopback."""
    if not addr:
        return False
    try:
        ip = ipaddress.ip_address(str(addr).split("%", 1)[0])
    except ValueError:
        return False
    if getattr(ip, "ipv4_mapped", None) is not None:
        return ip.ipv4_mapped.is_loopback
    return ip.is_loopback


def discover_ipv4_addrs():
    """Return list of (iface, ip) for all non-loopback IPv4 interfaces."""
    out = []
    try:
        txt = subprocess.check_output(["ip", "-4", "-o", "addr", "show"], text=True)
        for line in txt.splitlines():
            match = re.match(r"\d+:\s+(\S+)\s+inet\s+(\d+\.\d+\.\d+\.\d+)/", line)
            if match and not match.group(2).startswith("127."):
                out.append((match.group(1), match.group(2)))
    except Exception:
        pass
    return out


def ensure_tls_cert(ips, cache_dir=None):
    """Create (or reuse) an EC P-256 X.509 v3 self-signed TLS cert with SANs."""
    if cache_dir is not None:
        cache = pathlib.Path(cache_dir)
        cache.mkdir(parents=True, exist_ok=True)
    else:
        base = os.environ.get("BTGW_CACHE_DIR")
        uid = os.getuid() if hasattr(os, "getuid") else 0
        candidates = [
            pathlib.Path(base) / "host_tls" if base else pathlib.Path.home() / ".cache" / "btgw" / "host_tls",
            pathlib.Path("/tmp") / f"btgw-host-tls-{uid}",
        ]
        cache = None
        for cand in candidates:
            try:
                cand.mkdir(parents=True, exist_ok=True)
                cache = cand
                break
            except OSError:
                continue
        if cache is None:
            raise ConfigError("could not create TLS certificate cache directory")

    cert = cache / "cert.pem"
    key = cache / "key.pem"
    san_file = cache / "san.txt"

    hostname = socket.gethostname()
    sans = ["DNS:localhost", f"DNS:{hostname}", f"DNS:{hostname}.local", "IP:127.0.0.1"]
    for _iface, ip in ips:
        sans.append(f"IP:{ip}")
    san_str = ",".join(dict.fromkeys(sans))
    stamp = f"v2:{san_str}"

    if cert.exists() and key.exists() and san_file.exists():
        try:
            if san_file.read_text(encoding="utf-8").strip() == stamp:
                return cert, key
        except OSError:
            pass

    try:
        subprocess.run(
            [
                "openssl", "req", "-x509", "-newkey", "ec",
                "-pkeyopt", "ec_paramgen_curve:prime256v1",
                "-keyout", str(key), "-out", str(cert),
                "-days", "365", "-nodes",
                "-subj", "/CN=BTGW Host",
                "-addext", "basicConstraints=CA:FALSE",
                "-addext", "keyUsage=digitalSignature",
                "-addext", "extendedKeyUsage=serverAuth",
                "-addext", f"subjectAltName={san_str}",
            ],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    except (OSError, subprocess.CalledProcessError) as exc:
        raise ConfigError(f"failed to generate TLS certificate ({exc})") from exc
    san_file.write_text(stamp + "\n", encoding="utf-8")
    return cert, key


def _bad_segment(seg):
    return (
        seg in ("", ".", "..")
        or "/" in seg
        or "\\" in seg
        or "\x00" in seg
    )


def parse_mount(text):
    if "=" not in text:
        raise ConfigError(f"bad --mount {text} (want /prefix=/directory)")
    prefix, directory = text.split("=", 1)
    prefix = "/" + prefix.strip("/")
    parts = [p for p in prefix.split("/") if p]
    if not parts or any(_bad_segment(p) for p in parts):
        raise ConfigError(f"bad mount prefix {prefix}")
    if prefix in ("/api", "/ws") or prefix.startswith("/api/") or prefix.startswith("/ws/"):
        raise ConfigError("a mount must not cover /api or /ws")
    directory = os.path.abspath(directory)
    if not os.path.isdir(directory):
        raise ConfigError(f"mount directory does not exist: {directory}")
    return prefix, directory


def parse_board(text):
    if not text or text.startswith("["):
        raise ConfigError(f"bad --board {text}")
    host, sep, port_s = text.rpartition(":")
    if sep and port_s.isdigit():
        port = int(port_s)
        if not host or not (1 <= port <= 65535):
            raise ConfigError(f"bad --board {text}")
        return host, port
    return text, 80


def _safe_join(root, parts):
    root_real = os.path.realpath(root)
    cand = root_real
    for part in parts:
        if _bad_segment(part):
            return None
        cand = os.path.join(cand, part)
    cand_real = os.path.realpath(cand)
    try:
        if os.path.commonpath([root_real, cand_real]) != root_real:
            return None
    except ValueError:
        return None
    return cand_real


def resolve_static(web, mounts, url_path):
    """Return ('ok', path), ('miss', None), or ('bad', None)."""
    parts = []
    for seg in url_path.split("/"):
        if seg == "":
            continue
        seg = unquote(seg)
        if _bad_segment(seg):
            return "bad", None
        parts.append(seg)
    root = web
    rel = parts
    for prefix, directory in mounts:
        pre = [p for p in prefix.split("/") if p]
        if len(parts) >= len(pre) and parts[:len(pre)] == pre:
            root = directory
            rel = parts[len(pre):]
            break
    if not rel:
        rel = ["index.html"]
    full = _safe_join(root, rel)
    if full is None:
        return "bad", None
    if os.path.isdir(full):
        full = _safe_join(full, ["index.html"])
        if full is None:
            return "bad", None
    if not os.path.isfile(full):
        return "miss", None
    return "ok", full


def _split_peer_path(url, marker):
    parsed = urlparse(url)
    path = parsed.path
    if not path.startswith(marker):
        return None
    tail = path[len(marker):]
    name, _, rest = tail.partition("/")
    name = unquote(name)
    if not name or _bad_segment(name):
        return "", ""
    if marker.startswith("/api/"):
        rest = "/" + rest if rest else "/"
        if parsed.query:
            rest += "?" + parsed.query
    return name, rest


def _request_target(url):
    parsed = urlparse(url)
    if parsed.query:
        return parsed.path + "?" + parsed.query
    return parsed.path


def _header_map(head):
    lines = head.decode("latin1", "replace").split("\r\n")
    status = 502
    if lines and lines[0].startswith("HTTP/"):
        parts = lines[0].split()
        if len(parts) >= 2 and parts[1].isdigit():
            status = int(parts[1])
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            key, val = line.split(":", 1)
            headers[key.strip().lower()] = val.strip()
    return status, headers


def _host_header(ip, port):
    return ip if int(port) == 80 else f"{ip}:{port}"


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def address_string(self):
        return self.client_address[0]

    def log_message(self, fmt, *args):
        if getattr(self.server, "config", None) and self.server.config.quiet:
            return
        sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

    def _cors(self):
        self.send_header("Access-Control-Allow-Origin", CORS_ORIGIN)
        self.send_header("Access-Control-Allow-Methods", CORS_METHODS)
        self.send_header("Access-Control-Allow-Headers", CORS_HEADERS)
        self.send_header("Access-Control-Expose-Headers", CORS_EXPOSE)

    def _send(self, code, body, content_type="application/json", extra=None):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self._cors()
        if extra:
            for key, val in extra.items():
                self.send_header(key, val)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def _json_err(self, code, msg):
        # HTTP errors are a string, matching the firmware and fs.js
        # (`error === "proxy busy"`). WebSocket errors are objects.
        self._send(code, js({"ok": False, "error": msg}))

    def _read_body(self, limit=FILE_MAX):
        raw = self.headers.get("Content-Length")
        if not raw:
            return b""
        try:
            length = int(raw)
        except ValueError:
            self._json_err(400, "bad content length")
            return None
        if length < 0:
            self._json_err(400, "bad content length")
            return None
        if length > limit:
            self.close_connection = True
            self._json_err(413, "file too large")
            return None
        if length == 0:
            return b""
        return self.rfile.read(length)

    def _is_host_api(self, path):
        return path == "/api/host" or path.startswith("/api/host/")

    def _has_version_query(self):
        vals = parse_qs(urlparse(self.path).query).get("v")
        return bool(vals and vals[0])

    def do_OPTIONS(self):
        path = urlparse(self.path).path
        cfg = self.server.config
        if self._is_host_api(path):
            self._send(204, b"", "text/plain")
            return
        if (not cfg.direct or cfg.allow_targets) and path.startswith("/api/target/"):
            self._proxy_target_http("OPTIONS")
            return
        if cfg.direct and (path == "/api" or path.startswith("/api/")):
            self._proxy_direct("OPTIONS")
            return
        if not cfg.direct and path.startswith("/api/peer/"):
            self._proxy_peer_http("OPTIONS")
            return
        self._send(204, b"", "text/plain")

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path = urlparse(self.path).path
        cfg = self.server.config
        if self._is_host_api(path):
            self._host_api("GET")
            return
        if path == "/ws":
            if cfg.direct:
                self._proxy_direct_ws()
            else:
                self._local_ws()
            return
        if path.startswith("/ws/peer/"):
            self._proxy_peer_ws()
            return
        if path.startswith("/ws/target/"):
            self._proxy_target_ws()
            return
        if not cfg.direct and path.startswith("/api/peer/"):
            self._proxy_peer_http("GET")
            return
        if (not cfg.direct or cfg.allow_targets) and path.startswith("/api/target/"):
            self._proxy_target_http("GET")
            return
        if path == "/api" or path.startswith("/api/"):
            if cfg.direct:
                self._proxy_direct("GET")
            else:
                self._json_err(404, "not found")
            return
        if cfg.packs is not None and (path == "/packs" or path.startswith("/packs/")):
            self._serve_pack(path)
            return
        self._static(path)

    def do_PUT(self):
        self._write("PUT")

    def do_POST(self):
        self._write("POST")

    def do_DELETE(self):
        self._write("DELETE")

    def _write(self, method):
        path = urlparse(self.path).path
        cfg = self.server.config
        if self._is_host_api(path):
            self._host_api(method)
            return
        if not cfg.direct and path.startswith("/api/peer/"):
            self._proxy_peer_http(method)
            return
        if (not cfg.direct or cfg.allow_targets) and path.startswith("/api/target/"):
            self._proxy_target_http(method)
            return
        if cfg.direct and (path == "/api" or path.startswith("/api/")):
            self._proxy_direct(method)
            return
        self._json_err(404, "not found")

    def _proxy_direct(self, method):
        body = self._read_body()
        if body is None:
            return
        ip, port = self.server.config.board
        target = _request_target(self.path)
        self._run_proxy(self.server.config.lane, ip, port, method, target, body)

    def _proxy_peer_http(self, method):
        parts = _split_peer_path(self.path, "/api/peer/")
        if not parts or not parts[0]:
            self._json_err(404, "not found")
            return
        name, rest = parts
        browser = self.server.config.browser
        peers_on = browser.enabled if browser is not None else self.server.config.peers_enabled
        if not peers_on:
            self._json_err(403, "peer discovery is disabled")
            return
        found = browser.lookup(name) if browser else None
        if not found:
            self._json_err(404, "peer is not on this network")
            return
        body = self._read_body()
        if body is None:
            return
        display, ip, port = found
        link = self.server.config.links.get(display, ip, port)
        self._run_proxy(link.http, ip, port, method, rest, body)

    def _proxy_target_http(self, method):
        parts = _split_peer_path(self.path, "/api/target/")
        if not parts or not parts[0]:
            self._json_err(404, "not found")
            return
        raw_target, rest = parts
        try:
            host, port = parse_target(raw_target)
        except ConfigError as exc:
            self._json_err(400, str(exc))
            return
        if not is_target_allowed(host, self.server.config.allow_targets):
            self._json_err(403, "target host not allowed")
            return
        body = self._read_body()
        if body is None:
            return
        link = self.server.config.links.get(f"target:{host}:{port}", host, port)
        self._run_proxy(link.http, host, port, method, rest, body)

    def _run_proxy(self, lane, ip, port, method, target, body):
        self._proxy_started = False
        try:
            lane.run(lambda: self._forward_http(ip, port, method, target, body))
        except ProxyBusy:
            if not self._proxy_started:
                self._json_err(409, "proxy busy")
        except OSError as exc:
            if not self._proxy_started:
                self._json_err(502, f"could not reach the peer ({exc})")

    def _forward_http(self, ip, port, method, target, body):
        """Proxy one request. Raises OSError only before the status is sent."""
        ctype = self.headers.get("Content-Type")
        req_range = self.headers.get("Range")
        req = [
            f"{method} {target} HTTP/1.1",
            f"Host: {_host_header(ip, port)}",
            "Connection: close",
        ]
        if body:
            req.append(f"Content-Length: {len(body)}")
        if ctype:
            req.append(f"Content-Type: {ctype}")
        if req_range:
            req.append(f"Range: {req_range}")
        raw = ("\r\n".join(req) + "\r\n\r\n").encode()
        if body:
            raw += body
        sock = socket.create_connection((ip, port), timeout=8)
        try:
            sock.settimeout(120)
            sock.sendall(raw)
            head, rest = read_http_head(sock)
            status, headers = _header_map(head)
            resp_type = headers.get("content-type", "application/octet-stream")
            encoding = headers.get("content-encoding")
            content_range = headers.get("content-range")
            accept_ranges = headers.get("accept-ranges")
            length_hdr = headers.get("content-length")
            known = bool(length_hdr) and length_hdr.isdigit()
            declared = int(length_hdr) if known else None
            if declared is not None and declared > 8 * 1024 * 1024 * 1024:
                raise OSError("response too large")
            if not known:
                buffered = bytearray(rest)
                while len(buffered) <= RESP_BUFFER_MAX:
                    chunk = sock.recv(65536)
                    if not chunk:
                        break
                    buffered += chunk
                if len(buffered) > RESP_BUFFER_MAX:
                    raise OSError("response too large")
                rest = bytes(buffered)
                declared = len(rest)
            # Anything written after this cannot be replaced with a JSON error.
            self._proxy_started = True
            self.send_response(status)
            self.send_header("Content-Type", resp_type)
            self.send_header("Cache-Control", "no-store")
            self._cors()
            if encoding:
                self.send_header("Content-Encoding", encoding)
            if content_range:
                self.send_header("Content-Range", content_range)
            if accept_ranges:
                self.send_header("Accept-Ranges", accept_ranges)
            self.send_header("Content-Length", str(declared))
            self.end_headers()
            if self.command == "HEAD":
                if known:
                    _drain(sock, rest, int(length_hdr))
                return
            if known:
                _stream(self.wfile, sock, rest, int(length_hdr))
            elif rest:
                self.wfile.write(rest)
        except OSError:
            if self._proxy_started:
                return
            raise
        finally:
            try:
                sock.close()
            except OSError:
                pass

    def _accept_ws(self, key):
        self.send_response(101, "Switching Protocols")
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", ws_accept(key))
        self.end_headers()
        self.close_connection = True

    def _ws_key(self):
        key = self.headers.get("Sec-WebSocket-Key")
        if not key:
            self._json_err(400, "expected a WebSocket upgrade")
            return None
        return key.strip()

    def _proxy_direct_ws(self):
        if self.command != "GET":
            self._json_err(400, "expected a WebSocket upgrade")
            return
        key = self._ws_key()
        if not key:
            return
        if not self.server.config.ws_lock.acquire(timeout=WS_WAIT_S):
            self._json_err(409, "proxy busy")
            return
        sock = None
        try:
            ip, port = self.server.config.board
            try:
                sock, reader = ws_open(ip, port, "/ws")
            except OSError as exc:
                self._json_err(502, f"could not reach the peer ({exc})")
                return
            self._accept_ws(key)
            _shuttle(self.connection, self.rfile, self.wfile, sock, reader)
        finally:
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
            self.server.config.ws_lock.release()

    def _proxy_peer_ws(self):
        if self.command != "GET":
            self._json_err(400, "expected a WebSocket upgrade")
            return
        if self.server.config.direct:
            self._json_err(404, "not found")
            return
        key = self._ws_key()
        if not key:
            return
        parts = _split_peer_path(self.path, "/ws/peer/")
        if not parts or not parts[0]:
            self._json_err(404, "not found")
            return
        name = parts[0]
        browser = self.server.config.browser
        peers_on = browser.enabled if browser is not None else self.server.config.peers_enabled
        if not peers_on:
            self._json_err(403, "peer discovery is disabled")
            return
        found = browser.lookup(name) if browser else None
        if not found:
            self._json_err(404, "peer is not on this network")
            return
        display, ip, port = found
        link = self.server.config.links.get(display, ip, port)
        if not link.acquire_raw():
            self._json_err(409, "proxy busy")
            return
        sock = None
        try:
            try:
                sock, reader = ws_open(ip, port, "/ws")
            except OSError as exc:
                self._json_err(502, f"could not reach the peer ({exc})")
                return
            self._accept_ws(key)
            _shuttle(self.connection, self.rfile, self.wfile, sock, reader)
        finally:
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
            link.release_raw()

    def _proxy_target_ws(self):
        if self.command != "GET":
            self._json_err(400, "expected a WebSocket upgrade")
            return
        cfg = self.server.config
        if cfg.direct and not cfg.allow_targets:
            self._json_err(404, "not found")
            return
        parts = _split_peer_path(self.path, "/ws/target/")
        if not parts or not parts[0] or parts[1]:
            self._json_err(404, "not found")
            return
        try:
            host, port = parse_target(parts[0])
        except ConfigError as exc:
            self._json_err(400, str(exc))
            return
        if not is_target_allowed(host, cfg.allow_targets):
            self._json_err(403, "target host not allowed")
            return
        key = self._ws_key()
        if not key:
            return
        link = cfg.links.get(f"target:{host}:{port}", host, port)
        if not link.acquire_raw():
            self._json_err(409, "proxy busy")
            return
        sock = None
        try:
            try:
                sock, reader = ws_open(host, port, "/ws")
            except OSError as exc:
                self._json_err(502, f"could not reach the peer ({exc})")
                return
            self._accept_ws(key)
            _shuttle(self.connection, self.rfile, self.wfile, sock, reader)
        finally:
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
            link.release_raw()

    def _local_ws(self):
        if self.command != "GET":
            self._json_err(400, "expected a WebSocket upgrade")
            return
        key = self._ws_key()
        if not key:
            return
        self._accept_ws(key)
        client = ClientConn(self.wfile)
        self.server.config.hub.add(client)
        try:
            self._local_loop(client)
        except OSError:
            pass
        finally:
            client.close()
            self.server.config.hub.remove(client)

    def _local_loop(self, client):
        reasm = Reassembler(FRAME_MAX)
        while True:
            frame = read_frame(self.rfile)
            if frame is None:
                break
            fin, opcode, payload = frame
            if opcode == 8:
                client.send_frame(8, payload[:125])
                break
            if opcode == 9:
                client.send_frame(10, payload)
                continue
            if opcode == 10:
                continue
            try:
                done = reasm.push(fin, opcode, payload)
            except OverflowError:
                break
            if not done or done[0] != 1:
                continue
            self._ws_op(client, done[1])

    def _ws_op(self, client, data):
        try:
            msg = json.loads(data.decode())
        except (UnicodeError, json.JSONDecodeError):
            return
        if not isinstance(msg, dict) or not msg:
            return
        # The page serializes `node` first (web/js/wsapi.js). A later node
        # key is not a forward; the firmware's scanner has the same rule.
        first = next(iter(msg))
        if first == "node" and isinstance(msg.get("node"), str) and msg["node"]:
            self._forward_node(client, msg)
            return
        op = msg.get("op")
        mid = msg.get("id")
        browser = self.server.config.browser
        if op == "mdns.peers_config":
            params = msg.get("params") or {}
            if browser is not None and isinstance(params, dict) and "enabled" in params:
                on = bool(params["enabled"])
                self.server.config.peers_enabled = on
                browser.set_enabled(on)
                if not on:
                    self.server.config.links.close_all()
            en = browser.enabled if browser is not None else False
            client.send_json({"id": mid, "ok": True, "result": {"enabled": en}})
            return
        if op == "mdns.browse" and browser is not None and browser.enabled:
            browser.kick()
            time.sleep(0.3)
        if op in ("mdns.peers", "mdns.browse"):
            snap = browser.snapshot() if browser is not None else {
                "enabled": False, "peers": []
            }
            client.send_json({"id": mid, "ok": True, "result": snap})
            return
        client.send_json({
            "id": mid,
            "ok": False,
            "error": {"code": "unsupported", "message": "not supported on this host"},
        })

    def _forward_node(self, client, msg):
        node = msg["node"]
        mid = msg.get("id")
        browser = self.server.config.browser
        peers_on = browser.enabled if browser is not None else self.server.config.peers_enabled
        if not peers_on:
            client.send_json({
                "node": node,
                "id": mid,
                "ok": False,
                "error": {"code": "peer_connect", "message": "peer discovery is disabled"},
            })
            return
        found = browser.lookup(node) if browser is not None else None
        if not found:
            client.send_json({
                "node": node,
                "id": mid,
                "ok": False,
                "error": {"code": "not_found", "message": "peer is not on this network"},
            })
            return
        display, ip, port = found
        link = self.server.config.links.get(display, ip, port)
        try:
            link.forward(client, msg)
        except ProxyBusy:
            client.send_json({
                "node": display,
                "id": mid,
                "ok": False,
                "error": {"code": "busy", "message": "proxy busy"},
            })
        except OSError:
            client.send_json({
                "node": display,
                "id": mid,
                "ok": False,
                "error": {"code": "unreachable", "message": "could not reach the peer"},
            })

    def _upload_name(self):
        query = parse_qs(urlparse(self.path).query)
        named = query.get("name", [""])[0]
        if named:
            return named
        disp = self.headers.get("Content-Disposition") or ""
        for part in disp.split(";"):
            part = part.strip()
            if part.lower().startswith("filename="):
                return part.split("=", 1)[1].strip().strip('"')
        return ""

    def _host_anker_login(self):
        if not self.server.config.allow_remote_anker_login and not is_loopback_client(self.client_address[0]):
            msg = "Anker sign-in is only allowed from localhost (loopback)."
            self._send(403, js({
                "ok": False,
                "code": "forbidden",
                "anker_code": 0,
                "message": msg,
                "error": msg,
            }))
            return
        body = self._read_body(16384)
        if body is None:
            return
        try:
            req = json.loads(body.decode("utf-8")) if body else {}
        except (UnicodeError, json.JSONDecodeError):
            self._json_err(400, "invalid JSON body")
            return
        if not isinstance(req, dict):
            self._json_err(400, "expected a JSON object")
            return
        email = req.get("email")
        password = req.get("password")
        country = req.get("country") or "US"
        region = req.get("region") or None
        tz_offset_sec = req.get("tz_offset_sec", 0)
        fetch_devices = bool(req.get("fetch_devices", True))
        result = anker_cloud.login_and_discover(
            email,
            password,
            country=country,
            region=region,
            tz_offset_sec=tz_offset_sec,
            fetch_devices=fetch_devices,
        )
        if result.get("ok"):
            safe = {
                "ok": True,
                "user_id": result["user_id"],
                "region": result["region"],
                "country": result["country"],
                "devices": result.get("devices") or [],
            }
            if result.get("warning"):
                safe["warning"] = result["warning"]
            self._send(200, js(safe))
            return
        code = result.get("code") or "anker_error"
        msg = result.get("message") or "Anker sign-in failed."
        status = (
            400 if code == "bad_request"
            else 401 if code == "auth_failed"
            else 403 if code in ("captcha", "mfa")
            else 502
        )
        self._send(status, js({
            "ok": False,
            "code": code,
            "anker_code": result.get("anker_code", 0),
            "message": msg,
            "error": msg,
        }))

    def _host_api(self, method):
        path = urlparse(self.path).path
        if len(path) > 1 and path.endswith("/"):
            path = path[:-1]
        if path == "/api/host/anker/status" and method == "GET":
            self._send(200, js({"ok": True, "available": True}))
            return
        if path == "/api/host/anker/login" and method == "POST":
            self._host_anker_login()
            return
        store = self.server.config.assets
        if path == "/api/host/apps" and method == "GET":
            if store is None:
                self._json_err(404, "not found")
                return
            self._send(200, js({"ok": True, "apps": store.list_apps()}))
            return
        if path == "/api/host/apps" and method == "POST":
            if store is None:
                self._json_err(404, "not found")
                return
            body = self._read_body(IMPORT_MAX)
            if body is None:
                return
            try:
                added = store.import_zip(body, self._upload_name())
            except AssetError as exc:
                self._json_err(400, str(exc))
                return
            self._send(200, js({"ok": True, **added}))
            return
        prefix = "/api/host/apps/"
        if path.startswith(prefix) and method == "DELETE":
            if store is None:
                self._json_err(404, "not found")
                return
            app_id = unquote(path[len(prefix):])
            if not app_id or "/" in app_id:
                self._json_err(404, "not found")
                return
            try:
                removed = store.delete(app_id)
            except AssetError as exc:
                self._json_err(400, str(exc))
                return
            if not removed:
                self._json_err(404, "not an imported app")
                return
            self._send(200, js({"ok": True}))
            return
        self._json_err(404, "not found")

    def _serve_pack(self, path):
        cfg = self.server.config
        tail = path[len("/packs"):]
        parts = []
        for seg in tail.split("/"):
            if seg == "":
                continue
            seg = unquote(seg)
            if _bad_segment(seg):
                self._json_err(400, "bad path")
                return
            parts.append(seg)
        if not parts:
            self._json_err(404, "not found")
            return
        full = _safe_join(cfg.packs, parts)
        if full is None:
            self._json_err(400, "bad path")
            return
        if os.path.isdir(full):
            parts = parts + ["index.html"]
            full = _safe_join(cfg.packs, parts)
            if full is None:
                self._json_err(400, "bad path")
                return
        serve_path = None
        gzipped = False
        ext = os.path.splitext(full)[1].lower()
        if os.path.isfile(full):
            serve_path = full
        else:
            gz_parts = parts[:-1] + [parts[-1] + ".gz"]
            gz_full = _safe_join(cfg.packs, gz_parts)
            if gz_full is not None and os.path.isfile(gz_full):
                ae = (self.headers.get("Accept-Encoding") or "").lower()
                if "gzip" in ae or ext in (".json", ".html", ".htm"):
                    serve_path = gz_full
                    gzipped = True
        if serve_path is None:
            self._json_err(404, "not found")
            return
        ctype = MIME.get(ext, "application/octet-stream")
        is_pack_index = parts[-1].lower() in ("index.html", "index.htm")
        if is_pack_index and not cfg.direct:
            with open(serve_path, "rb") as handle:
                raw = handle.read()
            if gzipped:
                try:
                    raw = gzip.decompress(raw)
                except OSError:
                    gzipped = False
            raw = _inject_hosted_meta(raw, bool(cfg.packs))
            ae = (self.headers.get("Accept-Encoding") or "").lower()
            send_gz = gzipped and "gzip" in ae
            if send_gz:
                raw = gzip.compress(raw)
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            if send_gz:
                self.send_header("Content-Encoding", "gzip")
                self.send_header("Vary", "Accept-Encoding")
            self._cors()
            self.end_headers()
            if self.command != "HEAD":
                try:
                    self.wfile.write(raw)
                except OSError:
                    pass
            return
        is_no_store = parts == ["index.json"] or is_pack_index
        if not is_no_store and self._has_version_query():
            cache_control = "public, max-age=31536000, immutable"
        else:
            cache_control = "no-store"
        size = os.path.getsize(serve_path)
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(size))
        self.send_header("Cache-Control", cache_control)
        if gzipped:
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Vary", "Accept-Encoding")
        self._cors()
        self.end_headers()
        if self.command == "HEAD":
            return
        with open(serve_path, "rb") as handle:
            while True:
                chunk = handle.read(65536)
                if not chunk:
                    break
                try:
                    self.wfile.write(chunk)
                except OSError:
                    break

    def _static(self, path):
        cfg = self.server.config
        kind, full = "miss", None
        gz_fallback = False
        if cfg.assets is not None:
            parts = []
            bad = False
            for seg in path.split("/"):
                if seg == "":
                    continue
                seg = unquote(seg)
                if _bad_segment(seg):
                    bad = True
                    break
                parts.append(seg)
            if bad:
                kind = "bad"
            else:
                kind, full = cfg.assets.resolve(parts)
        if kind == "miss":
            kind, full = resolve_static(cfg.web, cfg.mounts, path)
        if kind == "miss" and not path.endswith("/") and not path.lower().endswith(".gz"):
            gz_kind, gz_full = resolve_static(cfg.web, cfg.mounts, path + ".gz")
            if gz_kind == "ok":
                kind, full = "ok", gz_full
                gz_fallback = True
        if kind == "bad":
            self._json_err(400, "bad path")
            return
        if kind != "ok":
            self._json_err(404, "not found")
            return
        logical = full[:-3] if gz_fallback else full
        ext = os.path.splitext(logical)[1].lower()
        ctype = MIME.get(ext, "application/octet-stream")
        ae = (self.headers.get("Accept-Encoding") or "").lower()
        accepts_gz = "gzip" in ae
        web_index = os.path.realpath(os.path.join(cfg.web, "index.html"))
        is_main_index = os.path.realpath(logical) == web_index
        if is_main_index and not cfg.direct:
            with open(full, "rb") as handle:
                raw = handle.read()
            if gz_fallback:
                try:
                    raw = gzip.decompress(raw)
                except OSError:
                    pass
            raw = _inject_hosted_meta(raw, bool(cfg.packs))
            send_gz = gz_fallback and accepts_gz
            if send_gz:
                raw = gzip.compress(raw)
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            if send_gz:
                self.send_header("Content-Encoding", "gzip")
                self.send_header("Vary", "Accept-Encoding")
            self._cors()
            self.end_headers()
            if self.command != "HEAD":
                try:
                    self.wfile.write(raw)
                except OSError:
                    pass
            return
        is_index = os.path.basename(logical).lower() in ("index.html", "index.htm")
        if not is_index and self._has_version_query():
            cache_control = "public, max-age=31536000, immutable"
        else:
            cache_control = "no-store"
        serve_path = full
        send_gz = gz_fallback
        if not gz_fallback and ext != ".gz" and accepts_gz:
            gz_sibling = full + ".gz"
            if os.path.isfile(gz_sibling):
                serve_path = gz_sibling
                send_gz = True
        if gz_fallback and not accepts_gz:
            with open(serve_path, "rb") as handle:
                raw = handle.read()
            try:
                raw = gzip.decompress(raw)
            except OSError:
                pass
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", cache_control)
            self._cors()
            self.end_headers()
            if self.command != "HEAD":
                try:
                    self.wfile.write(raw)
                except OSError:
                    pass
            return
        size = os.path.getsize(serve_path)
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(size))
        self.send_header("Cache-Control", cache_control)
        if send_gz:
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Vary", "Accept-Encoding")
        self._cors()
        self.end_headers()
        if self.command == "HEAD":
            return
        with open(serve_path, "rb") as handle:
            while True:
                chunk = handle.read(65536)
                if not chunk:
                    break
                try:
                    self.wfile.write(chunk)
                except OSError:
                    break


def _drain(sock, rest, length):
    got = len(rest)
    if got >= length:
        return
    left = length - got
    while left > 0:
        chunk = sock.recv(min(65536, left))
        if not chunk:
            break
        left -= len(chunk)


def _stream(wfile, sock, rest, length):
    if length <= 0:
        return
    first = rest[:length]
    if first:
        wfile.write(first)
    left = length - len(first)
    while left > 0:
        chunk = sock.recv(min(65536, left))
        if not chunk:
            break
        wfile.write(chunk)
        left -= len(chunk)


def _shuttle(browser_sock, browser_rfile, browser_wfile, board_sock, board_reader):
    """Move frames after both handshakes. Mask toward the board only."""

    def browser_to_board():
        try:
            while True:
                frame = read_frame(browser_rfile)
                if frame is None:
                    return
                fin, opcode, payload = frame
                write_frame(board_sock, opcode, payload, mask=True, fin=fin)
                if opcode == 8:
                    return
        except (OSError, OverflowError):
            return
        finally:
            try:
                board_sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    worker = threading.Thread(target=browser_to_board, name="ws-c2b", daemon=True)
    worker.start()
    try:
        while True:
            frame = read_frame(board_reader)
            if frame is None:
                break
            fin, opcode, payload = frame
            write_frame(browser_wfile, opcode, payload, mask=False, fin=fin)
            if opcode == 8:
                break
    except (OSError, OverflowError):
        pass
    finally:
        for end in (board_sock, browser_sock):
            try:
                end.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        worker.join(timeout=2)


class HostHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64
    allow_reuse_address = True

    def __init__(self, addr, config):
        self.config = config
        super().__init__(addr, Handler)

    def handle_error(self, request, client_address):
        if self.config.quiet:
            return
        super().handle_error(request, client_address)


class ThreadingHTTPSServer(HostHTTPServer):
    """Per-connection TLS handshake on worker threads so one stalled client never blocks accept()."""

    def __init__(self, addr, config, ssl_context):
        self.ssl_context = ssl_context
        super().__init__(addr, config)

    def finish_request(self, request, client_address):
        try:
            request.settimeout(15.0)
            tls_sock = self.ssl_context.wrap_socket(request, server_side=True)
            tls_sock.settimeout(None)
        except (ssl.SSLError, OSError) as exc:
            if not self.config.quiet:
                sys.stderr.write(
                    f"[HTTPS] {client_address[0]}:{client_address[1]} TLS handshake failed: {exc}\n"
                )
            return
        try:
            super().finish_request(tls_sock, client_address)
        finally:
            try:
                tls_sock.close()
            except OSError:
                pass


def default_web():
    here = os.path.dirname(os.path.abspath(__file__))
    return os.path.join(os.path.dirname(here), "web")


def build_config(
    web, mounts, board, browser, quiet=False, assets=None,
    packs=None, allow_targets=False, allow_remote_anker_login=False,
):
    cfg = Config()
    cfg.web = web
    cfg.mounts = sorted(mounts, key=lambda item: len(item[0]), reverse=True)
    cfg.board = board
    cfg.browser = browser
    cfg.quiet = quiet
    cfg.assets = assets
    cfg.packs = os.path.abspath(packs) if packs else None
    cfg.allow_targets = bool(allow_targets)
    cfg.allow_remote_anker_login = bool(allow_remote_anker_login)
    if board is None and browser is None:
        cfg.peers_enabled = False
    return cfg


def serve_background(httpd):
    thread = threading.Thread(
        target=httpd.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True,
    )
    thread.start()
    return thread


def run_server(
    web, addr, port, mounts, board, quiet=False, apps=None, imports=None,
    packs=None, https_port=0, allow_targets=False, lan_mdns=False,
    allow_remote_anker_login=False,
):
    """Bind and serve until the process stops. Used by the CLI and by the Android app."""
    if not os.path.isfile(os.path.join(web, "index.html")):
        raise FileNotFoundError(f"no index.html in {web}")
    if not (0 <= int(port) <= 65535):
        raise ConfigError(f"bad port {port}")
    https_port = int(https_port or 0)
    if not (0 <= https_port <= 65535):
        raise ConfigError(f"bad https port {https_port}")
    if packs is not None:
        packs = os.path.abspath(packs)
        if not os.path.isdir(packs):
            raise ConfigError(f"packs directory does not exist: {packs}")
    if apps is None:
        cand_apps = os.path.join(web, "apps")
        if os.path.isdir(cand_apps):
            apps = cand_apps
    try:
        store = open_store(apps, default_imports() if imports is None else imports)
    except AssetError as exc:
        raise ConfigError(str(exc)) from exc
    browser = None
    if board is None and lan_mdns:
        browser = Browser()
        browser.start()
    cfg = build_config(
        web, mounts, board, browser, quiet=quiet, assets=store,
        packs=packs, allow_targets=allow_targets,
        allow_remote_anker_login=allow_remote_anker_login,
    )
    httpsd = None
    ips = discover_ipv4_addrs() if (https_port > 0 or addr in ("0.0.0.0", "::", "")) else []
    try:
        httpd = HostHTTPServer((addr, int(port)), cfg)
    except OSError:
        if browser is not None:
            browser.stop()
        raise
    if https_port > 0:
        try:
            cert, key = ensure_tls_cert(ips)
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
            httpsd = ThreadingHTTPSServer((addr, https_port), cfg, ctx)
            serve_background(httpsd)
        except Exception:
            if browser is not None:
                browser.stop()
            httpd.server_close()
            raise
    if board:
        mode = f"board {board[0]}:{board[1]}"
    elif browser is not None:
        mode = "LAN mDNS _btgw._tcp"
    else:
        mode = "hosted static/packs — no LAN mDNS"
    shown = "127.0.0.1" if addr in ("0.0.0.0", "::", "") else addr
    print(f"btgw host on http://{shown}:{port}/  ({mode})", flush=True)
    if httpsd is not None:
        print(f"btgw host on https://{shown}:{https_port}/  ({mode})", flush=True)
    if addr in ("0.0.0.0", "::", ""):
        for iface, ip in ips:
            if httpsd is not None:
                print(
                    f"  {iface:14s}  https://{ip}:{https_port}/  (HTTP: http://{ip}:{port}/)",
                    flush=True,
                )
            else:
                print(f"  {iface:14s}  http://{ip}:{port}/", flush=True)
    elif addr not in ("127.0.0.1", "::1", "localhost"):
        print(f"bound {addr}:{port}", flush=True)
    if cfg.packs:
        print(f"packs {cfg.packs} -> /packs/", flush=True)
    try:
        httpd.serve_forever()
    finally:
        if httpsd is not None:
            stop_httpd(httpsd)
        if browser is not None:
            browser.stop()
        cfg.links.close_all()
        httpd.server_close()


def stop_httpd(httpd):
    httpd.shutdown()
    httpd.server_close()
