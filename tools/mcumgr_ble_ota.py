#!/usr/bin/env python3
"""Drive the BTGW mcumgr_ble PEX module over WebSocket to scan, inspect, and
OTA-update any Zephyr / Mynewt BLE MCUmgr SMP peripheral (such as XIAO MG24).

Examples:
  # 1. Scan for BLE MCUmgr SMP peripherals
  python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --scan

  # 2. Connect by name or MAC and read SMP echo / params / image slots
  python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --name "Xiao" --info

  # 3. Upload zephyr.signed.bin over BLE, mark Test, reset, reconnect & confirm
  python3 tools/mcumgr_ble_ota.py --host 192.168.1.192 --name "Xiao" \
      --file ~/zephyrproject/build/Xiao_test/zephyr/zephyr.signed.bin \
      --test --reset --wait-confirm
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import sys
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

    def call(self, op: str, params: dict | None = None, timeout: float = 20.0) -> dict:
        self.seq += 1
        rid = self.seq
        self.ws.send({"id": rid, "op": op, "params": params or {}})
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
        raise TimeoutError(f"timeout waiting for {op}")

    def wait_evt(self, topics: tuple[str, ...], timeout: float = 30.0) -> tuple[str, dict]:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for i, e in enumerate(self.evts):
                if e.get("evt") in topics:
                    ev = self.evts.pop(i)
                    return ev["evt"], ev.get("data") or {}
            raw = self.ws.recv(timeout=min(2.0, max(0.2, deadline - time.monotonic())))
            if raw is None:
                continue
            j = json.loads(raw)
            if j.get("evt") in topics:
                return j["evt"], j.get("data") or {}
            if j.get("evt") == "mcumgr.progress":
                d = j.get("data") or {}
                print(f"\r  progress: {d.get('off', 0):,}/{d.get('total', 0):,} B ({d.get('pct', 0)}%)",
                      end="", flush=True)
            elif "evt" in j:
                self.evts.append(j)
        raise TimeoutError(f"timeout waiting for {topics}")

    def close(self) -> None:
        self.ws.close()


def has_sd_card(base: str) -> bool:
    st, _ = http_req(f"{base}/api/sd/status", method="GET", timeout=4.0)
    return st == 200


def connect_target(rpc: Rpc, addr: str | None, name: str | None, timeout: float = 25.0) -> dict:
    # Ensure clean state first
    st = rpc.call("mcumgr.ctl", {"action": "status"})
    if st.get("ok") and (st["result"].get("ready") or st["result"].get("connecting")):
        rpc.call("mcumgr.ctl", {"action": "disconnect"})
        time.sleep(0.3)
    rpc.evts.clear()

    params = {"action": "connect"}
    if addr:
        params["addr"] = addr
    else:
        params["name"] = name or ""
    r = rpc.call("mcumgr.ctl", params)
    if not r.get("ok"):
        raise RuntimeError(f"mcumgr.ctl connect failed: {r}")

    topic, data = rpc.wait_evt(("mcumgr.ready", "mcumgr.down"), timeout=timeout)
    if topic != "mcumgr.ready":
        raise RuntimeError(f"BLE connect failed: {data}")
    print(f"Connected to {data.get('addr')} (MTU={data.get('mtu')}, max_gatt={data.get('max_gatt')}, chr={data.get('chr')})")
    return data


def smp_cmd(rpc: Rpc, params: dict, timeout: float = 15.0) -> dict:
    r = rpc.call("mcumgr.cmd", params)
    if not r.get("ok"):
        raise RuntimeError(f"mcumgr.cmd({params.get('op')}) submit failed: {r}")
    topic, data = rpc.wait_evt(("mcumgr.rsp", "mcumgr.down"), timeout=timeout)
    if topic == "mcumgr.down" and params.get("op") != "reset":
        raise RuntimeError(f"BLE link dropped during {params.get('op')}: {data}")
    return data


def upload_stream(rpc: Rpc, fw: bytes, sha_hex: str, image: int, chunk_bytes: int) -> None:
    r = rpc.call("mcumgr.upload", {
        "action": "begin",
        "size": len(fw),
        "sha256": sha_hex,
        "image": image,
    })
    if not r.get("ok"):
        raise RuntimeError(f"mcumgr.upload begin failed: {r}")

    t0 = time.monotonic()
    off = 0
    while off < len(fw):
        piece = fw[off:off + chunk_bytes]
        b64 = base64.b64encode(piece).decode("ascii")
        cr = rpc.call("mcumgr.upload", {"action": "chunk", "off": off, "b64": b64})
        if not cr.get("ok"):
            raise RuntimeError(f"chunk submit failed at off={off}: {cr}")
        topic, data = rpc.wait_evt(("mcumgr.chunk.done", "mcumgr.down"), timeout=30.0)
        if topic != "mcumgr.chunk.done" or data.get("rc", -1) < 0:
            raise RuntimeError(f"chunk upload failed at off={off}: {topic} {data}")
        off = int(data["off"])
        el = max(time.monotonic() - t0, 1e-3)
        pct = 100.0 * off / len(fw)
        print(f"\r  BLE OTA: {off:,}/{len(fw):,} B ({pct:5.1f}%)  {off / el / 1024:.2f} KiB/s", end="", flush=True)
    el = max(time.monotonic() - t0, 1e-3)
    print(f"\nUploaded {len(fw):,} B in {el:.2f}s ({len(fw) / el / 1024:.2f} KiB/s)")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", required=True, help="BTGW IP or mDNS hostname")
    ap.add_argument("--port", type=int, default=80)
    ap.add_argument("--scan", action="store_true", help="Scan for BLE MCUmgr SMP devices and exit")
    ap.add_argument("--scan-ms", type=int, default=4000)
    ap.add_argument("--addr", help="Target BLE MAC address (AA:BB:CC:DD:EE:FF)")
    ap.add_argument("--name", help="Target BLE advertising name prefix (e.g. 'Xiao')")
    ap.add_argument("--info", action="store_true", help="Query echo, params, and image list")
    ap.add_argument("--file", help="Signed MCUboot .bin image to upload over BLE")
    ap.add_argument("--mode", choices=("auto", "sd", "lfs", "stream"), default="auto")
    ap.add_argument("--image", type=int, default=0)
    ap.add_argument("--chunk-bytes", type=int, default=600,
                    help="Stream chunk size (<=640 B to fit BTGW 1024 B WS_RX_MAX)")
    ap.add_argument("--test", action="store_true", help="Mark uploaded slot 1 pending (Test boot)")
    ap.add_argument("--confirm", action="store_true", help="Confirm uploaded slot immediately")
    ap.add_argument("--reset", action="store_true", help="Send OS Reset after upload/test")
    ap.add_argument("--wait-confirm", action="store_true",
                    help="After --reset, wait for reboot, reconnect, verify new slot active & confirm")
    args = ap.parse_args(argv)

    base = f"http://{args.host}:{args.port}" if args.port != 80 else f"http://{args.host}"
    rpc = Rpc(args.host, port=args.port)
    try:
        if args.scan:
            rpc.call("mcumgr.scan", {"action": "start", "duration_ms": args.scan_ms})
            time.sleep(args.scan_ms / 1000.0 + 0.3)
            res = rpc.call("mcumgr.scan", {"action": "list", "smp_only": True})
            print("SMP BLE devices:", json.dumps(res.get("result"), indent=2))
            return 0

        ready = connect_target(rpc, args.addr, args.name)
        peer_addr = ready["addr"]

        if args.info or not args.file:
            print("  echo  :", json.dumps(smp_cmd(rpc, {"op": "echo", "data": "btgw"})))
            print("  params:", json.dumps(smp_cmd(rpc, {"op": "params"})))
            print("  list  :", json.dumps(smp_cmd(rpc, {"op": "list"}), indent=2))
            if not args.file:
                return 0

        fw_path = Path(args.file)
        if not fw_path.is_file():
            raise SystemExit(f"firmware file not found: {fw_path}")
        fw = fw_path.read_bytes()
        sha_hex = hashlib.sha256(fw).hexdigest()
        print(f"Image: {fw_path.name} ({len(fw):,} B, sha256={sha_hex[:16]}...)")

        mode = args.mode
        if mode == "auto":
            if has_sd_card(base):
                mode = "sd"
            elif len(fw) <= 65536:
                mode = "lfs"
            else:
                mode = "stream"

        if mode in ("sd", "lfs"):
            put_url = f"{base}/api/sd/files/mcumgr_ota.bin" if mode == "sd" else f"{base}/api/fs/mcumgr_ota.bin"
            swd_path = f"{mode}:/mcumgr_ota.bin"
            st, body = http_req(put_url, method="PUT", data=fw)
            if st not in (200, 201, 204):
                raise RuntimeError(f"PUT {put_url} failed HTTP {st}: {body[:160]!r}")
            try:
                r = rpc.call("mcumgr.upload", {
                    "action": "start",
                    "path": swd_path,
                    "sha256": sha_hex,
                    "image": args.image,
                    "test": bool(args.test),
                    "confirm": bool(args.confirm),
                    "reset": bool(args.reset),
                })
                if not r.get("ok"):
                    raise RuntimeError(f"mcumgr.upload start failed: {r}")
                topic, done = rpc.wait_evt(("mcumgr.done", "mcumgr.down"), timeout=600.0)
                print()
                print("Autonomous upload done:", topic, json.dumps(done))
                if topic != "mcumgr.done" or done.get("rc", -1) < 0:
                    return 1
            finally:
                http_req(put_url, method="DELETE", timeout=10.0)
        else:
            upload_stream(rpc, fw, sha_hex, args.image, min(args.chunk_bytes, 640))
            slots_rsp = smp_cmd(rpc, {"op": "list"})
            print("Post-upload image list:", json.dumps(slots_rsp, indent=2))
            slot1_hash = None
            for sl in slots_rsp.get("images", []):
                if sl.get("slot") == 1 and sl.get("hash"):
                    slot1_hash = sl["hash"]
                    break
            if (args.test or args.confirm) and slot1_hash:
                op = "confirm" if args.confirm else "test"
                st_rsp = smp_cmd(rpc, {"op": op, "hash": slot1_hash})
                print(f"Image {op} response:", json.dumps(st_rsp, indent=2))
            if args.reset:
                print("Sending OS Reset...")
                rst_rsp = smp_cmd(rpc, {"op": "reset"}, timeout=10.0)
                print("Reset response:", json.dumps(rst_rsp))

        if args.wait_confirm and args.reset:
            print("\nWaiting for MCUboot swap + reboot...")
            time.sleep(6.0)
            reconnected = False
            for attempt in range(1, 5):
                try:
                    rpc.call("mcumgr.scan", {"action": "start", "duration_ms": 3000})
                    time.sleep(3.2)
                    connect_target(rpc, peer_addr, args.name, timeout=20.0)
                    reconnected = True
                    break
                except Exception as exc:
                    print(f"  reconnect attempt {attempt}/4: {exc}")
                    time.sleep(3.0)
            if not reconnected:
                raise RuntimeError("failed to reconnect after MCUboot swap")
            post_list = smp_cmd(rpc, {"op": "list"})
            print("Post-reboot image list:", json.dumps(post_list, indent=2))
            active_unconfirmed = [
                sl for sl in post_list.get("images", [])
                if sl.get("active") and not sl.get("confirmed")
            ]
            if active_unconfirmed:
                conf = smp_cmd(rpc, {"op": "confirm", "hash": active_unconfirmed[0]["hash"]})
                print("Confirmed new active image:", json.dumps(conf, indent=2))
            else:
                print("Active image is already confirmed.")

        return 0
    finally:
        try:
            rpc.call("mcumgr.ctl", {"action": "disconnect"}, timeout=5.0)
        except Exception:
            pass
        rpc.close()


if __name__ == "__main__":
    raise SystemExit(main())
