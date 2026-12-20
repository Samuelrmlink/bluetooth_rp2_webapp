#!/usr/bin/env python3
"""
BLE Connection Reliability, Download Stress & Adversarial Fuzz Regression Suite.

Exercises a live BTGW device over real BLE (MCUmgr SMP + NUS BLE-WS) to verify:
  1. Large & repeated gzip-encoded file downloads (index.html.gz, pack.json.gz)
     with SHA-256 verification and zero unexpected BLE disconnects.
  2. Concurrent SMP file downloads interleaved with NUS JSON-RPC traffic.
  3. Adversarial / malformed / fuzzed inputs written to the SMP characteristic
     (truncated headers, oversize lengths, deeply nested CBOR stack-overflow
     probes, uint64 map-count overflows, illegal CBOR, path traversals, random
     garbage) — verifying the link stays up, the board does not reboot, and
     valid SMP operations immediately succeed afterward.
  4. Adversarial / malformed / fuzzed inputs written to the NUS RX characteristic
     (invalid JSON, binary non-UTF8, embedded NULs, blank newlines, deeply
     nested JSON, and runaway >2 KB unterminated lines) — verifying zero link
     drops, zero reboots, and immediate recovery without wedging.
  5. Repeated connect -> download -> RPC -> disconnect cycling with uptime_ms
     monotonicity and sys.mem heap/stack leak reporting.

Usage:
  python3 tools/ble_regression_test.py --ble A0:F2:62:77:F3:92
  python3 tools/ble_regression_test.py --ble A0:F2:62:77:F3:92 --cycles 5
"""

import argparse
import asyncio
import gzip
import hashlib
import json
import random
import struct
import sys
import time
from pathlib import Path

import cbor2
from bleak import BleakClient, BleakError

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ota_delta  # noqa: E402

SMP_CHR_UUID = "da2e7828-fbce-4e01-ae9e-261174997c48"
NUS_RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
NUS_TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


class BleSession:
    """Combined SMP + NUS BLE session with unexpected-disconnect tracking."""

    def __init__(self, mac: str, timeout: float = 20.0):
        self.mac = mac
        self.timeout = timeout
        self.client: BleakClient | None = None
        self.unexpected_disconnects = 0
        self._closing = False
        self._connected = False

        # SMP framing state
        self._smp_seq = 0
        self._smp_rx = bytearray()
        self._smp_want: int | None = None
        self._smp_waiter: asyncio.Future | None = None
        self._smp_lock = asyncio.Lock()

        # NUS framing state
        self._nus_buf = bytearray()
        self._nus_pending: dict[int, asyncio.Future] = {}
        self._nus_events: list[dict] = []
        self._nus_id = 0
        self._nus_lock = asyncio.Lock()
        self.mtu_chunk = 180

    def _on_disconnect(self, _client):
        if not self._closing and self._connected:
            self.unexpected_disconnects += 1
            print(f"  [!] UNEXPECTED BLE DISCONNECT (#{self.unexpected_disconnects})!")
        if self._connected:
            self._connected = False
            if self._smp_waiter and not self._smp_waiter.done():
                self._smp_waiter.set_exception(ConnectionError("BLE disconnected"))
            for fut in list(self._nus_pending.values()):
                if not fut.done():
                    fut.set_exception(ConnectionError("BLE disconnected"))

    def _on_smp_notify(self, _sender, data: bytearray):
        chunk = bytes(data)
        if not self._smp_rx:
            if len(chunk) < 8:
                return
            plen = (chunk[2] << 8) | chunk[3]
            if plen > 4096:
                return
            self._smp_want = 8 + plen
        self._smp_rx.extend(chunk)
        if self._smp_want is not None and len(self._smp_rx) >= self._smp_want:
            frame = bytes(self._smp_rx[: self._smp_want])
            self._smp_rx.clear()
            self._smp_want = None
            if self._smp_waiter and not self._smp_waiter.done():
                self._smp_waiter.set_result(frame)

    def _on_nus_notify(self, _sender, data: bytearray):
        self._nus_buf.extend(data)
        while b"\n" in self._nus_buf:
            idx = self._nus_buf.index(b"\n")
            raw = bytes(self._nus_buf[:idx]).decode("utf-8", "replace").strip()
            del self._nus_buf[: idx + 1]
            if not raw:
                continue
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            if isinstance(msg, dict) and "id" in msg:
                fut = self._nus_pending.pop(msg["id"], None)
                if fut and not fut.done():
                    fut.set_result(msg)
            elif isinstance(msg, dict):
                self._nus_events.append(msg)

    async def connect(self):
        self._closing = False
        self._connected = False
        self.client = BleakClient(
            self.mac,
            timeout=self.timeout,
            disconnected_callback=self._on_disconnect,
        )
        await self.client.connect()
        self._connected = True
        # Let BlueZ settle after per-connection Service Changed indication.
        await asyncio.sleep(0.4)
        smp_chr = self.client.services.get_characteristic(SMP_CHR_UUID)
        max_w = getattr(smp_chr, "max_write_without_response_size", None) if smp_chr else None
        self.mtu_chunk = max(20, min(240, int(max_w))) if (max_w and max_w >= 20) else 180
        await self.client.start_notify(SMP_CHR_UUID, self._on_smp_notify)
        await self.client.start_notify(NUS_TX_UUID, self._on_nus_notify)

    async def close(self):
        self._closing = True
        self._connected = False
        if self.client:
            try:
                if self.client.is_connected:
                    await self.client.disconnect()
            except Exception:
                pass
            self.client = None

    async def _write_chunked(self, uuid: str, payload: bytes, response: bool = True):
        assert self.client is not None
        if not payload:
            await self.client.write_gatt_char(uuid, b"", response=response)
            return
        step = self.mtu_chunk
        for off in range(0, len(payload), step):
            await self.client.write_gatt_char(uuid, payload[off : off + step], response=response)

    async def smp_call(self, op: int, group: int, cmd_id: int, body: dict, timeout: float = 15.0) -> dict:
        async with self._smp_lock:
            self._smp_seq = (self._smp_seq + 1) & 0xFF
            seq = self._smp_seq
            cbor = cbor2.dumps(body)
            hdr = struct.pack(">BBHHBB", (1 << 3) | (op & 7), 0, len(cbor), group, seq, cmd_id)
            frame = hdr + cbor

            self._smp_rx.clear()
            self._smp_want = None
            loop = asyncio.get_running_loop()
            self._smp_waiter = loop.create_future()
            await self._write_chunked(SMP_CHR_UUID, frame, response=False)
            raw = await asyncio.wait_for(self._smp_waiter, timeout=timeout)
            if raw[6] != seq:
                raise RuntimeError(f"SMP seq mismatch: sent {seq}, got {raw[6]}")
            plen = (raw[2] << 8) | raw[3]
            return cbor2.loads(raw[8 : 8 + plen])

    async def smp_raw_write(self, raw: bytes, wait_rsp: float = 0.0) -> bytes | None:
        """Write arbitrary raw bytes to SMP without assuming valid framing."""
        async with self._smp_lock:
            self._smp_rx.clear()
            self._smp_want = None
            fut = None
            if wait_rsp > 0:
                fut = asyncio.get_running_loop().create_future()
                self._smp_waiter = fut
            try:
                await self._write_chunked(SMP_CHR_UUID, raw, response=True)
            except BleakError:
                # ATT errors (e.g. Invalid Attribute Value Length / Unlikely) are expected!
                self._smp_waiter = None
                return None
            if fut:
                try:
                    return await asyncio.wait_for(fut, timeout=wait_rsp)
                except asyncio.TimeoutError:
                    self._smp_waiter = None
                    return None
            return None

    async def nus_call(self, op: str, params: dict | None = None, timeout: float = 10.0) -> dict:
        async with self._nus_lock:
            self._nus_id += 1
            rid = self._nus_id
            req = {"id": rid, "op": op}
            if params is not None:
                req["params"] = params
            line = (json.dumps(req) + "\n").encode("utf-8")
            fut = asyncio.get_running_loop().create_future()
            self._nus_pending[rid] = fut
            try:
                await self._write_chunked(NUS_RX_UUID, line, response=True)
                return await asyncio.wait_for(fut, timeout=timeout)
            finally:
                self._nus_pending.pop(rid, None)

    async def nus_raw_write(self, raw: bytes):
        async with self._nus_lock:
            try:
                await self._write_chunked(NUS_RX_UUID, raw, response=True)
            except BleakError:
                # Expected on overflow / invalid length ATT errors
                pass

    async def fs_download(self, rel_path: str) -> tuple[bytes, str | None, float]:
        rname = "/lfs/" + rel_path.lstrip("/")
        chunks = []
        off = 0
        total = None
        enc = None
        t0 = time.monotonic()
        while True:
            rsp = await self.smp_call(ota_delta.SMP_OP_READ, ota_delta.SMP_GROUP_FS, 0, {"name": rname, "off": off})
            if "err" in rsp or (rsp.get("rc", 0) != 0):
                raise RuntimeError(f"fs_download({rel_path}) error at off={off}: {rsp}")
            if off == 0:
                enc = rsp.get("enc")
                total = rsp.get("len")
            else:
                if "enc" in rsp:
                    raise AssertionError(f"unexpected enc key on off={off} for {rel_path}")
            data = rsp.get("data", b"")
            if not data:
                break
            chunks.append(data)
            off += len(data)
            if total is not None and off >= total:
                break
        return b"".join(chunks), enc, time.monotonic() - t0

    async def fs_hash_sha256(self, rel_path: str) -> bytes:
        rname = "/lfs/" + rel_path.lstrip("/")
        rsp = await self.smp_call(
            ota_delta.SMP_OP_READ, ota_delta.SMP_GROUP_FS, 2, {"name": rname, "type": "sha256"}
        )
        if "err" in rsp or rsp.get("rc", 0) != 0:
            raise RuntimeError(f"fs_hash({rel_path}) error: {rsp}")
        return bytes(rsp["output"])


async def check_health(sess: BleSession, prev_uptime: int, label: str) -> tuple[int, dict]:
    assert sess.client and sess.client.is_connected, f"[{label}] BLE link dropped!"
    assert sess.unexpected_disconnects == 0, f"[{label}] saw {sess.unexpected_disconnects} unexpected disconnect(s)!"
    info = await sess.nus_call("sys.info")
    assert info.get("ok"), f"[{label}] sys.info failed: {info}"
    res = info.get("result") or info
    up = int(res["uptime_ms"])
    assert up >= prev_uptime, f"[{label}] BOARD REBOOTED! uptime went {prev_uptime} -> {up} ms"
    mem = await sess.nus_call("sys.mem")
    if mem.get("ok"):
        mres = mem.get("result") or mem
        return up, mres
    # RP2 builds expose heap metrics inside sys.info instead of a separate sys.mem op
    c_free = res.get("c_heap_free", res.get("heap_free", 0))
    return up, {
        "heap_free": c_free,
        "heap_min": res.get("c_heap_min", c_free),
        "heap_largest": res.get("c_heap_largest", c_free),
        "stack_free": None,
    }


async def test_1_downloads(sess: BleSession, skip_large: bool):
    print("\n=== Test 1: Large & Repeated BLE Gzip File Downloads ===")
    files = ["index.html.gz", "index.html.gz", "index.html.gz", "p/wifi.json.gz"]
    if not skip_large:
        files.append("pack.json.gz")
    for path in files:
        wire, enc, dt = await sess.fs_download(path)
        expected_sha = await sess.fs_hash_sha256(path)
        actual_sha = hashlib.sha256(wire).digest()
        assert actual_sha == expected_sha, f"SHA-256 mismatch on {path}"
        assert enc == "gzip", f"Expected enc='gzip' for {path}, got {enc!r}"
        plain = gzip.decompress(wire)
        if path.endswith(".json.gz"):
            json.loads(plain.decode("utf-8"))
        print(
            f"  PASS {path:16s} wire={len(wire):6d} B -> plain={len(plain):6d} B "
            f"({len(wire) / max(dt, 0.001) / 1024:.1f} KB/s, sha256 OK, enc=gzip)"
        )


async def test_2_concurrent_smp_and_nus(sess: BleSession, skip_large: bool):
    print("\n=== Test 2: Concurrent BLE SMP Download + NUS JSON-RPC Stress ===")
    target = "index.html.gz" if skip_large else "p/files.json.gz"
    stop = False
    rpc_ok = 0

    async def nus_hammer():
        nonlocal rpc_ok
        ops = ["sys.info", "fs.info", "bt.state", "dev.list"]
        i = 0
        while not stop:
            op = ops[i % len(ops)]
            i += 1
            rsp = await sess.nus_call(op)
            assert rsp.get("ok"), f"Concurrent NUS {op} failed: {rsp}"
            rpc_ok += 1
            await asyncio.sleep(0.15)

    dl_task = asyncio.create_task(sess.fs_download(target))
    nus_task = asyncio.create_task(nus_hammer())
    try:
        wire, enc, dt = await dl_task
    finally:
        stop = True
        await nus_task

    assert enc == "gzip"
    plain = gzip.decompress(wire)
    sha = await sess.fs_hash_sha256(target)
    assert hashlib.sha256(wire).digest() == sha
    print(
        f"  PASS {target} ({len(wire)} B wire -> {len(plain)} B plain in {dt:.2f}s) "
        f"+ {rpc_ok} concurrent NUS RPCs with 0 drops"
    )


async def test_3_smp_adversarial_fuzz(sess: BleSession):
    print("\n=== Test 3: Adversarial / Malformed Data on BLE SMP Characteristic ===")

    def smp_frame(op: int, group: int, cmd_id: int, payload: bytes, fake_len: int | None = None) -> bytes:
        plen = len(payload) if fake_len is None else fake_len
        return struct.pack(">BBHHBB", (1 << 3) | (op & 7), 0, plen, group, 0x5A, cmd_id) + payload

    cases: list[tuple[str, bytes, float]] = [
        ("empty 0-byte write", b"", 0.0),
        ("1-byte truncated", b"\x08", 0.0),
        ("7-byte truncated", b"\x08\x00\x00\x05\x00\x08\x01", 0.0),
        ("oversize header len=65535", smp_frame(0, 8, 0, b"\xa0", fake_len=65535), 0.0),
        ("deeply nested CBOR array x200", smp_frame(0, 8, 0, b"\x81" * 200), 0.25),
        ("deeply nested CBOR map x200", smp_frame(0, 8, 0, b"\xbf" * 200), 0.25),
        ("deeply nested CBOR tag x200", smp_frame(0, 8, 0, b"\xc0" * 200), 0.25),
        ("deeply nested CBOR indef bstr x200", smp_frame(0, 8, 0, b"\x5f" * 200), 0.25),
        ("uint64 map count overflow", smp_frame(0, 8, 0, bytes([0xBB, 0x80, 0, 0, 0, 0, 0, 0, 0])), 0.25),
        ("huge CBOR array count", smp_frame(0, 8, 0, b"\xa1\x61x\x9b" + b"\xff" * 8), 0.25),
        ("illegal indef int 0x1f", smp_frame(0, 8, 0, b"\x1f\x00\x00"), 0.25),
        ("stray break 0xff", smp_frame(0, 8, 0, b"\xff\xff\xff\xff"), 0.25),
        ("non-request op=1 (read_rsp)", smp_frame(1, 8, 0, b"\xa0"), 0.0),
        ("unknown group=99", smp_frame(0, 99, 0, b"\xa0"), 0.25),
        ("unknown fs cmd id=99", smp_frame(0, 8, 99, b"\xa0"), 0.25),
        ("wrong-type name=int", smp_frame(0, 8, 0, cbor2.dumps({"name": 12345, "off": 0})), 0.25),
        ("off=UINT64_MAX", smp_frame(0, 8, 0, cbor2.dumps({"name": "/lfs/index.html.gz", "off": (1 << 64) - 1})), 0.25),
        ("path traversal ../../etc/passwd", smp_frame(0, 8, 0, cbor2.dumps({"name": "../../etc/passwd", "off": 0})), 0.25),
        ("embedded NUL in path", smp_frame(0, 8, 0, cbor2.dumps({"name": "/lfs/a\x00b", "off": 0})), 0.25),
    ]

    for label, payload, wait_s in cases:
        await sess.smp_raw_write(payload, wait_rsp=wait_s)
        assert sess.client and sess.client.is_connected, f"Link dropped during SMP fuzz case: {label}"

    # 30 deterministic random byte bursts
    rng = random.Random(20261219)
    for i in range(30):
        n = rng.randint(1, 180)
        blob = bytes(rng.getrandbits(8) for _ in range(n))
        await sess.smp_raw_write(blob, wait_rsp=0.0)
        assert sess.client and sess.client.is_connected, f"Link dropped during SMP random burst #{i}"

    # Brief pause so any abandoned partial SMP frame expires if a random byte matched a multi-chunk header,
    # OR send a deliberately oversize frame first to clear partial state on ESP32 immediately.
    await sess.smp_raw_write(b"\x00" * 200, wait_rsp=0.0)
    await asyncio.sleep(0.2)

    # Immediately verify real SMP download still works!
    wire, enc, _ = await sess.fs_download("p/wifi.json.gz")
    assert enc == "gzip" and len(gzip.decompress(wire)) > 0
    print(f"  PASS {len(cases)} crafted + 30 random SMP fuzz payloads; link intact & p/wifi.json.gz OK")


async def test_4_nus_adversarial_fuzz(sess: BleSession):
    print("\n=== Test 4: Adversarial / Malformed Data on BLE NUS RX Characteristic ===")
    cases: list[tuple[str, bytes]] = [
        ("empty write", b""),
        ("blank newlines", b"\r\n\n\r\n\n"),
        ("malformed JSON {{{", b"{{{{not valid json\n"),
        ("JSON scalar null", b"null\n"),
        ("JSON array []", b"[1,2,3]\n"),
        ("missing op", b'{"id":555}\n'),
        ("unknown op", b'{"id":556,"op":"definitely.not.a.real.op","params":{"x":1}}\n'),
        ("embedded NUL bytes", b'{"id":557,"op":"sys.\x00info"}\n'),
        ("truncated \\u1 escape", b'{"id":558,"op":"\\u1"}\n'),
        ("truncated \\u escape", b'{"id":559,"op":"\\u"}\n'),
        ("non-UTF8 binary garbage", bytes(range(128, 256)) + b"\n"),
        ("deeply nested JSON", (b"[" * 120) + (b"]" * 120) + b"\n"),
        ("runaway oversize >2400 B without newline", b"A" * 2400),
    ]
    for label, payload in cases:
        await sess.nus_raw_write(payload)
        assert sess.client and sess.client.is_connected, f"Link dropped during NUS fuzz case: {label}"

    # Verify NUS recovers IMMEDIATELY after the >2400 B runaway overflow (zero 5s wedge!)
    t0 = time.monotonic()
    info = await sess.nus_call("sys.info", timeout=5.0)
    dt = time.monotonic() - t0
    assert info.get("ok"), f"NUS failed to recover after fuzzing: {info}"
    print(f"  PASS {len(cases)} malformed/oversize NUS payloads; recovered in {dt * 1000:.0f} ms")


async def test_5_connect_cycles(mac: str, cycles: int, prev_uptime: int) -> tuple[int, dict]:
    print(f"\n=== Test 5: {cycles}x Connect -> Download -> RPC -> Disconnect Cycles ===")
    last_mem = {}
    for c in range(1, cycles + 1):
        sess = BleSession(mac)
        await sess.connect()
        try:
            wire, enc, dt = await sess.fs_download("index.html.gz")
            assert enc == "gzip" and len(gzip.decompress(wire)) > 1000
            prev_uptime, last_mem = await check_health(sess, prev_uptime, f"cycle-{c}")
            print(
                f"  PASS cycle {c}/{cycles}: index.html.gz ({len(wire)} B in {dt:.2f}s), "
                f"uptime={prev_uptime}ms, heap_free={last_mem['heap_free']} B"
            )
        finally:
            await sess.close()
        await asyncio.sleep(0.5)
    return prev_uptime, last_mem


async def run_suite(args):
    sess = BleSession(args.ble)
    await sess.connect()
    try:
        up0, mem0 = await check_health(sess, 0, "baseline")
        print(
            f"Connected to {args.ble} (chunk={sess.mtu_chunk} B) | "
            f"uptime={up0} ms | heap_free={mem0['heap_free']} B "
            f"(min={mem0['heap_min']} B, largest={mem0['heap_largest']} B) | "
            f"stacks={mem0.get('stack_free')}"
        )

        await test_1_downloads(sess, args.skip_large)
        up1, mem1 = await check_health(sess, up0, "after-test-1")

        await test_2_concurrent_smp_and_nus(sess, args.skip_large)
        up2, mem2 = await check_health(sess, up1, "after-test-2")

        await test_3_smp_adversarial_fuzz(sess)
        up3, mem3 = await check_health(sess, up2, "after-test-3")

        await test_4_nus_adversarial_fuzz(sess)
        up4, mem4 = await check_health(sess, up3, "after-test-4")

        assert sess.unexpected_disconnects == 0, f"Unexpected disconnects: {sess.unexpected_disconnects}"
    finally:
        await sess.close()

    await asyncio.sleep(0.6)
    up5, mem5 = await test_5_connect_cycles(args.ble, args.cycles, up4)

    print("\n=== SUMMARY: ALL BLE REGRESSION TESTS PASSED ===")
    print(f"  Uptime monotonic : {up0} ms -> {up5} ms (0 reboots / 0 crashes)")
    print(f"  Heap free        : {mem0['heap_free']} B -> {mem5['heap_free']} B (min={mem5['heap_min']} B, largest={mem5['heap_largest']} B)")
    print(f"  Stack high-water : {mem5.get('stack_free')}")


def main():
    ap = argparse.ArgumentParser(description="Live BLE connection reliability & fuzz regression suite")
    ap.add_argument("--ble", required=True, help="Target BLE MAC address (e.g. A0:F2:62:77:F3:92)")
    ap.add_argument("--cycles", type=int, default=5, help="Connect/download/disconnect cycles (default: 5)")
    ap.add_argument("--skip-large", action="store_true", help="Skip ~132 KB pack.json.gz / 90 KB files.json.gz downloads")
    args = ap.parse_args()
    asyncio.run(run_suite(args))


if __name__ == "__main__":
    main()
