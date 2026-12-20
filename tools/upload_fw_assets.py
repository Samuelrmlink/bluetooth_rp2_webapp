#!/usr/bin/env python3
"""Uploads web-dist/ to a running km003c_fw device's /api/fs so web assets
and client behavior can be updated without reflashing.

Stdlib only, mirrors the confirmed-working reference's tools/pack_web.py
(--upload) at /home/samuel/Projects/pm220-pico2w — same PUT-per-file /
optional-sync-via-DELETE shape, adapted for: this project's separate
tools/make_release.py already produces web-dist/ (nothing is packed here),
and a nested asset tree (js/modals/*.js etc, not pm220's flat one) served
by GET/PUT/DELETE /api/fs/<path> on src/net/http.c.

Only *.gz files are uploaded: src/net/http.c's resolve_static() always
prefers "<name>.gz" over "<name>" when both exist, so shipping the plain
uncompressed copies too would just waste flash on the 6MiB LittleFS
region for no benefit — matching how the device is actually served.

Usage:
    python3 tools/upload_fw_assets.py                    # upload web-dist/*.gz that differ
    python3 tools/upload_fw_assets.py --src web-dist/esp32c6-noble --base http://<board>
    python3 tools/upload_fw_assets.py --sync              # + delete remote .gz files not in web-dist/
    python3 tools/upload_fw_assets.py --list               # just list what's on the device
    python3 tools/upload_fw_assets.py --base http://btgw.local

    # Provision a target MCU's LittleFS v2 partition exclusively over SWD
    # via a BTGW host running a swd_* PEX module (swd.ctl / swd.lfs):
    python3 tools/upload_fw_assets.py --swd --base http://btgw-swdtest.local \\
        --swd-offset 0x100000 --swd-blocks 188 --swd-format \\
        --file /tmp/wifi.json:cfg/wifi.json
"""
from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIST = ROOT / "web-dist"

DEFAULT_BASE = "http://192.168.8.1"
NAME_MAX = 64      # must match src/fs/fs.h FS_NAME_MAX (per path segment)
FILE_MAX = 1024 * 1024  # must match src/fs/fs.h FS_FILE_MAX
SWD_CHUNK = 256    # keeps JSON params < 960B (pex_gw_bus.c api_scratch_size()/4) and matches lfs prog_size


def valid_segment(seg: str) -> bool:
    if not seg or len(seg) > NAME_MAX or seg[0] == ".":
        return False
    return all(ch.isalnum() or ch in "._-" for ch in seg)


def valid_path(rel: str) -> bool:
    return bool(rel) and all(valid_segment(seg) for seg in rel.split("/"))


def request(url: str, method: str = "GET", data: bytes | None = None,
            timeout: float = 30, content_type: str = "application/octet-stream",
            retries: int = 3, check: bool = True):
    last: Exception | None = None
    for attempt in range(retries):
        req = urllib.request.Request(url, data=data, method=method)
        if data is not None:
            req.add_header("Content-Type", content_type)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.status, resp.read()
        except urllib.error.HTTPError as e:
            body = e.read() if e.fp else b""
            if not check:
                return e.code, body
            raise SystemExit(f"{method} {url} -> {e.code} {body.decode('utf-8', 'replace')}") from e
        except (urllib.error.URLError, TimeoutError, OSError) as e:
            last = e
            if attempt + 1 < retries:
                continue
            reason = getattr(e, "reason", e)
            raise SystemExit(f"{method} {url} failed: {reason}") from e
    raise SystemExit(f"{method} {url} failed: {last}")


def swd_op(base: str, op_name: str, params: dict | None = None) -> dict:
    payload = json.dumps({"op": op_name, "params": params or {}}).encode()
    _, body = request(f"{base}/api/op", method="POST", data=payload,
                      timeout=60, content_type="application/json")
    try:
        msg = json.loads(body.decode())
    except json.JSONDecodeError as e:
        raise SystemExit(f"{op_name}: invalid JSON reply: {body[:200]!r}") from e
    if not msg.get("ok"):
        err = msg.get("error") or {}
        raise SystemExit(f"{op_name} failed: {err.get('code', 'error')}: {err.get('message', msg)}")
    return msg.get("result") or {}


def swd_ensure_mounted(base: str, args: argparse.Namespace) -> dict:
    caps = swd_op(base, "swd.ctl", {"action": "caps"})
    if not (caps.get("features") or {}).get("lfs"):
        raise SystemExit(f"SWD module on {base} ({caps.get('target')}) does not support swd.lfs")
    if not caps.get("connected"):
        conn = {
            "action": "connect",
            "driver": args.swd_driver,
            "swclk": args.swclk,
            "swdio": args.swdio,
            "khz": args.freq_khz,
        }
        res = swd_op(base, "swd.ctl", conn)
        print(f"swd connected: target={res.get('target')} driver={res.get('driver')} khz={res.get('khz')}")

    if args.swd_format:
        if args.swd_blocks <= 0:
            raise SystemExit("--swd-format requires --swd-blocks > 0")
        st = swd_op(base, "swd.lfs", {
            "action": "format",
            "offset": args.swd_offset,
            "block_size": args.swd_block_size,
            "blocks": args.swd_blocks,
        })
        print(f"swd.lfs formatted: offset={st.get('offset')} blocks={st.get('block_count')} "
              f"block_size={st.get('block_size')} name_max={st.get('name_max')}")
        return st

    st = swd_op(base, "swd.lfs", {"action": "status"})
    if not st.get("mounted"):
        mp: dict = {
            "action": "mount",
            "offset": args.swd_offset,
            "block_size": args.swd_block_size,
            "async": True,
        }
        if args.swd_blocks > 0:
            mp["blocks"] = args.swd_blocks
        st = swd_op(base, "swd.lfs", mp)
        deadline = time.monotonic() + 30.0
        while not st.get("mounted"):
            if not st.get("mounting"):
                err = st.get("mount_err", -5)
                raise SystemExit(f"swd.lfs async mount failed (err={err}): {st}")
            if time.monotonic() >= deadline:
                raise SystemExit(f"swd.lfs async mount timed out: {st}")
            time.sleep(0.05)
            st = swd_op(base, "swd.lfs", {"action": "status"})
        print(f"swd.lfs mounted: offset={st.get('offset')} blocks={st.get('block_count')} "
              f"block_size={st.get('block_size')}")
    return st


def local_gz_files(src: Path) -> dict[str, Path]:
    if not src.is_dir():
        raise SystemExit(f"web-dist missing: {src} (run tools/make_release.py first?)")
    out: dict[str, Path] = {}
    for path in sorted(src.rglob("*.gz")):
        if not path.is_file():
            continue
        rel = path.relative_to(src).as_posix()
        if not is_asset(rel):
            raise SystemExit(f"{rel}: not a web-app file this tool manages (see is_asset)")
        if not valid_path(rel):
            raise SystemExit(f"{rel}: not a valid device fs path (see src/fs/fs.c valid_segment)")
        size = path.stat().st_size
        if size > FILE_MAX:
            raise SystemExit(f"{rel}: {size} bytes exceeds FS_FILE_MAX ({FILE_MAX})")
        out[rel] = path
    if not out:
        raise SystemExit(f"no *.gz files under {src}")
    return out


def extra_files(specs: list[str]) -> dict[str, Path]:
    out: dict[str, Path] = {}
    for spec in specs:
        if ":" in spec:
            src_s, dst_s = spec.split(":", 1)
        else:
            src_s, dst_s = spec, Path(spec).name
        p = Path(src_s)
        if not p.is_file():
            raise SystemExit(f"--file not found: {p}")
        dst = dst_s.lstrip("/")
        if not valid_path(dst):
            raise SystemExit(f"{dst}: not a valid device fs path")
        if p.stat().st_size > FILE_MAX:
            raise SystemExit(f"{p}: exceeds FS_FILE_MAX ({FILE_MAX})")
        out[dst] = p
    return out


# What this tool owns on the device: the web app's own files. Everything
# else -- cfg/ (secrets, and the ESP firmware refuses to list it), pex/,
# lua/, apps/, a module's js/pexui/, an add-on's js/ext/, a user's notes --
# is never listed, compared or deleted here.
ASSET_ROOT_FILES = {"index.html.gz", "pack.json.gz", "features.json.gz"}
ASSET_DIRS = ("p", "js", "css")
NOT_ASSETS = ("js/ext", "js/pexui")


def is_asset(rel: str) -> bool:
    if any(rel == d or rel.startswith(d + "/") for d in NOT_ASSETS):
        return False
    if "/" not in rel:
        return rel in ASSET_ROOT_FILES
    return rel.split("/", 1)[0] in ASSET_DIRS


def remote_gz_files(base: str, dir_rel: str = "") -> dict[str, int]:
    """Every web-app *.gz on the device (is_asset), keyed by its path from
    the fs root. The /api/fs listing is one level, so this walks it, into
    the asset folders only. A folder that cannot be listed (404: not there;
    403: kept by the firmware) is taken as empty."""
    url = f"{base}/api/fs/" if not dir_rel else f"{base}/api/fs/{dir_rel}/"
    status, body = request(url, check=False)
    if status != 200:
        if dir_rel and status in (403, 404):
            return {}
        raise SystemExit(f"GET {url} -> {status} {body.decode('utf-8', 'replace')}")
    listing = json.loads(body.decode())
    out: dict[str, int] = {}
    for entry in listing.get("files", []):
        name = entry.get("name")
        if not name:
            continue
        rel = f"{dir_rel}/{name}" if dir_rel else name
        if entry.get("dir"):
            if (dir_rel or name in ASSET_DIRS) and not any(rel == d for d in NOT_ASSETS):
                out.update(remote_gz_files(base, rel))
        elif name.endswith(".gz") and is_asset(rel):
            out[rel] = int(entry.get("size", 0))
    return out


def remote_files_swd(base: str, dir_rel: str = "", gz_only: bool = False) -> dict[str, int]:
    res = swd_op(base, "swd.lfs", {"action": "ls", "path": dir_rel or "/"})
    out: dict[str, int] = {}
    for entry in res.get("entries", []):
        name = entry.get("name")
        if not name:
            continue
        rel = f"{dir_rel}/{name}" if dir_rel else name
        if entry.get("dir"):
            out.update(remote_files_swd(base, rel, gz_only=gz_only))
        elif not gz_only or name.endswith(".gz"):
            out[rel] = int(entry.get("size", 0))
    return out


def upload_order(files: dict[str, Path]) -> list[str]:
    """The pages last. A packed index.html names its packs by hash, so it
    goes up only once they are there: a browser that loads in between gets
    the old page and the old packs, never the new page with an old pack."""
    return sorted(files, key=lambda rel: (rel.endswith(".html.gz"), rel))


def same_on_device(base: str, rel: str, data: bytes, remote: dict[str, int]) -> bool:
    if remote.get(rel) != len(data):
        return False
    status, body = request(f"{base}/api/fs/{rel}", check=False)
    return status == 200 and body == data


def put(base: str, rel: str, data: bytes) -> None:
    url = f"{base}/api/fs/{rel}"
    status, body = request(url, method="PUT", data=data, check=False)
    if status >= 500:
        # LittleFS writes the new copy before it drops the old one, so
        # replacing a file needs its size free again. Drop the old copy
        # first and try once more (the page that names it goes up last).
        print(f"  PUT {rel} {len(data)}B -> {status} {body.decode('utf-8', 'replace')}; "
              "deleting the old copy and retrying")
        request(url, method="DELETE", check=False)
        status, body = request(url, method="PUT", data=data, check=False)
    if status >= 300:
        raise SystemExit(f"PUT {url} -> {status} {body.decode('utf-8', 'replace')}")
    print(f"  PUT {rel} {len(data)}B -> {status} {body.decode()}")


def upload(base: str, files: dict[str, Path], force: bool = False) -> None:
    remote = {} if force else remote_gz_files(base)
    todo = []
    for rel in upload_order(files):
        data = files[rel].read_bytes()
        if not force and same_on_device(base, rel, data, remote):
            print(f"  same {rel}")
            continue
        todo.append((rel, data))
    print(f"uploading {len(todo)} of {len(files)} files to {base}")
    for rel, data in todo:
        put(base, rel, data)


def upload_swd(base: str, files: dict[str, Path]) -> None:
    total_bytes = sum(p.stat().st_size for p in files.values())
    print(f"uploading {len(files)} files ({total_bytes} B) over SWD via {base}")
    dirs: set[str] = set()
    for rel in files:
        parts = rel.split("/")[:-1]
        for i in range(1, len(parts) + 1):
            dirs.add("/".join(parts[:i]))
    for d in sorted(dirs, key=lambda s: (s.count("/"), s)):
        swd_op(base, "swd.lfs", {"action": "mkdir", "path": d})
    for rel, path in files.items():
        data = path.read_bytes()
        if not data:
            r = swd_op(base, "swd.lfs", {"action": "write", "path": rel, "hex": "", "offset": 0, "final": True})
            if "written" not in r:
                raise SystemExit(f"swd.lfs write unexpected reply for {rel}: {r}")
        else:
            for off in range(0, len(data), SWD_CHUNK):
                chunk = data[off:off + SWD_CHUNK]
                is_final = (off + SWD_CHUNK) >= len(data)
                r = swd_op(base, "swd.lfs", {
                    "action": "write",
                    "path": rel,
                    "hex": chunk.hex(),
                    "offset": off,
                    "final": is_final,
                })
                if "written" not in r:
                    raise SystemExit(f"swd.lfs write unexpected reply for {rel}@{off}: {r}")
        print(f"  SWD {rel} {len(data)}B -> ok")


def sync(base: str, files: dict[str, Path]) -> None:
    remote = remote_gz_files(base)
    stale = [rel for rel in remote if rel not in files]
    if not stale:
        print("sync: nothing stale on device")
        return
    print(f"sync: deleting {len(stale)} stale file(s)")
    for rel in sorted(stale):
        status, body = request(f"{base}/api/fs/{rel}", method="DELETE")
        print(f"  DELETE {rel} -> {status} {body.decode()}")


def sync_swd(base: str, files: dict[str, Path]) -> None:
    remote = remote_files_swd(base, gz_only=True)
    stale = [rel for rel in remote if rel not in files]
    if not stale:
        print("sync: nothing stale on target")
        return
    print(f"sync: deleting {len(stale)} stale file(s) over SWD")
    for rel in sorted(stale):
        swd_op(base, "swd.lfs", {"action": "rm", "path": rel})
        print(f"  RM {rel} -> ok")


def list_remote(base: str) -> None:
    remote = remote_gz_files(base)
    total = 0
    for rel in sorted(remote):
        size = remote[rel]
        total += size
        print(f"  {rel} {size}")
    print(f"  {len(remote)} files, {total} bytes")


def list_remote_swd(base: str) -> None:
    remote = remote_files_swd(base, gz_only=False)
    total = 0
    for rel in sorted(remote):
        size = remote[rel]
        total += size
        print(f"  {rel} {size}")
    print(f"  {len(remote)} files, {total} bytes")


async def _smp_ls_dir(od, tr, dir_rel: str) -> list[dict] | None:
    rdir = od._norm_remote(dir_rel)
    off = 0
    entries: list[dict] = []
    while True:
        rsp = await tr.call(od.SMP_OP_READ, od.SMP_GROUP_FS, 5, {"name": rdir, "off": off})
        err = od._smp_err(rsp)
        if err:
            if dir_rel and err == (od.SMP_GROUP_FS, 3):
                return None
            raise SystemExit(f"SMP fs ls {rdir} failed: {err}")
        entries.extend(rsp.get("files", []))
        if not rsp.get("more"):
            break
        off = int(rsp.get("next", len(entries)))
    return entries


async def _smp_remote_gz_files(od, tr, dir_rel: str = "") -> dict[str, int]:
    entries = await _smp_ls_dir(od, tr, dir_rel)
    if entries is None:
        return {}
    out: dict[str, int] = {}
    for entry in entries:
        name = entry.get("name")
        if not name:
            continue
        rel = f"{dir_rel}/{name}" if dir_rel else name
        if entry.get("dir"):
            if (dir_rel or name in ASSET_DIRS) and not any(rel == d for d in NOT_ASSETS):
                out.update(await _smp_remote_gz_files(od, tr, rel))
        elif name.endswith(".gz") and is_asset(rel):
            out[rel] = int(entry.get("size", 0))
    return out


async def _smp_same_on_device(od, tr, rel: str, data: bytes, remote: dict[str, int]) -> bool:
    if remote.get(rel) != len(data):
        return False
    rsp = await tr.call(od.SMP_OP_READ, od.SMP_GROUP_FS, 2,
                        {"name": od._norm_remote(rel), "type": "sha256"})
    if od._smp_err(rsp) or not isinstance(rsp.get("output"), (bytes, bytearray)):
        return False
    return bytes(rsp["output"]) == hashlib.sha256(data).digest()


async def _smp_put_file(od, tr, rel: str, data: bytes) -> None:
    ok, err = await od._fs_upload_bytes(tr, rel, data, rel)
    if not ok:
        print(f"  SMP PUT {rel} {len(data)}B -> {err}; deleting old copy and retrying")
        await tr.call(od.SMP_OP_WRITE, od.SMP_GROUP_FS, 6, {"name": od._norm_remote(rel)})
        ok, err = await od._fs_upload_bytes(tr, rel, data, rel)
    if not ok:
        raise SystemExit(f"SMP PUT {rel} failed: {err}")


async def _run_smp(args: argparse.Namespace) -> int:
    tools_dir = str(Path(__file__).resolve().parent)
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import ota_delta as od  # type: ignore

    smp_args = argparse.Namespace(
        ble=args.ble,
        ip=None,
        port=1337,
        ws=args.ws,
        node=args.node,
        serial=args.serial,
        baud=args.baud,
    )
    tr = od._make_transport(smp_args)
    desc = od._transport_desc(smp_args)
    await tr.connect()
    try:
        await tr.probe_mtu()
        print(f"Connected ({desc}), SMP buf_size={tr.mtu}")
        if args.list:
            remote = await _smp_remote_gz_files(od, tr)
            total = 0
            for rel in sorted(remote):
                size = remote[rel]
                total += size
                print(f"  {rel} {size}")
            print(f"  {len(remote)} files, {total} bytes")
            return 0

        files: dict[str, Path] = {}
        if not args.no_assets:
            files.update(local_gz_files(args.src))
        files.update(extra_files(args.file))

        remote = {} if (args.force and not args.sync) else await _smp_remote_gz_files(od, tr)
        if args.sync and not args.no_assets:
            stale = [rel for rel in remote if rel not in files]
            if not stale:
                print("sync: nothing stale on device")
            else:
                print(f"sync: deleting {len(stale)} stale file(s)")
                for rel in sorted(stale):
                    rsp = await tr.call(od.SMP_OP_WRITE, od.SMP_GROUP_FS, 6, {"name": od._norm_remote(rel)})
                    err = od._smp_err(rsp)
                    if err:
                        raise SystemExit(f"SMP DELETE {rel} failed: {err}")
                    print(f"  DELETE {rel} -> ok")
                    remote.pop(rel, None)

        if files:
            todo = []
            for rel in upload_order(files):
                data = files[rel].read_bytes()
                if not args.force and await _smp_same_on_device(od, tr, rel, data, remote):
                    print(f"  same {rel}")
                    continue
                todo.append((rel, data))
            print(f"uploading {len(todo)} of {len(files)} files via {desc}")
            for rel, data in todo:
                await _smp_put_file(od, tr, rel, data)
        return 0
    finally:
        await tr.close()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, default=DIST, help="local packed dir (default web-dist/)")
    ap.add_argument("--base", default=DEFAULT_BASE, help=f"device HTTP base URL (default {DEFAULT_BASE})")
    ap.add_argument("--ws", help="upload via WebSocket JSON-RPC smp.call on host[:port] (no HTTP /api/fs needed)")
    ap.add_argument("--node", help="optional mDNS peer name to forward through --ws (e.g. a LAN board behind a WireGuard gateway)")
    ap.add_argument("--ble", help="upload via BLE MCUmgr SMP (MAC address or device name)")
    ap.add_argument("--serial", help="upload via USB CDC-ACM / UART serial SMP (e.g. /dev/ttyACM0)")
    ap.add_argument("--baud", type=int, default=115200, help="serial baud rate (default 115200)")
    ap.add_argument("--sync", action="store_true",
                    help="also DELETE the device's web-app .gz files (index/pack/features.json, p/, js/, css/; "
                         "never js/ext/, js/pexui/, cfg/, pex/ or anything else) that are not in --src")
    ap.add_argument("--force", action="store_true", help="upload every file, even those already the same on the device")
    ap.add_argument("--list", action="store_true", help="list files already on the device and exit")
    ap.add_argument("--file", action="append", default=[], metavar="SRC:DST",
                    help="extra file to upload (SRC:DST, or SRC using basename)")
    ap.add_argument("--no-assets", action="store_true", help="skip web-dist/*.gz upload")
    ap.add_argument("--swd", action="store_true",
                    help="deploy via BTGW SWD PEX module (swd.lfs) on --base instead of target HTTP /api/fs")
    ap.add_argument("--swd-offset", default="0x100000", help="target LittleFS flash offset (default 0x100000)")
    ap.add_argument("--swd-blocks", type=int, default=0, help="target LittleFS block count (required for --swd-format)")
    ap.add_argument("--swd-block-size", type=int, default=4096, help="target LittleFS block size (default 4096)")
    ap.add_argument("--swd-format", action="store_true", help="format target LittleFS before mounting/uploading")
    ap.add_argument("--swd-driver", default="pio", choices=("pio", "gpio"), help="SWD PHY driver (default pio)")
    ap.add_argument("--swclk", type=int, default=21, help="SWD_CLK GPIO on BTGW (default 21)")
    ap.add_argument("--swdio", type=int, default=20, help="SWD_DATA GPIO on BTGW (default 20)")
    ap.add_argument("--freq-khz", type=int, default=4000, help="SWD clock frequency in kHz (default 4000)")
    args = ap.parse_args()

    if args.ws or args.ble or args.serial:
        return asyncio.run(_run_smp(args))

    base = args.base.rstrip("/")
    if args.swd:
        swd_ensure_mounted(base, args)
        try:
            if args.list:
                list_remote_swd(base)
                return 0
            files: dict[str, Path] = {}
            if not args.no_assets:
                files.update(local_gz_files(args.src))
            files.update(extra_files(args.file))
            if files:
                upload_swd(base, files)
            if args.sync and not args.no_assets:
                sync_swd(base, files)
        finally:
            swd_op(base, "swd.lfs", {"action": "unmount"})
        return 0

    if args.list:
        list_remote(base)
        return 0

    files = {}
    if not args.no_assets:
        files.update(local_gz_files(args.src))
    files.update(extra_files(args.file))
    if args.sync and not args.no_assets:
        sync(base, files)       # first: the space it frees is what the upload may need
    if files:
        upload(base, files, force=args.force)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
