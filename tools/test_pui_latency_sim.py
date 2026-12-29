#!/usr/bin/env python3
"""
Automated E2E BLE Latency + SD-Read Latency Verification Suite for BTGW Pebble UI
(Dynamic Multi-Device Attached-Only Architecture).

Starts tools/pui_sim_server.py on an ephemeral port (default 8797 — NEVER touches 8765 or 8795!)
with realistic simulated BLE RTT/jitter (--latency-ms 220 --jitter-ms 60) and async SD/6h read
latency (--sd-latency-ms 45), then runs:

  Layer 1 (default, fast, no QEMU needed):
    - WebSocket protocol & latency stress test against real compiled C pui_core.c + pui_meter.c + anker_pui.c:
      1. Handshake & pui.home: verify all 4 attached devices (anker/c1000_0, anker/p160_1,
         meter/m_0, meter/m_1), frame < 950 B, zero fake `demo` widgets, clean Root menu.
      2. Prime 160W (/anker/p160_1, /anker/p160_1/graph, /anker/p160_1/graph/opts):
         verify 6-hour history graph (dt=300000, gm=3 -> ONLY Total+C1 on wire), toggle C2 & C3 ON
         -> full 6h backfill < 950 B, act 91 zoom/pan < 950 B (including 0xFFFF idle C3 verification),
         and async Refresh 6h (act 525).
      3. KM003C (/meter/m_0): rapid 80ms-spaced continuous-hold act 91 v2 zoom-out burst
         (strides 1->2->4->10->30->60->300s) and pan-left burst to -2h00m (7200s) under 220±60ms
         BLE RTT + 45ms SD latency; verify order, coherence, < 950 B, zero mask violations.
      4. KM003C channel-toggle backfill at -1h00m (3600s): toggle CC1 (act 22) + PWR (act 24) ON,
         verify historical backfill patch includes ONLY {0,1,2,4} (NOT CC2), < 950 B.
      5. KM003C /meter/m_0/sessions: switch Live (9000s) -> SD Archive ("20261229-091500", 2700s)
         + deep SD pan@1800s -> back to Live Capture (>= 9000s).
      6. 2nd USB meter KM001 (/meter/m_1): verify independent 5V/0.85A live capture (1800s) +
         slot-1 async SD pan@1200s.
      7. Cross-check all frames < 950 B, mask_violations == 0, tx_oversize_warnings == 0, RTT stats.

  Layer 2 (optional --with-qemu):
    - Installs Pebble Emery watchapp via `pebble install --emulator emery`, injects realistic
      QEMU button presses/holds across Home Deck (top & scrolled), Prime 160W Dashboard, 6h Graph,
      6h Graph Options (toggle C2/C3), KM003C Live Graph, Zoom+Pan into SD history, KM003C Graph
      Options (toggle CC1/CC2), Older SD Captures, and Archived Capture view.

Usage:
  python3 tools/test_pui_latency_sim.py
  python3 tools/test_pui_latency_sim.py --port 8797 --latency-ms 220 --jitter-ms 60 --sd-latency-ms 45
  python3 tools/test_pui_latency_sim.py --with-qemu --screenshots-dir /tmp/pui_qemu_shots
"""
import argparse
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM_SCRIPT = os.path.join(ROOT, "tools/pui_sim_server.py")
PEBBLE_DIR = os.path.join(ROOT, "pebble")

BLE_FRAME_LIMIT = 950
STRIDE_TABLE_V2 = (1, 2, 4, 10, 30, 60, 300)


def encode_act91_v2(end_age_s: int, stride_code: int, direction: int = 0, holding: bool = False) -> int:
    """
    act 91 v2 encoding (bit 23 = 1):
      [0..16]  = req_end_age_s (0..131071)
      [17..19] = stride_code (0..6 -> 1, 2, 4, 10, 30, 60, 300s)
      [20..21] = dir (0=none/zoom, 1=older/left, 2=newer/right)
      [22]     = holding (1 if button held)
      [23]     = 1 (v2 marker)
    """
    return (
        (1 << 23)
        | ((1 if holding else 0) << 22)
        | ((direction & 0x3) << 20)
        | ((stride_code & 0x7) << 17)
        | (end_age_s & 0x1FFFF)
    )


def decode_series_map(g_list: list) -> dict:
    """Return {ch_idx: bytes} for graph element id=2 entries in a `g` array."""
    out = {}
    if not isinstance(g_list, list):
        return out
    for item in g_list:
        if isinstance(item, list) and len(item) >= 3 and item[0] == 2:
            ch = int(item[1])
            raw = base64.b64decode(item[2]) if item[2] else b""
            out[ch] = raw
    return out


# ---- Async RFC 6455 WebSocket Test Client (stdlib only) ----

class AsyncWsClient:
    def __init__(self, host: str, port: int, path: str = "/ws", timeout: float = 5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode())
        hdr = b""
        while b"\r\n\r\n" not in hdr and len(hdr) < 8192:
            c = self.sock.recv(1)
            if not c:
                raise RuntimeError("WS closed during handshake")
            hdr += c
        if b"101" not in hdr.split(b"\r\n")[0]:
            raise RuntimeError(f"WS upgrade failed: {hdr.split(b'\\r\\n')[0]!r}")

        self._buf = b""
        self._send_lock = threading.Lock()
        self._state_lock = threading.Lock()
        self._cond = threading.Condition(self._state_lock)
        self._next_id = 1
        self._sent_ts = {}      # id -> monotonic ts
        self._replies = {}      # id -> (msg_dict, byte_len, recv_ts, rtt_ms)
        self.events = []        # list of (msg_dict, byte_len, recv_ts)
        self.all_frames = []    # list of (byte_len, recv_ts, msg_dict)
        self.max_frame_bytes = 0
        self.oversize_frames = []
        self.closed = False
        self.err = None

        self.sock.settimeout(0.5)
        self._reader = threading.Thread(target=self._read_loop, name="ws-test-rx", daemon=True)
        self._reader.start()

    def _need(self, n: int):
        while len(self._buf) < n:
            if self.closed:
                return None
            try:
                chunk = self.sock.recv(max(4096, n - len(self._buf)))
            except socket.timeout:
                continue
            if not chunk:
                return None
            self._buf += chunk
        out = self._buf[:n]
        self._buf = self._buf[n:]
        return out

    def _read_loop(self):
        try:
            while not self.closed:
                h = self._need(2)
                if not h:
                    break
                op = h[0] & 0x0F
                masked = (h[1] & 0x80) != 0
                ln = h[1] & 0x7F
                if ln == 126:
                    b = self._need(2)
                    if not b:
                        break
                    ln = struct.unpack("!H", b)[0]
                elif ln == 127:
                    b = self._need(8)
                    if not b:
                        break
                    ln = struct.unpack("!Q", b)[0]
                mask = self._need(4) if masked else b""
                pay = self._need(ln) if ln else b""
                if pay is None:
                    break
                if masked:
                    pay = bytes(pay[i] ^ mask[i & 3] for i in range(len(pay)))
                if op == 8:
                    break
                if op == 9:
                    with self._send_lock:
                        self.sock.sendall(bytes([0x8A, 0x80]) + os.urandom(4))
                    continue
                if op != 1:
                    continue
                recv_ts = time.monotonic()
                byte_len = len(pay)
                txt = pay.decode("utf-8", errors="replace")
                try:
                    obj = json.loads(txt)
                except Exception:
                    continue
                with self._cond:
                    self.all_frames.append((byte_len, recv_ts, obj))
                    if byte_len > self.max_frame_bytes:
                        self.max_frame_bytes = byte_len
                    if byte_len >= BLE_FRAME_LIMIT:
                        self.oversize_frames.append((byte_len, obj))
                    if "id" in obj:
                        rid = obj["id"]
                        t0 = self._sent_ts.get(rid)
                        rtt_ms = (recv_ts - t0) * 1000.0 if t0 is not None else 0.0
                        self._replies[rid] = (obj, byte_len, recv_ts, rtt_ms)
                    elif "evt" in obj:
                        self.events.append((obj, byte_len, recv_ts))
                    self._cond.notify_all()
        except Exception as e:
            self.err = e
        finally:
            self.closed = True
            with self._cond:
                self._cond.notify_all()

    def send_rpc(self, op: str, params: dict = None) -> int:
        with self._send_lock:
            rid = self._next_id
            self._next_id += 1
            payload = json.dumps({"id": rid, "op": op, "params": params or {}}, separators=(",", ":")).encode("utf-8")
            m = os.urandom(4)
            n = len(payload)
            if n < 126:
                hdr = bytes([0x81, 0x80 | n])
            elif n < 65536:
                hdr = bytes([0x81, 0x80 | 126]) + struct.pack("!H", n)
            else:
                hdr = bytes([0x81, 0x80 | 127]) + struct.pack("!Q", n)
            with self._state_lock:
                self._sent_ts[rid] = time.monotonic()
            self.sock.sendall(hdr + m + bytes(b ^ m[i & 3] for i, b in enumerate(payload)))
            return rid

    def wait_reply(self, rid: int, timeout: float = 5.0):
        deadline = time.monotonic() + timeout
        with self._cond:
            while rid not in self._replies:
                if self.closed:
                    raise RuntimeError(f"WS closed while waiting for reply id={rid} (err={self.err})")
                rem = deadline - time.monotonic()
                if rem <= 0:
                    raise TimeoutError(f"Timed out waiting for RPC reply id={rid}")
                self._cond.wait(timeout=rem)
            return self._replies[rid]

    def call(self, op: str, params: dict = None, timeout: float = 5.0):
        rid = self.send_rpc(op, params)
        return self.wait_reply(rid, timeout=timeout)

    def event_cursor(self) -> int:
        with self._state_lock:
            return len(self.events)

    def wait_events(self, start_idx: int, pred, min_count: int = 1, timeout: float = 5.0) -> list:
        deadline = time.monotonic() + timeout
        with self._cond:
            while True:
                matched = [ev for ev in self.events[start_idx:] if pred(ev[0])]
                if len(matched) >= min_count:
                    return matched
                if self.closed:
                    return matched
                rem = deadline - time.monotonic()
                if rem <= 0:
                    return matched
                self._cond.wait(timeout=rem)

    def close(self):
        self.closed = True
        try:
            with self._send_lock:
                self.sock.sendall(bytes([0x88, 0x80]) + os.urandom(4))
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


# ---- Sim Server Lifecycle ----

def wait_for_port(host: str, port: int, timeout: float = 15.0, proc=None):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc is not None and proc.poll() is not None:
            raise RuntimeError(f"Simulator exited early with rc={proc.returncode}")
        try:
            s = socket.create_connection((host, port), timeout=0.5)
            s.close()
            return
        except OSError:
            time.sleep(0.1)
    raise TimeoutError(f"Simulator did not open {host}:{port} within {timeout}s")


def start_sim_server(host: str, port: int, latency_ms: int, jitter_ms: int, sd_latency_ms: int):
    cmd = [
        sys.executable,
        SIM_SCRIPT,
        "--host", host,
        "--port", str(port),
        "--latency-ms", str(latency_ms),
        "--jitter-ms", str(jitter_ms),
        "--sd-latency-ms", str(sd_latency_ms),
        "--capture-fixture",
    ]
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    logs = []

    def _drain():
        for line in proc.stdout:
            logs.append(line.rstrip("\n"))

    threading.Thread(target=_drain, name="sim-log-drain", daemon=True).start()
    connect_host = "127.0.0.1" if host == "0.0.0.0" else host
    try:
        wait_for_port(connect_host, port, timeout=15.0, proc=proc)
    except Exception:
        if proc.poll() is None:
            proc.terminate()
        time.sleep(0.15)
        print("Sim server failed to start. Output:\n" + "\n".join(logs), file=sys.stderr)
        raise
    return proc, logs


# ---- Layer 1: Protocol & Latency Stress Client Test ----

def run_layer1(host: str, port: int, latency_ms: int, jitter_ms: int, sd_latency_ms: int) -> dict:
    print(f"\n=== LAYER 1: Multi-Device Protocol & BLE/SD Latency Stress Test (ws://{host}:{port}/ws) ===")
    print(f"    Profile: BLE RTT={latency_ms}±{jitter_ms}ms | SD/6h async={sd_latency_ms}ms")
    ws = AsyncWsClient(host, port)
    rtts = []
    try:
        # 1. Handshake & subscribe
        for op, params in (("sys.services", {}), ("sys.sub", {"proto": 2}), ("sys.ping", {})):
            msg, blen, _, rtt = ws.call(op, params)
            assert msg.get("ok") is True, f"{op} failed: {msg}"
            rtts.append(rtt)
            assert blen < BLE_FRAME_LIMIT, f"{op} frame too large: {blen} B"

        # Verify Home Deck contains all 4 attached devices, fits < 950 B, and has zero fake demo widgets!
        h_msg, h_len, _, rtt = ws.call("pui.home", {})
        rtts.append(rtt)
        assert h_msg.get("ok") is True, f"pui.home failed: {h_msg}"
        assert h_len < BLE_FRAME_LIMIT, f"pui.home frame exceeded 950 B: {h_len} B"
        h_res = h_msg["result"]
        deck_pairs = [tuple(x) for x in (h_res.get("deck") or [])]
        item_pairs = [(it.get("mod"), it.get("wid")) for it in (h_res.get("items") or [])]
        expected_pairs = [
            ("anker", "c1000_0"),
            ("anker", "p160_1"),
            ("meter", "m_0"),
            ("meter", "m_1"),
        ]
        assert deck_pairs == expected_pairs, f"Expected 4 attached devices in deck {expected_pairs}, got {deck_pairs}"
        assert item_pairs == expected_pairs, f"Expected 4 attached devices in items {expected_pairs}, got {item_pairs}"
        for it in h_res.get("items") or []:
            assert it.get("mod") != "demo", f"Fake demo widget found in pui.home: {it}"
            assert "/demo" not in (it.get("target") or ""), f"Fake /demo target in pui.home: {it}"

        # Also check Root menu ("/") has zero /demo entries
        r_msg, r_len, _, rtt = ws.call("pui.open", {"path": "/"})
        rtts.append(rtt)
        assert r_msg.get("ok") is True and r_len < BLE_FRAME_LIMIT, f"Root menu open err/len={r_len}"
        root_paths = [row.get("open") for row in ((r_msg["result"].get("s") or {}).get("rows") or [])]
        assert all("/demo" not in (p or "") for p in root_paths), f"Fake /demo mount in Root menu: {root_paths}"
        for need_p in ("/anker/c1000_0", "/anker/p160_1", "/meter/m_0", "/meter/m_1", "/sys"):
            assert need_p in root_paths, f"Missing {need_p} in Root menu: {root_paths}"
        print(
            f"  [1/8] Handshake + pui.home OK (len={h_len} B < 950 B, 4 attached devices: "
            f"{[f'{m}/{w}' for m, w in item_pairs]}, 0 demo widgets, ping RTT={rtts[2]:.1f} ms)"
        )

        # 2. Prime 160W (/anker/p160_1, /anker/p160_1/graph, /anker/p160_1/graph/opts)
        p160_dash, p160_dlen, _, rtt = ws.call("pui.open", {"path": "/anker/p160_1"})
        rtts.append(rtt)
        assert p160_dash.get("ok") is True and p160_dlen < BLE_FRAME_LIMIT, f"p160 dash err/len={p160_dlen}"

        p160_g, p160_glen, _, rtt = ws.call("pui.open", {"path": "/anker/p160_1/graph"})
        rtts.append(rtt)
        assert p160_g.get("ok") is True, f"pui.open /anker/p160_1/graph failed: {p160_g}"
        assert p160_glen < BLE_FRAME_LIMIT, f"/anker/p160_1/graph exceeded 950 B: {p160_glen} B"
        p160_res = p160_g["result"]
        p160_els = (p160_res.get("s") or {}).get("el") or []
        p160_gel = next((e for e in p160_els if e.get("type") == "graph"), None)
        assert p160_gel is not None and int(p160_gel.get("dt") or 0) == 300000, (
            f"Expected Prime 160W graph dt=300000 (5m), got {p160_gel}"
        )
        p160_v = p160_res.get("v") or {}
        assert p160_v.get("gm") == 3, f"Expected Prime 160W initial gm=3 (Total+C1), got {p160_v.get('gm')}"
        assert int(p160_v.get("gtot") or 0) == 73, f"Expected Prime 160W 73 records (6h), got {p160_v.get('gtot')}"
        p160_smap0 = decode_series_map(p160_v.get("g"))
        assert set(p160_smap0.keys()) == {0, 1}, (
            f"Prime 160W initial wire channels must be ONLY {{0,1}}, got {set(p160_smap0.keys())}"
        )
        assert len(p160_smap0[0]) >= 60 and len(set(p160_smap0[0])) > 3, (
            f"Prime 160W 6h history should be multi-phase non-flat, pts={len(p160_smap0[0])}"
        )

        # Open /anker/p160_1/graph/opts and toggle C2 (522) & C3 (523) ON
        p160_opt, p160_olen, _, rtt = ws.call("pui.open", {"path": "/anker/p160_1/graph/opts"})
        rtts.append(rtt)
        assert p160_opt.get("ok") is True and p160_olen < BLE_FRAME_LIMIT
        for aid, lbl in ((522, "C2 W ON"), (523, "C3 W ON")):
            tm, tl, _, rtt = ws.call("pui.act", {"path": "/anker/p160_1/graph/opts", "id": aid})
            rtts.append(rtt)
            assert tm.get("ok") is True and lbl in (tm["result"].get("toast") or ""), f"p160 toggle {aid} failed: {tm}"
            assert tl < BLE_FRAME_LIMIT

        # Re-open /anker/p160_1/graph (cache hit) -> verify 4-channel backfill < 950 B
        p160_re, p160_relen, _, rtt = ws.call("pui.open", {"path": "/anker/p160_1/graph", "have": p160_res["hash"]})
        rtts.append(rtt)
        assert p160_re.get("ok") is True and p160_re["result"].get("hit") is True
        assert p160_relen < BLE_FRAME_LIMIT, f"Prime 160W 4-ch reopen exceeded 950 B: {p160_relen} B"
        p160_rv = p160_re["result"].get("v") or {}
        assert p160_rv.get("gm") == 15, f"Expected Prime 160W gm=15 after toggling C2+C3, got {p160_rv.get('gm')}"
        p160_smap4 = decode_series_map(p160_rv.get("g"))
        assert set(p160_smap4.keys()) == {0, 1, 2, 3}, f"Expected all 4 P160 channels, got {set(p160_smap4.keys())}"

        # act 91 zoom (stride=2 -> full 6h span) & pan (age=20, stride=1) on /anker/p160_1/graph < 950 B!
        val_p160_zoom = encode_act91_v2(end_age_s=0, stride_code=1, direction=0, holding=False)
        pz_msg, pz_len, _, rtt = ws.call("pui.act", {"path": "/anker/p160_1/graph", "id": 91, "val": val_p160_zoom})
        rtts.append(rtt)
        assert pz_msg.get("ok") is True and pz_len < BLE_FRAME_LIMIT, f"p160 act91 zoom err/len={pz_len}"
        pz_patch = pz_msg["result"].get("patch") or {}
        assert pz_patch.get("p") == "/anker/p160_1/graph" and pz_patch.get("gm") == 15 and pz_patch.get("gstr") == 2
        pz_smap = decode_series_map(pz_patch.get("g"))
        assert set(pz_smap.keys()) == {0, 1, 2, 3}, f"p160 zoom channels mismatch: {set(pz_smap.keys())}"
        # Verify C3 has BOTH 0 (0xFFFF idle intervals) AND >0 (5V active interval)!
        assert min(pz_smap[3]) == 0 and max(pz_smap[3]) > 0, (
            f"Expected Prime 160W C3 history to contain both 0xFFFF idle (0) and active (>0), got {list(pz_smap[3])}"
        )

        val_p160_pan = encode_act91_v2(end_age_s=20, stride_code=0, direction=1, holding=False)
        pp_msg, pp_len, _, rtt = ws.call("pui.act", {"path": "/anker/p160_1/graph", "id": 91, "val": val_p160_pan})
        rtts.append(rtt)
        assert pp_msg.get("ok") is True and pp_len < BLE_FRAME_LIMIT, f"p160 act91 pan err/len={pp_len}"
        assert (pp_msg["result"].get("patch") or {}).get("gage") == 20

        # Async "Refresh 6h" (act 525) triggers hist_req_fn -> delivers updated 6h patch after --sd-latency-ms
        ev_p160_ref = ws.event_cursor()
        rf_msg, rf_len, _, rtt = ws.call("pui.act", {"path": "/anker/p160_1/graph", "id": 525})
        rtts.append(rtt)
        assert rf_msg.get("ok") is True and rf_len < BLE_FRAME_LIMIT
        rf_evs = ws.wait_events(
            ev_p160_ref,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/anker/p160_1/graph"
            and int((e.get("data") or {}).get("gtot") or 0) == 73,
            min_count=1,
            timeout=5.0,
        )
        assert rf_evs, "Missing async 6h refresh patch for /anker/p160_1/graph"
        assert rf_evs[-1][1] < BLE_FRAME_LIMIT
        print(
            f"  [2/8] Prime 160W 6h Graph OK (open={p160_glen} B, dt=300000, gm=3->15, "
            f"4ch_reopen={p160_relen} B, zoom={pz_len} B, pan={pp_len} B, async_refresh={rf_evs[-1][1]} B)"
        )

        # 3. Open KM003C (/meter/m_0) and verify initial state & mask compliance
        msg, blen, _, rtt = ws.call("pui.open", {"path": "/meter/m_0"})
        rtts.append(rtt)
        assert msg.get("ok") is True, f"pui.open /meter/m_0 failed: {msg}"
        assert blen < BLE_FRAME_LIMIT, f"pui.open /meter/m_0 exceeded 950 B: {blen} B"
        res = msg["result"]
        assert res.get("path") == "/meter/m_0", f"unexpected path: {res.get('path')}"
        v = res.get("v") or {}
        gtot0 = int(v.get("gtot") or 0)
        assert 9000 <= gtot0 <= 9030, f"Expected initial KM003C gtot ~9000, got {gtot0}"
        assert v.get("gm") == 3, f"Expected initial mask gm=3 (VBUS+IBUS), got {v.get('gm')}"
        smap0 = decode_series_map(v.get("g"))
        assert set(smap0.keys()) == {0, 1}, f"Initial wire channels must be ONLY {{0,1}}, got {set(smap0.keys())}"
        assert len(smap0[0]) >= 32 and len(smap0[1]) >= 32, f"Expected initial history points, got {[len(x) for x in smap0.values()]}"
        assert len(set(smap0[1])) > 1, "Initial IBUS history should not be flat constant"
        print(f"  [3/8] Open KM003C /meter/m_0 OK (len={blen} B, gtot={gtot0}s, gm=3, ch={sorted(smap0.keys())}, pts={len(smap0[0])})")

        # 4. Rapid 80ms-spaced continuous hold act 91 zoom-out + pan-left stress burst on /meter/m_0!
        # Phase A: zoom-out across strides 1 -> 2 -> 4 -> 10 -> 30 -> 60 -> 300
        ev_start_zoom = ws.event_cursor()
        zoom_reqs = []
        t_burst0 = time.monotonic()
        for scode in range(7):
            val = encode_act91_v2(end_age_s=0, stride_code=scode, direction=0, holding=(scode < 6))
            rid = ws.send_rpc("pui.act", {"path": "/meter/m_0", "id": 91, "val": val})
            zoom_reqs.append((rid, STRIDE_TABLE_V2[scode]))
            time.sleep(0.080)

        zoom_loading_cnt = 0
        zoom_sync_strides = []
        for rid, _ in zoom_reqs:
            reply, rlen, _, rtt = ws.wait_reply(rid, timeout=6.0)
            rtts.append(rtt)
            assert reply.get("ok") is True, f"zoom act 91 failed: {reply}"
            assert rlen < BLE_FRAME_LIMIT, f"zoom reply > 950 B: {rlen} B"
            rres = reply["result"]
            if rres.get("loading"):
                zoom_loading_cnt += 1
            elif isinstance(rres.get("patch"), dict):
                p = rres["patch"]
                zoom_sync_strides.append(int(p.get("gstr", 0)))
                ch_keys = set(decode_series_map(p.get("g")).keys())
                assert ch_keys.issubset({0, 1}), f"Mask violation in sync zoom patch: {ch_keys}"

        assert zoom_loading_cnt >= 2, f"Expected >=2 async SD loading replies on coarse zoom strides, got {zoom_loading_cnt}"
        zoom_sd_events = ws.wait_events(
            ev_start_zoom,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and "gstr" in (e.get("data") or {}),
            min_count=zoom_loading_cnt,
            timeout=6.0,
        )
        assert len(zoom_sd_events) >= zoom_loading_cnt, (
            f"Expected {zoom_loading_cnt} async SD zoom patches, got {len(zoom_sd_events)}"
        )
        zoom_sd_strides = [int(ev[0]["data"]["gstr"]) for ev in zoom_sd_events[:zoom_loading_cnt]]
        assert zoom_sd_strides == sorted(zoom_sd_strides), f"Zoom async SD strides arrived out of order: {zoom_sd_strides}"
        assert zoom_sd_strides[-1] == 300, f"Expected final zoom stride=300s, got {zoom_sd_strides}"
        for ev_obj, ev_len, _ in zoom_sd_events:
            assert ev_len < BLE_FRAME_LIMIT, f"Zoom SD patch > 950 B: {ev_len} B"
            ch_keys = set(decode_series_map(ev_obj["data"].get("g")).keys())
            assert ch_keys == {0, 1}, f"Mask violation in async zoom patch: {ch_keys}"

        # Phase B: rapid 80ms-spaced continuous pan-left hold to -2h00m (7200s) at stride 60s (scode=5)
        ev_start_pan = ws.event_cursor()
        pan_targets = [600, 1200, 1800, 2400, 3600, 4800, 6000, 7200]
        pan_reqs = []
        for idx, age in enumerate(pan_targets):
            is_hold = idx < (len(pan_targets) - 1)
            val = encode_act91_v2(end_age_s=age, stride_code=5, direction=1 if is_hold else 0, holding=is_hold)
            rid = ws.send_rpc("pui.act", {"path": "/meter/m_0", "id": 91, "val": val})
            pan_reqs.append((rid, age))
            time.sleep(0.080)

        pan_loading_cnt = 0
        for rid, _ in pan_reqs:
            reply, rlen, _, rtt = ws.wait_reply(rid, timeout=6.0)
            rtts.append(rtt)
            assert reply.get("ok") is True, f"pan act 91 failed: {reply}"
            assert rlen < BLE_FRAME_LIMIT, f"pan reply > 950 B: {rlen} B"
            if reply["result"].get("loading"):
                pan_loading_cnt += 1

        assert pan_loading_cnt == len(pan_targets), (
            f"Expected all {len(pan_targets)} deep pan requests to trigger async SD load, got {pan_loading_cnt}"
        )
        pan_sd_events = ws.wait_events(
            ev_start_pan,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and "gage" in (e.get("data") or {}),
            min_count=pan_loading_cnt,
            timeout=8.0,
        )
        assert len(pan_sd_events) >= pan_loading_cnt, (
            f"Expected {pan_loading_cnt} async SD pan patches, got {len(pan_sd_events)}"
        )
        pan_ages = [int(ev[0]["data"]["gage"]) for ev in pan_sd_events[:pan_loading_cnt]]
        hold_ages = pan_ages[:-1]
        assert hold_ages == sorted(hold_ages), f"Pan-left hold ages arrived out of order: {hold_ages}"
        assert pan_ages[-1] == 7200, f"Final release pan age should be 7200s (-2h00m), got {pan_ages[-1]}"

        pan_2h_series = decode_series_map(pan_sd_events[pan_loading_cnt - 1][0]["data"].get("g"))
        assert set(pan_2h_series.keys()) == {0, 1}, f"Mask violation during pan: {set(pan_2h_series.keys())}"
        vbus_2h_mean = sum(pan_2h_series[0]) / max(1, len(pan_2h_series[0]))
        t_burst_ms = (time.monotonic() - t_burst0) * 1000.0
        print(
            f"  [4/8] KM003C 80ms Zoom+Pan stress OK in {t_burst_ms:.0f}ms | "
            f"sync_strides={zoom_sync_strides} sd_strides={zoom_sd_strides} | "
            f"pan_ages={pan_ages} (vbus@-2h00m q={vbus_2h_mean:.1f})"
        )

        # 5. Toggle CC1 (act 22) + PWR (act 24) ON while panned back at -1h00m (3600s)
        ev_pre_1h = ws.event_cursor()
        val_1h = encode_act91_v2(end_age_s=3600, stride_code=4, direction=0, holding=False)  # stride=30s
        reply, _, _, rtt = ws.call("pui.act", {"path": "/meter/m_0", "id": 91, "val": val_1h})
        rtts.append(rtt)
        assert reply.get("ok") is True and reply["result"].get("loading") is True
        evs_1h_before = ws.wait_events(
            ev_pre_1h,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and (e.get("data") or {}).get("gage") == 3600,
            min_count=1,
            timeout=5.0,
        )
        assert evs_1h_before, "Missing SD patch for -1h00m baseline"
        vbus_1h_series = decode_series_map(evs_1h_before[-1][0]["data"].get("g"))
        vbus_1h_mean = sum(vbus_1h_series[0]) / max(1, len(vbus_1h_series[0]))
        assert vbus_1h_mean > vbus_2h_mean + 50, (
            f"Expected real 20V profile at -1h00m (q={vbus_1h_mean:.1f}) > 5V/9V at -2h00m (q={vbus_2h_mean:.1f})"
        )

        opt_msg, opt_len, _, rtt = ws.call("pui.open", {"path": "/meter/m_0/opts"})
        rtts.append(rtt)
        assert opt_msg.get("ok") is True and opt_len < BLE_FRAME_LIMIT, f"opts open err/len={opt_len}"
        for aid, label in ((22, "CC1 ON"), (24, "Power ON")):
            tmsg, tlen, _, rtt = ws.call("pui.act", {"path": "/meter/m_0/opts", "id": aid})
            rtts.append(rtt)
            assert tmsg.get("ok") is True and label in (tmsg["result"].get("toast") or ""), f"toggle {aid} failed: {tmsg}"
            assert tlen < BLE_FRAME_LIMIT

        re_msg, re_len, _, rtt = ws.call("pui.open", {"path": "/meter/m_0", "have": res["hash"]})
        rtts.append(rtt)
        assert re_msg.get("ok") is True and re_msg["result"].get("hit") is True and re_len < BLE_FRAME_LIMIT

        ev_backfill = ws.event_cursor()
        bf_reply, _, _, rtt = ws.call("pui.act", {"path": "/meter/m_0", "id": 91, "val": val_1h})
        rtts.append(rtt)
        assert bf_reply.get("ok") is True and bf_reply["result"].get("loading") is True
        bf_events = ws.wait_events(
            ev_backfill,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and (e.get("data") or {}).get("gage") == 3600
            and (e.get("data") or {}).get("gm") == 0x17,
            min_count=1,
            timeout=5.0,
        )
        assert bf_events, "Missing historical backfill SD patch with CC1+PWR at -1h00m"
        bf_obj, bf_len, _ = bf_events[-1]
        assert bf_len < BLE_FRAME_LIMIT, f"4-channel backfill patch exceeded 950 B: {bf_len} B"
        bf_data = bf_obj["data"]
        bf_smap = decode_series_map(bf_data.get("g"))
        assert set(bf_smap.keys()) == {0, 1, 2, 4}, (
            f"Backfill must contain EXACTLY VBUS+IBUS+CC1+PWR {{0,1,2,4}} (NOT CC2=3!), got {set(bf_smap.keys())}"
        )
        cc1_1h_mean = sum(bf_smap[2]) / len(bf_smap[2])
        pwr_1h_mean = sum(bf_smap[4]) / len(bf_smap[4])
        assert 60 <= cc1_1h_mean <= 130, f"Unexpected CC1 historical value at -1h00m: q={cc1_1h_mean:.1f}"
        assert 115 <= pwr_1h_mean <= 215, f"Unexpected PWR historical value at -1h00m: q={pwr_1h_mean:.1f}"
        print(
            f"  [5/8] KM003C Channel-toggle backfill at -1h00m OK (len={bf_len} B, gm=0x17, "
            f"ch={sorted(bf_smap.keys())}, CC1_q={cc1_1h_mean:.1f}, PWR_q={pwr_1h_mean:.1f})"
        )

        # 6. Open /meter/m_0/sessions, switch to older SD archive ("20261229-091500" 2700s), then back to Live!
        s_msg, s_len, _, rtt = ws.call("pui.open", {"path": "/meter/m_0/sessions"})
        rtts.append(rtt)
        assert s_msg.get("ok") is True, f"open /meter/m_0/sessions failed: {s_msg}"
        assert s_len < BLE_FRAME_LIMIT, f"/meter/m_0/sessions > 950 B: {s_len} B"
        s_rows = (s_msg["result"].get("s") or {}).get("rows") or []
        row_titles = [r.get("t", "") for r in s_rows]
        live_row = next((r for r in s_rows if "live" in (r.get("t", "").lower())), None)
        arch_row = next((r for r in s_rows if "20261229-091500" in r.get("t", "")), None)
        assert live_row is not None and arch_row is not None, f"Missing live/archive rows in sessions: {row_titles}"
        live_act = int(live_row["act"])
        arch_act = int(arch_row["act"])

        ev_sw = ws.event_cursor()
        sw_msg, sw_len, _, rtt = ws.call("pui.act", {"path": "/meter/m_0/sessions", "id": arch_act})
        rtts.append(rtt)
        assert sw_msg.get("ok") is True and sw_len < BLE_FRAME_LIMIT, f"switch archive failed: {sw_msg}"
        sw_evs = ws.wait_events(
            ev_sw,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and (e.get("data") or {}).get("gtot") == 2700,
            min_count=1,
            timeout=5.0,
        )
        assert sw_evs, "Missing /meter/m_0 patch with gtot=2700 after selecting 45m archive"

        ev_arch_pan = ws.event_cursor()
        val_arch = encode_act91_v2(end_age_s=1800, stride_code=3, direction=0, holding=False)  # stride=10s
        ap_msg, _, _, rtt = ws.call("pui.act", {"path": "/meter/m_0", "id": 91, "val": val_arch})
        rtts.append(rtt)
        assert ap_msg.get("ok") is True and ap_msg["result"].get("loading") is True
        arch_evs = ws.wait_events(
            ev_arch_pan,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and (e.get("data") or {}).get("gage") == 1800
            and (e.get("data") or {}).get("gtot") == 2700,
            min_count=1,
            timeout=5.0,
        )
        assert arch_evs, "Missing SD patch for deep pan inside 45m archived capture"
        assert arch_evs[-1][1] < BLE_FRAME_LIMIT

        ev_live = ws.event_cursor()
        lv_msg, lv_len, _, rtt = ws.call("pui.act", {"path": "/meter/m_0/sessions", "id": live_act})
        rtts.append(rtt)
        assert lv_msg.get("ok") is True and lv_len < BLE_FRAME_LIMIT
        lv_evs = ws.wait_events(
            ev_live,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_0"
            and int((e.get("data") or {}).get("gtot") or 0) >= 9000,
            min_count=1,
            timeout=5.0,
        )
        assert lv_evs, "Missing /meter/m_0 patch restoring gtot>=9000 after switching back to Live Capture"
        restored_gtot = int(lv_evs[-1][0]["data"]["gtot"])
        print(
            f"  [6/8] /meter/m_0/sessions switch OK (Live 9000s -> Archive 2700s + SD pan@1800s -> Live {restored_gtot}s)"
        )

        # 7. Open 2nd USB meter KM001 (/meter/m_1) and verify independent 5V/0.85A live data + slot-1 SD pan!
        m1_msg, m1_len, _, rtt = ws.call("pui.open", {"path": "/meter/m_1"})
        rtts.append(rtt)
        assert m1_msg.get("ok") is True, f"pui.open /meter/m_1 failed: {m1_msg}"
        assert m1_len < BLE_FRAME_LIMIT, f"/meter/m_1 open exceeded 950 B: {m1_len} B"
        m1_res = m1_msg["result"]
        m1_v = m1_res.get("v") or {}
        m1_gtot = int(m1_v.get("gtot") or 0)
        assert 1800 <= m1_gtot <= 1860, f"Expected KM001 gtot ~1800s, got {m1_gtot}"
        assert m1_v.get("gm") == 3, f"Expected KM001 independent gm=3 (unaffected by KM003C gm=0x17!), got {m1_v.get('gm')}"
        m1_smap = decode_series_map(m1_v.get("g"))
        assert set(m1_smap.keys()) == {0, 1}, f"KM001 wire channels must be ONLY {{0,1}}, got {set(m1_smap.keys())}"
        m1_vbus_q = sum(m1_smap[0]) / max(1, len(m1_smap[0]))
        assert 35 <= m1_vbus_q <= 60, f"Expected KM001 ~5.05V (q~46), got q={m1_vbus_q:.1f}"

        ev_m1_pan = ws.event_cursor()
        val_m1 = encode_act91_v2(end_age_s=1200, stride_code=3, direction=0, holding=False)  # stride=10s > 1024s RAM
        m1p_msg, _, _, rtt = ws.call("pui.act", {"path": "/meter/m_1", "id": 91, "val": val_m1})
        rtts.append(rtt)
        assert m1p_msg.get("ok") is True and m1p_msg["result"].get("loading") is True
        m1_evs = ws.wait_events(
            ev_m1_pan,
            lambda e: e.get("evt") == "pui.patch"
            and (e.get("data") or {}).get("p") == "/meter/m_1"
            and (e.get("data") or {}).get("gage") == 1200,
            min_count=1,
            timeout=5.0,
        )
        assert m1_evs, "Missing slot-1 async SD patch for /meter/m_1 at age=1200s"
        assert m1_evs[-1][1] < BLE_FRAME_LIMIT
        print(
            f"  [7/8] 2nd USB Meter KM001 /meter/m_1 OK (len={m1_len} B, gtot={m1_gtot}s, "
            f"gm=3, vbus_q={m1_vbus_q:.1f} ~5.05V, slot1_sd_pan={m1_evs[-1][1]} B)"
        )

        # 8. Cross-check all frames & server-side telemetry stats
        assert not ws.oversize_frames, f"Client observed frames >= 950 B: {[(l, o) for l, o in ws.oversize_frames]}"
        st_msg, _, _, rtt = ws.call("sim.stats", {})
        rtts.append(rtt)
        sstats = st_msg.get("result") or {}
        assert sstats.get("mask_violations") == 0, f"Server reported mask violations: {sstats}"
        assert sstats.get("tx_oversize_warnings") == 0, f"Server reported oversize frames: {sstats}"
        assert sstats.get("sd_fetches", 0) >= 11, f"Expected >=11 async SD fetches, got {sstats}"
        assert sstats.get("p160_hist_fetches", 0) >= 1, f"Expected >=1 async Prime 160W 6h fetch, got {sstats}"

        avg_rtt = sum(rtts) / max(1, len(rtts))
        min_rtt = min(rtts)
        max_rtt = max(rtts)
        if latency_ms >= 50:
            assert min_rtt >= max(0, latency_ms - jitter_ms - 40), f"RTT unexpectedly low: {min_rtt:.1f}ms"
        print(
            f"  [8/8] Compliance & stats OK | frames={len(ws.all_frames)} | "
            f"max_frame={ws.max_frame_bytes} B (<950 B) | sd_fetches={sstats['sd_fetches']} | "
            f"p160_6h_fetches={sstats['p160_hist_fetches']} | "
            f"RTT min/avg/max={min_rtt:.1f}/{avg_rtt:.1f}/{max_rtt:.1f} ms | mask_violations=0"
        )
        print("LAYER 1 PASS!")
        return {
            "frames": len(ws.all_frames),
            "max_frame_bytes": ws.max_frame_bytes,
            "sd_fetches": sstats["sd_fetches"],
            "p160_hist_fetches": sstats["p160_hist_fetches"],
            "rtt_min_ms": round(min_rtt, 1),
            "rtt_avg_ms": round(avg_rtt, 1),
            "rtt_max_ms": round(max_rtt, 1),
            "mask_violations": sstats["mask_violations"],
        }
    finally:
        ws.close()


# ---- Layer 2: Optional Full Pebble Emery QEMU Visual & Interactive Test ----

class QemuButtonDriver:
    """Sends real QemuButton press/hold/release packets directly to running Pebble QEMU."""

    BTN_BACK = 1
    BTN_UP = 2
    BTN_SELECT = 4
    BTN_DOWN = 8

    def __init__(self, platform: str = "emery"):
        from libpebble2.communication.transports.websocket import MessageTargetPhone, WebsocketTransport
        from libpebble2.communication.transports.websocket.protocol import WebSocketRelayQemu
        from libpebble2.communication.transports.qemu.protocol import QemuButton, QemuPacket

        self._QemuButton = QemuButton
        self._QemuPacket = QemuPacket
        self._WebSocketRelayQemu = WebSocketRelayQemu
        self._target = MessageTargetPhone()
        info_path = os.path.join(tempfile.gettempdir(), "pb-emulator.json")
        if not os.path.exists(info_path):
            raise RuntimeError(f"QEMU emulator info not found at {info_path}")
        info = json.load(open(info_path))
        plat_map = info.get(platform) or {}
        if not plat_map:
            raise RuntimeError(f"No running '{platform}' emulator entry in {info_path}")
        emu_entry = next(iter(plat_map.values()))
        pypkjs_port = int(emu_entry["pypkjs"]["port"])
        self.transport = WebsocketTransport(f"ws://127.0.0.1:{pypkjs_port}/")
        self.transport.connect()

    def set_state(self, mask: int):
        btn = self._QemuButton(state=mask)
        pkt = self._QemuPacket(data=btn)
        pkt.serialise()
        self.transport.send_packet(
            self._WebSocketRelayQemu(protocol=pkt.protocol, data=btn.serialise()),
            target=self._target,
        )

    def tap(self, btn: int, hold_s: float = 0.12, settle_s: float = 0.45):
        self.set_state(btn)
        time.sleep(hold_s)
        self.set_state(0)
        if settle_s > 0:
            time.sleep(settle_s)

    def hold(self, btn: int, hold_s: float = 1.5, settle_s: float = 0.6):
        self.set_state(btn)
        time.sleep(hold_s)
        self.set_state(0)
        if settle_s > 0:
            time.sleep(settle_s)

    def close(self):
        try:
            self.set_state(0)
            self.transport.close()
        except Exception:
            pass


def _capture_screenshot(emulator: str, out_path: str) -> float:
    t0 = time.monotonic()
    subprocess.check_call(
        ["pebble", "screenshot", "--emulator", emulator, out_path],
        cwd=PEBBLE_DIR,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
    )
    return (time.monotonic() - t0) * 1000.0


def run_layer2_qemu(host: str, port: int, emulator: str, shots_dir: str):
    print(f"\n=== LAYER 2: Pebble '{emulator}' QEMU Visual & Interactive Test ===")
    os.makedirs(shots_dir, exist_ok=True)

    pbw = os.path.join(PEBBLE_DIR, "build", "pebble.pbw")
    if not os.path.exists(pbw):
        print("  Building Pebble watchapp (`pebble build`)...")
        subprocess.check_call(["pebble", "build"], cwd=PEBBLE_DIR)

    print(f"  Installing watchapp into QEMU emulator ({emulator})...")
    subprocess.check_call(["pebble", "install", "--emulator", emulator], cwd=PEBBLE_DIR)
    time.sleep(2.5)  # Allow PKJS to connect WS and load initial 4-device Home Deck

    ws_mon = AsyncWsClient(host, port)
    st_before = ws_mon.call("sim.stats", {})[0].get("result") or {}

    drv = QemuButtonDriver(emulator)
    timings = []
    try:
        # Home Deck widget order:
        #   0: anker/c1000_0 (SOLIX C1000 hero battery gauge)
        #   1: anker/p160_1  (Prime 160W large wattage + C1/C2/C3)
        #   2: meter/m_0     (KM003C live + 2.5h SD)
        #   3: meter/m_1     (KM001 live + 30m)
        steps = [
            (
                "01_home_top.png",
                None,
                "Home Deck top (C1000 hero + Prime 160W + KM003C)",
            ),
            (
                "02_home_scrolled.png",
                lambda: (
                    drv.tap(drv.BTN_DOWN, settle_s=0.35),
                    drv.tap(drv.BTN_DOWN, settle_s=0.35),
                    drv.tap(drv.BTN_DOWN, settle_s=0.55),
                ),
                "Home Deck scrolled (Prime 160W + KM003C + KM001)",
            ),
            (
                "03_p160_dash.png",
                lambda: (
                    drv.tap(drv.BTN_UP, settle_s=0.35),
                    drv.tap(drv.BTN_UP, settle_s=0.35),
                    drv.tap(drv.BTN_SELECT, settle_s=1.0),
                ),
                "Open Prime 160W Dashboard (/anker/p160_1)",
            ),
            (
                "04_p160_6h_graph.png",
                lambda: drv.tap(drv.BTN_SELECT, settle_s=1.1),
                "SELECT -> Prime 160W 6-Hour History Graph (/anker/p160_1/graph)",
            ),
            (
                "05_p160_6h_opts.png",
                lambda: (
                    drv.hold(drv.BTN_SELECT, hold_s=1.2, settle_s=0.9),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_SELECT, settle_s=0.7),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_SELECT, settle_s=0.7),
                ),
                "Hold SELECT -> Prime 160W Graph Opts & toggle C2/C3",
            ),
            (
                "06_km003c_graph.png",
                lambda: (
                    drv.tap(drv.BTN_BACK, settle_s=0.7),
                    drv.tap(drv.BTN_BACK, settle_s=0.7),
                    drv.tap(drv.BTN_BACK, settle_s=0.8),
                    drv.tap(drv.BTN_DOWN, settle_s=0.4),
                    drv.tap(drv.BTN_SELECT, settle_s=1.1),
                ),
                "Back to Home -> open KM003C Live + Historical Graph (/meter/m_0)",
            ),
            (
                "07_km003c_panned.png",
                lambda: (
                    drv.hold(drv.BTN_DOWN, hold_s=1.8, settle_s=0.8),
                    drv.tap(drv.BTN_SELECT, settle_s=0.6),
                    drv.hold(drv.BTN_UP, hold_s=2.0, settle_s=1.1),
                ),
                "Zoom out + Pan left into multi-hour SD history",
            ),
            (
                "08_km003c_opts.png",
                lambda: (
                    drv.hold(drv.BTN_SELECT, hold_s=1.2, settle_s=0.9),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_SELECT, settle_s=0.7),
                    drv.tap(drv.BTN_DOWN, settle_s=0.3),
                    drv.tap(drv.BTN_SELECT, settle_s=0.7),
                ),
                "Hold SELECT -> KM003C Graph Opts & toggle CC1/CC2",
            ),
            (
                "09_km003c_sessions.png",
                lambda: (
                    [drv.tap(drv.BTN_DOWN, hold_s=0.08, settle_s=0.22) for _ in range(4)],
                    drv.tap(drv.BTN_SELECT, settle_s=1.0),
                ),
                "Open Older SD Captures (/meter/m_0/sessions)",
            ),
            (
                "10_km003c_archive.png",
                lambda: (
                    drv.tap(drv.BTN_DOWN, settle_s=0.35),
                    drv.tap(drv.BTN_SELECT, settle_s=1.0),
                    drv.tap(drv.BTN_BACK, settle_s=0.8),
                    drv.tap(drv.BTN_BACK, settle_s=1.2),
                ),
                "Select older SD archive -> Back to Graph showing archive",
            ),
        ]

        for fname, action, desc in steps:
            t_step0 = time.monotonic()
            if action:
                action()
            step_ms = (time.monotonic() - t_step0) * 1000.0
            out_png = os.path.join(shots_dir, fname)
            shot_ms = _capture_screenshot(emulator, out_png)
            timings.append((fname, desc, step_ms, shot_ms))
            print(f"  [QEMU] {fname}: {desc} (act={step_ms:.0f}ms, shot={shot_ms:.0f}ms)")
    finally:
        drv.close()

    st_after = ws_mon.call("sim.stats", {})[0].get("result") or {}
    ws_mon.close()

    d_rx = st_after.get("rx_msgs", 0) - st_before.get("rx_msgs", 0)
    d_tx = st_after.get("tx_msgs", 0) - st_before.get("tx_msgs", 0)
    d_sd = st_after.get("sd_fetches", 0) - st_before.get("sd_fetches", 0)
    print("\n  QEMU Timing & Smoothness Summary:")
    print(f"    Screenshots saved to : {shots_dir} ({len(timings)} PNGs)")
    print(f"    Server traffic delta : RX={d_rx} TX={d_tx} SD_fetches={d_sd}")
    print(f"    Max wire frame       : {st_after.get('max_frame_bytes', 0)} B (oversize_warns={st_after.get('tx_oversize_warnings', 0)})")
    print(f"    Server RTT avg/max   : {st_after.get('rtt_avg_ms', 0)} / {st_after.get('rtt_max_ms', 0)} ms")
    print(f"    Channel mask errors  : {st_after.get('mask_violations', 0)}")
    assert d_rx >= 5, f"QEMU watchapp did not exchange expected traffic with sim server (RX={d_rx}, TX={d_tx})"
    assert st_after.get("mask_violations", 0) == 0, "QEMU run triggered channel-mask violations!"
    assert st_after.get("tx_oversize_warnings", 0) == 0, "QEMU run triggered >950 B wire frames!"
    print("LAYER 2 PASS!")


def main():
    ap = argparse.ArgumentParser(description="Automated BLE + SD Latency E2E Test Suite for BTGW Pebble UI")
    ap.add_argument("--host", default="127.0.0.1", help="Sim server bind host (default 127.0.0.1)")
    ap.add_argument("--port", type=int, default=8797, help="Ephemeral sim server port (default 8797; never touches 8765/8795)")
    ap.add_argument("--latency-ms", type=int, default=220, help="Simulated BLE RTT in ms (default 220)")
    ap.add_argument("--jitter-ms", type=int, default=60, help="Simulated BLE +/- jitter in ms (default 60)")
    ap.add_argument("--sd-latency-ms", type=int, default=45, help="Simulated async SD read latency in ms (default 45)")
    ap.add_argument("--with-qemu", action="store_true", help="Also run Layer 2 Pebble QEMU visual & interactive test")
    ap.add_argument("--emulator", default="emery", help="Pebble QEMU emulator platform for --with-qemu (default emery)")
    ap.add_argument("--screenshots-dir", default="/tmp/pui_qemu_shots", help="Output dir for Layer 2 PNG screenshots")
    ap.add_argument("--dump-server-logs", action="store_true", help="Print sim server stdout on exit")
    args = ap.parse_args()

    bind_host = "0.0.0.0" if (args.with_qemu and args.host == "127.0.0.1") else args.host
    connect_host = "127.0.0.1" if bind_host == "0.0.0.0" else bind_host
    proc, logs = start_sim_server(bind_host, args.port, args.latency_ms, args.jitter_ms, args.sd_latency_ms)
    try:
        run_layer1(connect_host, args.port, args.latency_ms, args.jitter_ms, args.sd_latency_ms)
        if args.with_qemu:
            run_layer2_qemu(connect_host, args.port, args.emulator, args.screenshots_dir)
    except Exception:
        print("\n--- Sim Server Logs (tail 40) ---", file=sys.stderr)
        print("\n".join(logs[-40:]), file=sys.stderr)
        raise
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            proc.kill()
        if args.dump_server_logs:
            print("\n--- Sim Server Logs ---")
            print("\n".join(logs))

    print("\nALL REQUESTED LAYERS PASSED!")


if __name__ == "__main__":
    main()
