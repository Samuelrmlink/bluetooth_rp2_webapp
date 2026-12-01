"""Minimal RFC 6455 frames. Stdlib only.

The browser handshake is answered here. A board connection does its own
handshake; those HTTP bytes are never forwarded as a WebSocket payload.
"""

import base64
import hashlib
import os
import socket
import struct

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
# Firmware frames are a few KB (WS_TX_MAX). Cap a proxied frame so a
# hostile peer cannot force an unbounded buffer.
FRAME_MAX = 1024 * 1024


def ws_accept(key):
    dig = hashlib.sha1((key.strip() + WS_GUID).encode()).digest()
    return base64.b64encode(dig).decode()


class SockReader:
    """Bytes already pulled past an HTTP header, then the socket."""

    def __init__(self, sock, pre=b""):
        self.sock = sock
        self.buf = bytearray(pre)

    def read(self, n):
        if n <= 0:
            return b""
        while len(self.buf) < n:
            chunk = self.sock.recv(max(n - len(self.buf), 4096))
            if not chunk:
                break
            self.buf += chunk
        take = min(n, len(self.buf))
        out = bytes(self.buf[:take])
        del self.buf[:take]
        return out


def _read_exact(src, n):
    buf = bytearray()
    while len(buf) < n:
        if isinstance(src, SockReader):
            chunk = src.read(n - len(buf))
        elif hasattr(src, "recv"):
            chunk = src.recv(n - len(buf))
        else:
            chunk = src.read(n - len(buf))
        if not chunk:
            return None
        buf += chunk
    return bytes(buf)


def read_frame(src, limit=FRAME_MAX):
    """Return (fin, opcode, payload) or None at EOF. Payload is unmasked."""
    hdr = _read_exact(src, 2)
    if not hdr:
        return None
    fin = bool(hdr[0] & 0x80)
    opcode = hdr[0] & 0x0F
    ln = hdr[1] & 0x7F
    if ln == 126:
        ext = _read_exact(src, 2)
        if not ext:
            return None
        ln = struct.unpack("!H", ext)[0]
    elif ln == 127:
        ext = _read_exact(src, 8)
        if not ext:
            return None
        ln = struct.unpack("!Q", ext)[0]
    if ln > limit:
        raise OverflowError(f"websocket frame is {ln} bytes")
    mask = _read_exact(src, 4) if hdr[1] & 0x80 else None
    data = _read_exact(src, ln) if ln else b""
    if data is None:
        return None
    if mask:
        data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
    return fin, opcode, data


def encode_frame(opcode, payload, mask, fin=True):
    if isinstance(payload, str):
        payload = payload.encode()
    ln = len(payload)
    if ln > FRAME_MAX:
        raise OverflowError(f"websocket frame is {ln} bytes")
    b0 = (0x80 if fin else 0) | (opcode & 0x0F)
    mask_bit = 0x80 if mask else 0
    if ln < 126:
        hdr = bytes([b0, mask_bit | ln])
    elif ln < 65536:
        hdr = bytes([b0, mask_bit | 126]) + struct.pack("!H", ln)
    else:
        hdr = bytes([b0, mask_bit | 127]) + struct.pack("!Q", ln)
    if not mask:
        return hdr + payload
    key = os.urandom(4)
    masked = bytes(b ^ key[i % 4] for i, b in enumerate(payload))
    return hdr + key + masked


def write_frame(dst, opcode, payload, mask, fin=True):
    blob = encode_frame(opcode, payload, mask=mask, fin=fin)
    if hasattr(dst, "sendall"):
        dst.sendall(blob)
    else:
        dst.write(blob)
        flush = getattr(dst, "flush", None)
        if flush:
            flush()


class Reassembler:
    """Join continuation frames. Control frames are returned immediately."""

    def __init__(self, limit=FRAME_MAX):
        self.limit = limit
        self.buf = bytearray()
        self.op = None

    def push(self, fin, opcode, payload):
        if opcode in (8, 9, 10):
            return opcode, payload
        if opcode == 0:
            if self.op is None:
                return None
            self.buf += payload
        elif opcode in (1, 2):
            self.op = opcode
            self.buf = bytearray(payload)
        else:
            return None
        if len(self.buf) > self.limit:
            raise OverflowError("websocket message too large")
        if not fin:
            return None
        out = (self.op, bytes(self.buf))
        self.op = None
        self.buf = bytearray()
        return out


def read_http_head(sock, limit=65536):
    """Read status/headers. Returns (head_bytes, leftover_body)."""
    data = bytearray()
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(4096)
        if not chunk:
            break
        data += chunk
        if len(data) > limit and b"\r\n\r\n" not in data:
            raise OSError("response headers too large")
    head, sep, rest = bytes(data).partition(b"\r\n\r\n")
    if not sep:
        raise OSError("no HTTP response")
    return head, rest


def ws_open(ip, port, path="/ws", timeout=8):
    """Connect as a WebSocket client. Returns (sock, SockReader) past the 101."""
    sock = socket.create_connection((ip, port), timeout=timeout)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError:
        pass
    key = base64.b64encode(os.urandom(16)).decode()
    host = ip if int(port) == 80 else f"{ip}:{port}"
    req = (
        f"GET {path} HTTP/1.1\r\n"
        f"Host: {host}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"
    )
    try:
        sock.sendall(req.encode())
        head, rest = read_http_head(sock)
    except Exception:
        sock.close()
        raise
    if not head.startswith(b"HTTP/1.1 101") and not head.startswith(b"HTTP/1.0 101"):
        sock.close()
        raise OSError("websocket upgrade failed")
    sock.settimeout(None)
    return sock, SockReader(sock, rest)
