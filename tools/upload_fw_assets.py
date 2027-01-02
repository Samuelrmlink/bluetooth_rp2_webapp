#!/usr/bin/env python3
"""Uploads web-dist/ to a running km003c_fw device's /api/fs so web assets
and client behavior can be updated without reflashing.

Stdlib only, mirrors the confirmed-working reference's tools/pack_web.py
(--upload) at /home/samuel/Projects/pm220-pico2w — upgraded with persistent
HTTP/1.1 keep-alive, 1-GET SHA-256 manifest diff (.btgw-assets.json),
single-request streaming POST /api/fs/tar (with automatic keep-alive PUT
fallback), deterministic --gzip-file, and concurrent multi-board --base
deployment.

Only *.gz files are uploaded from web-dist/: src/net/http.c's resolve_static()
always prefers "<name>.gz" over "<name>" when both exist, so shipping the plain
uncompressed copies too would just waste flash on the 6MiB LittleFS region for
no benefit — matching how the device is actually served.

Usage:
    python3 tools/upload_fw_assets.py                    # upload web-dist/*.gz that differ
    python3 tools/upload_fw_assets.py --src web-dist/esp32c6-noble --base http://<board>
    python3 tools/upload_fw_assets.py --base http://10.255.255.30 --base http://10.255.255.32
    python3 tools/upload_fw_assets.py --sync              # + delete remote .gz files not in web-dist/
    python3 tools/upload_fw_assets.py --list              # just list what's on the device
    python3 tools/upload_fw_assets.py --gzip-file app.js:js/pexui/app.js --no-assets

    # Provision a target MCU's LittleFS v2 partition exclusively over SWD
    # via a BTGW host running a swd_* PEX module (swd.ctl / swd.lfs):
    python3 tools/upload_fw_assets.py --swd --base http://btgw-swdtest.local \\
        --swd-offset 0x100000 --swd-blocks 188 --swd-format \\
        --file /tmp/wifi.json:cfg/wifi.json
"""
from __future__ import annotations

import argparse
import asyncio
import concurrent.futures
import gzip
import hashlib
import http.client
import io
import json
import sys
import tarfile
import threading
import time
import urllib.parse
from collections.abc import Callable, Iterable, Mapping
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIST = ROOT / "web-dist"

DEFAULT_BASE = "http://192.168.8.1"
NAME_MAX = 64           # must match src/fs/fs.h FS_NAME_MAX (per path segment)
FILE_MAX = 1024 * 1024  # must match src/fs/fs.h FS_FILE_MAX
SWD_CHUNK = 256         # keeps JSON params < 960B (pex_gw_bus.c api_scratch_size()/4) and matches lfs prog_size
MANIFEST_PATH = "btgw-assets.json"
MANIFEST_VERSION = 1

FileData = Path | bytes
LogFn = Callable[[str], None]

_PRINT_LOCK = threading.Lock()


def _default_log(msg: str) -> None:
    with _PRINT_LOCK:
        print(msg, flush=True)


def _prefixed_log(prefix: str) -> LogFn:
    def _log(msg: str) -> None:
        with _PRINT_LOCK:
            for line in msg.splitlines() or [""]:
                print(f"[{prefix}] {line}", flush=True)
    return _log


def _read_bytes(val: FileData) -> bytes:
    return val if isinstance(val, (bytes, bytearray)) else val.read_bytes()


def _file_size(val: FileData) -> int:
    return len(val) if isinstance(val, (bytes, bytearray)) else val.stat().st_size


def valid_segment(seg: str) -> bool:
    if not seg or len(seg) > NAME_MAX or seg[0] == ".":
        return False
    return all(ch.isalnum() or ch in "._-" for ch in seg)


def valid_path(rel: str) -> bool:
    return bool(rel) and all(valid_segment(seg) for seg in rel.split("/"))


class BoardHttp:
    """Persistent HTTP/1.1 keep-alive client for a single board.

    Uses http.client.HTTPConnection (or HTTPSConnection for https://) with
    Connection: keep-alive, automatically reconnecting and retrying up to
    3 times on transient socket errors / RemoteDisconnected.
    """

    def __init__(self, base_url: str, timeout: float = 30.0) -> None:
        self.base = base_url.rstrip("/")
        parsed = urllib.parse.urlsplit(self.base)
        if parsed.scheme not in ("http", "https") or not parsed.hostname:
            raise SystemExit(f"invalid HTTP base URL: {base_url}")
        self.scheme = parsed.scheme
        self.host = parsed.hostname
        self.port = parsed.port
        self.netloc = parsed.netloc
        self.base_path = parsed.path.rstrip("/")
        self.timeout = timeout
        self._conn: http.client.HTTPConnection | None = None

    def _connect(self, timeout: float) -> http.client.HTTPConnection:
        if self.scheme == "https":
            return http.client.HTTPSConnection(self.host, self.port, timeout=timeout)
        return http.client.HTTPConnection(self.host, self.port, timeout=timeout)

    def close(self) -> None:
        conn = self._conn
        self._conn = None
        if conn is not None:
            try:
                conn.close()
            except OSError:
                pass

    def __enter__(self) -> BoardHttp:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def request(
        self,
        path: str,
        method: str = "GET",
        data: bytes | None = None,
        timeout: float | None = None,
        content_type: str = "application/octet-stream",
        retries: int = 3,
        check: bool = True,
    ) -> tuple[int, bytes]:
        if not path.startswith("/"):
            path = "/" + path
        full_path = f"{self.base_path}{path}"
        eff_timeout = self.timeout if timeout is None else timeout
        headers = {"Connection": "keep-alive"}
        if data is not None:
            headers["Content-Type"] = content_type
            headers["Content-Length"] = str(len(data))

        last: Exception | None = None
        for attempt in range(max(1, retries)):
            if self._conn is None:
                self._conn = self._connect(eff_timeout)
            else:
                self._conn.timeout = eff_timeout
                if self._conn.sock is not None:
                    try:
                        self._conn.sock.settimeout(eff_timeout)
                    except OSError:
                        self.close()
                        self._conn = self._connect(eff_timeout)
            try:
                self._conn.request(method, full_path, body=data, headers=headers)
                resp = self._conn.getresponse()
                body = resp.read()
                conn_hdr = (resp.getheader("Connection") or "").lower()
                if resp.will_close or conn_hdr == "close":
                    self.close()
                if check and resp.status >= 400:
                    raise SystemExit(
                        f"{method} {self.base}{path} -> {resp.status} "
                        f"{body.decode('utf-8', 'replace')}"
                    )
                return resp.status, body
            except (
                http.client.RemoteDisconnected,
                http.client.HTTPException,
                TimeoutError,
                OSError,
            ) as e:
                last = e
                self.close()
                if attempt + 1 < retries:
                    continue
                raise SystemExit(f"{method} {self.base}{path} failed: {e}") from e
        raise SystemExit(f"{method} {self.base}{path} failed: {last}")


def _as_http(base_or_http: str | BoardHttp) -> tuple[BoardHttp, bool]:
    if isinstance(base_or_http, BoardHttp):
        return base_or_http, False
    return BoardHttp(base_or_http), True


def request(url: str, method: str = "GET", data: bytes | None = None,
            timeout: float = 30, content_type: str = "application/octet-stream",
            retries: int = 3, check: bool = True) -> tuple[int, bytes]:
    parsed = urllib.parse.urlsplit(url)
    base = f"{parsed.scheme}://{parsed.netloc}"
    path = parsed.path or "/"
    if parsed.query:
        path = f"{path}?{parsed.query}"
    with BoardHttp(base, timeout=timeout) as http:
        return http.request(
            path,
            method=method,
            data=data,
            timeout=timeout,
            content_type=content_type,
            retries=retries,
            check=check,
        )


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


def gzip_files(specs: list[str]) -> dict[str, bytes]:
    """Read each LOCAL[:REMOTE] spec, gzip deterministically (compresslevel=9,
    mtime=0) so SHA-256 is stable across runs, and target REMOTE (appending
    .gz if not already present)."""
    out: dict[str, bytes] = {}
    for spec in specs:
        if ":" in spec:
            src_s, dst_s = spec.split(":", 1)
        else:
            src_s, dst_s = spec, Path(spec).name
        p = Path(src_s)
        if not p.is_file():
            raise SystemExit(f"--gzip-file not found: {p}")
        dst = dst_s.lstrip("/")
        if not dst.endswith(".gz"):
            dst = dst + ".gz"
        if not valid_path(dst):
            raise SystemExit(f"{dst}: not a valid device fs path")
        gz = gzip.compress(p.read_bytes(), compresslevel=9, mtime=0)
        if len(gz) > FILE_MAX:
            raise SystemExit(f"{p} (gzipped): {len(gz)} bytes exceeds FS_FILE_MAX ({FILE_MAX})")
        out[dst] = gz
    return out


# What this tool owns on the device: the web app's own files. Everything
# else -- cfg/ (secrets, and the ESP firmware refuses to list it), pex/,
# lua/, apps/, a module's js/pexui/, an add-on's js/ext/, a user's notes,
# .btgw-assets.json -- is never listed, compared or deleted here.
ASSET_ROOT_FILES = {"index.html.gz", "pack.json.gz", "features.json.gz"}
ASSET_DIRS = ("p", "js", "css")
NOT_ASSETS = ("js/ext", "js/pexui", "js/libs")


def is_asset(rel: str) -> bool:
    if rel == MANIFEST_PATH:
        return False
    if any(rel == d or rel.startswith(d + "/") for d in NOT_ASSETS):
        return False
    if "/" not in rel:
        return rel in ASSET_ROOT_FILES
    return rel.split("/", 1)[0] in ASSET_DIRS


def remote_gz_files(base_or_http: str | BoardHttp, dir_rel: str = "") -> dict[str, int]:
    """Every web-app *.gz on the device (is_asset), keyed by its path from
    the fs root. The /api/fs listing is one level, so this walks it, into
    the asset folders only. A folder that cannot be listed (404: not there;
    403: kept by the firmware) is taken as empty."""
    http, owned = _as_http(base_or_http)
    try:
        path = "/api/fs/" if not dir_rel else f"/api/fs/{dir_rel}/"
        status, body = http.request(path, check=False)
        if status != 200:
            if dir_rel and status in (403, 404):
                return {}
            raise SystemExit(f"GET {http.base}{path} -> {status} {body.decode('utf-8', 'replace')}")
        listing = json.loads(body.decode())
        out: dict[str, int] = {}
        for entry in listing.get("files", []):
            name = entry.get("name")
            if not name or name == MANIFEST_PATH:
                continue
            rel = f"{dir_rel}/{name}" if dir_rel else name
            if entry.get("dir"):
                if (dir_rel or name in ASSET_DIRS) and not any(rel == d for d in NOT_ASSETS):
                    out.update(remote_gz_files(http, rel))
            elif name.endswith(".gz") and is_asset(rel):
                out[rel] = int(entry.get("size", 0))
        return out
    finally:
        if owned:
            http.close()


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


def _upload_order_key(rel: str) -> tuple[int, str]:
    if rel == MANIFEST_PATH:
        return (2, rel)
    if rel.endswith(".html.gz"):
        return (1, rel)
    return (0, rel)


def upload_order(files: Iterable[str]) -> list[str]:
    """Packs/assets first, *.html.gz next, and .btgw-assets.json very last.
    A packed index.html names its packs by hash, so it goes up only once
    they are there: a browser that loads in between gets the old page and
    the old packs, never the new page with an old pack. Placing the manifest
    last guarantees an interrupted upload never marks unwritten files as
    present."""
    return sorted(files, key=_upload_order_key)


def encode_manifest(files_sha: Mapping[str, str]) -> bytes:
    payload = {
        "v": MANIFEST_VERSION,
        "files": dict(sorted(files_sha.items())),
    }
    return json.dumps(payload, separators=(",", ":")).encode("utf-8")


def fetch_manifest(http: BoardHttp) -> dict[str, str] | None:
    """Single GET /api/fs/.btgw-assets.json; returns {rel: sha256_hex} or None."""
    status, body = http.request(f"/api/fs/{MANIFEST_PATH}", check=False)
    if status != 200:
        return None
    try:
        obj = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    if not isinstance(obj, dict) or obj.get("v") != MANIFEST_VERSION:
        return None
    raw_files = obj.get("files")
    if not isinstance(raw_files, dict):
        return None
    out: dict[str, str] = {}
    for k, v in raw_files.items():
        if isinstance(k, str) and isinstance(v, str):
            out[k] = v
    return out


def build_tar(entries: list[tuple[str, bytes]]) -> bytes:
    """Pack (rel, data) entries in order into an in-memory standard ustar archive."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        for rel, data in entries:
            info = tarfile.TarInfo(name=rel)
            info.size = len(data)
            info.mtime = 0
            info.mode = 0o644
            info.type = tarfile.REGTYPE
            tf.addfile(info, io.BytesIO(data))
    return buf.getvalue()


def same_on_device(base_or_http: str | BoardHttp, rel: str, data: bytes, remote: dict[str, int]) -> bool:
    if remote.get(rel) != len(data):
        return False
    http, owned = _as_http(base_or_http)
    try:
        status, body = http.request(f"/api/fs/{rel}", check=False)
        return status == 200 and body == data
    finally:
        if owned:
            http.close()


def put(base_or_http: str | BoardHttp, rel: str, data: bytes, *, log: LogFn = _default_log) -> None:
    http, owned = _as_http(base_or_http)
    try:
        path = f"/api/fs/{rel}"
        status, body = http.request(path, method="PUT", data=data, check=False)
        if status >= 500:
            # LittleFS writes the new copy before it drops the old one, so
            # replacing a file needs its size free again. Drop the old copy
            # first and try once more (the page that names it goes up last).
            log(f"  PUT {rel} {len(data)}B -> {status} {body.decode('utf-8', 'replace')}; "
                "deleting the old copy and retrying")
            http.request(path, method="DELETE", check=False)
            status, body = http.request(path, method="PUT", data=data, check=False)
        if rel == MANIFEST_PATH and status in (400, 403):
            log(f"  note: manifest {rel} rejected by firmware (HTTP {status}), continuing")
            return
        if status >= 300:
            raise SystemExit(f"PUT {http.base}{path} -> {status} {body.decode('utf-8', 'replace')}")
        log(f"  PUT {rel} {len(data)}B -> {status} {body.decode('utf-8', 'replace')}")
    finally:
        if owned:
            http.close()


def _send_batch(
    http: BoardHttp,
    batch: list[tuple[str, bytes]],
    *,
    no_tar: bool = False,
    log: LogFn = _default_log,
) -> None:
    ordered = sorted(batch, key=lambda item: _upload_order_key(item[0]))
    if not no_tar:
        tar_bytes = build_tar(ordered)
        status, body = http.request(
            "/api/fs/tar",
            method="POST",
            data=tar_bytes,
            timeout=120.0,
            content_type="application/x-tar",
            check=False,
        )
        if 200 <= status < 300:
            msg = body.decode("utf-8", "replace").strip()
            suffix = f" {msg}" if msg else ""
            log(f"  POST /api/fs/tar ({len(ordered)} files, {len(tar_bytes)}B) -> {status}{suffix}")
            return
        if status in (404, 405, 501):
            log(f"tar upload unsupported (HTTP {status}), falling back to keep-alive PUT")
        else:
            raise SystemExit(
                f"POST {http.base}/api/fs/tar -> {status} {body.decode('utf-8', 'replace')}"
            )

    for rel, data in ordered:
        put(http, rel, data, log=log)


def upload(
    base_or_http: str | BoardHttp,
    files: Mapping[str, FileData],
    force: bool = False,
    *,
    no_tar: bool = False,
    no_assets: bool = False,
    do_sync: bool = False,
    deleted: list[str] | None = None,
    remote_cache: dict[str, int] | None = None,
    log: LogFn = _default_log,
) -> None:
    http, owned = _as_http(base_or_http)
    deleted_list = list(deleted) if deleted else []
    try:
        # 1-GET SHA-256 manifest diff (when not --force, or to preserve
        # untouched entries when --no-assets / --sync deletions occurred).
        if not force or no_assets or deleted_list:
            manifest = fetch_manifest(http)
        else:
            manifest = None

        remote: dict[str, int] | None = remote_cache
        todo: list[tuple[str, bytes]] = []
        local_hashes: dict[str, str] = {}

        for rel in upload_order(files):
            data = _read_bytes(files[rel])
            sha = hashlib.sha256(data).hexdigest()
            local_hashes[rel] = sha
            if force:
                todo.append((rel, data))
                continue

            m_sha = manifest.get(rel) if manifest is not None else None
            if m_sha is not None:
                if m_sha == sha:
                    log(f"  same {rel}")
                    continue
                todo.append((rel, data))
                continue

            # File not in manifest (e.g. first deploy before manifest exists):
            # fall back to remote_gz_files listing (size check + GET only if size matches).
            if is_asset(rel):
                if remote is None:
                    remote = remote_gz_files(http)
                if same_on_device(http, rel, data, remote):
                    log(f"  same {rel}")
                    continue
            todo.append((rel, data))

        new_manifest = dict(manifest) if manifest is not None else {}
        for rel in deleted_list:
            new_manifest.pop(rel, None)
        if do_sync and not no_assets:
            for rel in list(new_manifest):
                if is_asset(rel) and rel not in files:
                    new_manifest.pop(rel, None)
        new_manifest.update(local_hashes)

        manifest_changed = (manifest is None) or (new_manifest != manifest)
        need_manifest = bool(todo) or bool(deleted_list) or (bool(files) and manifest_changed)
        manifest_bytes = encode_manifest(new_manifest) if need_manifest else None

        if files:
            log(f"uploading {len(todo)} of {len(files)} files to {http.base}")

        if todo:
            batch = list(todo)
            if manifest_bytes is not None:
                batch.append((MANIFEST_PATH, manifest_bytes))
            _send_batch(http, batch, no_tar=no_tar, log=log)
            # Delete any stale uncompressed shadow file (e.g. js/pexui/*/index.js)
            # that would otherwise take precedence over index.js.gz in WS fs.read.
            for rel, _ in todo:
                if rel.endswith(".gz"):
                    plain = rel[:-3]
                    if plain and plain not in files and not is_asset(rel):
                        st, _ = http.request(f"/api/fs/{plain}", method="DELETE", check=False)
                        if 200 <= st < 300:
                            log(f"  DELETE stale shadow {plain} -> {st}")
        elif need_manifest and manifest_bytes is not None:
            put(http, MANIFEST_PATH, manifest_bytes, log=log)
    finally:
        if owned:
            http.close()


def upload_swd(base: str, files: Mapping[str, FileData]) -> None:
    total_bytes = sum(_file_size(v) for v in files.values())
    print(f"uploading {len(files)} files ({total_bytes} B) over SWD via {base}")
    dirs: set[str] = set()
    for rel in files:
        parts = rel.split("/")[:-1]
        for i in range(1, len(parts) + 1):
            dirs.add("/".join(parts[:i]))
    for d in sorted(dirs, key=lambda s: (s.count("/"), s)):
        swd_op(base, "swd.lfs", {"action": "mkdir", "path": d})
    for rel, val in files.items():
        data = _read_bytes(val)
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


def sync(
    base_or_http: str | BoardHttp,
    files: Mapping[str, FileData],
    *,
    log: LogFn = _default_log,
) -> tuple[list[str], dict[str, int]]:
    http, owned = _as_http(base_or_http)
    try:
        remote = remote_gz_files(http)
        stale = [rel for rel in remote if rel not in files and rel != MANIFEST_PATH]
        deleted: list[str] = []
        if not stale:
            log("sync: nothing stale on device")
            return deleted, remote
        log(f"sync: deleting {len(stale)} stale file(s)")
        for rel in sorted(stale):
            status, body = http.request(f"/api/fs/{rel}", method="DELETE")
            log(f"  DELETE {rel} -> {status} {body.decode('utf-8', 'replace')}")
            remote.pop(rel, None)
            deleted.append(rel)
        return deleted, remote
    finally:
        if owned:
            http.close()


def sync_swd(base: str, files: Mapping[str, FileData]) -> None:
    remote = remote_files_swd(base, gz_only=True)
    stale = [rel for rel in remote if rel not in files and rel != MANIFEST_PATH]
    if not stale:
        print("sync: nothing stale on target")
        return
    print(f"sync: deleting {len(stale)} stale file(s) over SWD")
    for rel in sorted(stale):
        swd_op(base, "swd.lfs", {"action": "rm", "path": rel})
        print(f"  RM {rel} -> ok")


def list_remote(base_or_http: str | BoardHttp, *, log: LogFn = _default_log) -> None:
    remote = remote_gz_files(base_or_http)
    total = 0
    for rel in sorted(remote):
        size = remote[rel]
        total += size
        log(f"  {rel} {size}")
    log(f"  {len(remote)} files, {total} bytes")


def list_remote_swd(base: str) -> None:
    remote = remote_files_swd(base, gz_only=False)
    total = 0
    for rel in sorted(remote):
        size = remote[rel]
        total += size
        print(f"  {rel} {size}")
    print(f"  {len(remote)} files, {total} bytes")


def deploy_http_board(
    base: str,
    files: Mapping[str, FileData],
    *,
    do_sync: bool = False,
    no_assets: bool = False,
    force: bool = False,
    no_tar: bool = False,
    do_list: bool = False,
    log: LogFn = _default_log,
) -> None:
    with BoardHttp(base) as http:
        if do_list:
            list_remote(http, log=log)
            return
        deleted: list[str] = []
        remote_cache: dict[str, int] | None = None
        if do_sync and not no_assets:
            deleted, remote_cache = sync(http, files, log=log)
        if files or deleted:
            upload(
                http,
                files,
                force=force,
                no_tar=no_tar,
                no_assets=no_assets,
                do_sync=do_sync,
                deleted=deleted,
                remote_cache=remote_cache,
                log=log,
            )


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
        if not name or name == MANIFEST_PATH:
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

        files: dict[str, FileData] = {}
        if not args.no_assets:
            files.update(local_gz_files(args.src))
        files.update(extra_files(args.file))
        files.update(gzip_files(args.gzip_file))

        remote = {} if (args.force and not args.sync) else await _smp_remote_gz_files(od, tr)
        if args.sync and not args.no_assets:
            stale = [rel for rel in remote if rel not in files and rel != MANIFEST_PATH]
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
                data = _read_bytes(files[rel])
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


def _host_label(base: str) -> str:
    parsed = urllib.parse.urlsplit(base)
    return parsed.netloc or base


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, default=DIST, help="local packed dir (default web-dist/)")
    ap.add_argument("--base", action="append", default=None,
                    help=f"device HTTP base URL; repeatable for concurrent multi-board deploy (default {DEFAULT_BASE})")
    ap.add_argument("--ws", help="upload via WebSocket JSON-RPC smp.call on host[:port] (no HTTP /api/fs needed)")
    ap.add_argument("--node", help="optional mDNS peer name to forward through --ws (e.g. a LAN board behind a WireGuard gateway)")
    ap.add_argument("--ble", help="upload via BLE MCUmgr SMP (MAC address or device name)")
    ap.add_argument("--serial", help="upload via USB CDC-ACM / UART serial SMP (e.g. /dev/ttyACM0)")
    ap.add_argument("--baud", type=int, default=115200, help="serial baud rate (default 115200)")
    ap.add_argument("--sync", action="store_true",
                    help="also DELETE the device's web-app .gz files (index/pack/features.json, p/, js/, css/; "
                         "never js/ext/, js/pexui/, cfg/, pex/, .btgw-assets.json or anything else) that are not in --src")
    ap.add_argument("--force", action="store_true", help="upload every file, even those already the same on the device")
    ap.add_argument("--no-tar", action="store_true", help="force per-file keep-alive PUT instead of POST /api/fs/tar")
    ap.add_argument("--list", action="store_true", help="list files already on the device and exit")
    ap.add_argument("--file", action="append", default=[], metavar="SRC:DST",
                    help="extra raw file to upload (SRC:DST, or SRC using basename)")
    ap.add_argument("--gzip-file", action="append", default=[], metavar="LOCAL:REMOTE",
                    help="local file to gzip deterministically (mtime=0, level 9) and upload to REMOTE[.gz]")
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
    args = ap.parse_args(argv)

    if args.ws or args.ble or args.serial:
        return asyncio.run(_run_smp(args))

    bases = [b.rstrip("/") for b in (args.base or [DEFAULT_BASE])]
    if args.swd:
        if len(bases) > 1:
            raise SystemExit("--swd supports only a single --base")
        base = bases[0]
        swd_ensure_mounted(base, args)
        try:
            if args.list:
                list_remote_swd(base)
                return 0
            files: dict[str, FileData] = {}
            if not args.no_assets:
                files.update(local_gz_files(args.src))
            files.update(extra_files(args.file))
            files.update(gzip_files(args.gzip_file))
            if files:
                upload_swd(base, files)
            if args.sync and not args.no_assets:
                sync_swd(base, files)
        finally:
            swd_op(base, "swd.lfs", {"action": "unmount"})
        return 0

    files_http: dict[str, bytes] = {}
    if not args.list:
        raw_files: dict[str, FileData] = {}
        if not args.no_assets:
            raw_files.update(local_gz_files(args.src))
        raw_files.update(extra_files(args.file))
        raw_files.update(gzip_files(args.gzip_file))
        # Materialize once so multi-board deploys don't re-read files per thread.
        files_http = {rel: _read_bytes(val) for rel, val in raw_files.items()}

    if len(bases) == 1:
        deploy_http_board(
            bases[0],
            files_http,
            do_sync=args.sync,
            no_assets=args.no_assets,
            force=args.force,
            no_tar=args.no_tar,
            do_list=args.list,
            log=_default_log,
        )
        return 0

    errors: list[tuple[str, BaseException]] = []

    def _worker(base: str) -> None:
        log = _prefixed_log(_host_label(base))
        deploy_http_board(
            base,
            files_http,
            do_sync=args.sync,
            no_assets=args.no_assets,
            force=args.force,
            no_tar=args.no_tar,
            do_list=args.list,
            log=log,
        )

    with concurrent.futures.ThreadPoolExecutor(max_workers=len(bases)) as pool:
        futs = {pool.submit(_worker, b): b for b in bases}
        for fut in concurrent.futures.as_completed(futs):
            b = futs[fut]
            try:
                fut.result()
            except BaseException as exc:
                errors.append((b, exc))
                _prefixed_log(_host_label(b))(f"ERROR: {exc}")

    if errors:
        raise SystemExit(1)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
