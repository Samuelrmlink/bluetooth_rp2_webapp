#!/usr/bin/env python3
"""
Host capture, ADB UI driver, and API discovery report generator for the
optional `anker_sim` PEX module (Anker Solix C1000 Simulator & Active MITM).

Zero external Python dependencies (uses a built-in RFC 6455 WebSocket client).

Examples:
  # Check status on gateway (LAN or WireGuard IP)
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 status

  # Start standalone C1000 simulator
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode sim

  # Start active MITM against a real C1000
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 start --mode mitm --target AA:BB:CC:DD:EE:FF

  # Stream decrypted frames live, save JSONL, and build Markdown API report on Ctrl+C
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 capture --out c1000.jsonl --report c1000_api.md

  # Inspect clickable controls in the Anker Android app over ADB
  python3 tools/anker_mitm_adb.py adb-dump

  # Tap a control by visible text while capturing & correlating triggered BLE frames
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 adb-tap-text "AC Recharge" --label ac_recharge_limit --out c1000.jsonl

  # Execute an automated UI sweep plan JSON and generate Markdown report
  python3 tools/anker_mitm_adb.py --host 10.255.255.32 adb-sweep plan.json --out sweep.jsonl --report api_report.md

  # Generate Markdown report offline from a saved JSONL capture
  python3 tools/anker_mitm_adb.py report c1000.jsonl --out api_report.md
"""

import argparse
import base64
import hashlib
import json
import os
import re
import select
import socket
import struct
import subprocess
import sys
import time
import urllib.parse
import xml.etree.ElementTree as ET
from collections import defaultdict


# ---- Minimal Zero-Dependency RFC 6455 WebSocket Client ----

class SimpleWS:
    def __init__(self, url: str, timeout: float = 10.0):
        parsed = urllib.parse.urlparse(url)
        if parsed.scheme not in ("ws", "http"):
            raise ValueError(f"Only ws:// URLs are supported (got {url})")
        host = parsed.hostname or "127.0.0.1"
        port = parsed.port or 80
        path = parsed.path or "/ws"
        if parsed.query:
            path += "?" + parsed.query

        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode("ascii"))

        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("WebSocket handshake closed early")
            buf += chunk
        hdr, rest = buf.split(b"\r\n\r\n", 1)
        status_line = hdr.split(b"\r\n", 1)[0].decode("latin1")
        if "101" not in status_line:
            raise ConnectionError(f"WebSocket upgrade rejected: {status_line}")
        self._buf = bytearray(rest)
        self._next_id = 1
        self._pending_evts = []

    def close(self):
        try:
            self._send_frame(0x8, b"")
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass

    def _recv_exact(self, n: int, timeout: float = None):
        if timeout is not None:
            self.sock.settimeout(timeout)
        while len(self._buf) < n:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError("WebSocket closed")
            self._buf.extend(chunk)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def _send_frame(self, opcode: int, payload: bytes):
        mask = os.urandom(4)
        hdr = bytearray([0x80 | (opcode & 0x0F)])
        ln = len(payload)
        if ln < 126:
            hdr.append(0x80 | ln)
        elif ln < 65536:
            hdr.append(0x80 | 126)
            hdr.extend(struct.pack("!H", ln))
        else:
            hdr.append(0x80 | 127)
            hdr.extend(struct.pack("!Q", ln))
        hdr.extend(mask)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self.sock.sendall(bytes(hdr) + masked)

    def send_json(self, obj: dict):
        self._send_frame(0x1, json.dumps(obj, separators=(",", ":")).encode("utf-8"))

    def recv_json(self, timeout: float = 5.0):
        deadline = time.monotonic() + timeout
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0:
                return None
            if not self._buf:
                r, _, _ = select.select([self.sock], [], [], rem)
                if not r:
                    return None
            b0, b1 = self._recv_exact(2, timeout=max(0.1, rem))
            opcode = b0 & 0x0F
            masked = (b1 & 0x80) != 0
            ln = b1 & 0x7F
            if ln == 126:
                ln = struct.unpack("!H", self._recv_exact(2))[0]
            elif ln == 127:
                ln = struct.unpack("!Q", self._recv_exact(8))[0]
            mask_key = self._recv_exact(4) if masked else None
            payload = self._recv_exact(ln) if ln else b""
            if mask_key:
                payload = bytes(b ^ mask_key[i & 3] for i, b in enumerate(payload))
            if opcode == 0x8:
                raise EOFError("WebSocket closed by peer")
            if opcode == 0x9:  # Ping -> Pong
                self._send_frame(0xA, payload)
                continue
            if opcode == 0xA:  # Pong
                continue
            if opcode in (0x1, 0x2):
                try:
                    return json.loads(payload.decode("utf-8", errors="replace"))
                except json.JSONDecodeError:
                    continue

    def call(self, op: str, params: dict = None, timeout: float = 8.0):
        req_id = self._next_id
        self._next_id += 1
        self.send_json({"id": req_id, "op": op, "params": params or {}})
        deadline = time.monotonic() + timeout
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise TimeoutError(f"Timeout waiting for reply to {op}")
            msg = self.recv_json(timeout=rem)
            if msg is None:
                continue
            if msg.get("id") == req_id:
                if not msg.get("ok", True) and "error" in msg:
                    raise RuntimeError(f"{op} failed: {msg['error']}")
                return msg.get("result", msg.get("data", msg))
            if "evt" in msg:
                self._pending_evts.append(msg)

    def next_event(self, timeout: float = 0.5):
        if self._pending_evts:
            return self._pending_evts.pop(0)
        msg = self.recv_json(timeout=timeout)
        if msg and "evt" in msg:
            return msg
        return None


# ---- Terminal Formatting ----

ANSI_RESET = "\033[0m"
ANSI_YELLOW = "\033[33m"
ANSI_CYAN = "\033[36m"
ANSI_GREEN = "\033[32m"
ANSI_MAGENTA = "\033[35m"
ANSI_DIM = "\033[2m"
ANSI_BOLD = "\033[1m"


def fmt_tlv_short(t: dict) -> str:
    tag = t.get("tag") or f"0x{int(t.get('tag_n', 0)):02x}"
    name = t.get("name")
    prefix = f"{tag}({name})" if name else tag
    if "val" in t:
        v = str(t["val"])
    elif "str" in t:
        v = json.dumps(t["str"])
    else:
        hx = t.get("hex", "")
        v = hx if len(hx) <= 24 else hx[:24] + "…"
    if not t.get("known", True):
        return f"{ANSI_YELLOW}{prefix}={v}*{ANSI_RESET}"
    return f"{prefix}={v}"


def print_frame(rec: dict, color: bool = True):
    if rec.get("is_mark"):
        lbl = rec.get("label") or rec.get("mark") or ""
        line = f"=== MARK #{rec.get('seq', 0)} [{rec.get('ts_ms', 0)}ms] {lbl} ==="
        print(f"{ANSI_CYAN}{ANSI_BOLD}{line}{ANSI_RESET}" if color else line, flush=True)
        return

    d = (rec.get("dir") or "?").upper()
    ft = int(rec.get("ft", 0))
    op_hex = rec.get("op_hex") or f"0x{int(rec.get('op', 0)):04x}"
    op_name = rec.get("op_name") or "unknown"
    known = bool(rec.get("known", False))
    unk_tags = int(rec.get("unknown_tags", 0))
    cip = rec.get("cipher", "none")
    st = f" st={rec['status']}" if "status" in rec else ""
    mark = f" [{rec['mark']}]" if rec.get("mark") else ""
    flag = " [NEW OP]" if not known else (f" [{unk_tags} UNK TAG]" if unk_tags else "")
    tlvs = " ".join(fmt_tlv_short(t) for t in (rec.get("tlvs") or []))

    if color:
        dcol = ANSI_CYAN if d == "P2D" else (ANSI_GREEN if d == "D2P" else ANSI_MAGENTA)
        ocol = ANSI_YELLOW + ANSI_BOLD if not known else ANSI_BOLD
        print(
            f"{ANSI_DIM}#{rec.get('seq', 0):<4d} {rec.get('ts_ms', 0):>8d}ms{ANSI_RESET} "
            f"{dcol}{d:<5s}{ANSI_RESET} FT:0x{ft:02x} {ocol}{op_hex} {op_name}{ANSI_RESET}"
            f"{ANSI_YELLOW}{flag}{ANSI_RESET} ({cip}{st}){mark}",
            flush=True,
        )
        if tlvs:
            print(f"    {tlvs}", flush=True)
        elif rec.get("pt_hex"):
            print(f"    {ANSI_DIM}pt: {rec['pt_hex']}{ANSI_RESET}", flush=True)
    else:
        print(f"#{rec.get('seq', 0)} {rec.get('ts_ms', 0)}ms {d} FT:0x{ft:02x} {op_hex} {op_name}{flag} ({cip}{st}){mark}", flush=True)
        if rec.get("pt_hex"):
            print(f"    pt: {rec['pt_hex']}", flush=True)


# ---- ADB UI Automation Helpers ----

BOUNDS_RE = re.compile(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]")


def run_adb(args_list, serial: str = None, capture: bool = True) -> bytes:
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(args_list)
    res = subprocess.run(cmd, check=True, stdout=subprocess.PIPE if capture else None, stderr=subprocess.PIPE)
    return res.stdout if capture else b""


def adb_dump_nodes(serial: str = None):
    """Dump Android UI hierarchy XML and extract all labeled/clickable controls."""
    run_adb(["shell", "uiautomator", "dump", "/sdcard/anker_ui_dump.xml"], serial=serial)
    raw = run_adb(["exec-out", "cat", "/sdcard/anker_ui_dump.xml"], serial=serial)
    xml_text = raw.decode("utf-8", errors="replace")
    idx = xml_text.find("<?xml")
    if idx >= 0:
        xml_text = xml_text[idx:]
    root = ET.fromstring(xml_text)

    nodes = []
    for elem in root.iter("node"):
        text = (elem.attrib.get("text") or "").strip()
        desc = (elem.attrib.get("content-desc") or "").strip()
        rid = (elem.attrib.get("resource-id") or "").strip()
        cls = (elem.attrib.get("class") or "").strip().split(".")[-1]
        clickable = elem.attrib.get("clickable") == "true"
        checkable = elem.attrib.get("checkable") == "true"
        checked = elem.attrib.get("checked") == "true"
        bounds = elem.attrib.get("bounds") or ""
        m = BOUNDS_RE.match(bounds)
        if not m:
            continue
        x1, y1, x2, y2 = map(int, m.groups())
        cx, cy = (x1 + x2) // 2, (y1 + y2) // 2
        if clickable or checkable or text or desc:
            nodes.append({
                "text": text,
                "desc": desc,
                "id": rid.split("/")[-1] if "/" in rid else rid,
                "class": cls,
                "clickable": clickable,
                "checkable": checkable,
                "checked": checked,
                "bounds": [x1, y1, x2, y2],
                "cx": cx,
                "cy": cy,
            })
    return nodes


def adb_find_control(nodes, query: str):
    q = query.lower()
    # Prefer exact text/desc match on clickable element, then substring match
    for exact in (True, False):
        for prefer_click in (True, False):
            for n in nodes:
                if prefer_click and not (n["clickable"] or n["checkable"]):
                    continue
                for fld in (n["text"], n["desc"], n["id"]):
                    fl = fld.lower()
                    if not fl:
                        continue
                    if (exact and fl == q) or (not exact and q in fl):
                        return n
    return None


def adb_tap(x: int, y: int, serial: str = None):
    run_adb(["shell", "input", "tap", str(x), str(y)], serial=serial)


def adb_swipe(x1: int, y1: int, x2: int, y2: int, dur_ms: int = 300, serial: str = None):
    run_adb(["shell", "input", "swipe", str(x1), str(y1), str(x2), str(y2), str(dur_ms)], serial=serial)


def adb_keyevent(keycode: str, serial: str = None):
    run_adb(["shell", "input", "keyevent", str(keycode)], serial=serial)


# ---- Markdown API Discovery Report Generator ----

def generate_markdown_report(records: list) -> str:
    frames = [r for r in records if not r.get("is_mark")]
    marks_seen = []
    by_mark = defaultdict(list)
    catalog = {}

    cur_mark = "(unmarked)"
    for r in records:
        if r.get("is_mark"):
            cur_mark = r.get("label") or r.get("mark") or "(unmarked)"
            if cur_mark not in marks_seen:
                marks_seen.append(cur_mark)
            continue
        m = r.get("mark") or cur_mark
        if m not in marks_seen:
            marks_seen.append(m)
        by_mark[m].append(r)

        key = (r.get("dir", "?"), int(r.get("ft", 0)), int(r.get("op", 0)))
        ent = catalog.get(key)
        if not ent:
            ent = {
                "dir": key[0],
                "ft": key[1],
                "op": key[2],
                "op_hex": r.get("op_hex") or f"0x{key[2]:04x}",
                "op_name": r.get("op_name") or "unknown",
                "known": bool(r.get("known", False)),
                "count": 0,
                "tags": set(),
                "unk_tags": set(),
                "marks": set(),
                "sample_hex": "",
                "sample_tlvs": [],
            }
            catalog[key] = ent
        ent["count"] += 1
        ent["marks"].add(m)
        if r.get("pt_hex"):
            ent["sample_hex"] = r["pt_hex"]
        if r.get("tlvs"):
            ent["sample_tlvs"] = r["tlvs"]
            for t in r["tlvs"]:
                th = t.get("tag") or f"0x{int(t.get('tag_n', 0)):02x}"
                ent["tags"].add(th)
                if not t.get("known", True):
                    ent["unk_tags"].add(th)

    unk_ops = [e for e in catalog.values() if not e["known"]]
    unk_tag_ops = [e for e in catalog.values() if e["known"] and e["unk_tags"]]
    profs = sorted({f"{r.get('profile', '?')} ({r.get('product_type', '?')})" for r in frames if r.get("profile")})
    title_prod = ", ".join(profs) if profs else "Anker Product"

    lines = [
        f"# Anker BLE API Discovery Report — {title_prod}",
        "",
        "## Summary",
        f"- **Product profile(s)**: {title_prod}",
        f"- **Total decrypted frames**: {len(frames)}",
        f"- **Unique (dir, ft, opcode) pairs**: {len(catalog)}",
        f"- **Newly discovered (unknown) opcodes**: {len(unk_ops)}",
        f"- **Known opcodes with unknown TLV tags**: {len(unk_tag_ops)}",
        f"- **UI Marks recorded**: {len(marks_seen)}",
        "",
    ]

    lines.append("## Newly Discovered (Unknown) Opcodes")
    if not unk_ops:
        lines.append("_None observed in this capture._")
    else:
        lines.append("| Dir | FT | Opcode | Hits | Tags | Triggered Under Marks | Sample Plaintext Hex |")
        lines.append("|-----|----|--------|------|------|-----------------------|----------------------|")
        for e in sorted(unk_ops, key=lambda x: (x["ft"], x["op"], x["dir"])):
            tags = ", ".join(sorted(e["tags"])) or "-"
            mks = ", ".join(sorted(e["marks"]))
            shx = e["sample_hex"][:64] + ("…" if len(e["sample_hex"]) > 64 else "")
            lines.append(f"| `{e['dir']}` | `0x{e['ft']:02x}` | **`{e['op_hex']}`** | {e['count']} | `{tags}` | {mks} | `{shx}` |")
    lines.append("")

    if unk_tag_ops:
        lines.append("## Known Opcodes With Unknown TLV Tags")
        lines.append("| Dir | FT | Opcode | Name | Unknown Tags |")
        lines.append("|-----|----|--------|------|--------------|")
        for e in sorted(unk_tag_ops, key=lambda x: (x["ft"], x["op"], x["dir"])):
            ut = ", ".join(sorted(e["unk_tags"]))
            lines.append(f"| `{e['dir']}` | `0x{e['ft']:02x}` | `{e['op_hex']}` | {e['op_name']} | **`{ut}`** |")
        lines.append("")

    lines.append("## UI Action (Mark) -> BLE Traffic Correlation")
    for m in marks_seen:
        mframes = by_mark.get(m, [])
        lines.append(f"### Mark: `{m}` ({len(mframes)} frames)")
        if not mframes:
            lines.append("_No BLE frames observed during this mark._")
        else:
            lines.append("| # | ms | Dir | FT | Opcode | Name | Known | TLVs / Plaintext |")
            lines.append("|---|----|-----|----|--------|------|-------|------------------|")
            for f in mframes[:80]:
                tlvs = ", ".join(
                    f"{t.get('tag')}={t.get('val', t.get('str', t.get('hex', '')[:16]))}"
                    for t in (f.get("tlvs") or [])
                )
                body = tlvs or (f.get("pt_hex", "")[:64])
                lines.append(
                    f"| {f.get('seq', 0)} | {f.get('ts_ms', 0)} | `{f.get('dir', '?')}` | "
                    f"`0x{int(f.get('ft', 0)):02x}` | `{f.get('op_hex', '')}` | "
                    f"{f.get('op_name', 'unknown')} | {'yes' if f.get('known') else '**NO**'} | `{body}` |"
                )
        lines.append("")

    lines.append("## Complete Opcode Catalog")
    lines.append("| Dir | FT | Opcode | Name | Known | Hits | Tags Seen |")
    lines.append("|-----|----|--------|------|-------|------|-----------|")
    for e in sorted(catalog.values(), key=lambda x: (x["ft"], x["op"], x["dir"])):
        tags = ", ".join(sorted(e["tags"])) or "-"
        lines.append(
            f"| `{e['dir']}` | `0x{e['ft']:02x}` | `{e['op_hex']}` | {e['op_name']} | "
            f"{'yes' if e['known'] else '**NO**'} | {e['count']} | `{tags}` |"
        )
    lines.append("")
    return "\n".join(lines)


def load_jsonl(path: str) -> list:
    out = []
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if not line:
                continue
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return out


# ---- CLI Subcommands ----

def ws_url_from_args(args) -> str:
    if args.url:
        return args.url
    return f"ws://{args.host}:{args.port}/ws"


def collect_events_for(ws: SimpleWS, duration_s: float, out_fh=None, color: bool = True) -> list:
    got = []
    deadline = time.monotonic() + duration_s
    while True:
        rem = deadline - time.monotonic()
        if rem <= 0:
            break
        ev = ws.next_event(timeout=min(0.25, rem))
        if not ev:
            continue
        topic = ev.get("evt")
        data = ev.get("data")
        if topic == "anker_sim.frame" and isinstance(data, dict):
            got.append(data)
            print_frame(data, color=color)
            if out_fh:
                out_fh.write(json.dumps(data) + "\n")
                out_fh.flush()
        elif topic == "anker_sim.mark" and isinstance(data, dict):
            rec = dict(data)
            rec["is_mark"] = True
            got.append(rec)
            print_frame(rec, color=color)
            if out_fh:
                out_fh.write(json.dumps(rec) + "\n")
                out_fh.flush()
    return got


def cmd_profiles(args):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        res = ws.call("anker_sim.profiles")
        for pr in res.get("profiles", []):
            fam = "GCM" if pr.get("fam_gcm") else "CBC"
            print(f"{pr['code']:<8s} PT={pr['product_type']} [{fam}]  {pr['name']} (adv='{pr['default_adv_name']}')")
    finally:
        ws.close()


def cmd_status(args):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        print(json.dumps(ws.call("anker_sim.status"), indent=2))
    finally:
        ws.close()


def cmd_config_or_start(args, do_start: bool):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        p = {}
        if getattr(args, "profile", None):
            p["profile"] = args.profile
        if getattr(args, "product_type", None):
            p["product_type"] = args.product_type
        if getattr(args, "fam_gcm", None) is not None:
            p["fam_gcm"] = args.fam_gcm
        if getattr(args, "auto_profile", None) is not None:
            p["auto_profile"] = args.auto_profile
        if getattr(args, "mode", None):
            p["mode"] = args.mode
        if getattr(args, "target", None) is not None:
            p["target_addr"] = args.target
        if getattr(args, "adv_name", None):
            p["adv_name"] = args.adv_name
        if getattr(args, "serial", None):
            p["serial"] = args.serial
        if getattr(args, "sd_log", None) is not None:
            p["sd_log_path"] = args.sd_log
        if getattr(args, "auto_ack", None) is not None:
            p["auto_ack"] = args.auto_ack
        if getattr(args, "priv_key", None):
            p["priv_key"] = args.priv_key
        if getattr(args, "user_id", None) is not None:
            p["user_id"] = args.user_id
        op = "anker_sim.start" if do_start else "anker_sim.config"
        print(json.dumps(ws.call(op, p), indent=2))
    finally:
        ws.close()


def cmd_stop(args):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        print(json.dumps(ws.call("anker_sim.stop"), indent=2))
    finally:
        ws.close()


def cmd_scan(args):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        ws.call("anker_sim.scan", {"duration_ms": int(args.duration * 1000)})
        if args.wait > 0:
            time.sleep(args.wait)
        res = ws.call("anker_sim.scan", {})
        print(json.dumps(res, indent=2))
    finally:
        ws.close()


def cmd_mark(args):
    ws = SimpleWS(ws_url_from_args(args))
    try:
        print(json.dumps(ws.call("anker_sim.mark", {"label": args.label}), indent=2))
    finally:
        ws.close()


def cmd_capture(args):
    ws = SimpleWS(ws_url_from_args(args))
    records = []
    out_fh = open(args.out, "a", encoding="utf-8") if args.out else None
    try:
        st = ws.call("anker_sim.status")
        print(f"Connected to {ws_url_from_args(args)} | mode={st.get('mode')} active={st.get('active')} | Ctrl+C to stop", flush=True)
        while True:
            ev = ws.next_event(timeout=0.5)
            if not ev:
                continue
            topic = ev.get("evt")
            data = ev.get("data")
            if topic == "anker_sim.frame" and isinstance(data, dict):
                if args.unknown_only and data.get("known") and int(data.get("unknown_tags", 0)) == 0:
                    continue
                records.append(data)
                print_frame(data, color=not args.no_color)
                if out_fh:
                    out_fh.write(json.dumps(data) + "\n")
                    out_fh.flush()
            elif topic == "anker_sim.mark" and isinstance(data, dict):
                rec = dict(data)
                rec["is_mark"] = True
                records.append(rec)
                print_frame(rec, color=not args.no_color)
                if out_fh:
                    out_fh.write(json.dumps(rec) + "\n")
                    out_fh.flush()
    except KeyboardInterrupt:
        print("\nCapture stopped.", flush=True)
    finally:
        if out_fh:
            out_fh.close()
        ws.close()
        if args.report:
            src = load_jsonl(args.out) if args.out else records
            md = generate_markdown_report(src)
            with open(args.report, "w", encoding="utf-8") as rf:
                rf.write(md)
            print(f"Wrote Markdown discovery report -> {args.report}", flush=True)


def cmd_adb_dump(args):
    nodes = adb_dump_nodes(serial=args.adb_serial)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as fh:
            json.dump(nodes, fh, indent=2)
    print(f"Found {len(nodes)} UI nodes:")
    for i, n in enumerate(nodes):
        flags = ("C" if n["clickable"] else "-") + ("K" if n["checkable"] else "-") + ("*" if n["checked"] else "")
        lbl = n["text"] or n["desc"] or n["id"] or "(unnamed)"
        print(f"  [{i:2d}] ({n['cx']:4d},{n['cy']:4d}) [{flags:3s}] {n['class']:<16s} {lbl}")


def cmd_adb_tap(args):
    ws = SimpleWS(ws_url_from_args(args))
    out_fh = open(args.out, "a", encoding="utf-8") if args.out else None
    try:
        label = args.label or f"tap_{args.x}_{args.y}"
        ws.call("anker_sim.mark", {"label": label})
        adb_tap(args.x, args.y, serial=args.adb_serial)
        got = collect_events_for(ws, args.wait, out_fh=out_fh, color=not args.no_color)
        print(f"Captured {len(got)} events after tap ({args.x},{args.y}) [{label}]")
    finally:
        if out_fh:
            out_fh.close()
        ws.close()


def cmd_adb_tap_text(args):
    nodes = adb_dump_nodes(serial=args.adb_serial)
    ctrl = adb_find_control(nodes, args.query)
    if not ctrl:
        print(f"ERROR: Could not find UI control matching {args.query!r}", file=sys.stderr)
        sys.exit(2)
    print(f"Matched control: text={ctrl['text']!r} desc={ctrl['desc']!r} id={ctrl['id']!r} -> ({ctrl['cx']}, {ctrl['cy']})")
    args.x = ctrl["cx"]
    args.y = ctrl["cy"]
    if not args.label:
        args.label = re.sub(r"[^a-zA-Z0-9_-]+", "_", ctrl["text"] or ctrl["desc"] or args.query).strip("_")[:40]
    cmd_adb_tap(args)


def cmd_adb_sweep(args):
    with open(args.plan, "r", encoding="utf-8") as fh:
        plan = json.load(fh)
    steps = plan if isinstance(plan, list) else plan.get("steps", [])
    ws = SimpleWS(ws_url_from_args(args))
    out_fh = open(args.out, "a", encoding="utf-8") if args.out else None
    all_records = []
    try:
        for idx, step in enumerate(steps):
            action = step.get("action", "")
            label = step.get("label") or f"step_{idx+1}_{action}"
            wait_s = float(step.get("wait", 1.5))
            print(f"\n--- Step {idx+1}/{len(steps)}: {label} ({action}) ---", flush=True)
            ws.call("anker_sim.mark", {"label": label})

            if action == "tap":
                adb_tap(int(step["x"]), int(step["y"]), serial=args.adb_serial)
            elif action == "tap_text":
                nodes = adb_dump_nodes(serial=args.adb_serial)
                ctrl = adb_find_control(nodes, step["text"])
                if not ctrl:
                    print(f"  WARN: control {step['text']!r} not found, skipping tap", flush=True)
                    continue
                print(f"  Tapping {ctrl['text'] or ctrl['desc']!r} at ({ctrl['cx']}, {ctrl['cy']})", flush=True)
                adb_tap(ctrl["cx"], ctrl["cy"], serial=args.adb_serial)
            elif action == "swipe":
                adb_swipe(int(step["x1"]), int(step["y1"]), int(step["x2"]), int(step["y2"]),
                          int(step.get("duration_ms", 300)), serial=args.adb_serial)
            elif action == "back":
                adb_keyevent("KEYCODE_BACK", serial=args.adb_serial)
            elif action == "sim_state":
                ws.call("anker_sim.set_state", step.get("state", {}))
            elif action == "sleep":
                pass
            else:
                print(f"  WARN: unknown action {action!r}", flush=True)

            got = collect_events_for(ws, wait_s, out_fh=out_fh, color=not args.no_color)
            all_records.extend(got)
    finally:
        if out_fh:
            out_fh.close()
        ws.close()

    if args.report:
        src = load_jsonl(args.out) if args.out else all_records
        md = generate_markdown_report(src)
        with open(args.report, "w", encoding="utf-8") as rf:
            rf.write(md)
        print(f"\nWrote Markdown API discovery report -> {args.report}", flush=True)


def cmd_report(args):
    records = load_jsonl(args.jsonl)
    md = generate_markdown_report(records)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as fh:
            fh.write(md)
        print(f"Wrote Markdown discovery report ({len(records)} records) -> {args.out}")
    else:
        print(md)


def main():
    p = argparse.ArgumentParser(description="Anker Solix C1000 Simulator / MITM + ADB Discovery Tool")
    p.add_argument("--host", default="10.255.255.32", help="Gateway IP or hostname")
    p.add_argument("--port", type=int, default=80, help="Gateway HTTP/WS port (default 80)")
    p.add_argument("--url", help="Full ws:// URL (overrides --host/--port)")
    p.add_argument("--adb-serial", help="Specific ADB device serial (adb -s)")
    p.add_argument("--no-color", action="store_true", help="Disable ANSI color output")

    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("profiles", help="List built-in Anker product profiles (A1761, A1790P/F3800+, etc.)")
    sub.add_parser("status", help="Query anker_sim.status")

    for name in ("config", "start"):
        sp = sub.add_parser(name, help=f"Call anker_sim.{name}")
        sp.add_argument("--profile", help="Product profile code or alias (e.g. A1761, C1000, A1790P, F3800+, A2687, GENERIC)")
        sp.add_argument("--product-type", help="Custom 4-hex product_type override (e.g. B112, B312)")
        sp.add_argument("--fam-gcm", type=lambda s: s.lower() in ("1", "true", "yes"), default=None, help="Force GCM cipher family (Prime devices)")
        sp.add_argument("--auto-profile", type=lambda s: s.lower() in ("1", "true", "yes"), default=None, help="Auto-detect profile from scanned real device in MITM mode")
        sp.add_argument("--mode", choices=["sim", "mitm", "passthrough"])
        sp.add_argument("--target", help="Real C1000 BLE MAC (empty string for auto)")
        sp.add_argument("--adv-name", help="Advertised BLE local name")
        sp.add_argument("--serial", help="Simulated C1000 serial number")
        sp.add_argument("--sd-log", help="Optional SD JSONL path (e.g. sd:/anker_mitm.jsonl)")
        sp.add_argument("--auto-ack", type=lambda s: s.lower() in ("1", "true", "yes"), default=None)
        sp.add_argument("--priv-key", help="64-hex-char P-256 private scalar override")
        sp.add_argument("--user-id", help="Optional Anker user_id for AesConferV1 fallback")

    sub.add_parser("stop", help="Stop anker_sim")

    sp = sub.add_parser("scan", help="Scan for nearby Anker BLE devices")
    sp.add_argument("--duration", type=float, default=6.0)
    sp.add_argument("--wait", type=float, default=4.0)

    sp = sub.add_parser("mark", help="Emit an anker_sim.mark annotation")
    sp.add_argument("label")

    sp = sub.add_parser("capture", help="Stream decrypted frames live to terminal & JSONL")
    sp.add_argument("--out", help="Append captured events to JSONL file")
    sp.add_argument("--report", help="Write Markdown API report on exit")
    sp.add_argument("--unknown-only", action="store_true", help="Only print unknown opcodes/tags")

    sp = sub.add_parser("adb-dump", help="Dump clickable Android UI controls over ADB")
    sp.add_argument("--out", help="Optional JSON output file for UI nodes")

    sp = sub.add_parser("adb-tap", help="Mark, tap (x, y) over ADB, and capture triggered BLE frames")
    sp.add_argument("x", type=int)
    sp.add_argument("y", type=int)
    sp.add_argument("--label", help="Mark label for this tap")
    sp.add_argument("--wait", type=float, default=1.5, help="Capture window after tap (seconds)")
    sp.add_argument("--out", help="Append captured events to JSONL file")

    sp = sub.add_parser("adb-tap-text", help="Find UI control by text/desc over ADB, mark, tap, and capture")
    sp.add_argument("query", help="Substring of text, content-desc, or resource-id")
    sp.add_argument("--label", help="Mark label for this tap")
    sp.add_argument("--wait", type=float, default=1.5)
    sp.add_argument("--out", help="Append captured events to JSONL file")

    sp = sub.add_parser("adb-sweep", help="Execute a JSON ADB sweep plan and correlate BLE opcodes")
    sp.add_argument("plan", help="Path to sweep plan JSON")
    sp.add_argument("--out", help="Append captured events to JSONL file")
    sp.add_argument("--report", help="Write Markdown API discovery report")

    sp = sub.add_parser("report", help="Generate Markdown API discovery report from a JSONL capture")
    sp.add_argument("jsonl", help="Input JSONL capture file")
    sp.add_argument("--out", help="Output Markdown path (stdout if omitted)")

    args = p.parse_args()
    if args.cmd == "profiles":
        cmd_profiles(args)
    elif args.cmd == "status":
        cmd_status(args)
    elif args.cmd == "config":
        cmd_config_or_start(args, do_start=False)
    elif args.cmd == "start":
        cmd_config_or_start(args, do_start=True)
    elif args.cmd == "stop":
        cmd_stop(args)
    elif args.cmd == "scan":
        cmd_scan(args)
    elif args.cmd == "mark":
        cmd_mark(args)
    elif args.cmd == "capture":
        cmd_capture(args)
    elif args.cmd == "adb-dump":
        cmd_adb_dump(args)
    elif args.cmd == "adb-tap":
        cmd_adb_tap(args)
    elif args.cmd == "adb-tap-text":
        cmd_adb_tap_text(args)
    elif args.cmd == "adb-sweep":
        cmd_adb_sweep(args)
    elif args.cmd == "report":
        cmd_report(args)


if __name__ == "__main__":
    main()
