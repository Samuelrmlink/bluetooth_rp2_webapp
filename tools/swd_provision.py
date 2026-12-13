#!/usr/bin/env python3
"""Provision a target MCU via a BTGW board over SWD using pre-built base and
device-specific .tar packages, with full per-phase timing.

Supports:
  - Autonomous local .tar execution when uploaded to BTGW SD card (sd:/) or lfs:/
  - Multi-in-flight pipelined WebSocket chunk streaming (stream mode) so SWD
    flash writes stay saturated without waiting on per-chunk network RTT
  - Separate non-FW device-specific .tar (cfg/wifi.json, cfg/hostname.json,
    cfg/wireguard.json) uploaded to BTGW and applied autonomously over SWD
"""
import argparse
import base64
import json
import sys
import tarfile
import time
import urllib.error
import urllib.request
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import wsapi  # noqa: E402


def http_req(url: str, method: str = "GET", data: bytes | None = None,
             timeout: float = 20.0, content_type: str = "application/octet-stream") -> tuple[int, bytes]:
    req = urllib.request.Request(url, data=data, method=method)
    if data is not None:
        req.add_header("Content-Type", content_type)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as e:
        return e.code, (e.read() if e.fp else b"")


def has_sd_card(base: str) -> bool:
    try:
        st, _ = http_req(f"{base}/api/sd/files/", method="GET", timeout=3.0)
        return st == 200
    except Exception:
        return False


class RpcClient:
    def __init__(self, host: str, port: int = 80, timeout: float = 30.0):
        self.ws = wsapi.WS(host, port=port, timeout=timeout)
        self._id = 0
        self.evts: list[dict] = []

    def close(self) -> None:
        try:
            self.ws.s.close()
        except Exception:
            pass

    def next_id(self) -> int:
        self._id += 1
        return self._id

    def send_op(self, op: str, params: dict) -> int:
        rid = self.next_id()
        self.ws.send({"id": rid, "op": op, "params": params})
        return rid

    def recv_msg(self, timeout: float = 30.0) -> dict | None:
        raw = self.ws.recv(timeout=timeout)
        if raw is None:
            return None
        return json.loads(raw)

    def call(self, op: str, params: dict | None = None, timeout: float = 30.0) -> dict:
        rid = self.send_op(op, params or {})
        deadline = time.monotonic() + timeout
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise TimeoutError(f"{op} timed out")
            msg = self.recv_msg(timeout=rem)
            if msg is None:
                raise TimeoutError(f"{op} timed out")
            if msg.get("id") == rid:
                if not msg.get("ok"):
                    raise RuntimeError(f"{op} failed: {msg}")
                return msg.get("result") or {}
            if "evt" in msg:
                self.evts.append(msg)

    def run_job_and_wait(self, params: dict, timeout: float = 300.0, label: str = "job") -> dict:
        ref = params["ref"]
        self.call("swd.job", params, timeout=15.0)
        deadline = time.monotonic() + timeout
        last_check = time.monotonic()
        while True:
            for idx, ev in enumerate(self.evts):
                if ev.get("evt") == "swd.job.done" and (ev.get("data") or {}).get("ref") == ref:
                    self.evts.pop(idx)
                    data = ev["data"]
                    if data.get("rc", 0) < 0:
                        raise RuntimeError(f"{label} failed rc={data.get('rc')} step={data.get('step')}")
                    return data
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise TimeoutError(f"{label} timed out")
            msg = self.recv_msg(timeout=min(rem, 5.0))
            if msg is None:
                if time.monotonic() - last_check >= 10.0:
                    last_check = time.monotonic()
                    try:
                        st = self.call("swd.job", {"action": "status"}, timeout=4.0)
                        if not st.get("running") and st.get("inflight", 0) == 0:
                            # Check buffered events once in case swd.job.done raced status call
                            for idx, ev in enumerate(self.evts):
                                if ev.get("evt") == "swd.job.done" and (ev.get("data") or {}).get("ref") == ref:
                                    self.evts.pop(idx)
                                    data = ev["data"]
                                    if data.get("rc", 0) < 0:
                                        raise RuntimeError(f"{label} failed rc={data.get('rc')} step={data.get('step')}")
                                    return data
                            raise RuntimeError(f"{label} stopped unexpectedly (status={st})")
                    except RuntimeError as re_err:
                        if "unknown_op" in str(re_err):
                            raise RuntimeError(f"{label} module faulted during execution") from re_err
                        raise
                continue
            if "evt" in msg:
                ev_name = msg.get("evt")
                ev_data = msg.get("data") or {}
                if ev_name == "swd.job.done" and ev_data.get("ref") == ref:
                    if ev_data.get("rc", 0) < 0:
                        raise RuntimeError(f"{label} failed rc={ev_data.get('rc')} step={ev_data.get('step')}")
                    return ev_data
                self.evts.append(msg)


def parse_u32(v) -> int:
    if isinstance(v, int):
        return v
    return int(str(v), 0)


def run_tar_on_board(rpc: RpcClient, base: str, tar_path: Path, storage: str,
                     remote_name: str, cleanup: bool = True) -> dict[str, float]:
    t0 = time.monotonic()
    data = tar_path.read_bytes()
    if storage == "sd":
        put_url = f"{base}/api/sd/files/{remote_name}"
        swd_path = f"sd:/{remote_name}"
    else:
        put_url = f"{base}/api/fs/{remote_name}"
        swd_path = f"lfs:/{remote_name}"

    st, body = http_req(put_url, method="PUT", data=data, timeout=60.0)
    if st not in (200, 201, 204):
        raise RuntimeError(f"PUT {put_url} failed HTTP {st}: {body[:200]!r}")
    t_upload = time.monotonic() - t0

    t1 = time.monotonic()
    ref = rpc.next_id() + 1000
    done = rpc.run_job_and_wait({"action": "run", "ref": ref, "path": swd_path},
                                timeout=600.0, label=remote_name)
    t_exec = time.monotonic() - t1

    if cleanup:
        del_url = put_url
        try:
            http_req(del_url, method="DELETE", timeout=5.0)
        except Exception:
            pass

    return {"upload_s": t_upload, "exec_s": t_exec, "steps": done.get("step", 0)}


def stream_base_tar(rpc: RpcClient, tar_path: Path, max_inflight: int, chunk_bytes: int) -> dict[str, float]:
    t0 = time.monotonic()
    members: dict[str, bytes] = {}
    with tarfile.open(tar_path, "r") as tf:
        for m in tf.getmembers():
            if m.isfile():
                fobj = tf.extractfile(m)
                if fobj is not None:
                    members[m.name.lstrip("./")] = fobj.read()
    manifest_raw = members.get("manifest.json") or members.get("swd.json")
    if not manifest_raw:
        raise RuntimeError(f"{tar_path} missing manifest.json")
    steps = json.loads(manifest_raw.decode("utf-8")).get("steps", [])

    # Phase 1: initial halt + erases sequentially (already cooperative on-board)
    t_erase0 = time.monotonic()
    write_items: list[tuple[int, bytes]] = []
    tail_steps: list[dict] = []
    for st in steps:
        op = st.get("op")
        if op in ("halt", "erase_sectors", "erase_chip"):
            ref = rpc.next_id() + 10000
            rpc.run_job_and_wait({"action": "run", "ref": ref, "steps": [st]}, timeout=120.0, label=f"prep:{op}")
        elif op == "write_sectors":
            blob = members[st["file"]]
            off = int(st.get("offset", 0))
            sz = int(st.get("size", len(blob) - off))
            base_addr = parse_u32(st["addr"])
            data = blob[off:off + sz]
            for i in range(0, len(data), chunk_bytes):
                write_items.append((base_addr + i, data[i:i + chunk_bytes]))
        else:
            tail_steps.append(st)
    t_erase = time.monotonic() - t_erase0

    # Phase 2: pipelined multi-in-flight Base64 write_data streaming over WebSocket
    t_prog0 = time.monotonic()
    window = max(1, max_inflight)
    total_bytes = sum(len(d) for _, d in write_items)
    next_idx = 0
    total_chunks = len(write_items)
    in_flight_acks: dict[int, int] = {}
    in_flight_jobs: set[int] = set()
    ref_counter = 20000

    def dispatch_one() -> None:
        nonlocal next_idx, ref_counter
        addr, chunk = write_items[next_idx]
        next_idx += 1
        ref_counter += 1
        ref = ref_counter
        b64 = base64.b64encode(chunk).decode("ascii")
        rid = rpc.send_op("swd.job", {
            "action": "run",
            "ref": ref,
            "steps": [{"op": "write_data", "addr": f"0x{addr:08x}", "finish": False, "b64": b64}],
        })
        in_flight_acks[rid] = ref
        in_flight_jobs.add(ref)

    def drain_evts() -> None:
        if not rpc.evts:
            return
        keep = []
        for ev in rpc.evts:
            if ev.get("evt") == "swd.job.done":
                d = ev.get("data") or {}
                rf = d.get("ref")
                if rf in in_flight_jobs:
                    if d.get("rc", 0) < 0:
                        raise RuntimeError(f"stream write failed rc={d.get('rc')} ref={rf}")
                    in_flight_jobs.remove(rf)
                    continue
            keep.append(ev)
        rpc.evts = keep

    last_log = time.monotonic()
    last_prog = last_log
    last_done_cnt = 0
    while next_idx < total_chunks or in_flight_jobs or in_flight_acks:
        drain_evts()
        while next_idx < total_chunks and len(in_flight_jobs) < window:
            dispatch_one()

        if not in_flight_jobs and not in_flight_acks:
            break

        msg = rpc.recv_msg(timeout=5.0)
        if msg is None:
            now = time.monotonic()
            if now - last_prog >= 15.0:
                raise TimeoutError(f"stream timed out ({next_idx}/{total_chunks} chunks, {len(in_flight_jobs)} in-flight)")
            continue
        if "id" in msg and msg["id"] in in_flight_acks:
            rid = msg["id"]
            in_flight_acks.pop(rid)
            if not msg.get("ok"):
                raise RuntimeError(f"swd.job queue rejected: {msg}")
        elif msg.get("evt") == "swd.job.done":
            d = msg.get("data") or {}
            rf = d.get("ref")
            if rf in in_flight_jobs:
                if d.get("rc", 0) < 0:
                    raise RuntimeError(f"stream write failed rc={d.get('rc')} ref={rf}")
                in_flight_jobs.remove(rf)
        elif "evt" in msg:
            rpc.evts.append(msg)

        now = time.monotonic()
        done_cnt = next_idx - len(in_flight_jobs)
        if done_cnt != last_done_cnt:
            last_done_cnt = done_cnt
            last_prog = now
        elif now - last_prog >= 12.0:
            st = rpc.call("swd.job", {"action": "status"}, timeout=5.0)
            if not st.get("running") and st.get("inflight", 0) == 0 and not in_flight_acks:
                raise RuntimeError(f"stream stalled: {len(in_flight_jobs)} job.done event(s) dropped (queue empty)")
            last_prog = now
        if now - last_log >= 5.0:
            done_b = sum(len(write_items[k][1]) for k in range(done_cnt))
            print(f"  stream progress: {done_cnt}/{total_chunks} chunks "
                  f"({done_b / 1024.0:.1f}/{total_bytes / 1024.0:.1f} KiB, {len(in_flight_jobs)} in-flight)")
            last_log = now
    t_prog = time.monotonic() - t_prog0

    # Phase 3: tail steps (flash_finish MUST precede verify_crc32 so XIP is live, then reset)
    order = {"flash_finish": 0, "verify_crc32": 1, "reset": 2}
    tail_steps.sort(key=lambda s: order.get(s.get("op", ""), 1))
    t_ver0 = time.monotonic()
    for st in tail_steps:
        ref = rpc.next_id() + 50000
        rpc.run_job_and_wait({"action": "run", "ref": ref, "steps": [st]}, timeout=180.0, label=st.get("op", "tail"))
    t_ver = time.monotonic() - t_ver0

    return {
        "parse_s": t_erase0 - t0,
        "erase_s": t_erase,
        "stream_prog_s": t_prog,
        "verify_finish_s": t_ver,
        "bytes_streamed": total_bytes,
        "chunks": total_chunks,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base", default="http://192.168.1.192", help="BTGW base HTTP URL")
    ap.add_argument("--base-tar", type=Path, help="base firmware+lfs2 .tar to flash")
    ap.add_argument("--device-tar", type=Path, help="device-specific config .tar (applied after base)")
    ap.add_argument("--mode", default="auto", choices=("auto", "sd", "lfs", "stream"),
                    help="delivery mode for --base-tar (default auto)")
    ap.add_argument("--driver", default="gpio", choices=("auto", "gpio", "pio"),
                    help="SWD PHY driver (default gpio; auto prefers pio)")
    ap.add_argument("--swclk", type=int, default=21)
    ap.add_argument("--swdio", type=int, default=20)
    ap.add_argument("--khz", type=int, default=8000, help="SWD clock kHz (default 8000)")
    ap.add_argument("--no-flasher-stub", action="store_true",
                    help="disable target-CPU SRAM flasher/CRC32 stubs (use slower DAP-only transfers where supported)")
    ap.add_argument("--chunk-bytes", type=int, default=512, help="streaming payload size per chunk (max 512 for WS)")
    ap.add_argument("--inflight", type=int, default=0, help="override in-flight window (0 = use target max_inflight)")
    ap.add_argument("--disconnect", action="store_true", help="disconnect SWD when finished")
    ap.add_argument("--verify-host", type=str, help="poll target HTTP endpoints after reset (e.g. btgw-rp2040-test.local)")
    ap.add_argument("--verify-timeout", type=float, default=35.0)
    args = ap.parse_args()

    if not args.base_tar and not args.device_tar:
        raise SystemExit("specify at least --base-tar or --device-tar")

    u = urlparse(args.base.rstrip("/"))
    host = u.hostname or "192.168.1.192"
    port = u.port or 80
    base = f"{u.scheme or 'http'}://{host}:{port}" if u.port else f"{u.scheme or 'http'}://{host}"

    timings: dict = {}
    t_total0 = time.monotonic()

    sd_ok = has_sd_card(base)
    rpc = RpcClient(host, port=port, timeout=20.0)
    try:
        t_conn0 = time.monotonic()
        caps = rpc.call("swd.ctl", {"action": "caps"})
        want_stub = not args.no_flasher_stub
        need_conn = (
            not caps.get("connected")
            or int(caps.get("khz", 0)) != args.khz
            or bool(caps.get("flasher_stub", True)) != want_stub
            or (args.driver != "auto" and caps.get("driver") != args.driver)
        )
        if need_conn:
            caps = rpc.call("swd.ctl", {
                "action": "connect",
                "driver": args.driver,
                "swclk": args.swclk,
                "swdio": args.swdio,
                "khz": args.khz,
                "flasher_stub": want_stub,
            })
        # Reset+halt before flashing so BootROM starts clean (stops Core1/DMA/XIP/WDT)
        if args.base_tar or args.device_tar:
            rpc.call("swd.ctl", {"action": "reset", "halt": True})
        timings["connect_s"] = round(time.monotonic() - t_conn0, 3)
        max_inflight = int(caps.get("max_inflight", 4))
        window = args.inflight if args.inflight > 0 else min(max_inflight, 10)
        print(f"SWD ready: target={caps.get('target')} driver={caps.get('driver')} "
              f"khz={caps.get('khz')} flasher_stub={caps.get('flasher_stub')} "
              f"max_inflight={max_inflight} sd_card={sd_ok}")

        if args.base_tar:
            tar_sz = args.base_tar.stat().st_size
            mode = args.mode
            if mode == "auto":
                if sd_ok:
                    mode = "sd"
                else:
                    sys_info = rpc.call("sys.info")
                    fs_bytes = int((sys_info.get("fs") or {}).get("kb", 0)) * 1024
                    mode = "lfs" if (fs_bytes > 0 and tar_sz < int(fs_bytes * 0.45)) else "stream"
            print(f"Base tar ({tar_sz} B) mode={mode} window={window}")
            if mode in ("sd", "lfs"):
                timings["base"] = {"mode": mode, **run_tar_on_board(rpc, base, args.base_tar, mode, "swd_base.tar")}
            else:
                timings["base"] = {"mode": "stream", **stream_base_tar(rpc, args.base_tar, window, args.chunk_bytes)}
            print("Base phase timings:", json.dumps(timings["base"]))

        if args.device_tar:
            dev_storage = "sd" if sd_ok else "lfs"
            print(f"Device tar ({args.device_tar.stat().st_size} B) upload -> {dev_storage}:/swd_dev.tar")
            timings["device"] = {"storage": dev_storage, **run_tar_on_board(rpc, base, args.device_tar, dev_storage, "swd_dev.tar")}
            print("Device phase timings:", json.dumps(timings["device"]))

        if args.disconnect:
            rpc.call("swd.ctl", {"action": "disconnect"})
    finally:
        rpc.close()

    if args.verify_host:
        tv0 = time.monotonic()
        deadline = tv0 + args.verify_timeout
        verified = {}
        while time.monotonic() < deadline:
            try:
                st, body = http_req(f"http://{args.verify_host}/api/fs/", timeout=4.0)
                if st == 200:
                    verified["/api/fs/"] = json.loads(body.decode())
                    for ep in ("/api/fs/cfg/wifi.json", "/api/fs/cfg/hostname.json", "/"):
                        s2, b2 = http_req(f"http://{args.verify_host}{ep}", timeout=4.0)
                        verified[ep] = {"status": s2, "bytes": len(b2),
                                        "preview": b2.decode("utf-8", "replace")[:200] if ep != "/" else None}
                    break
            except Exception:
                time.sleep(1.5)
        timings["boot_verify_s"] = round(time.monotonic() - tv0, 3)
        if not verified:
            print(f"ERROR: http://{args.verify_host} did not become reachable within {args.verify_timeout}s")
            return 1
        print(f"Target http://{args.verify_host} verified:", json.dumps(verified, indent=2))

    timings["total_s"] = round(time.monotonic() - t_total0, 3)
    print("\n=== PROVISION TIMING SUMMARY ===")
    print(json.dumps(timings, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
