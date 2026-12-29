#!/usr/bin/env python3
"""Minimal WebSocket / BLE-WS (Nordic UART) / Serial client for the gateway's JSON API.

Stdlib only over TCP (--host), uses bleak when --ble is specified, and pyserial
when --serial is specified.

  python3 tools/wsapi.py sys.info
  python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 pex.list
  python3 tools/wsapi.py --serial /dev/ttyACM0 --baud 115200 sys.info
  python3 tools/wsapi.py --serial /dev/ttyACM0 --listen 5
"""
import argparse, base64, json, os, socket, struct, sys, time

class WS:
    def __init__(self, host, port=80, path="/ws", timeout=10):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
                        "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n" % (path, host, key)).encode())
        hdr = b""
        while b"\r\n\r\n" not in hdr:
            c = self.s.recv(1)
            if not c:
                raise RuntimeError("closed during handshake")
            hdr += c
        if b"101" not in hdr.split(b"\r\n")[0]:
            raise RuntimeError("upgrade refused: %s" % hdr.split(b"\r\n")[0])
        self.buf = b""

    def send(self, obj):
        p = json.dumps(obj).encode()
        m = os.urandom(4)
        # Extended length forms matter here: a script.draft payload is well over
        # the 125 bytes the short form can express.
        n = len(p)
        if n < 126:
            hdr = bytes([0x81, 0x80 | n])
        elif n < (1 << 16):
            hdr = bytes([0x81, 0x80 | 126]) + struct.pack("!H", n)
        else:
            hdr = bytes([0x81, 0x80 | 127]) + struct.pack("!Q", n)
        self.s.sendall(hdr + m + bytes(b ^ m[i % 4] for i, b in enumerate(p)))

    def recv(self, timeout=None):
        self.s.settimeout(timeout)
        try:
            h = self._need(2)
        except (socket.timeout, TimeoutError):
            return None
        if timeout is not None and timeout < 5.0:
            self.s.settimeout(5.0)
        ln = h[1] & 0x7F
        if ln == 126:
            ln = struct.unpack(">H", self._need(2))[0]
        elif ln == 127:
            ln = struct.unpack(">Q", self._need(8))[0]
        return self._need(ln).decode(errors="replace")

    def draft(self, script, source, chunk=600, run=True):
        """Push a Lua draft of any size. RAM only -- nothing is written to
        flash, which is the point of the draft tier; chunking exists so that
        stays true without needing a large per-connection receive buffer."""
        off, last = 0, None
        while off < len(source):
            part = source[off:off + chunk]
            final = (off + len(part)) >= len(source)
            self.send({"id": 1, "op": "script.draft", "params": {
                "script": script, "source": part, "offset": off,
                "final": final, "run": run}})
            while True:
                r = self.recv(timeout=8)
                if r is None:
                    raise RuntimeError("no reply to draft chunk at %d" % off)
                if r.startswith('{"id"'):
                    last = json.loads(r)
                    break
            if not last.get("ok"):
                return last
            off += len(part)
        return last

    def source(self, script):
        """Read back the source currently in effect, reassembling the pages.
        Returns (tier, text). The tier says which of draft/staged/committed
        answered, which is how you tell what is actually running."""
        out, off, tier = [], 0, None
        while True:
            self.send({"id": 1, "op": "script.source",
                       "params": {"script": script, "offset": off}})
            while True:
                r = self.recv(timeout=8)
                if r is None:
                    raise RuntimeError("no reply to script.source at %d" % off)
                if r.startswith('{"id"'):
                    break
            j = json.loads(r)
            if not j.get("ok"):
                return None, j.get("error", {}).get("message", "error")
            res = j["result"]
            tier = res["tier"]
            out.append(res["chunk"])
            off += res["bytes"]
            if res["eof"] or res["bytes"] == 0:
                break
        return tier, "".join(out)

    def close(self):
        """Send a proper close frame. Without it the device holds the slot
        until keepalive expires, and a handful of test runs exhaust them."""
        try:
            m = os.urandom(4)
            self.s.sendall(bytes([0x88, 0x80]) + m)
            self.s.close()
        except OSError:
            pass

    def _need(self, n):
        while len(self.buf) < n:
            d = self.s.recv(4096)
            if not d:
                raise RuntimeError("closed")
            self.buf += d
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

NUS_RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
NUS_TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


class BLEWS:
    """Async BLE client for the gateway's NUS-framed JSON-RPC service."""

    def __init__(self, target):
        self.target = target
        self._client = None
        self._rx = None
        self._tx = None
        self._chunk = 20
        self._buf = bytearray()
        self._lines = None
        self._disconnected = None

    def _on_disconnect(self, _client):
        if self._disconnected is not None:
            self._disconnected.set()

    def _on_notify(self, _sender, data):
        self._buf.extend(data)
        while True:
            idx = self._buf.find(b"\n")
            if idx < 0:
                break
            raw = bytes(self._buf[:idx]).rstrip(b"\r")
            del self._buf[:idx + 1]
            if raw and self._lines is not None:
                self._lines.put_nowait(raw.decode("utf-8", errors="replace"))

    async def connect(self):
        import asyncio
        from bleak import BleakClient, BleakScanner

        self._lines = asyncio.Queue()
        self._disconnected = asyncio.Event()
        dev = None
        for _ in range(2):
            dev = await BleakScanner.find_device_by_address(self.target, timeout=8.0)
            if dev is None and ":" not in self.target:
                dev = await BleakScanner.find_device_by_name(self.target, timeout=6.0)
            if dev is not None:
                break
            await asyncio.sleep(1.0)
        if dev is None:
            raise RuntimeError("BLE device '%s' not found" % self.target)

        for attempt in range(2):
            self._disconnected.clear()
            self._client = BleakClient(dev, disconnected_callback=self._on_disconnect, timeout=15.0)
            await self._client.connect()
            self._rx = self._client.services.get_characteristic(NUS_RX_UUID)
            self._tx = self._client.services.get_characteristic(NUS_TX_UUID)
            if self._rx is None or self._tx is None:
                await self.close()
                raise RuntimeError("Target does not expose NUS BLE-WS service")
            max_w = getattr(self._rx, "max_write_without_response_size", None)
            self._chunk = int(max_w) if (max_w and max_w >= 20) else max(20, getattr(self._client, "mtu_size", 23) - 3)
            await self._client.start_notify(self._tx, self._on_notify)
            await asyncio.sleep(0.25)
            if self._client.is_connected and not self._disconnected.is_set():
                return
            await self.close()
            if attempt == 0:
                await asyncio.sleep(0.8)
        raise ConnectionError("BLE link dropped immediately after connect")

    async def send(self, obj):
        if self._client is None or not self._client.is_connected:
            raise ConnectionError("BLE link not connected")
        raw = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
        for off in range(0, len(raw), self._chunk):
            await self._client.write_gatt_char(self._rx, raw[off : off + self._chunk], response=False)

    async def recv(self, timeout=8.0):
        import asyncio
        try:
            return await asyncio.wait_for(self._lines.get(), timeout=timeout)
        except asyncio.TimeoutError:
            return None

    async def close(self):
        if self._client is not None:
            try:
                if self._client.is_connected:
                    await self._client.disconnect()
            except Exception:
                pass
            self._client = None


class SerialWS:
    """Serial (USB CDC-ACM / UART) client for BTGW's multiplexed JSON-RPC stream.

    Opens the port with DTR=True, RTS=False so ESP32 USB-Serial/JTAG and RP2
    TinyUSB CDC detect host connection without triggering ESP32 auto-reset.
    Ignores interleaved MCUmgr serial frames (0x06 0x09 / 0x04 0x14) and raw
    console log lines (forwarded to optional `on_raw` callback).
    """

    def __init__(self, port, baud=115200, on_raw=None):
        self.port = port
        self.baud = int(baud)
        self.on_raw = on_raw
        self._ser = None
        self._buf = bytearray()

    def connect(self):
        import serial

        ser = serial.Serial()
        ser.port = self.port
        ser.baudrate = self.baud
        ser.timeout = 0.05
        ser.dtr = True
        ser.rts = False
        ser.open()
        try:
            ser.dtr = True
            ser.rts = False
        except Exception:
            pass
        try:
            ser.reset_input_buffer()
        except Exception:
            pass
        self._ser = ser
        self._buf.clear()

    def send(self, obj):
        if self._ser is None or not self._ser.is_open:
            raise ConnectionError("Serial port not connected")
        raw = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
        self._ser.write(raw)
        self._ser.flush()

    def recv(self, timeout=8.0):
        if self._ser is None or not self._ser.is_open:
            return None
        deadline = time.monotonic() + (timeout if timeout is not None else 3600.0)
        while True:
            idx = self._buf.find(b"\n")
            if idx >= 0:
                raw = bytes(self._buf[:idx]).rstrip(b"\r")
                del self._buf[: idx + 1]
                if not raw:
                    continue
                if len(raw) >= 2 and raw[:2] in (b"\x06\x09", b"\x04\x14"):
                    continue
                text = raw.decode("utf-8", errors="replace")
                stripped = text.lstrip(" \t")
                if stripped.startswith("{"):
                    return stripped
                if self.on_raw:
                    self.on_raw(text)
                continue
            rem = deadline - time.monotonic()
            if rem <= 0:
                return None
            self._ser.timeout = min(0.05, rem)
            chunk = self._ser.read(max(1, self._ser.in_waiting or 1))
            if chunk:
                self._buf.extend(chunk)

    def close(self):
        if self._ser is not None:
            try:
                self._ser.dtr = False
                self._ser.rts = False
            except Exception:
                pass
            try:
                self._ser.close()
            except Exception:
                pass
            self._ser = None


def _parse_sub_arg(sub_arg):
    """Parse --sub spec like 'sys,log' or 'usb_meter:usb_meter.readout' or JSON."""
    if not sub_arg:
        return None
    s = sub_arg.strip()
    if s.startswith("{"):
        return json.loads(s)
    core = []
    pex = {}
    for tok in s.split(","):
        tok = tok.strip()
        if not tok:
            continue
        if ":" in tok:
            mod, ev = tok.split(":", 1)
            mod = mod.strip()
            ev = ev.strip() or "*"
            pex.setdefault(mod, []).append(ev)
        else:
            core.append(tok)
    return {"core": core, "pex": pex}


async def _run_ble(a):
    ws = BLEWS(a.ble)
    await ws.connect()
    try:
        sub_params = _parse_sub_arg(a.sub)
        if sub_params is not None:
            req = {"id": 999, "op": "sys.sub", "params": sub_params}
            if a.node:
                req = {"node": a.node, **req}
            await ws.send(req)
            deadline = time.time() + 5.0
            while time.time() < deadline:
                r = await ws.recv(timeout=max(0.2, deadline - time.time()))
                if r is None or '"id":999' in r or '"id": 999' in r:
                    break
        if a.op:
            req = {"id": 1, "op": a.op, "params": json.loads(a.params)}
            if a.node:
                req = {"node": a.node, **req}
            await ws.send(req)
            deadline = time.time() + 10.0
            while time.time() < deadline:
                r = await ws.recv(timeout=max(0.2, deadline - time.time()))
                if r is None:
                    break
                print(r)
                if '"id":1' in r or '"id": 1' in r:
                    break
        if a.listen:
            end = time.time() + a.listen
            while time.time() < end:
                line = await ws.recv(timeout=max(0.2, end - time.time()))
                if line:
                    print(line)
    finally:
        await ws.close()


def _run_serial(a):
    ws = SerialWS(a.serial, baud=a.baud)
    ws.connect()
    try:
        sub_params = _parse_sub_arg(a.sub)
        if sub_params is not None:
            req = {"id": 999, "op": "sys.sub", "params": sub_params}
            if a.node:
                req = {"node": a.node, **req}
            ws.send(req)
            deadline = time.time() + 5.0
            while time.time() < deadline:
                r = ws.recv(timeout=max(0.2, deadline - time.time()))
                if r is None or '"id":999' in r or '"id": 999' in r:
                    break
        if a.op:
            req = {"id": 1, "op": a.op, "params": json.loads(a.params)}
            if a.node:
                req = {"node": a.node, **req}
            ws.send(req)
            deadline = time.time() + 10.0
            while time.time() < deadline:
                r = ws.recv(timeout=max(0.2, deadline - time.time()))
                if r is None:
                    break
                print(r)
                if '"id":1' in r or '"id": 1' in r:
                    break
        if a.listen:
            end = time.time() + a.listen
            while time.time() < end:
                line = ws.recv(timeout=max(0.2, end - time.time()))
                if line:
                    print(line)
    finally:
        ws.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("op", nargs="?")
    ap.add_argument("params", nargs="?", default="{}")
    ap.add_argument("--host", default="192.168.8.1")
    ap.add_argument("--port", type=int, default=80)
    ap.add_argument("--node", help="optional peer mDNS name to forward the op to")
    ap.add_argument("--ble", help="connect over BLE Nordic UART (MAC address or name) instead of TCP")
    ap.add_argument("--serial", help="connect over USB CDC-ACM / UART serial device (e.g. /dev/ttyACM0)")
    ap.add_argument("--baud", type=int, default=115200, help="serial baud rate (default: 115200)")
    ap.add_argument("--sub", help="Pipe Protocol v2 subscription (e.g. 'sys,log,usb_meter:usb_meter.readout' or JSON)")
    ap.add_argument("--listen", type=float, default=0, metavar="SECONDS",
                    help="after the reply, print events for this long")
    a = ap.parse_args()

    if a.ble:
        import asyncio
        asyncio.run(_run_ble(a))
        return

    if a.serial:
        _run_serial(a)
        return

    ws = WS(a.host, port=a.port)
    sub_params = _parse_sub_arg(a.sub)
    if sub_params is not None:
        req = {"id": 999, "op": "sys.sub", "params": sub_params}
        if a.node:
            req = {"node": a.node, **req}
        ws.send(req)
        deadline = time.time() + 5.0
        while time.time() < deadline:
            r = ws.recv(timeout=max(0.2, deadline - time.time()))
            if r is None or '"id":999' in r or '"id": 999' in r:
                break
    if a.op:
        req = {"id": 1, "op": a.op, "params": json.loads(a.params)}
        if a.node:
            req = {"node": a.node, **req}
        ws.send(req)
        deadline = time.time() + 8.0
        while time.time() < deadline:
            r = ws.recv(timeout=max(0.2, deadline - time.time()))
            if r is None:
                break
            print(r)
            if '"id":1' in r or '"id": 1' in r:
                break
    if a.listen:
        end = time.time() + a.listen
        while time.time() < end:
            line = ws.recv(timeout=max(0.2, end - time.time()))
            if line:
                print(line)
    ws.close()

if __name__ == "__main__":
    main()
