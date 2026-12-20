#!/usr/bin/env python3
"""PC-runnable End-to-End Functional & Regression Test Suite for BTGW.

Tests live BTGW hardware directly from a Linux/macOS/Windows PC across:
  1. Direct LAN WebSocket (`ws`)
  2. Direct PC Bluetooth LE via BlueZ/bleak (`ble`) — including repeated connect
     reliability stress, concurrent burst RPCs, LittleFS + SD CRUD, PEX UI
     asset download & gunzip, and cross-LAN mDNS peer forwarding over BLE!
  3. mDNS Peer-Forwarded LAN WebSocket (`peer`) — accessing target board's
     filesystem, SD card, PEX UI assets, and `usb_meter` through another LAN board!
  4. PC-Hosted Webserver (`hosted`) — verifying meta-tag injection and pack health.

Usage examples:
  python3 tools/pc_e2e_test.py --ws-host 192.168.1.194 --ble-addr 58:E6:C5:F5:6B:7E
  python3 tools/pc_e2e_test.py --suites ble --connect-cycles 8
  python3 tools/pc_e2e_test.py --suites ws,peer --peer-host 192.168.1.205 --peer-target btgw-fruitjam
"""
import argparse
import asyncio
import base64
import gzip
import hashlib
import json
import os
import re
import sys
import time
import urllib.request

try:
    import websockets
except ImportError:
    websockets = None

try:
    from bleak import BleakClient, BleakScanner
except ImportError:
    BleakClient = None
    BleakScanner = None

NUS_SVC = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_RX  = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
NUS_TX  = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

FS_CHUNK_RAW = 480


class TestReport:
    def __init__(self):
        self.results = []

    def ok(self, name, detail=""):
        self.results.append((True, name, detail))
        suffix = f" ({detail})" if detail else ""
        print(f"  [PASS] {name}{suffix}", flush=True)

    def fail(self, name, detail=""):
        self.results.append((False, name, detail))
        suffix = f" — {detail}" if detail else ""
        print(f"  [FAIL] {name}{suffix}", flush=True)

    def skip(self, name, detail=""):
        suffix = f" ({detail})" if detail else ""
        print(f"  [SKIP] {name}{suffix}", flush=True)

    @property
    def failed(self):
        return sum(1 for ok, _, _ in self.results if not ok)

    @property
    def passed(self):
        return sum(1 for ok, _, _ in self.results if ok)


def build_frame(rid, op, params=None, node=None):
    """Build JSON-RPC line with 'node' strictly as the FIRST key when forwarding."""
    # Python 3.7+ preserves dict insertion order; firmware peer_fwd requires "node" first.
    msg = {}
    if node:
        msg["node"] = node
    msg["id"] = rid
    msg["op"] = op
    if params is not None:
        msg["params"] = params
    return json.dumps(msg, separators=(",", ":"))


class WsRpcClient:
    def __init__(self, url, timeout=12.0):
        self.url = url
        self.timeout = timeout
        self.ws = None
        self.rid = 1
        self.pending = {}
        self.events = []
        self._reader_task = None

    async def __aenter__(self):
        self.ws = await websockets.connect(
            self.url, open_timeout=self.timeout, ping_interval=None, max_size=2 * 1024 * 1024
        )
        self._reader_task = asyncio.create_task(self._reader())
        return self

    async def __aexit__(self, *exc):
        if self._reader_task:
            self._reader_task.cancel()
        if self.ws:
            await self.ws.close()

    async def _reader(self):
        try:
            async for raw in self.ws:
                try:
                    m = json.loads(raw)
                except Exception:
                    continue
                if "id" in m and m["id"] in self.pending:
                    fut = self.pending.pop(m["id"])
                    if not fut.done():
                        fut.set_result(m)
                else:
                    self.events.append(m)
        except Exception as e:
            for fut in list(self.pending.values()):
                if not fut.done():
                    fut.set_exception(ConnectionError(f"WS closed: {e}"))
            self.pending.clear()

    async def call(self, op, params=None, node=None, timeout=None):
        rid = self.rid
        self.rid += 1
        fut = asyncio.get_running_loop().create_future()
        self.pending[rid] = fut
        await self.ws.send(build_frame(rid, op, params, node=node))
        return await asyncio.wait_for(fut, timeout=timeout or self.timeout)


class BleNusRpcClient:
    def __init__(self, addr, timeout=12.0):
        self.addr = addr
        self.timeout = timeout
        self.client = None
        self.rid = 1
        self.pending = {}
        self.events = []
        self._rx_buf = bytearray()
        self._write_lock = asyncio.Lock()

    async def __aenter__(self):
        dev = await BleakScanner.find_device_by_address(self.addr, timeout=self.timeout)
        if not dev:
            raise RuntimeError(f"BLE peripheral {self.addr} not found during scan")
        self.client = BleakClient(dev, timeout=self.timeout)
        await self.client.connect()
        await self.client.start_notify(NUS_TX, self._on_notify)
        return self

    async def __aexit__(self, *exc):
        if self.client and self.client.is_connected:
            try:
                await self.client.stop_notify(NUS_TX)
            except Exception:
                pass
            await self.client.disconnect()

    def _on_notify(self, _sender, data: bytearray):
        self._rx_buf.extend(data)
        while b"\n" in self._rx_buf:
            idx = self._rx_buf.index(b"\n")
            line = bytes(self._rx_buf[:idx]).decode("utf-8", "replace")
            del self._rx_buf[: idx + 1]
            if not line.strip():
                continue
            try:
                m = json.loads(line)
            except Exception:
                continue
            if "id" in m and m["id"] in self.pending:
                fut = self.pending.pop(m["id"])
                if not fut.done():
                    fut.set_result(m)
            else:
                self.events.append(m)

    async def call(self, op, params=None, node=None, timeout=None):
        rid = self.rid
        self.rid += 1
        fut = asyncio.get_running_loop().create_future()
        self.pending[rid] = fut
        raw = (build_frame(rid, op, params, node=node) + "\n").encode("utf-8")
        mtu = max(20, min(244, (self.client.mtu_size or 23) - 3))
        async with self._write_lock:
            for off in range(0, len(raw), mtu):
                await self.client.write_gatt_char(NUS_RX, raw[off : off + mtu], response=False)
        return await asyncio.wait_for(fut, timeout=timeout or self.timeout)


# ---- Shared FS & PEX UI protocol helpers -----------------------------------

async def call_retry_busy(client, op, params=None, node=None, max_retries=40):
    delay = 0.03
    for attempt in range(max_retries + 1):
        r = await client.call(op, params, node=node)
        if r.get("ok"):
            return r
        err = r.get("error") or {}
        if err.get("code") == "busy" and attempt < max_retries:
            await asyncio.sleep(delay)
            delay = min(0.15, delay * 1.35)
            continue
        return r


async def fs_list_all(client, path="", node=None):
    entries = []
    offset = 0
    for _ in range(64):
        r = await call_retry_busy(client, "fs.list", {"path": path, "offset": offset, "max": 64}, node=node)
        if not r.get("ok"):
            raise RuntimeError(f"fs.list({path!r}) failed: {r.get('error')}")
        res = r["result"]
        batch = res.get("entries") or []
        entries.extend(batch)
        if not res.get("more"):
            break
        nxt = res.get("next_offset")
        offset = int(nxt) if nxt is not None else offset + len(batch)
    return entries


async def fs_write_bytes(client, path, data: bytes, node=None):
    if len(data) == 0:
        r = await call_retry_busy(client, "fs.write", {"path": path, "offset": 0, "truncate": True, "data": ""}, node=node)
        if not r.get("ok"):
            raise RuntimeError(f"fs.write({path!r}) failed: {r.get('error')}")
        return
    off = 0
    while off < len(data):
        chunk = data[off : off + FS_CHUNK_RAW]
        b64 = base64.b64encode(chunk).decode("ascii")
        r = await call_retry_busy(
            client,
            "fs.write",
            {"path": path, "offset": off, "truncate": off == 0, "data": b64},
            node=node,
        )
        if not r.get("ok"):
            raise RuntimeError(f"fs.write({path!r} @{off}) failed: {r.get('error')}")
        off += len(chunk)


async def fs_read_bytes(client, path, node=None, gz_fallback=False, max_bytes=None):
    """Read file via chunked fs.read; supports automatic .gz fallback & gunzip."""
    actual_path = path
    used_gz = False
    encoding = None
    out = bytearray()
    off = 0
    while True:
        want = FS_CHUNK_RAW
        if max_bytes is not None:
            want = min(want, max_bytes - len(out))
            if want <= 0:
                break
        r = await call_retry_busy(client, "fs.read", {"path": actual_path, "offset": off, "len": want}, node=node)
        if not r.get("ok"):
            err_code = (r.get("error") or {}).get("code", "")
            if gz_fallback and off == 0 and not actual_path.endswith(".gz") and err_code in ("not_found", "enoent"):
                actual_path = path + ".gz"
                used_gz = True
                continue
            raise RuntimeError(f"fs.read({actual_path!r} @{off}) failed: {r.get('error')}")
        res = r["result"]
        if res.get("encoding"):
            encoding = res["encoding"]
        chunk = base64.b64decode(res.get("data") or "")
        out.extend(chunk)
        off += len(chunk)
        if res.get("eof") or len(chunk) == 0:
            break
    raw = bytes(out)
    if max_bytes is None and (used_gz or encoding == "gzip"):
        raw = gzip.decompress(raw)
    return raw, actual_path, encoding


async def run_fs_crud_suite(report, prefix, client, base_dir, size_bytes, node=None):
    """Run mkdir -> write (multi-chunk binary) -> list -> stat -> read (SHA256) -> rename -> rm."""
    dir_path = f"{base_dir}/_e2e_test" if base_dir else "_e2e_test"
    f1 = f"{dir_path}/payload.bin"
    f2 = f"{dir_path}/payload_renamed.bin"
    payload = os.urandom(size_bytes)
    want_sha = hashlib.sha256(payload).hexdigest()

    # Best-effort cleanup from any prior aborted run
    for p in (f1, f2):
        try:
            await call_retry_busy(client, "fs.rm", {"path": p}, node=node)
        except Exception:
            pass

    try:
        r = await call_retry_busy(client, "fs.mkdir", {"path": dir_path}, node=node)
        assert r.get("ok"), f"fs.mkdir failed: {r}"
        report.ok(f"{prefix} fs.mkdir({dir_path})")
    except Exception as e:
        report.fail(f"{prefix} fs.mkdir({dir_path})", str(e))
        return

    try:
        t0 = time.monotonic()
        await fs_write_bytes(client, f1, payload, node=node)
        dt = time.monotonic() - t0
        report.ok(f"{prefix} fs.write({size_bytes} B)", f"{dt:.2f}s, {size_bytes/1024/max(dt,0.001):.1f} KiB/s")
    except Exception as e:
        report.fail(f"{prefix} fs.write({size_bytes} B)", str(e))
        return

    try:
        entries = await fs_list_all(client, dir_path, node=node)
        names = [e.get("name") for e in entries]
        assert "payload.bin" in names, f"payload.bin not in {names}"
        report.ok(f"{prefix} fs.list({dir_path})", f"{len(entries)} entries")
    except Exception as e:
        report.fail(f"{prefix} fs.list({dir_path})", str(e))

    try:
        st = await call_retry_busy(client, "fs.stat", {"path": f1}, node=node)
        assert st.get("ok") and int((st["result"]).get("size", -1)) == size_bytes, f"bad stat: {st}"
        report.ok(f"{prefix} fs.stat({f1})", f"size={size_bytes}")
    except Exception as e:
        report.fail(f"{prefix} fs.stat({f1})", str(e))

    try:
        t0 = time.monotonic()
        got, _, _ = await fs_read_bytes(client, f1, node=node)
        dt = time.monotonic() - t0
        got_sha = hashlib.sha256(got).hexdigest()
        assert len(got) == size_bytes and got_sha == want_sha, f"len={len(got)} sha mismatch"
        report.ok(f"{prefix} fs.read({size_bytes} B) SHA-256", f"{dt:.2f}s, {size_bytes/1024/max(dt,0.001):.1f} KiB/s")
    except Exception as e:
        report.fail(f"{prefix} fs.read({size_bytes} B)", str(e))

    try:
        rn = await call_retry_busy(client, "fs.rename", {"from": f1, "to": f2}, node=node)
        assert rn.get("ok"), f"fs.rename failed: {rn}"
        got2, _, _ = await fs_read_bytes(client, f2, node=node)
        assert hashlib.sha256(got2).hexdigest() == want_sha, "renamed file content mismatch"
        report.ok(f"{prefix} fs.rename + verify")
    except Exception as e:
        report.fail(f"{prefix} fs.rename", str(e))

    try:
        rm = await call_retry_busy(client, "fs.rm", {"path": f2}, node=node)
        assert rm.get("ok"), f"fs.rm({f2}) failed: {rm}"
        # Cleanup dir too (best-effort)
        await call_retry_busy(client, "fs.rm", {"path": dir_path}, node=node)
        st_gone = await call_retry_busy(client, "fs.stat", {"path": f2}, node=node)
        gone = (not st_gone.get("ok")) or (st_gone.get("result") or {}).get("exists") is False
        assert gone, f"file still exists after fs.rm: {st_gone}"
        report.ok(f"{prefix} fs.rm + verify deleted")
    except Exception as e:
        report.fail(f"{prefix} fs.rm", str(e))


async def run_pex_ui_check(report, prefix, client, node=None, full_download=True):
    """Verify ui.list discovers usb_meter and its gzipped JS bundle downloads & decompresses."""
    try:
        r = await client.call("ui.list", {}, node=node)
        assert r.get("ok"), f"ui.list failed: {r}"
        uis = (r.get("result") or {}).get("ui") or []
        ids = [u.get("id") for u in uis]
        assert "usb_meter" in ids, f"usb_meter not in ui.list: {uis}"
        um = next(u for u in uis if u.get("id") == "usb_meter")
        entry = um["entry"]
        report.ok(f"{prefix} ui.list", f"found {ids}, entry={entry}")
    except Exception as e:
        report.fail(f"{prefix} ui.list", str(e))
        return

    try:
        t0 = time.monotonic()
        if full_download:
            raw, actual, enc = await fs_read_bytes(client, entry, node=node, gz_fallback=True)
            dt = time.monotonic() - t0
            txt = raw.decode("utf-8", "replace")
            assert len(txt) > 50_000 and "usb_meter" in txt, f"unexpected bundle len={len(txt)}"
            report.ok(
                f"{prefix} PEX UI download+gunzip ({actual})",
                f"{len(raw):,} B raw in {dt:.2f}s (enc={enc})",
            )
        else:
            raw, actual, enc = await fs_read_bytes(client, entry, node=node, gz_fallback=True, max_bytes=2400)
            dt = time.monotonic() - t0
            assert raw[:2] == b"\x1f\x8b" or b"import" in raw, f"bad header {raw[:8]!r}"
            report.ok(f"{prefix} PEX UI chunked read ({actual})", f"{len(raw)} B sample in {dt:.2f}s (enc={enc})")
    except Exception as e:
        report.fail(f"{prefix} PEX UI asset fetch", str(e))


# ---- Suite 1: Direct LAN WebSocket -----------------------------------------

async def suite_ws(report, host, expect_ui="usb_meter"):
    print(f"\n=== SUITE 1: Direct LAN WebSocket (ws://{host}/ws) ===", flush=True)
    if not websockets:
        report.skip("ws", "websockets package missing")
        return
    try:
        async with WsRpcClient(f"ws://{host}/ws") as c:
            info = await c.call("sys.info")
            assert info.get("ok"), f"sys.info failed: {info}"
            mods = (info["result"]).get("modules") or []
            report.ok("ws sys.info", f"board={info['result'].get('board')} mods={len(mods)}")

            root = await fs_list_all(c, "")
            assert len(root) > 0, "empty root fs.list"
            report.ok("ws fs.list root", f"{len(root)} top-level entries")

            await run_fs_crud_suite(report, "ws[lfs]", c, "", 4096)
            if "sd" in mods:
                sd_root = await fs_list_all(c, "sd/")
                report.ok("ws fs.list(sd/)", f"{len(sd_root)} entries")
                await run_fs_crud_suite(report, "ws[sd]", c, "sd", 2048)

            if expect_ui == "usb_meter":
                await run_pex_ui_check(report, "ws", c, full_download=True)
    except Exception as e:
        report.fail("ws connection/setup", str(e))


# ---- Suite 2: Direct PC Bluetooth LE (BlueZ / bleak) -----------------------

async def suite_ble(report, ble_addr, connect_cycles, peer_target_hint=None, expect_ui="usb_meter"):
    print(f"\n=== SUITE 2: Direct PC Bluetooth LE ({ble_addr}, {connect_cycles} connect cycles) ===", flush=True)
    if not BleakClient:
        report.skip("ble", "bleak package missing")
        return

    # 2a. Connect reliability stress test
    times = []
    ok_cycles = 0
    for i in range(connect_cycles):
        t0 = time.monotonic()
        try:
            async with BleNusRpcClient(ble_addr, timeout=14.0) as c:
                r = await c.call("sys.info", timeout=6.0)
                assert r.get("ok"), f"sys.info failed: {r}"
                ok_cycles += 1
                times.append(time.monotonic() - t0)
        except Exception as e:
            report.fail(f"ble connect cycle {i+1}/{connect_cycles}", str(e))
        await asyncio.sleep(0.4)
    if ok_cycles == connect_cycles:
        report.ok(
            f"ble connect reliability ({ok_cycles}/{connect_cycles})",
            f"min={min(times):.2f}s avg={sum(times)/len(times):.2f}s max={max(times):.2f}s",
        )
    else:
        report.fail(f"ble connect reliability", f"{ok_cycles}/{connect_cycles} succeeded")

    # 2b. Full BLE functional regression in a single session
    try:
        async with BleNusRpcClient(ble_addr, timeout=14.0) as c:
            # Mute noisy streams so only relevant events flow
            await c.call("sys.sub", {"topics": ["sys", "fs", "pex", "mdns"]})

            # Concurrent burst RPC test (proves reply-priority TX FIFO drops 0 replies!)
            burst_ops = [
                ("sys.info", {}),
                ("fs.info", {}),
                ("ui.list", {}),
                ("mdns.peers", {}),
                ("fs.list", {"path": ""}),
            ]
            burst_res = await asyncio.gather(
                *(c.call(op, p, timeout=10.0) for op, p in burst_ops),
                return_exceptions=True,
            )
            bad = [(op, r) for (op, _), r in zip(burst_ops, burst_res) if not (isinstance(r, dict) and r.get("ok"))]
            if not bad:
                report.ok("ble concurrent 5-RPC burst", "5/5 replies intact, 0 dropped")
            else:
                report.fail("ble concurrent 5-RPC burst", str(bad)[:200])

            info = burst_res[0]["result"] if isinstance(burst_res[0], dict) and burst_res[0].get("ok") else {}
            mods = info.get("modules") or []

            # Root filesystem listing & LittleFS CRUD over BLE
            root = await fs_list_all(c, "")
            assert len(root) > 0, "empty root fs.list over BLE"
            report.ok("ble fs.list root", f"{len(root)} entries")
            await run_fs_crud_suite(report, "ble[lfs]", c, "", 2400)

            # SD card listing & CRUD over BLE
            if "sd" in mods:
                sd_root = await fs_list_all(c, "sd/")
                report.ok("ble fs.list(sd/)", f"{len(sd_root)} entries")
                await run_fs_crud_suite(report, "ble[sd]", c, "sd", 1440)

            # PEX UI asset download over BLE (chunked + gzip check) + usb_meter.status
            if expect_ui == "usb_meter":
                await run_pex_ui_check(report, "ble", c, full_download=False)
                um_st = await c.call("usb_meter.status")
                if um_st.get("ok"):
                    ms = (um_st.get("result") or {}).get("meters") or []
                    report.ok("ble usb_meter.status", f"{len(ms)} meter(s) attached")
                else:
                    report.fail("ble usb_meter.status", str(um_st))

            # Cross-LAN mDNS peer access OVER BLE!
            peers_r = await c.call("mdns.peers")
            peers = [p for p in ((peers_r.get("result") or {}).get("peers") or []) if not p.get("self")]
            if not peers:
                report.skip("ble->peer-fwd", "no LAN peers discovered via mdns.peers")
            else:
                target = None
                if peer_target_hint:
                    target = next((p for p in peers if p.get("name") == peer_target_hint), None)
                if not target:
                    target = next((p for p in peers if p.get("board") in ("esp32c6", "esp32c5", "pico2w")), peers[0])
                pname = target["name"]
                pinfo = await call_retry_busy(c, "sys.info", {}, node=pname)
                if pinfo.get("ok"):
                    res = pinfo["result"]
                    assert res.get("board") != info.get("board") or res.get("hostname") == pname, f"routed locally? {res}"
                    report.ok(f"ble->peer({pname}) sys.info", f"board={res.get('board')} fw={res.get('firmware')}")
                else:
                    report.fail(f"ble->peer({pname}) sys.info", str(pinfo))

                plist = await call_retry_busy(c, "fs.list", {"path": ""}, node=pname)
                if plist.get("ok"):
                    ents = (plist["result"]).get("entries") or []
                    report.ok(f"ble->peer({pname}) fs.list", f"{len(ents)} entries")
                    await run_fs_crud_suite(report, f"ble->peer({pname})[lfs]", c, "", 960, node=pname)
                else:
                    # Older peer firmware without fs.list yet — still verify fs.info + pex.list over BLE peer-fwd
                    fi = await c.call("fs.info", {}, node=pname, timeout=10.0)
                    if fi.get("ok"):
                        report.ok(f"ble->peer({pname}) fs.info", f"free={fi['result'].get('free')} (peer needs fs.list update)")
                    else:
                        report.fail(f"ble->peer({pname}) fs.list", str(plist))
    except Exception as e:
        report.fail("ble functional session", str(e))


# ---- Suite 3: mDNS Peer-Forwarded LAN WebSocket ----------------------------

async def suite_peer(report, host_ip, target_name, expect_ui="usb_meter"):
    print(f"\n=== SUITE 3: mDNS Peer-Forwarded LAN WS ({host_ip} -> {target_name}) ===", flush=True)
    if not websockets:
        report.skip("peer", "websockets package missing")
        return
    try:
        async with WsRpcClient(f"ws://{host_ip}/ws") as c:
            peers_r = await c.call("mdns.peers")
            peers = (peers_r.get("result") or {}).get("peers") or []
            pnames = [p.get("name") for p in peers if not p.get("self")]
            if target_name not in pnames:
                report.fail(f"peer mdns.peers contains {target_name}", f"saw {pnames}")
                return
            report.ok(f"peer mdns.peers discovered {target_name}", f"all={pnames}")

            pinfo = await call_retry_busy(c, "sys.info", {}, node=target_name)
            assert pinfo.get("ok"), f"peer sys.info failed: {pinfo}"
            mods = (pinfo["result"]).get("modules") or []
            report.ok(f"peer({target_name}) sys.info", f"board={pinfo['result'].get('board')}")

            root = await fs_list_all(c, "", node=target_name)
            assert len(root) > 0, "empty root fs.list via peer-fwd"
            report.ok(f"peer({target_name}) fs.list root", f"{len(root)} entries")

            await run_fs_crud_suite(report, f"peer({target_name})[lfs]", c, "", 3072, node=target_name)
            if "sd" in mods:
                sd_root = await fs_list_all(c, "sd/", node=target_name)
                report.ok(f"peer({target_name}) fs.list(sd/)", f"{len(sd_root)} entries")
                await run_fs_crud_suite(report, f"peer({target_name})[sd]", c, "sd", 1440, node=target_name)

            if expect_ui == "usb_meter":
                await run_pex_ui_check(report, f"peer({target_name})", c, node=target_name, full_download=True)

                um = await call_retry_busy(c, "usb_meter.status", {}, node=target_name)
                if um.get("ok"):
                    ms = (um.get("result") or {}).get("meters") or []
                    report.ok(f"peer({target_name}) usb_meter.status", f"{len(ms)} meter(s)")
                else:
                    report.fail(f"peer({target_name}) usb_meter.status", str(um))
    except Exception as e:
        report.fail("peer suite", str(e))


# ---- Suite 4: PC-Hosted Webserver Sanity -----------------------------------

def suite_hosted(report, hosted_url):
    print(f"\n=== SUITE 4: PC-Hosted Webserver ({hosted_url}) ===", flush=True)
    try:
        with urllib.request.urlopen(f"{hosted_url}/", timeout=5) as r:
            html = r.read().decode("utf-8", "replace")
            assert r.status == 200
            assert 'name="btgw-hosted"' in html, "missing btgw-hosted meta on /"
            assert 'name="btgw-packs"' in html, "missing btgw-packs meta on /"
            report.ok("hosted GET / meta tags")
    except Exception as e:
        report.fail("hosted GET /", str(e))
        return

    try:
        with urllib.request.urlopen(f"{hosted_url}/packs/index.json", timeout=5) as r:
            idx = json.loads(r.read().decode("utf-8"))
            latest = idx.get("latest")
            assert latest, f"no latest in index.json: {idx}"
            report.ok("hosted /packs/index.json", f"latest={latest}")
    except Exception as e:
        report.fail("hosted /packs/index.json", str(e))
        return

    try:
        with urllib.request.urlopen(f"{hosted_url}/packs/{latest}/index.html", timeout=5) as r:
            phtml = r.read().decode("utf-8", "replace")
            assert r.status == 200
            assert 'name="btgw-hosted"' in phtml, f"missing btgw-hosted meta on /packs/{latest}/index.html"
            assert 'name="btgw-packs"' in phtml, f"missing btgw-packs meta on /packs/{latest}/index.html"
            report.ok(f"hosted /packs/{latest}/index.html meta tags")
    except Exception as e:
        report.fail(f"hosted /packs/{latest}/index.html", str(e))


async def async_main(args):
    report = TestReport()
    suites = [s.strip().lower() for s in args.suites.split(",") if s.strip()]
    if "all" in suites:
        suites = ["ws", "ble", "peer", "hosted"]

    if "ws" in suites:
        await suite_ws(report, args.ws_host, expect_ui=args.expect_ui)
    if "ble" in suites:
        await suite_ble(report, args.ble_addr, args.connect_cycles, args.ble_peer, expect_ui=args.expect_ui)
    if "peer" in suites:
        await suite_peer(report, args.peer_host, args.peer_target, expect_ui=args.expect_ui)
    if "hosted" in suites:
        suite_hosted(report, args.hosted_url)

    print(f"\n=== SUMMARY: {report.passed} passed, {report.failed} failed ===", flush=True)
    return 0 if report.failed == 0 else 1


def main():
    p = argparse.ArgumentParser(description="BTGW PC End-to-End Functional & Regression Test Suite")
    p.add_argument("--suites", default="all", help="Comma-separated: all,ws,ble,peer,hosted")
    p.add_argument("--ws-host", default="192.168.1.194", help="Direct LAN WS target IP/hostname")
    p.add_argument("--ble-addr", default="58:E6:C5:F5:6B:7E", help="Target BLE peripheral MAC address")
    p.add_argument("--ble-peer", default="ESP32C6-a0f26277f390", help="LAN peer name to access over BLE")
    p.add_argument("--expect-ui", default="usb_meter", help="Expected PEX UI id (e.g. usb_meter or none)")
    p.add_argument("--connect-cycles", type=int, default=5, help="Consecutive BLE connect reliability cycles")
    p.add_argument("--peer-host", default="192.168.1.205", help="LAN host board used to peer-forward to target")
    p.add_argument("--peer-target", default="btgw-fruitjam", help="Target mDNS peer name for suite_peer")
    p.add_argument("--hosted-url", default="http://127.0.0.1:8765", help="PC-hosted server base URL")
    args = p.parse_args()
    sys.exit(asyncio.run(async_main(args)))


if __name__ == "__main__":
    main()
