#!/usr/bin/env python3
"""Live hardware multi-client & PEX non-starvation stress harness for BTGW.

Stdlib-only (uses tools/wsapi.py + http.client). Verifies that paced board file
downloads (both bounded HTTP 206 Range slices and paced WS fs.read) never
starve concurrent WebSocket clients, interactive RPCs, or live PEX telemetry.

Examples:
  python3 tools/test_non_starvation.py --self-test
  python3 tools/test_non_starvation.py --host 10.66.66.23 --path pack.json.gz --mode both
  python3 tools/test_non_starvation.py --host 10.66.66.23 --peer btgw-fruitjam --path sd/meter_logs/run.lmlg --mode both
"""

import argparse
import base64
import hashlib
import http.client
import json
import os
import re
import socket
import struct
import sys
import threading
import time
import urllib.parse

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from wsapi import WS  # noqa: E402


CONTENT_RANGE_RE = re.compile(r"^bytes\s+(\d+)-(\d+)/(\d+|\*)$", re.I)
CONTENT_RANGE_416_RE = re.compile(r"^bytes\s+\*/(\d+)$", re.I)


def percentile(values, pct):
    if not values:
        return 0.0
    ordered = sorted(values)
    k = (len(ordered) - 1) * (pct / 100.0)
    lo = int(k)
    hi = min(lo + 1, len(ordered) - 1)
    frac = k - lo
    return ordered[lo] + (ordered[hi] - ordered[lo]) * frac


def build_http_path(board_path, peer=None):
    clean = board_path.lstrip("/")
    if clean == "sd" or clean.startswith("sd/"):
        rel = clean[3:] if len(clean) > 2 else ""
        enc = "/".join(urllib.parse.quote(seg, safe="") for seg in rel.split("/") if seg)
        ep = f"/api/sd/files/{enc}" if enc else "/api/sd/files"
    else:
        enc = "/".join(urllib.parse.quote(seg, safe="") for seg in clean.split("/") if seg)
        ep = f"/api/fs/{enc}"
    if peer:
        return f"/api/peer/{urllib.parse.quote(peer, safe='')}{ep}"
    return ep


def ws_rpc(ws, req_id, op, params=None, node=None, timeout=5.0, on_event=None):
    req = {"id": req_id, "op": op, "params": params or {}}
    if node:
        req = {"node": node, **req}
    t0 = time.monotonic()
    ws.send(req)
    deadline = t0 + timeout
    while True:
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError(f"{op} timed out after {timeout:.2f}s")
        raw = ws.recv(timeout=min(4.0, rem))
        if raw is None:
            continue
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            continue
        if "evt" in msg:
            if on_event:
                on_event(msg)
            continue
        if msg.get("id") == req_id:
            rtt_ms = (time.monotonic() - t0) * 1000.0
            return msg, rtt_ms


class TokenPacer:
    """Simple rate ceiling + minimum inter-slice gap pacer."""

    def __init__(self, rate_kbps=96.0, min_gap_ms=20.0):
        self.rate_bps = max(1024.0, float(rate_kbps) * 1024.0)
        self.min_gap_s = max(0.0, float(min_gap_ms) / 1000.0)
        self._debt_s = 0.0

    def pace(self, nbytes, dt_s, is_slice=False):
        cost_s = nbytes / self.rate_bps
        self._debt_s = max(0.0, self._debt_s + cost_s - max(0.0, dt_s))
        if is_slice:
            wait_s = max(self.min_gap_s, self._debt_s)
            self._debt_s = 0.0
        elif self._debt_s >= self.min_gap_s:
            wait_s = self._debt_s
            self._debt_s = 0.0
        else:
            wait_s = 0.0
        if wait_s > 0:
            time.sleep(wait_s)


def download_http_range(host, port, board_path, peer=None, slice_bytes=32768,
                        rate_kbps=96.0, min_gap_ms=20.0, timeout=10.0):
    """Client A: paced HTTP 206 Range downloader (falls back to WS on large 200 OK)."""
    url_path = build_http_path(board_path, peer=peer)
    pacer = TokenPacer(rate_kbps=rate_kbps, min_gap_ms=min_gap_ms)
    h = hashlib.sha256()
    offset = 0
    total = 0
    slices = 0
    t_start = time.monotonic()

    while True:
        req_end = min(offset + slice_bytes - 1, total - 1) if total > 0 else (offset + slice_bytes - 1)
        t0 = time.monotonic()
        conn = http.client.HTTPConnection(host, port, timeout=timeout)
        try:
            conn.request("GET", url_path, headers={
                "Range": f"bytes={offset}-{req_end}",
                "Cache-Control": "no-store",
                "Connection": "close",
            })
            resp = conn.getresponse()
            status = resp.status
            cr_hdr = resp.getheader("Content-Range") or ""
            cl_hdr = resp.getheader("Content-Length") or ""

            if status == 206:
                m = CONTENT_RANGE_RE.match(cr_hdr.strip())
                if m and m.group(3) != "*":
                    total = int(m.group(3))
                data = resp.read()
                dt_s = time.monotonic() - t0
                h.update(data)
                offset += len(data)
                slices += 1
                if not data or (total > 0 and offset >= total):
                    break
                pacer.pace(len(data), dt_s, is_slice=True)
            elif status == 416:
                m416 = CONTENT_RANGE_416_RE.match(cr_hdr.strip())
                resp.read()
                if m416 and offset >= int(m416.group(1)):
                    total = int(m416.group(1))
                    break
                raise RuntimeError(f"HTTP 416 at offset {offset} ({cr_hdr})")
            elif status == 200:
                cl = int(cl_hdr) if cl_hdr.isdigit() else 0
                if offset == 0 and 0 < cl <= 65536:
                    data = resp.read()
                    h.update(data)
                    offset = len(data)
                    total = len(data)
                    slices = 1
                    break
                # Large file on legacy firmware without 206 -> close immediately & fall back to WS
                conn.close()
                ws_res = download_ws_paced(
                    host, port, board_path, peer=peer,
                    rate_kbps=rate_kbps, min_gap_ms=min_gap_ms,
                    start_offset=offset, hasher=h,
                )
                ws_res["via"] = "ws-fallback-from-200"
                return ws_res
            else:
                body = resp.read(256)
                raise RuntimeError(f"HTTP {status} for {url_path}: {body!r}")
        finally:
            try:
                conn.close()
            except Exception:
                pass

    elapsed = max(0.001, time.monotonic() - t_start)
    return {
        "via": "http-range",
        "bytes": offset,
        "total": total or offset,
        "slices": slices,
        "elapsed_s": elapsed,
        "kbps": (offset / 1024.0) / elapsed,
        "sha256": h.hexdigest(),
    }


def download_ws_paced(host, port, board_path, peer=None, raw_chunk=480,
                      rate_kbps=96.0, min_gap_ms=20.0, timeout=10.0,
                      start_offset=0, hasher=None):
    """Client A: paced WS fs.read downloader (zero extra HTTP sockets)."""
    clean = board_path.lstrip("/")
    pacer = TokenPacer(rate_kbps=rate_kbps, min_gap_ms=min_gap_ms)
    h = hasher or hashlib.sha256()
    offset = int(start_offset)
    total = 0
    chunks = 0
    busy_retries = 0
    req_id = 1
    t_start = time.monotonic()

    ws = WS(host, port=port, timeout=timeout)
    try:
        while True:
            t0 = time.monotonic()
            msg, _ = ws_rpc(
                ws, req_id, "fs.read",
                {"path": clean, "offset": offset, "len": raw_chunk},
                node=peer, timeout=timeout,
            )
            req_id += 1
            dt_s = time.monotonic() - t0
            if not msg.get("ok"):
                code = (msg.get("error") or {}).get("code", "")
                if code in ("busy", "peer_fwd_busy"):
                    busy_retries += 1
                    if busy_retries > 200:
                        raise RuntimeError(f"fs.read exceeded busy retries: {msg}")
                    time.sleep(0.04 if code == "peer_fwd_busy" else 0.01)
                    continue
                raise RuntimeError(f"fs.read failed at offset {offset}: {msg}")
            busy_retries = 0
            res = msg.get("result") or {}
            b64 = res.get("data") or ""
            chunk = base64.b64decode(b64) if b64 else b""
            if chunk:
                h.update(chunk)
                offset += len(chunk)
                chunks += 1
            if "size" in res and res["size"] is not None:
                total = int(res["size"])
            if res.get("eof") is True or not chunk:
                break
            pacer.pace(len(chunk), dt_s, is_slice=False)
    finally:
        ws.close()

    elapsed = max(0.001, time.monotonic() - t_start)
    return {
        "via": "ws-paced",
        "bytes": offset,
        "total": total or offset,
        "chunks": chunks,
        "elapsed_s": elapsed,
        "kbps": (offset / 1024.0) / elapsed,
        "sha256": h.hexdigest(),
    }


def run_client_b_probe(host, port, peer, stop_evt, interval_s, stats):
    """Client B: concurrent WS client sending sys.ping + ui.query + pex.list."""
    ops = [("sys.ping", {}), ("ui.query", {}), ("pex.list", {})]
    req_id = 100
    idx = 0
    ws = None
    try:
        ws = WS(host, port=port, timeout=5.0)
        while not stop_evt.is_set():
            op, params = ops[idx % len(ops)]
            idx += 1
            t_loop = time.monotonic()
            try:
                msg, rtt_ms = ws_rpc(ws, req_id, op, params, node=peer, timeout=3.0)
                req_id += 1
                # Legacy boards without ui.query reply unknown_op cleanly (still responsive!)
                if msg.get("ok") or (msg.get("error") or {}).get("code") == "unknown_op":
                    stats["rtts_ms"].append(rtt_ms)
                    stats["ok"] += 1
                else:
                    stats["errors"].append(f"{op}: {msg.get('error')}")
            except TimeoutError as exc:
                stats["timeouts"] += 1
                stats["errors"].append(str(exc))
            except Exception as exc:
                stats["disconnects"] += 1
                stats["errors"].append(f"{op}: {exc}")
                try:
                    ws.close()
                except Exception:
                    pass
                if stop_evt.is_set():
                    break
                time.sleep(0.2)
                try:
                    ws = WS(host, port=port, timeout=5.0)
                except Exception as reconn_exc:
                    stats["errors"].append(f"reconnect: {reconn_exc}")
                    break
            rem = interval_s - (time.monotonic() - t_loop)
            if rem > 0:
                stop_evt.wait(rem)
    finally:
        if ws is not None:
            ws.close()


def run_client_c_telemetry(host, port, peer, stop_evt, topics, stats):
    """Client C: concurrent WS telemetry subscriber verifying continuous delivery."""
    ws = None
    try:
        ws = WS(host, port=port, timeout=5.0)
        # Subscribe to requested topics (ignore unknown_op on older firmware)
        try:
            ws_rpc(ws, 1, "sys.sub", {"topics": topics}, node=peer, timeout=3.0)
        except Exception:
            pass

        last_evt_at = time.monotonic()
        seq_by_evt = {}
        while not stop_evt.is_set():
            raw = ws.recv(timeout=0.3)
            now = time.monotonic()
            if raw is None:
                continue
            try:
                msg = json.loads(raw)
            except json.JSONDecodeError:
                continue
            evt = msg.get("evt")
            if not evt:
                continue
            if peer and msg.get("node") and msg.get("node") != peer:
                continue
            gap_s = now - last_evt_at
            if stats["events"] > 0 and gap_s > stats["max_gap_s"]:
                stats["max_gap_s"] = gap_s
            last_evt_at = now
            stats["events"] += 1
            stats["by_evt"][evt] = stats["by_evt"].get(evt, 0) + 1
            data = msg.get("data")
            if isinstance(data, dict):
                dev_key = (evt, data.get("dev_id") or data.get("serial") or "")
                # Batched ADC stream (seq0 + n): contiguous sample batches per meter
                if isinstance(data.get("seq0"), int) and isinstance(data.get("n"), int):
                    seq0 = data["seq0"]
                    cnt = data["n"]
                    prev_end = seq_by_evt.get(dev_key)
                    if prev_end is not None and seq0 > prev_end:
                        stats["seq_drops"] += (seq0 - prev_end)
                    seq_by_evt[dev_key] = seq0 + cnt
                # Contiguous per-event seq (skip decimated readout snapshots whose
                # `seq` is the underlying high-SPS sample counter).
                elif isinstance(data.get("seq"), int) and evt != "usb_meter.readout":
                    seq = data["seq"]
                    prev = seq_by_evt.get(dev_key)
                    if prev is not None and seq > prev + 1:
                        stats["seq_drops"] += (seq - prev - 1)
                    seq_by_evt[dev_key] = seq
    except Exception as exc:
        stats["errors"].append(str(exc))
    finally:
        if ws is not None:
            ws.close()


def check_board_health(host, port, peer=None):
    ws = WS(host, port=port, timeout=5.0)
    try:
        msg, rtt_ms = ws_rpc(ws, 1, "sys.info", {}, node=peer, timeout=5.0)
        if not msg.get("ok"):
            return {"ok": False, "error": msg.get("error"), "rtt_ms": rtt_ms}
        info = msg.get("result") or {}
        return {
            "ok": True,
            "rtt_ms": rtt_ms,
            "watchdog_reboot": bool(info.get("watchdog_reboot", False)),
            "safe_mode": bool(info.get("safe_mode", False)),
            "free_heap": info.get("free_heap") or info.get("heap_free"),
            "version": info.get("version") or info.get("firmware"),
            "raw": info,
        }
    finally:
        ws.close()


def measure_idle_baseline(host, port, peer=None, samples=5):
    """Measure idle WS RPC RTT before bulk transfer starts (handles WAN/WireGuard links)."""
    rtts = []
    ws = WS(host, port=port, timeout=5.0)
    try:
        for i in range(samples):
            msg, rtt_ms = ws_rpc(ws, 900 + i, "sys.ping", {}, node=peer, timeout=3.0)
            if msg.get("ok"):
                rtts.append(rtt_ms)
            time.sleep(0.05)
    except Exception:
        pass
    finally:
        ws.close()
    return {
        "samples": len(rtts),
        "p50_ms": round(percentile(rtts, 50), 2) if rtts else 0.0,
        "p95_ms": round(percentile(rtts, 95), 2) if rtts else 0.0,
        "max_ms": round(max(rtts), 2) if rtts else 0.0,
    }


def run_stress_pass(args, mode, check_telemetry=False, baseline=None):
    stop_evt = threading.Event()
    b_stats = {"rtts_ms": [], "ok": 0, "timeouts": 0, "disconnects": 0, "errors": []}
    c_stats = {"events": 0, "by_evt": {}, "seq_drops": 0, "max_gap_s": 0.0, "errors": []}

    t_b = threading.Thread(
        target=run_client_b_probe,
        args=(args.host, args.port, args.peer, stop_evt, args.ping_interval_ms / 1000.0, b_stats),
        daemon=True,
    )
    t_b.start()

    t_c = None
    if check_telemetry:
        topics = [t.strip() for t in args.telemetry_topics.split(",") if t.strip()]
        t_c = threading.Thread(
            target=run_client_c_telemetry,
            args=(args.host, args.port, args.peer, stop_evt, topics, c_stats),
            daemon=True,
        )
        t_c.start()

    # Let probes open cleanly before starting Client A
    time.sleep(0.15)
    try:
        if mode == "http-range":
            dl = download_http_range(
                args.host, args.port, args.path,
                peer=args.peer,
                slice_bytes=args.slice_bytes,
                rate_kbps=args.rate_kbps,
                min_gap_ms=args.min_gap_ms,
            )
        else:
            dl = download_ws_paced(
                args.host, args.port, args.path,
                peer=args.peer,
                rate_kbps=args.rate_kbps,
                min_gap_ms=args.min_gap_ms,
            )
    finally:
        stop_evt.set()
        t_b.join(timeout=5.0)
        if t_c is not None:
            t_c.join(timeout=5.0)

    rtts = b_stats["rtts_ms"]
    p50 = percentile(rtts, 50)
    p95 = percentile(rtts, 95)
    pmax = max(rtts) if rtts else 0.0
    health = check_board_health(args.host, args.port, peer=args.peer)

    base_p95 = (baseline or {}).get("p95_ms", 0.0)
    base_max = (baseline or {}).get("max_ms", 0.0)
    p95_delta = getattr(args, "p95_delta_ms", 250.0)
    max_delta = getattr(args, "max_delta_ms", 600.0)
    strict_abs = getattr(args, "strict_absolute", False)
    eff_p95_limit = args.p95_limit_ms if strict_abs else max(args.p95_limit_ms, base_p95 + p95_delta)
    eff_max_limit = args.max_limit_ms if strict_abs else max(args.max_limit_ms, base_max + max_delta)

    ok = True
    reasons = []
    if b_stats["timeouts"] > 0:
        ok = False
        reasons.append(f"Client B had {b_stats['timeouts']} timeout(s)")
    if b_stats["disconnects"] > 0:
        ok = False
        reasons.append(f"Client B had {b_stats['disconnects']} disconnect(s)")
    if b_stats["ok"] == 0:
        ok = False
        reasons.append("Client B completed 0 RPCs")
    if p95 > eff_p95_limit:
        ok = False
        reasons.append(
            f"Client B p95 {p95:.1f}ms > limit {eff_p95_limit:.1f}ms "
            f"(baseline p95={base_p95:.1f}ms)"
        )
    if pmax > eff_max_limit:
        ok = False
        reasons.append(
            f"Client B max {pmax:.1f}ms > limit {eff_max_limit:.1f}ms "
            f"(baseline max={base_max:.1f}ms)"
        )
    if args.expect_sha256 and dl["sha256"].lower() != args.expect_sha256.lower():
        ok = False
        reasons.append(f"SHA-256 mismatch: got {dl['sha256']}, expected {args.expect_sha256}")
    if check_telemetry:
        if c_stats["seq_drops"] > 0:
            ok = False
            reasons.append(f"Client C observed {c_stats['seq_drops']} telemetry sequence drop(s)")
        if c_stats["errors"]:
            ok = False
            reasons.append(f"Client C errors: {c_stats['errors']}")
    if not health.get("ok"):
        ok = False
        reasons.append(f"Post-run sys.info failed: {health.get('error')}")
    elif health.get("watchdog_reboot") or health.get("safe_mode"):
        ok = False
        reasons.append(f"Board unhealthy post-run: watchdog_reboot={health['watchdog_reboot']} safe_mode={health['safe_mode']}")

    return {
        "mode": mode,
        "ok": ok,
        "reasons": reasons,
        "download": dl,
        "client_b": {
            "ok": b_stats["ok"],
            "timeouts": b_stats["timeouts"],
            "disconnects": b_stats["disconnects"],
            "p50_ms": round(p50, 2),
            "p95_ms": round(p95, 2),
            "max_ms": round(pmax, 2),
            "added_p95_ms": round(max(0.0, p95 - base_p95), 2),
            "eff_p95_limit_ms": round(eff_p95_limit, 2),
            "eff_max_limit_ms": round(eff_max_limit, 2),
            "errors": b_stats["errors"][:5],
        },
        "client_c": c_stats if check_telemetry else None,
        "health": {k: v for k, v in health.items() if k != "raw"},
    }


# --- Self-test loopback mock board (HTTP 206 Range + RFC-6455 WS) -----------

class _MockBoardServer:
    """Tiny stdlib HTTP + WebSocket mock board for --self-test verification."""

    WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

    def __init__(self, payload_bytes):
        self.payload = payload_bytes
        self.sha256 = hashlib.sha256(payload_bytes).hexdigest()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(16)
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)

    def _serve(self):
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except (socket.timeout, TimeoutError, OSError):
                continue
            threading.Thread(target=self._handle_conn, args=(conn,), daemon=True).start()

    @staticmethod
    def _send_ws_text(conn, obj):
        raw = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        n = len(raw)
        if n < 126:
            hdr = bytes([0x81, n])
        elif n < (1 << 16):
            hdr = bytes([0x81, 126]) + struct.pack("!H", n)
        else:
            hdr = bytes([0x81, 127]) + struct.pack("!Q", n)
        conn.sendall(hdr + raw)

    @staticmethod
    def _recv_exact(conn, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = conn.recv(n - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf)

    def _handle_conn(self, conn):
        conn.settimeout(2.0)
        try:
            raw_hdr = b""
            while b"\r\n\r\n" not in raw_hdr:
                c = conn.recv(1024)
                if not c:
                    return
                raw_hdr += c
            head_str = raw_hdr.split(b"\r\n\r\n", 1)[0].decode("latin1")
            lines = head_str.split("\r\n")
            req_line = lines[0].split(" ")
            path = req_line[1] if len(req_line) > 1 else "/"
            headers = {}
            for ln in lines[1:]:
                if ":" in ln:
                    k, v = ln.split(":", 1)
                    headers[k.strip().lower()] = v.strip()

            if headers.get("upgrade", "").lower() == "websocket":
                key = headers.get("sec-websocket-key", "")
                accept = base64.b64encode(
                    hashlib.sha1((key + self.WS_GUID).encode("ascii")).digest()
                ).decode("ascii")
                conn.sendall((
                    "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
                ).encode("ascii"))
                self._serve_ws(conn)
                return

            # HTTP GET /api/fs/... or /api/sd/files/...
            rng = headers.get("range", "")
            m = re.match(r"^bytes=(\d+)-(\d*)$", rng, re.I)
            total = len(self.payload)
            if m:
                start = int(m.group(1))
                end = int(m.group(2)) if m.group(2) else total - 1
                if start >= total:
                    conn.sendall((
                        "HTTP/1.1 416 Range Not Satisfiable\r\n"
                        f"Content-Range: bytes */{total}\r\n"
                        "Content-Length: 0\r\nConnection: close\r\n\r\n"
                    ).encode("ascii"))
                    return
                end = min(end, total - 1)
                body = self.payload[start:end + 1]
                conn.sendall((
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Accept-Ranges: bytes\r\n"
                    f"Content-Range: bytes {start}-{end}/{total}\r\n"
                    f"Content-Length: {len(body)}\r\n"
                    "Connection: close\r\n\r\n"
                ).encode("ascii") + body)
            else:
                conn.sendall((
                    "HTTP/1.1 200 OK\r\n"
                    "Accept-Ranges: bytes\r\n"
                    f"Content-Length: {total}\r\n"
                    "Connection: close\r\n\r\n"
                ).encode("ascii") + self.payload)
        except Exception:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _serve_ws(self, conn):
        send_lock = threading.Lock()
        sub_active = threading.Event()
        ws_done = threading.Event()

        def telemetry_loop():
            seq = 0
            while not self._stop.is_set() and not ws_done.is_set():
                if sub_active.is_set():
                    seq += 1
                    try:
                        with send_lock:
                            self._send_ws_text(conn, {
                                "evt": "usb_meter.sample",
                                "data": {"seq": seq, "v": 5.01, "a": 1.15},
                            })
                    except OSError:
                        break
                time.sleep(0.05)

        t_tel = threading.Thread(target=telemetry_loop, daemon=True)
        t_tel.start()
        conn.settimeout(0.5)
        try:
            while not self._stop.is_set():
                try:
                    h2 = self._recv_exact(conn, 2)
                except (socket.timeout, TimeoutError):
                    continue
                if not h2:
                    break
                opcode = h2[0] & 0x0F
                masked = bool(h2[1] & 0x80)
                ln = h2[1] & 0x7F
                if ln == 126:
                    ln = struct.unpack("!H", self._recv_exact(conn, 2))[0]
                elif ln == 127:
                    ln = struct.unpack("!Q", self._recv_exact(conn, 8))[0]
                mask = self._recv_exact(conn, 4) if masked else b"\x00\x00\x00\x00"
                raw = self._recv_exact(conn, ln) if ln else b""
                if raw is None:
                    break
                if opcode == 8:
                    break
                if masked:
                    raw = bytes(b ^ mask[i % 4] for i, b in enumerate(raw))
                req = json.loads(raw.decode("utf-8"))
                op = req.get("op")
                req_id = req.get("id")
                params = req.get("params") or {}
                if op == "fs.read":
                    off = int(params.get("offset", 0))
                    want = int(params.get("len", 480))
                    chunk = self.payload[off:off + want]
                    resp = {
                        "id": req_id, "ok": True,
                        "result": {
                            "offset": off,
                            "size": len(self.payload),
                            "n": len(chunk),
                            "eof": off + len(chunk) >= len(self.payload),
                            "data": base64.b64encode(chunk).decode("ascii"),
                        },
                    }
                elif op == "sys.ping":
                    resp = {"id": req_id, "ok": True, "result": {"pong": True}}
                elif op == "ui.query":
                    resp = {"id": req_id, "ok": True, "result": {"windows": []}}
                elif op == "pex.list":
                    resp = {"id": req_id, "ok": True, "result": {"modules": []}}
                elif op == "sys.sub":
                    sub_active.set()
                    resp = {"id": req_id, "ok": True, "result": {"ok": True}}
                elif op == "sys.info":
                    resp = {
                        "id": req_id, "ok": True,
                        "result": {
                            "version": "2.0.selftest",
                            "watchdog_reboot": False,
                            "safe_mode": False,
                            "free_heap": 131072,
                        },
                    }
                else:
                    resp = {"id": req_id, "ok": False, "error": {"code": "unknown_op", "message": op}}
                with send_lock:
                    self._send_ws_text(conn, resp)
        finally:
            ws_done.set()
            t_tel.join(timeout=1.0)


def run_self_test():
    payload = bytes((i * 37 + (i >> 7) * 13) & 0xFF for i in range(96 * 1024 + 123))
    srv = _MockBoardServer(payload)
    srv.start()
    try:
        ns = argparse.Namespace(
            host="127.0.0.1",
            port=srv.port,
            path="sd/logs/selftest.bin",
            peer=None,
            mode="both",
            slice_bytes=32768,
            rate_kbps=160.0,
            min_gap_ms=15.0,
            ping_interval_ms=80.0,
            p95_limit_ms=250.0,
            max_limit_ms=600.0,
            p95_delta_ms=250.0,
            max_delta_ms=600.0,
            strict_absolute=False,
            telemetry_topics="usb_meter,anker,sys",
            expect_sha256=srv.sha256,
            skip_telemetry=False,
        )
        baseline = measure_idle_baseline("127.0.0.1", srv.port)
        r_http = run_stress_pass(ns, "http-range", check_telemetry=True, baseline=baseline)
        r_ws = run_stress_pass(ns, "ws-paced", check_telemetry=True, baseline=baseline)
        summary = {"self_test": True, "baseline": baseline, "results": [r_http, r_ws]}
        print(json.dumps(summary, indent=2))
        if not (r_http["ok"] and r_ws["ok"]):
            return 1
        if r_http["download"]["sha256"] != r_ws["download"]["sha256"]:
            print("FAIL: SHA-256 mismatch between http-range and ws-paced", file=sys.stderr)
            return 1
        if (r_http["client_c"]["events"] or 0) < 2 or (r_ws["client_c"]["events"] or 0) < 2:
            print("FAIL: expected live telemetry events on Client C during self-test", file=sys.stderr)
            return 1
        return 0
    finally:
        srv.stop()


def main():
    ap = argparse.ArgumentParser(description="BTGW multi-client & PEX non-starvation stress harness")
    ap.add_argument("--host", default="192.168.8.1", help="Target BTGW host/IP")
    ap.add_argument("--port", type=int, default=80, help="Target HTTP/WS port (default: 80)")
    ap.add_argument("--path", default="pack.json.gz", help="Board file path (LittleFS or sd/...)")
    ap.add_argument("--peer", default=None, help="Optional mDNS peer name for LAN-proxied stress test")
    ap.add_argument("--mode", choices=["http-range", "ws-paced", "both"], default="both")
    ap.add_argument("--slice-bytes", type=int, default=32768, help="HTTP Range slice size in bytes")
    ap.add_argument("--rate-kbps", type=float, default=96.0, help="Client A pacing ceiling in KB/s")
    ap.add_argument("--min-gap-ms", type=float, default=20.0, help="Minimum inter-slice gap in ms")
    ap.add_argument("--ping-interval-ms", type=float, default=250.0, help="Client B probe interval in ms")
    ap.add_argument("--p95-limit-ms", type=float, default=250.0, help="Floor threshold for Client B p95 RTT (ms)")
    ap.add_argument("--max-limit-ms", type=float, default=600.0, help="Floor threshold for Client B max RTT (ms)")
    ap.add_argument("--p95-delta-ms", type=float, default=250.0, help="Max allowed p95 RTT increase over idle baseline (ms)")
    ap.add_argument("--max-delta-ms", type=float, default=600.0, help="Max allowed max RTT increase over idle baseline (ms)")
    ap.add_argument("--strict-absolute", action="store_true", help="Enforce --p95-limit-ms/--max-limit-ms without idle baseline adjustment")
    ap.add_argument("--telemetry-topics", default="usb_meter,anker,sys,tel,pex")
    ap.add_argument("--expect-sha256", default=None, help="Optional expected SHA-256 hex digest")
    ap.add_argument("--skip-telemetry", action="store_true", help="Skip Client C telemetry listener")
    ap.add_argument("--self-test", action="store_true", help="Run loopback mock-board verification")
    args = ap.parse_args()

    if args.self_test:
        sys.exit(run_self_test())

    baseline = measure_idle_baseline(args.host, args.port, peer=args.peer)
    modes = ["http-range", "ws-paced"] if args.mode == "both" else [args.mode]
    results = []
    for m in modes:
        res = run_stress_pass(args, m, check_telemetry=not args.skip_telemetry, baseline=baseline)
        results.append(res)

    all_ok = all(r["ok"] for r in results)
    if len(results) == 2 and results[0]["download"]["sha256"] != results[1]["download"]["sha256"]:
        all_ok = False
        results[1]["ok"] = False
        results[1]["reasons"].append(
            f"SHA-256 mismatch vs http-range ({results[0]['download']['sha256']} != {results[1]['download']['sha256']})"
        )

    print(json.dumps({"ok": all_ok, "host": args.host, "peer": args.peer, "path": args.path, "baseline": baseline, "results": results}, indent=2))
    sys.exit(0 if all_ok else 1)


if __name__ == "__main__":
    main()
