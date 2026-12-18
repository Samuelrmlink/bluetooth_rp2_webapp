#!/usr/bin/env python3
"""Renesas RL78/L13 1-wire TOOL0 PIO Programmer CLI via BTGW.

Talks to a BTGW board running `rl78_tool0.m33.pex` / `rl78_tool0.m0p.pex`
over USB CDC-NCM (default 192.168.8.1) or Wi-Fi/LAN.

Usage examples:
  # Install/start rl78_tool0 (optional --pex) and read Silicon Signature + Security:
  python3 tools/rl78_flash.py --host 192.168.8.1 info

  # Flash a Motorola S-record (.mot), Intel HEX (.hex), raw .bin, or .tar:
  python3 tools/rl78_flash.py --host 192.168.8.1 flash firmware.mot
  python3 tools/rl78_flash.py --host 192.168.8.1 flash firmware.hex --baud 1000000 --vdd-mv 3300

  # Autonomous flash via BTGW LittleFS or SD card (packs .tar automatically):
  python3 tools/rl78_flash.py --host 192.168.8.1 flash firmware.mot --mode lfs

  # Verify target flash against a firmware image:
  python3 tools/rl78_flash.py --host 192.168.8.1 verify firmware.mot

  # Erase / blank-check / checksum / boot user application:
  python3 tools/rl78_flash.py --host 192.168.8.1 erase --addr 0x00000 --size 0x20000
  python3 tools/rl78_flash.py --host 192.168.8.1 blank-check --addr 0x00000 --size 0x20000
  python3 tools/rl78_flash.py --host 192.168.8.1 checksum --addr 0x00000 --size 0x20000
  python3 tools/rl78_flash.py --host 192.168.8.1 reset
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_rl78_tar as rl78tar  # noqa: E402
import wsapi  # noqa: E402


def http_put(url: str, data: bytes) -> None:
    req = urllib.request.Request(
        url, data=data, method="PUT",
        headers={"Content-Type": "application/octet-stream"},
    )
    with urllib.request.urlopen(req, timeout=30) as r:
        r.read()


def http_post_pex_install(host: str, data: bytes) -> tuple[int, dict]:
    req = urllib.request.Request(
        f"http://{host}/api/pex/install", data=data, method="POST",
        headers={"Content-Type": "application/octet-stream", "Content-Length": str(len(data))},
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode("utf-8", "replace"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            body = json.loads(raw)
        except Exception:
            body = {"ok": False, "error": raw or str(e)}
        return e.code, body


def http_delete(url: str) -> None:
    req = urllib.request.Request(url, method="DELETE")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            r.read()
    except Exception:
        pass


class Rl78Client:
    def __init__(self, host: str, timeout: float = 15.0):
        self.host = host
        self.ws = wsapi.WS(host, timeout=timeout)
        self.seq = 0
        self.events: list[dict] = []

    def close(self) -> None:
        self.ws.close()

    def call(self, op: str, params: dict | None = None, timeout: float = 15.0) -> dict:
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
                self.events.append(j)
        raise TimeoutError(f"timeout waiting for {op}")

    def wait_event(self, topic: str, timeout: float = 120.0, on_progress=None) -> dict:
        deadline = time.monotonic() + timeout
        while True:
            while self.events:
                ev = self.events.pop(0)
                if ev.get("evt") == "rl78.progress" and on_progress:
                    on_progress(ev.get("data", {}))
                elif ev.get("evt") == topic:
                    return ev.get("data", {})
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError(f"timeout waiting for event {topic}")
            raw = self.ws.recv(timeout=min(1.0, left))
            if raw is None:
                continue
            j = json.loads(raw)
            if "evt" in j:
                self.events.append(j)

    def ensure_module(self, pex_path: str | None = None) -> None:
        if pex_path:
            p = Path(pex_path)
            data = p.read_bytes()
            for other in ("swd_efr32mg21", "swd_efr32mg24", "swd_rp2040", "swd_rp2350", "swd_samd21", "rl78_tool0"):
                self.call("pex.stop", {"name": other})
                self.call("pex.unload", {"name": other})
            self.call("pex.uninstall", {"name": "rl78_tool0"})
            st, inst = http_post_pex_install(self.host, data)
            if st in (404, 405):
                http_put(f"http://{self.host}/api/fs/pex/{p.name}", data)
                inst = self.call("pex.install", {"name": "rl78_tool0"})
                if not inst.get("ok") and "pool memory" in str(inst):
                    for other in ("swd_efr32mg21", "swd_efr32mg24", "swd_rp2040", "swd_rp2350", "swd_samd21"):
                        self.call("pex.uninstall", {"name": other})
                    inst = self.call("pex.install", {"name": "rl78_tool0"})
            elif not inst.get("ok") and ("pool memory" in str(inst) or "RW reservation" in str(inst) or st == 507):
                for other in ("swd_efr32mg21", "swd_efr32mg24", "swd_rp2040", "swd_rp2350", "swd_samd21"):
                    self.call("pex.uninstall", {"name": other})
                st, inst = http_post_pex_install(self.host, data)
            if not inst.get("ok"):
                raise RuntimeError(f"pex.install rl78_tool0 failed: {inst}")
        # Ensure rl78_tool0 is loaded & started (free competing SWD module if active)
        chk = self.call("rl78.ctl", {"action": "status"})
        if not chk.get("ok") and chk.get("error", {}).get("code") == "unknown_op":
            for other in ("swd_efr32mg21", "swd_efr32mg24", "swd_rp2040", "swd_rp2350", "swd_samd21"):
                self.call("pex.stop", {"name": other})
                self.call("pex.unload", {"name": other})
            r1 = self.call("pex.load", {"name": "rl78_tool0"})
            r2 = self.call("pex.start", {"name": "rl78_tool0"})
            if not r2.get("ok"):
                raise RuntimeError(f"failed to start rl78_tool0: load={r1} start={r2}")

    def connect_target(self, a: argparse.Namespace) -> dict:
        r = self.call("rl78.ctl", {
            "action": "connect",
            "tool0": a.tool0,
            "reset": a.reset_pin,
            "baud": a.baud,
            "vdd_mv": a.vdd_mv,
            "reset_od": not a.reset_pushpull,
        })
        if not r.get("ok"):
            raise RuntimeError(f"RL78 connect failed: {r.get('error')}")
        return r["result"]


def cmd_info(c: Rl78Client, a: argparse.Namespace) -> int:
    info = c.connect_target(a)
    print("Connected to Renesas RL78 over PIO TOOL0:")
    print(f"  Device:     {info.get('device_name')} (code={info.get('device_code')}, boot_fw={info.get('boot_fw')})")
    print(f"  Code Flash: {info.get('code_flash_size')} B (0x00000..0x{info.get('code_flash_end', 0):05x})")
    print(f"  Data Flash: {info.get('data_flash_size')} B (0xF1000..0x{info.get('data_flash_end', 0):05x})")
    print(f"  Link:       TOOL0=GP{info.get('tool0')} RESET=GP{info.get('reset')} "
          f"baud={info.get('baud')} bps VDD={info.get('vdd_mv')} mV")
    sec = c.call("rl78.ctl", {"action": "security_get"})
    if sec.get("ok"):
        s = sec["result"]
        print(f"  Security:   flags=0x{s.get('flags', 0):02x} hex={s.get('hex')} "
              f"boot_cluster={s.get('boot_cluster')} shield=[{s.get('shield_start')}..{s.get('shield_end')}]")
        print(f"              chip_erase_dis={s.get('chip_erase_disabled')} "
              f"block_erase_dis={s.get('block_erase_disabled')} "
              f"write_dis={s.get('write_disabled')} boot_swap_dis={s.get('boot_swap_disabled')}")
    if not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def cmd_erase(c: Rl78Client, a: argparse.Namespace) -> int:
    info = c.connect_target(a)
    addr = int(a.addr, 0)
    size = int(a.size, 0) if a.size else int(info.get("code_flash_size", 0))
    t0 = time.monotonic()
    r = c.call("rl78.flash", {"action": "erase", "addr": addr, "size": size}, timeout=60.0)
    if not r.get("ok"):
        raise RuntimeError(f"erase failed: {r.get('error')}")
    print(f"Erased {r['result']['blocks']} x 1 KiB block(s) from 0x{addr:05x} in {time.monotonic() - t0:.2f}s")
    if not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def cmd_blank_check(c: Rl78Client, a: argparse.Namespace) -> int:
    info = c.connect_target(a)
    addr = int(a.addr, 0)
    size = int(a.size, 0) if a.size else int(info.get("code_flash_size", 0))
    r = c.call("rl78.flash", {"action": "blank_check", "addr": addr, "size": size}, timeout=30.0)
    if not r.get("ok"):
        raise RuntimeError(f"blank_check failed: {r.get('error')}")
    print(f"Blank check 0x{addr:05x}..0x{addr + size - 1:05x}: blank={r['result']['blank']}")
    if not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def cmd_checksum(c: Rl78Client, a: argparse.Namespace) -> int:
    info = c.connect_target(a)
    addr = int(a.addr, 0)
    size = int(a.size, 0) if a.size else int(info.get("code_flash_size", 0))
    r = c.call("rl78.flash", {"action": "checksum", "addr": addr, "size": size}, timeout=30.0)
    if not r.get("ok"):
        raise RuntimeError(f"checksum failed: {r.get('error')}")
    print(f"Checksum 0x{addr:05x}..0x{addr + size - 1:05x} ({size} B): {r['result']['hex']}")
    if not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def cmd_reset(c: Rl78Client, a: argparse.Namespace) -> int:
    # Ensure config has pins set even if not currently connected
    r = c.call("rl78.ctl", {"action": "reset_run"})
    if not r.get("ok"):
        raise RuntimeError(f"reset_run failed: {r.get('error')}")
    print("Target RL78 reset into user application (TOOL0 released HIGH).")
    return 0


def _flash_stream(c: Rl78Client, segments: list[tuple[int, bytes]], a: argparse.Namespace) -> None:
    t0 = time.monotonic()
    total_bytes = sum(len(d) for _, d in segments)
    done_bytes = 0

    for idx, (addr, data) in enumerate(segments):
        label = "Data Flash" if addr >= rl78tar.RL78_DATA_FLASH_BASE else "Code Flash"
        print(f"Segment {idx + 1}/{len(segments)} ({label}): 0x{addr:05x}..0x{addr + len(data) - 1:05x} ({len(data)} B)")

        if not a.no_erase:
            er = c.call("rl78.flash", {"action": "erase", "addr": addr, "size": len(data)}, timeout=60.0)
            if not er.get("ok"):
                raise RuntimeError(f"erase failed at 0x{addr:05x}: {er.get('error')}")

        # Program in 256-byte chunks
        off = 0
        while off < len(data):
            chunk = data[off : off + 256]
            b64 = base64.b64encode(chunk).decode("ascii")
            wr = c.call("rl78.flash", {"action": "write_chunk", "addr": addr + off, "b64": b64})
            if not wr.get("ok"):
                raise RuntimeError(f"write_chunk failed at 0x{addr + off:05x}: {wr.get('error')}")
            off += len(chunk)
            done_bytes += len(chunk)
            if off % 2048 == 0 or off >= len(data):
                el = max(time.monotonic() - t0, 1e-3)
                print(f"\r  Program: {done_bytes}/{total_bytes} B ({100.0 * done_bytes / total_bytes:5.1f}%) "
                      f"{done_bytes / el / 1024:5.1f} KiB/s", end="", flush=True)
        print()

        if not a.no_verify:
            off = 0
            while off < len(data):
                chunk = data[off : off + 256]
                b64 = base64.b64encode(chunk).decode("ascii")
                vr = c.call("rl78.flash", {"action": "verify_chunk", "addr": addr + off, "b64": b64})
                if not vr.get("ok"):
                    raise RuntimeError(f"verify_chunk failed at 0x{addr + off:05x}: {vr.get('error')}")
                off += len(chunk)
            expect_cs = rl78tar.rl78_checksum16(data)
            cr = c.call("rl78.flash", {"action": "checksum", "addr": addr, "size": len(data)})
            if not cr.get("ok"):
                raise RuntimeError(f"checksum failed: {cr.get('error')}")
            got_cs = int(cr["result"]["checksum"])
            if got_cs != expect_cs:
                raise RuntimeError(f"checksum mismatch at 0x{addr:05x}: got 0x{got_cs:04x}, expected 0x{expect_cs:04x}")
            print(f"  Verified OK (0x13 + 0xB0 checksum=0x{got_cs:04x})")

    el = time.monotonic() - t0
    print(f"Flashed {total_bytes} B in {el:.2f}s ({total_bytes / max(el, 1e-3) / 1024:.1f} KiB/s)")


def _flash_via_storage(c: Rl78Client, file_path: Path, a: argparse.Namespace) -> None:
    tmp_tar: Path | None = None
    if file_path.suffix.lower() == ".tar":
        tar_path = file_path
    else:
        tf = tempfile.NamedTemporaryFile(suffix=".tar", delete=False)
        tf.close()
        tmp_tar = Path(tf.name)
        rl78tar.build_rl78_tar([str(file_path)], tmp_tar, default_addr=int(a.addr, 0))
        tar_path = tmp_tar

    try:
        data = tar_path.read_bytes()
        if a.mode == "sd":
            remote_url = f"http://{c.host}/api/sd/files/_rl78_tmp.tar"
            remote_path = "sd:/_rl78_tmp.tar"
        else:
            remote_url = f"http://{c.host}/api/fs/tmp/_rl78_tmp.tar"
            remote_path = "lfs:/tmp/_rl78_tmp.tar"

        print(f"Uploading {tar_path.name} ({len(data)} B) -> {remote_path}...")
        http_put(remote_url, data)
        try:
            st = c.call("rl78.flash", {
                "action": "start",
                "path": remote_path,
                "erase": not a.no_erase,
                "verify": not a.no_verify,
                "reset_run": not a.no_reset,
            })
            if not st.get("ok"):
                raise RuntimeError(f"rl78.flash start failed: {st.get('error')}")

            def on_prog(d: dict) -> None:
                tot = max(int(d.get("total", 0)), 1)
                done = int(d.get("done", 0))
                print(f"\r  [{d.get('stage')}] seg {int(d.get('seg', 0)) + 1}/{d.get('nsegs')} "
                      f"{done}/{tot} B ({100.0 * done / tot:5.1f}%)", end="", flush=True)

            done = c.wait_event("rl78.done", timeout=180.0, on_progress=on_prog)
            print()
            if not done.get("ok"):
                raise RuntimeError(f"RL78 autonomous flash failed: {done}")
            print(f"Autonomous flash complete: {done.get('bytes')} B in {done.get('ms', 0) / 1000.0:.2f}s")
        finally:
            if not a.keep_remote:
                http_delete(remote_url)
    finally:
        if tmp_tar and tmp_tar.exists():
            tmp_tar.unlink()


def cmd_flash(c: Rl78Client, a: argparse.Namespace) -> int:
    fpath = Path(a.file)
    if not fpath.is_file():
        raise FileNotFoundError(fpath)
    info = c.connect_target(a)
    print(f"Target: {info.get('device_name')} (code={info.get('code_flash_size')} B, "
          f"data={info.get('data_flash_size')} B, baud={info.get('baud')})")

    mode = a.mode
    if mode == "auto":
        mode = "lfs" if fpath.suffix.lower() == ".tar" else "stream"

    if mode in ("lfs", "sd"):
        _flash_via_storage(c, fpath, a)
        return 0

    chunks = rl78tar.load_firmware_chunks(str(fpath), default_addr=int(a.addr, 0))
    segments = rl78tar.merge_rl78_segments(chunks)
    ob = rl78tar.inspect_option_bytes(segments)
    if ob:
        print(f"  {ob}")
    _flash_stream(c, segments, a)
    if not a.no_reset:
        c.call("rl78.ctl", {"action": "reset_run"})
        print("Target RL78 reset into user application.")
    elif not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def cmd_verify(c: Rl78Client, a: argparse.Namespace) -> int:
    fpath = Path(a.file)
    chunks = rl78tar.load_firmware_chunks(str(fpath), default_addr=int(a.addr, 0))
    segments = rl78tar.merge_rl78_segments(chunks)
    info = c.connect_target(a)
    print(f"Verifying against {info.get('device_name')}...")
    for addr, data in segments:
        off = 0
        while off < len(data):
            chunk = data[off : off + 256]
            b64 = base64.b64encode(chunk).decode("ascii")
            vr = c.call("rl78.flash", {"action": "verify_chunk", "addr": addr + off, "b64": b64})
            if not vr.get("ok"):
                raise RuntimeError(f"verify mismatch at 0x{addr + off:05x}: {vr.get('error')}")
            off += len(chunk)
        expect_cs = rl78tar.rl78_checksum16(data)
        cr = c.call("rl78.flash", {"action": "checksum", "addr": addr, "size": len(data)})
        if not cr.get("ok") or int(cr["result"]["checksum"]) != expect_cs:
            raise RuntimeError(f"checksum mismatch at 0x{addr:05x}: {cr}")
        print(f"  0x{addr:05x}..0x{addr + len(data) - 1:05x} ({len(data)} B): MATCH (checksum=0x{expect_cs:04x})")
    if not a.keep_connected:
        c.call("rl78.ctl", {"action": "disconnect"})
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=os.environ.get("BTGW_HOST", "192.168.8.1"), help="BTGW IP/host (default 192.168.8.1 CDC-NCM)")
    ap.add_argument("--pex", help="Optional path to rl78_tool0.{m33,m0p}.pex to upload & install before running")
    ap.add_argument("--tool0", type=int, default=20, help="BTGW GPIO pin for bi-directional TOOL0 (default 20)")
    ap.add_argument("--reset-pin", type=int, default=21, help="BTGW GPIO pin for active-LOW /RESET (-1 for manual, default 21)")
    ap.add_argument("--reset-pushpull", action="store_true", help="Drive /RESET push-pull instead of open-drain")
    ap.add_argument("--baud", type=int, default=500000, choices=(115200, 250000, 500000, 1000000),
                    help="TOOL0 UART baud rate after handshake (default 500000)")
    ap.add_argument("--vdd-mv", type=int, default=3300, help="Target VDD in millivolts (1800..5500, default 3300)")
    ap.add_argument("--keep-connected", action="store_true", help="Leave RL78 in programming mode after command")

    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", help="Connect and read Silicon Signature & Security settings")
    sub.add_parser("reset", help="Release TOOL0 HIGH and pulse /RESET to run user firmware")

    for name, hlp in (
        ("erase", "Erase 1 KiB flash blocks"),
        ("blank-check", "Check if flash range is blank (0xFF)"),
        ("checksum", "Compute target hardware 16-bit two's-complement checksum"),
    ):
        sp = sub.add_parser(name, help=hlp)
        sp.add_argument("--addr", default="0x00000", help="Start address (default 0x00000)")
        sp.add_argument("--size", help="Byte length (defaults to full code flash size)")

    p_fl = sub.add_parser("flash", help="Erase, program, verify, and reset an RL78/L13 board")
    p_fl.add_argument("file", help="Firmware image (.mot/.s37/.hex/.bin/.tar)")
    p_fl.add_argument("--addr", default="0x00000", help="Base address for raw .bin input (default 0x00000)")
    p_fl.add_argument("--mode", choices=("auto", "stream", "lfs", "sd"), default="auto",
                      help="Transfer mode (default auto: stream for .mot/.hex/.bin, lfs for .tar)")
    p_fl.add_argument("--no-erase", action="store_true", help="Skip 1 KiB block erase before programming")
    p_fl.add_argument("--no-verify", action="store_true", help="Skip 0x13 verify + 0xB0 checksum check")
    p_fl.add_argument("--no-reset", action="store_true", help="Do not reset into user app after flashing")
    p_fl.add_argument("--keep-remote", action="store_true", help="Keep uploaded _rl78_tmp.tar on BTGW storage")

    p_vr = sub.add_parser("verify", help="Verify target flash against a firmware image")
    p_vr.add_argument("file", help="Firmware image (.mot/.s37/.hex/.bin)")
    p_vr.add_argument("--addr", default="0x00000", help="Base address for raw .bin input")

    a = ap.parse_args(argv)
    c = Rl78Client(a.host)
    try:
        c.ensure_module(a.pex)
        if a.cmd == "info":
            return cmd_info(c, a)
        if a.cmd == "erase":
            return cmd_erase(c, a)
        if a.cmd == "blank-check":
            return cmd_blank_check(c, a)
        if a.cmd == "checksum":
            return cmd_checksum(c, a)
        if a.cmd == "reset":
            return cmd_reset(c, a)
        if a.cmd == "flash":
            return cmd_flash(c, a)
        if a.cmd == "verify":
            return cmd_verify(c, a)
        return 2
    finally:
        c.close()


if __name__ == "__main__":
    raise SystemExit(main())
