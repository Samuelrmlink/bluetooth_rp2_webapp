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
import urllib.parse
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


def _query_psram_info(rpc: Rpc) -> dict | None:
    """Return psram.info result dict if supported & present, else None."""
    try:
        r = rpc.call("psram.info", {}, timeout=5.0)
    except Exception:
        return None
    if not r.get("ok"):
        return None
    res = r.get("result") or {}
    if not res.get("present"):
        return None
    return res


def _psram_upload_cache(
    base: str,
    name: str,
    target: str,
    tar_bytes: bytes,
    sha256_hex: str,
    pin: bool = False,
) -> dict:
    q = urllib.parse.urlencode({
        "name": name,
        "target": target,
        "sha256": sha256_hex,
        "pin": "1" if pin else "0",
    })
    url = f"{base}/api/psram/cache?{q}"
    st, body = http_req(
        url,
        method="POST",
        data=tar_bytes,
        timeout=60.0,
    )
    if st != 200:
        raise RuntimeError(f"PSRAM cache upload {url} failed (HTTP {st}): {body[:200]!r}")
    return json.loads(body.decode("utf-8", errors="replace"))


def run_psram_cached_tar(
    rpc: Rpc,
    base: str,
    tar_bytes: bytes,
    cache_name: str,
    target: str,
    ref: str,
    pin: bool = False,
) -> dict:
    """Upload tar_bytes into BTGW PSRAM cache (deduped by SHA-256) and execute autonomously from psram:/<name>."""
    sha_hex = hashlib.sha256(tar_bytes).hexdigest()
    st_r = rpc.call("psram.stat", {"sha256": sha_hex}, timeout=5.0)
    use_name = cache_name
    if st_r.get("ok") and (st_r.get("result") or {}).get("found"):
        entry = st_r["result"]["entry"]
        use_name = entry["name"]
        print(
            f"PSRAM cache HIT: psram:/{use_name} ({entry['size']:,} B, "
            f"sha256={sha_hex[:16]}..., uses={entry.get('use_count', 0)}) — skipping upload!"
        )
    else:
        t0 = time.monotonic()
        meta = _psram_upload_cache(base, cache_name, target, tar_bytes, sha_hex, pin=pin)
        dt = max(time.monotonic() - t0, 1e-6)
        use_name = meta.get("name", cache_name)
        print(
            f"PSRAM cache MISS: uploaded {len(tar_bytes):,} B -> psram:/{use_name} "
            f"in {dt:.2f}s ({len(tar_bytes) / 1024.0 / dt:.1f} KiB/s, sha256={sha_hex[:16]}...)"
        )

    swd_path = f"psram:/{use_name}"
    t1 = time.monotonic()
    sub = rpc.call("swd.job", {"action": "run", "ref": ref, "path": swd_path})
    if not sub.get("ok"):
        raise RuntimeError(f"swd.job start ({swd_path}) failed: {sub}")
    done = rpc.wait_done(ref, timeout=300.0)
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


def _reconnect_after_erase(rpc: Rpc, connect_params: dict, timeout: float = 8.0) -> dict:
    """Wait for SE dci_erase_device reset to finish, re-attach SWD DP + AHB-AP,
    and verify AHB-AP unlock (locked=False).

    If nreset is wired (connect_params['nreset'] >= 0) and the chip remains locked
    (as on EFR32MG21 SE FW 1.2.6 where ERASE_DEVICE requires a hardware pin reset
    to exit se_status=0x0005), automatically pulse nRESET and retry once.
    """
    time.sleep(0.10)
    did_nreset = False
    has_nreset = int(connect_params.get("nreset", -1)) >= 0
    deadline = time.monotonic() + timeout
    last_ci: dict | None = None
    last_err: object = None
    while time.monotonic() < deadline:
        conn = rpc.call("swd.ctl", connect_params)
        if not conn.get("ok"):
            last_err = conn.get("error", conn)
            time.sleep(0.03)
            continue
        ci = conn["result"]
        last_ci = ci
        if ci.get("locked"):
            if has_nreset and not did_nreset:
                did_nreset = True
                print(f"Target still locked after dci_erase_device — pulsing nRESET (GP{connect_params['nreset']})...")
                rpc.call("swd.ctl", {"action": "reset", "nreset": True, "halt": False})
                time.sleep(0.04)
                # Poll briefly until DP + DCI se_status respond; if blank Secure Boot holds M33, issue one more erase_device
                st_deadline = time.monotonic() + 1.0
                while time.monotonic() < st_deadline:
                    c2 = rpc.call("swd.ctl", connect_params)
                    if c2.get("ok"):
                        if not c2["result"].get("locked"):
                            break
                        st2 = rpc.call("swd.dci", {"action": "se_status"})
                        if st2.get("ok"):
                            if not st2["result"].get("debug_lock_active"):
                                rpc.call("swd.dci", {"action": "erase_device", "confirm": True})
                                time.sleep(0.12)
                            break
                    time.sleep(0.03)
                continue
            # SE mass erase + reboot can still be in progress; keep polling until unlocked
            time.sleep(0.03)
            continue
        # Non-fatal informational DCI readback
        st = rpc.call("swd.dci", {"action": "se_status"})
        if st.get("ok"):
            sr = st["result"]
            print(
                f"Reconnected after dci_erase_device: DPIDR=0x{ci['dpidr']:08x}, "
                f"flash={ci['flash_size'] // 1024} KiB, page={ci['page_size']} B, "
                f"locked={ci['locked']}, se_fw={sr.get('se_fw')}, "
                f"debug_lock_active={sr.get('debug_lock_active')}, "
                f"boot_status=0x{sr.get('boot_status', 0):x}"
            )
        else:
            print(
                f"Reconnected after dci_erase_device: DPIDR=0x{ci['dpidr']:08x}, "
                f"flash={ci['flash_size'] // 1024} KiB, page={ci['page_size']} B, "
                f"locked={ci['locked']} (DCI se_status non-fatal on blank chip: {st.get('error', st)})"
            )
        return ci

    if last_ci is not None and last_ci.get("locked"):
        st = rpc.call("swd.dci", {"action": "se_status"})
        raise RuntimeError(
            "Target is still debug-locked after dci_erase_device "
            f"(se_status={st.get('result') if st.get('ok') else st.get('error')}; "
            "Device Erase may be disabled in OTP — unlock with --command-key instead)"
        )
    raise RuntimeError(f"SWD reconnect after dci_erase_device failed: {last_err}")


def _run_inline_steps(
    rpc: Rpc,
    steps: list[dict],
    members: dict[str, bytes],
    ref_prefix: str,
    connect_params: dict | None = None,
) -> dict:
    """Execute steps strictly in BTGW RAM via inline swd.job calls (zero flash writes)."""
    all_results: list = []
    skip_next_delay = False
    for i, raw_step in enumerate(steps):
        step = _inline_step(raw_step, members)
        op = step.get("op")
        if skip_next_delay and (op == "delay_ms" or (op == "wait_ready" and step.get("mode") == "unlocked")):
            skip_next_delay = False
            continue
        skip_next_delay = False

        if op == "dci_erase_device":
            st_before = rpc.call("swd.dci", {"action": "se_status"})
            if st_before.get("ok"):
                sb = st_before["result"]
                print(
                    f"Pre-erase SE status: se_fw={sb.get('se_fw')} "
                    f"debug_lock_active={sb.get('debug_lock_active')} "
                    f"device_erase_enabled={sb.get('device_erase_enabled')} "
                    f"secure_boot={sb.get('secure_boot')}"
                )
                if sb.get("device_erase_enabled") is False:
                    raise RuntimeError(
                        "Device Erase is permanently disabled in OTP on this chip; "
                        "cannot blank via --erase-first (use --command-key instead)"
                    )

        ref = f"{ref_prefix}-{i}"
        r = rpc.call("swd.job", {"action": "run", "ref": ref, "steps": [step]})
        if not r.get("ok"):
            raise RuntimeError(f"inline step {i} ({op}) submit failed: {r}")
        d = rpc.wait_done(ref, timeout=120.0)
        if d.get("results"):
            all_results.extend(d["results"])
        if d.get("rc", -1) < 0:
            # If dci_erase_device reset the chip mid-response (rc=-12), still try reconnecting
            if op == "dci_erase_device" and connect_params is not None:
                print(f"Note: dci_erase_device returned rc={d['rc']} (expected if SE reset mid-response); reconnecting...")
            elif op == "dci_se_status":
                diag = rpc.call("swd.dci", {"action": "se_status"})
                print(
                    f"Note: informational step {i} (dci_se_status) returned rc={d['rc']} "
                    f"(expected on blank Secure-Boot chip): {diag.get('result') if diag.get('ok') else diag.get('error')}"
                )
            else:
                print(f"Inline step {i} ({op}) failed: rc={d['rc']} results={d.get('results')}")
                return {"rc": d["rc"], "step": i, "op": op, "results": all_results}
        if op == "dci_erase_device" and connect_params is not None:
            # SE ERASE_DEVICE performs a full chip reset that drops the SWD DP;
            # poll until SWD DP re-attaches, AHB-AP #0 unlocks, and DCI responds.
            _reconnect_after_erase(rpc, connect_params)
            skip_next_delay = True
    return {"rc": 0, "step": len(steps), "results": all_results}


def _stream_write_http(base: str, addr: int, data: bytes, finish: bool) -> dict:
    """Stream raw binary firmware directly over HTTP POST into BTGW's quadruple buffer."""
    url = f"{base}/api/pex/stream/swd.write?addr=0x{addr:08x}&finish={1 if finish else 0}"
    st, body = http_req(url, method="POST", data=data, timeout=180.0)
    if st != 200:
        raise RuntimeError(f"HTTP stream {url} failed (HTTP {st}): {body[:200]!r}")
    return json.loads(body.decode("utf-8"))


def run_stream_tar(
    rpc: Rpc,
    base: str,
    tar_path: Path,
    max_inflight: int,
    chunk_bytes: int,
    connect_params: dict | None = None,
    initially_locked: bool = False,
    http_stream: bool = False,
) -> dict:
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

    if initially_locked and write_steps and not any(s.get("op") == "dci_erase_device" for s in pre_steps):
        raise RuntimeError(
            "Target is debug-locked (locked=True) and manifest has no dci_erase_device step. "
            "Re-run with --erase-first (to blank & unlock via DCI) or --command-key <cmd_priv.pem>."
        )

    t0 = time.monotonic()
    if pre_steps:
        d_pre = _run_inline_steps(rpc, pre_steps, members, "efr-pre", connect_params=connect_params)
        print(f"Pre-steps ({len(pre_steps)}) done in {time.monotonic() - t0:.2f}s: rc={d_pre['rc']} results={d_pre.get('results')}")
        if d_pre["rc"] < 0:
            return d_pre

    need_flash_finish = bool(write_steps)
    if write_steps and http_stream:
        t_wr = time.monotonic()
        total_bytes = 0
        last_meta: dict = {}
        for idx_s, ws_step in enumerate(write_steps):
            blob = members[ws_step["file"]]
            off = int(ws_step.get("offset", 0))
            sz = int(ws_step.get("size", len(blob) - off))
            base_addr = int(ws_step["addr"], 0) if isinstance(ws_step["addr"], str) else int(ws_step["addr"])
            data = blob[off:off + sz]
            is_last = (idx_s == len(write_steps) - 1)
            last_meta = _stream_write_http(base, base_addr, data, finish=is_last)
            total_bytes += len(data)
        dt = max(0.001, time.monotonic() - t_wr)
        kibs = (total_bytes / 1024.0) / dt
        print(
            f"HTTP-streamed {total_bytes:,} B in {dt:.2f}s ({kibs:.1f} KiB/s, "
            f"slots={last_meta.get('slots')}, async={last_meta.get('async')})"
        )
        need_flash_finish = False
    elif write_steps:
        if chunk_bytes > 512:
            print(f"Note: clamping WS --chunk-bytes from {chunk_bytes} to 512 (BTGW WS_RX_MAX=1024 limit)")
            chunk_bytes = 512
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

    tail_with_fin = ([{"op": "flash_finish"}] if need_flash_finish else []) + tail_steps
    if not tail_with_fin:
        return {"rc": 0, "step": len(steps), "results": []}

    t_tail = time.monotonic()
    d_tail = _run_inline_steps(rpc, tail_with_fin, members, "efr-tail", connect_params=connect_params)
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
    ap.add_argument("--nreset", type=int, default=-1, help="Optional target nRESET GPIO pin (default: -1 / unwired)")
    ap.add_argument("--freq-khz", type=int, default=4000, help="SWD clock kHz (default: 4000)")
    ap.add_argument("--no-flasher-stub", action="store_true", help="Disable SRAM flasher/CRC32 stubs (DAP-only fallback)")
    ap.add_argument("--chunk-bytes", type=int, default=512, help="Stream chunk size in bytes (default: 512)")
    ap.add_argument("--psram-cache", action="store_true",
                    help="Cache .tar in BTGW external PSRAM (deduped by SHA-256) and flash autonomously; silently ignored if PSRAM is absent")
    ap.add_argument("--psram-name", help="Override PSRAM cache entry name (default: <tar filename>)")
    ap.add_argument("--psram-pin", action="store_true",
                    help="Pin the cached PSRAM entry so LRU eviction will not remove it")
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
        has_http_stream = bool(c.get("features", {}).get("http_stream"))
        print(f"BTGW SWD module: {c['target']} (max_inflight={c['max_inflight']}, dci=True, http_stream={has_http_stream})")

        connect_params = {
            "action": "connect",
            "driver": args.driver,
            "swclk": args.swclk,
            "swdio": args.swdio,
            "nreset": args.nreset,
            "freq_khz": args.freq_khz,
            "flasher_stub": not args.no_flasher_stub,
        }
        conn = rpc.call("swd.ctl", connect_params)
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
        use_psram = False
        if args.psram_cache:
            pi = _query_psram_info(rpc)
            if pi:
                use_psram = True
                print(
                    f"BTGW PSRAM detected: {pi['size'] // 1024} KiB total, "
                    f"{pi['free'] // 1024} KiB free, {pi.get('cache_count', 0)} cached entries"
                )
            else:
                print(f"Note: PSRAM not detected on {args.host} — ignoring --psram-cache and streaming normally.")

        if not use_psram and mode == "auto":
            if has_sd_card(base):
                mode = "sd"
            elif len(tar_bytes) <= 65536:
                mode = "lfs"
            else:
                mode = "stream"
        print(f"Provisioning {tar_path.name} ({len(tar_bytes):,} B) via mode={'psram' if use_psram else mode}")

        t_all = time.monotonic()
        if use_psram:
            cname = args.psram_name or tar_path.name
            done = run_psram_cached_tar(
                rpc, base, tar_bytes, cname, c["target"], "efr-prov", pin=args.psram_pin
            )
        elif mode in ("sd", "lfs"):
            done = run_onboard_tar(rpc, base, tar_bytes, mode, tar_path.name, "efr-prov")
        else:
            done = run_stream_tar(
                rpc,
                base,
                tar_path,
                c["max_inflight"],
                args.chunk_bytes,
                connect_params=connect_params,
                initially_locked=bool(ci.get("locked")),
                http_stream=has_http_stream,
            )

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
