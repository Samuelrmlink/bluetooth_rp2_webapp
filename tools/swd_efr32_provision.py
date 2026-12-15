#!/usr/bin/env python3
"""Execute an EFR32 Series 2 provisioning .tar manifest (created by
tools/pack_efr32_security_tar.py) against a BTGW board running
swd_efr32mg21.m33.pex or swd_efr32mg24.m33.pex.

Execution modes (--mode):
  auto   : Execute directly from sd:/ (if SD card is mounted), or lfs:/ if the
           archive is small (<= 64 KiB), otherwise stream everything over
           WebSocket RAM with zero writes to BTGW flash.
  sd     : Upload full .tar to BTGW SD card (/api/sd/files/...) and run sd:/...
  lfs    : Upload full .tar to BTGW LittleFS (/api/fs/...) and run lfs:/...
  stream : Stream firmware (pipelined write_data) and inline DCI/OTP/reset steps
           directly over WebSocket RAM — ZERO writes to BTGW flash.

Examples:
  # Inspect live EFR32 SE / OTP status (strictly read-only)
  python3 tools/swd_efr32_provision.py --host 192.168.1.192 --status-only

  # Run a full combined provisioning archive
  python3 tools/swd_efr32_provision.py --host 192.168.1.192 \\
      --tar keys/efr32mg21_full_provision.tar
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import io
import json
import sys
import tarfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import wsapi  # noqa: E402


def http_req(url: str, method: str = "GET", data: bytes | None = None,
             timeout: float = 60.0) -> tuple[int, bytes]:
    req = urllib.request.Request(url, data=data, method=method)
    if data is not None:
        req.add_header("Content-Type", "application/octet-stream")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()
    except (urllib.error.URLError, OSError) as e:
        return 0, str(e).encode("utf-8", errors="replace")


class Rpc:
    def __init__(self, host: str, port: int = 80, timeout: float = 15.0):
        self.ws = wsapi.WS(host, port=port, timeout=timeout)
        self.seq = 0
        self.evts: list[dict] = []

    def send_op(self, op: str, params: dict | None = None) -> int:
        self.seq += 1
        rid = self.seq
        self.ws.send({"id": rid, "op": op, "params": params or {}})
        return rid

    def call(self, op: str, params: dict | None = None, timeout: float = 25.0) -> dict:
        rid = self.send_op(op, params)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw = self.ws.recv(timeout=max(0.2, deadline - time.monotonic()))
            if raw is None:
                continue
            j = json.loads(raw)
            if j.get("id") == rid:
                return j
            if "evt" in j:
                self.evts.append(j)
        raise TimeoutError(f"timeout waiting for reply to {op}")

    def wait_done(self, ref: str | int, timeout: float = 180.0) -> dict:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for i, e in enumerate(self.evts):
                if e.get("evt") == "swd.job.done" and (e.get("data") or {}).get("ref") == ref:
                    return self.evts.pop(i)["data"]
            raw = self.ws.recv(timeout=min(5.0, max(0.2, deadline - time.monotonic())))
            if raw is None:
                continue
            j = json.loads(raw)
            if j.get("evt") == "swd.job.done" and (j.get("data") or {}).get("ref") == ref:
                return j["data"]
            if "evt" in j:
                self.evts.append(j)
        raise TimeoutError(f"timeout waiting for swd.job.done ref={ref}")

    def close(self) -> None:
        self.ws.close()


def make_ustar(manifest_steps: list[dict], blobs: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        def add(name: str, data: bytes) -> None:
            ti = tarfile.TarInfo(name=name)
            ti.size = len(data)
            ti.mode = 0o644
            ti.mtime = 0
            tf.addfile(ti, io.BytesIO(data))
        add("manifest.json", json.dumps({"steps": manifest_steps}, separators=(",", ":")).encode("utf-8"))
        for k, v in blobs.items():
            add(k, v)
    return buf.getvalue()


def has_sd_card(base: str) -> bool:
    st, _ = http_req(f"{base}/api/sd/status", method="GET", timeout=5.0)
    return st == 200


def run_onboard_tar(rpc: Rpc, base: str, tar_bytes: bytes, dest: str, remote_name: str,
                    ref: str, keep_remote: bool = False) -> dict:
    if dest == "sd":
        put_url = f"{base}/api/sd/files/{remote_name}"
        swd_path = f"sd:/{remote_name}"
    else:
        put_url = f"{base}/api/fs/{remote_name}"
        swd_path = f"lfs:/{remote_name}"

    t0 = time.monotonic()
    st, body = http_req(put_url, method="PUT", data=tar_bytes, timeout=60.0)
    if st not in (200, 201, 204):
        raise RuntimeError(f"PUT {put_url} failed (HTTP {st}): {body[:200]!r}")
    print(f"Uploaded {swd_path} ({len(tar_bytes):,} B) in {time.monotonic() - t0:.2f}s")

    t1 = time.monotonic()
    sub = rpc.call("swd.job", {"action": "run", "ref": ref, "path": swd_path})
    if not sub.get("ok"):
        if not keep_remote:
            http_req(put_url, method="DELETE", timeout=10.0)
        raise RuntimeError(f"swd.job submit failed: {sub}")
    try:
        done = rpc.wait_done(ref, timeout=300.0)
    finally:
        if not keep_remote:
            http_req(put_url, method="DELETE", timeout=10.0)
    print(f"Autonomous {swd_path} finished in {time.monotonic() - t1:.2f}s: rc={done.get('rc')} step={done.get('step')}")
    return done


def _inline_step(step: dict, members: dict[str, bytes]) -> dict:
    """Convert a tar-file-referenced DCI step into a RAM-only inline hex step."""
    out = dict(step)
    fname = out.pop("file", None)
    if fname is not None:
        if fname not in members:
            raise RuntimeError(f"manifest references missing tar member: {fname}")
        out["hex"] = members[fname].hex()
    return out


def _run_inline_steps(rpc: Rpc, steps: list[dict], members: dict[str, bytes], ref_prefix: str) -> dict:
    """Execute steps strictly in BTGW RAM via inline swd.job calls (zero flash writes)."""
    all_results: list = []
    for i, raw_step in enumerate(steps):
        step = _inline_step(raw_step, members)
        ref = f"{ref_prefix}-{i}"
        r = rpc.call("swd.job", {"action": "run", "ref": ref, "steps": [step]})
        if not r.get("ok"):
            raise RuntimeError(f"inline step {i} ({step.get('op')}) submit failed: {r}")
        d = rpc.wait_done(ref, timeout=120.0)
        if d.get("results"):
            all_results.extend(d["results"])
        if d.get("rc", -1) < 0:
            return {"rc": d["rc"], "step": i, "results": all_results}
    return {"rc": 0, "step": len(steps), "results": all_results}


def run_stream_tar(rpc: Rpc, base: str, tar_path: Path, max_inflight: int, chunk_bytes: int) -> dict:
    (void_base,) = (base,)
    del void_base
    with tarfile.open(tar_path, "r") as tf:
        members = {m.name.lstrip("./"): tf.extractfile(m).read() for m in tf.getmembers() if m.isfile()}
    manifest_raw = members.get("manifest.json") or members.get("swd.json")
    if not manifest_raw:
        raise RuntimeError(f"{tar_path} has no manifest.json")
    steps = json.loads(manifest_raw.decode("utf-8")).get("steps", [])

    pre_steps: list[dict] = []
    write_steps: list[dict] = []
    tail_steps: list[dict] = []
    seen_write = False
    for s in steps:
        if s.get("op") == "write_sectors":
            seen_write = True
            write_steps.append(s)
        elif not seen_write:
            pre_steps.append(s)
        else:
            tail_steps.append(s)

    t0 = time.monotonic()
    if pre_steps:
        d_pre = _run_inline_steps(rpc, pre_steps, members, "efr-pre")
        print(f"Pre-steps ({len(pre_steps)}) done in {time.monotonic() - t0:.2f}s: rc={d_pre['rc']} results={d_pre.get('results')}")
        if d_pre["rc"] < 0:
            return d_pre

    if write_steps:
        t_wr = time.monotonic()
        items: list[tuple[int, bytes]] = []
        for ws_step in write_steps:
            blob = members[ws_step["file"]]
            off = int(ws_step.get("offset", 0))
            sz = int(ws_step.get("size", len(blob) - off))
            base_addr = int(ws_step["addr"], 0) if isinstance(ws_step["addr"], str) else int(ws_step["addr"])
            data = blob[off:off + sz]
            for pos in range(0, len(data), chunk_bytes):
                items.append((base_addr + pos, data[pos:pos + chunk_bytes]))

        total_bytes = sum(len(c) for _, c in items)
        window = max(1, min(max_inflight, 16))
        inflight_rids: dict[int, int] = {}
        inflight_refs: set[int] = set()
        idx = 0
        ref_n = 5000
        while idx < len(items) or inflight_refs or inflight_rids:
            while idx < len(items) and len(inflight_refs) < window:
                addr, chunk = items[idx]
                idx += 1
                ref_n += 1
                rid = rpc.send_op("swd.job", {
                    "action": "run",
                    "ref": ref_n,
                    "steps": [{"op": "write_data", "addr": f"0x{addr:08x}", "finish": False,
                               "b64": base64.b64encode(chunk).decode("ascii")}],
                })
                inflight_rids[rid] = ref_n
                inflight_refs.add(ref_n)
            raw = rpc.ws.recv(timeout=20.0)
            if raw is None:
                raise TimeoutError("stream chunk timeout")
            j = json.loads(raw)
            if "id" in j and j["id"] in inflight_rids:
                if not j.get("ok"):
                    raise RuntimeError(f"chunk submit failed: {j}")
                inflight_rids.pop(j["id"])
            elif j.get("evt") == "swd.job.done":
                d = j["data"]
                if d["rc"] < 0:
                    raise RuntimeError(f"chunk write failed: {d}")
                inflight_refs.discard(d["ref"])
                if idx % 128 == 0 and idx < len(items):
                    print(f"  flashed {idx * chunk_bytes:,}/{total_bytes:,} B ({time.monotonic() - t_wr:.2f}s)")
        print(f"Streamed {total_bytes:,} B in {time.monotonic() - t_wr:.2f}s")

    tail_with_fin = ([{"op": "flash_finish"}] if write_steps else []) + tail_steps
    if not tail_with_fin:
        return {"rc": 0, "step": len(steps), "results": []}

    t_tail = time.monotonic()
    d_tail = _run_inline_steps(rpc, tail_with_fin, members, "efr-tail")
    print(f"Tail steps ({len(tail_with_fin)}) streamed inline in {time.monotonic() - t_tail:.2f}s (zero BTGW flash writes)")
    return d_tail


def print_dci_status(rpc: Rpc) -> None:
    print("\n=== EFR32 DCI Status Readback ===")
    for label, params in (
        ("se_status", {"action": "se_status"}),
        ("se_serial", {"action": "se_serial"}),
        ("read_otp_config", {"action": "read_otp_config"}),
    ):
        r = rpc.call("swd.dci", params)
        print(f"  {label:16s}: {json.dumps(r.get('result') if r.get('ok') else r.get('error'))}")
    for slot in ("command", "sign"):
        r = rpc.call("swd.dci", {"action": "read_pubkey", "slot": slot})
        if r.get("ok"):
            raw = bytes.fromhex(r["result"]["hex"])
            print(f"  read_pubkey({slot:7s}): ok=True, {len(raw)}B, sha256={hashlib.sha256(raw).hexdigest()[:16]}...")
        else:
            print(f"  read_pubkey({slot:7s}): {json.dumps(r.get('error'))}")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", required=True, help="BTGW IP or mDNS hostname (e.g. 192.168.1.192)")
    ap.add_argument("--port", type=int, default=80, help="BTGW HTTP/WS port (default: 80)")
    ap.add_argument("--tar", help="Path to EFR32 provisioning .tar built by pack_efr32_security_tar.py")
    ap.add_argument("--mode", choices=("auto", "sd", "lfs", "stream"), default="auto",
                    help="Execution transport mode (default: auto)")
    ap.add_argument("--driver", choices=("pio", "gpio"), default="pio", help="SWD PHY driver (default: pio)")
    ap.add_argument("--swclk", type=int, default=21, help="SWDCLK GPIO pin (default: 21)")
    ap.add_argument("--swdio", type=int, default=20, help="SWDIO GPIO pin (default: 20)")
    ap.add_argument("--freq-khz", type=int, default=4000, help="SWD clock kHz (default: 4000)")
    ap.add_argument("--no-flasher-stub", action="store_true", help="Disable SRAM flasher/CRC32 stubs (DAP-only fallback)")
    ap.add_argument("--chunk-bytes", type=int, default=512, help="Stream chunk size in bytes (default: 512)")
    ap.add_argument("--status-only", action="store_true", help="Only connect and read SE/OTP status (no mutations)")
    args = ap.parse_args(argv)

    if not args.status_only and not args.tar:
        ap.error("provide --tar <archive.tar> or --status-only")

    base = f"http://{args.host}:{args.port}" if args.port != 80 else f"http://{args.host}"
    rpc = Rpc(args.host, port=args.port)
    try:
        caps = rpc.call("swd.ctl", {"action": "caps"})
        if not caps.get("ok"):
            raise SystemExit(f"swd.ctl caps failed: {caps}")
        c = caps["result"]
        if not c.get("features", {}).get("dci"):
            raise SystemExit(f"loaded module {c.get('target')!r} does not have DCI support enabled")
        print(f"BTGW SWD module: {c['target']} (max_inflight={c['max_inflight']}, dci=True)")

        conn = rpc.call("swd.ctl", {
            "action": "connect",
            "driver": args.driver,
            "swclk": args.swclk,
            "swdio": args.swdio,
            "freq_khz": args.freq_khz,
            "flasher_stub": not args.no_flasher_stub,
        })
        if not conn.get("ok"):
            raise SystemExit(f"swd.ctl connect failed: {conn}")
        ci = conn["result"]
        print(f"Connected: DPIDR=0x{ci['dpidr']:08x}, flash={ci['flash_size'] // 1024} KiB, "
              f"page={ci['page_size']} B, locked={ci['locked']}")

        if args.status_only:
            print_dci_status(rpc)
            return 0

        tar_path = Path(args.tar)
        if not tar_path.is_file():
            raise SystemExit(f"tar archive not found: {tar_path}")
        tar_bytes = tar_path.read_bytes()

        mode = args.mode
        if mode == "auto":
            if has_sd_card(base):
                mode = "sd"
            elif len(tar_bytes) <= 65536:
                mode = "lfs"
            else:
                mode = "stream"
        print(f"Provisioning {tar_path.name} ({len(tar_bytes):,} B) via mode={mode}")

        t_all = time.monotonic()
        if mode in ("sd", "lfs"):
            done = run_onboard_tar(rpc, base, tar_bytes, mode, tar_path.name, "efr-prov")
        else:
            done = run_stream_tar(rpc, base, tar_path, c["max_inflight"], args.chunk_bytes)

        print(f"Completed in {time.monotonic() - t_all:.2f}s: rc={done.get('rc')} step={done.get('step')}")
        if done.get("results"):
            print("Results:", json.dumps(done["results"], indent=2))
        if done.get("rc", -1) < 0:
            return 1

        print_dci_status(rpc)
        return 0
    finally:
        try:
            rpc.call("swd.ctl", {"action": "disconnect"}, timeout=5.0)
        except Exception:
            pass
        rpc.close()


if __name__ == "__main__":
    raise SystemExit(main())
