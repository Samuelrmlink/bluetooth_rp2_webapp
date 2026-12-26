#!/usr/bin/env python3
"""Unit tests for tools/upload_fw_assets.py using real in-process HTTP/1.1 servers."""
from __future__ import annotations

import contextlib
import gzip
import hashlib
import http.server
import io
import json
import struct
import sys
import tarfile
import tempfile
import threading
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import upload_fw_assets as ufa  # noqa: E402


class MockBoardServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, *, tar_status: int | None = None) -> None:
        self.files: dict[str, bytes] = {}
        self.requests: list[tuple[str, str]] = []
        self.tar_batches: list[list[str]] = []
        self.tar_status: int | None = tar_status
        self.connections: int = 0
        self.drop_next_keepalive: bool = False
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", 0), MockBoardHandler)

    @property
    def base_url(self) -> str:
        host, port = self.server_address
        return f"http://{host}:{port}"

    def clear_log(self) -> None:
        with self.lock:
            self.requests.clear()
            self.tar_batches.clear()


class MockBoardHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: MockBoardServer

    def log_message(self, format: str, *args) -> None:  # noqa: A002
        return

    def setup(self) -> None:
        super().setup()
        with self.server.lock:
            self.server.connections += 1
        self._handled_on_conn = 0

    def _read_body(self) -> bytes:
        length = int(self.headers.get("Content-Length", "0") or "0")
        return self.rfile.read(length) if length > 0 else b""

    def _send(self, code: int, body: bytes = b"", content_type: str = "application/json") -> None:
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.wfile.flush()

    def _maybe_drop(self) -> bool:
        with self.server.lock:
            if self._handled_on_conn > 0 and self.server.drop_next_keepalive:
                self.server.drop_next_keepalive = False
                self.close_connection = True
                return True
        return False

    def _list_dir(self, dir_rel: str) -> list[dict] | None:
        prefix = f"{dir_rel}/" if dir_rel else ""
        dirs: set[str] = set()
        entries: dict[str, dict] = {}
        found_dir = dir_rel == ""
        with self.server.lock:
            for path, data in self.server.files.items():
                if not path.startswith(prefix):
                    continue
                found_dir = True
                rest = path[len(prefix):]
                if "/" in rest:
                    sub = rest.split("/", 1)[0]
                    dirs.add(sub)
                else:
                    entries[rest] = {"name": rest, "dir": False, "size": len(data)}
        if not found_dir:
            return None
        for d in sorted(dirs):
            entries[d] = {"name": d, "dir": True, "size": 0}
        return [entries[k] for k in sorted(entries)]

    def do_GET(self) -> None:
        if self._maybe_drop():
            return
        self._handled_on_conn += 1
        with self.server.lock:
            self.server.requests.append(("GET", self.path))
        if not self.path.startswith("/api/fs/"):
            self._send(404, b"not found", "text/plain")
            return
        rel = self.path[len("/api/fs/"):]
        if rel == "" or rel.endswith("/"):
            dir_rel = rel.rstrip("/")
            listing = self._list_dir(dir_rel)
            if listing is None:
                self._send(404, b"no such dir", "text/plain")
                return
            self._send(200, json.dumps({"files": listing}).encode("utf-8"))
            return
        with self.server.lock:
            data = self.server.files.get(rel)
        if data is None:
            self._send(404, b"not found", "text/plain")
            return
        self._send(200, data, "application/octet-stream")

    def do_PUT(self) -> None:
        body = self._read_body()
        if self._maybe_drop():
            return
        self._handled_on_conn += 1
        with self.server.lock:
            self.server.requests.append(("PUT", self.path))
        if not self.path.startswith("/api/fs/"):
            self._send(404, b"not found", "text/plain")
            return
        rel = self.path[len("/api/fs/"):]
        with self.server.lock:
            self.server.files[rel] = body
        self._send(200, json.dumps({"ok": True, "size": len(body)}).encode("utf-8"))

    def do_DELETE(self) -> None:
        self._read_body()
        if self._maybe_drop():
            return
        self._handled_on_conn += 1
        with self.server.lock:
            self.server.requests.append(("DELETE", self.path))
        if not self.path.startswith("/api/fs/"):
            self._send(404, b"not found", "text/plain")
            return
        rel = self.path[len("/api/fs/"):]
        with self.server.lock:
            existed = self.server.files.pop(rel, None) is not None
        if not existed:
            self._send(404, b"not found", "text/plain")
            return
        self._send(200, json.dumps({"ok": True}).encode("utf-8"))

    def do_POST(self) -> None:
        body = self._read_body()
        if self._maybe_drop():
            return
        self._handled_on_conn += 1
        with self.server.lock:
            self.server.requests.append(("POST", self.path))
            tar_status = self.server.tar_status
        if self.path != "/api/fs/tar":
            self._send(404, b"not found", "text/plain")
            return
        if tar_status is not None:
            self._send(tar_status, b"unsupported", "text/plain")
            return
        # Validate standard ustar header magic on the first 512-byte block
        if len(body) >= 512 and body[257:263] not in (b"ustar\x00", b"ustar "):
            self._send(400, b"not ustar", "text/plain")
            return
        names: list[str] = []
        extracted: list[tuple[str, bytes]] = []
        with tarfile.open(fileobj=io.BytesIO(body), mode="r:") as tf:
            for member in tf.getmembers():
                names.append(member.name)
                f = tf.extractfile(member)
                extracted.append((member.name, f.read() if f else b""))
        with self.server.lock:
            for name, data in extracted:
                self.server.files[name] = data
            self.server.tar_batches.append(names)
        self._send(200, json.dumps({"ok": True, "files": len(names)}).encode("utf-8"))


@contextlib.contextmanager
def start_mock_board(*, tar_status: int | None = None):
    srv = MockBoardServer(tar_status=tar_status)
    th = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True)
    th.start()
    try:
        yield srv
    finally:
        srv.shutdown()
        srv.server_close()
        th.join(timeout=2.0)


def _write_dist(root: Path, files: dict[str, bytes]) -> Path:
    for rel, raw in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(gzip.compress(raw, compresslevel=9, mtime=0))
    return root


class UploadFwAssetsTests(unittest.TestCase):
    def _run_main(self, argv: list[str]) -> tuple[int, str]:
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = ufa.main(argv)
        return rc, buf.getvalue()

    def test_first_deploy_tar_order_and_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            dist = _write_dist(Path(td), {
                "index.html.gz": b"<html>v1</html>",
                "p/app.aaa.js.gz": b"console.log('app');",
                "css/style.css.gz": b"body{color:red}",
                "pack.json.gz": b'{"v":1}',
            })
            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url])
            self.assertEqual(rc, 0)

            # Exactly 1 POST /api/fs/tar
            tar_posts = [r for r in srv.requests if r == ("POST", "/api/fs/tar")]
            self.assertEqual(len(tar_posts), 1)
            self.assertEqual(len(srv.tar_batches), 1)

            order = srv.tar_batches[0]
            self.assertEqual(order[-1], ufa.MANIFEST_PATH)
            self.assertEqual(order[-2], "index.html.gz")
            self.assertLess(order.index("p/app.aaa.js.gz"), order.index("index.html.gz"))
            self.assertLess(order.index("css/style.css.gz"), order.index("index.html.gz"))
            self.assertLess(order.index("pack.json.gz"), order.index("index.html.gz"))

            # Manifest written with accurate SHA-256 hashes
            self.assertIn(ufa.MANIFEST_PATH, srv.files)
            manifest = json.loads(srv.files[ufa.MANIFEST_PATH].decode("utf-8"))
            self.assertEqual(manifest["v"], 1)
            for rel in ("index.html.gz", "p/app.aaa.js.gz", "css/style.css.gz", "pack.json.gz"):
                expected = (dist / rel).read_bytes()
                self.assertEqual(srv.files[rel], expected)
                self.assertEqual(manifest["files"][rel], hashlib.sha256(expected).hexdigest())

    def test_incremental_deploy_one_changed_file_zero_extra_gets(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            dist = _write_dist(Path(td), {
                "index.html.gz": b"<html>v1</html>",
                "p/app.aaa.js.gz": b"console.log('v1');",
                "css/style.css.gz": b"body{color:red}",
                "js/util.js.gz": b"export const x = 1;",
            })
            self._run_main(["--src", str(dist), "--base", srv.base_url])
            srv.clear_log()

            # Modify ONLY 1 file
            (dist / "p/app.aaa.js.gz").write_bytes(gzip.compress(b"console.log('v2');", compresslevel=9, mtime=0))

            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url])
            self.assertEqual(rc, 0)

            # Strictly ONLY 1 GET (.btgw-assets.json) + 1 POST (/api/fs/tar), 0 GETs of unchanged files
            self.assertEqual(
                srv.requests,
                [
                    ("GET", f"/api/fs/{ufa.MANIFEST_PATH}"),
                    ("POST", "/api/fs/tar"),
                ],
            )
            self.assertEqual(srv.tar_batches, [["p/app.aaa.js.gz", ufa.MANIFEST_PATH]])
            self.assertEqual(
                srv.files["p/app.aaa.js.gz"],
                (dist / "p/app.aaa.js.gz").read_bytes(),
            )

            # Third deploy with 0 changes: ONLY 1 GET (.btgw-assets.json), 0 writes
            srv.clear_log()
            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url])
            self.assertEqual(rc, 0)
            self.assertEqual(srv.requests, [("GET", f"/api/fs/{ufa.MANIFEST_PATH}")])

    def test_gzip_file_deterministic_and_skips_second_run(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            root = Path(td)
            dist = _write_dist(root / "dist", {
                "index.html.gz": b"<html>main</html>",
                "p/core.js.gz": b"core()",
            })
            # Initial asset deploy so we also verify --no-assets preserves manifest entries
            self._run_main(["--src", str(dist), "--base", srv.base_url])
            srv.clear_log()

            raw_js = root / "anker_ui.js"
            raw_payload = b"export function render() { return 42; }\n" * 20
            raw_js.write_bytes(raw_payload)

            # Upload via --gzip-file (without .gz suffix on remote)
            rc, _ = self._run_main([
                "--base", srv.base_url,
                "--no-assets",
                "--gzip-file", f"{raw_js}:js/pexui/anker/index.js",
            ])
            self.assertEqual(rc, 0)

            remote_path = "js/pexui/anker/index.js.gz"
            self.assertIn(remote_path, srv.files)
            uploaded = srv.files[remote_path]
            # Verify gzip header mtime == 0 (bytes 4..8 little-endian uint32)
            mtime = struct.unpack("<I", uploaded[4:8])[0]
            self.assertEqual(mtime, 0)
            self.assertEqual(gzip.decompress(uploaded), raw_payload)
            self.assertEqual(uploaded, gzip.compress(raw_payload, compresslevel=9, mtime=0))

            # Manifest preserved untouched web-dist entries AND added the gzipped file
            manifest = json.loads(srv.files[ufa.MANIFEST_PATH].decode("utf-8"))
            self.assertIn("index.html.gz", manifest["files"])
            self.assertIn("p/core.js.gz", manifest["files"])
            self.assertEqual(
                manifest["files"][remote_path],
                hashlib.sha256(uploaded).hexdigest(),
            )

            # Second run with same file (even after touching mtime on disk) skips with 0 writes!
            srv.clear_log()
            raw_js.write_bytes(raw_payload)
            rc, out = self._run_main([
                "--base", srv.base_url,
                "--no-assets",
                "--gzip-file", f"{raw_js}:js/pexui/anker/index.js",
            ])
            self.assertEqual(rc, 0)
            self.assertIn(f"same {remote_path}", out)
            self.assertEqual(srv.requests, [("GET", f"/api/fs/{ufa.MANIFEST_PATH}")])

            # Also check --gzip-file when REMOTE already ends with .gz (no double .gz.gz)
            srv.clear_log()
            rc, _ = self._run_main([
                "--base", srv.base_url,
                "--no-assets",
                "--gzip-file", f"{raw_js}:js/pexui/anker/index.js.gz",
            ])
            self.assertEqual(rc, 0)
            self.assertNotIn("js/pexui/anker/index.js.gz.gz", srv.files)
            self.assertEqual(srv.requests, [("GET", f"/api/fs/{ufa.MANIFEST_PATH}")])

    def test_tar_fallback_to_keepalive_put_on_404_and_405(self) -> None:
        for status_code in (404, 405, 501):
            with self.subTest(tar_status=status_code):
                with tempfile.TemporaryDirectory() as td, start_mock_board(tar_status=status_code) as srv:
                    dist = _write_dist(Path(td), {
                        "index.html.gz": b"<html>fb</html>",
                        "p/chunk.js.gz": b"chunk()",
                    })
                    rc, out = self._run_main(["--src", str(dist), "--base", srv.base_url])
                    self.assertEqual(rc, 0)
                    self.assertIn(
                        f"tar upload unsupported (HTTP {status_code}), falling back to keep-alive PUT",
                        out,
                    )

                    # Verify PUT order: pack first, index.html.gz next, manifest last
                    puts = [path for method, path in srv.requests if method == "PUT"]
                    self.assertEqual(
                        puts,
                        [
                            "/api/fs/p/chunk.js.gz",
                            "/api/fs/index.html.gz",
                            f"/api/fs/{ufa.MANIFEST_PATH}",
                        ],
                    )
                    # All requests reused ONE persistent HTTP/1.1 keep-alive TCP connection!
                    self.assertEqual(srv.connections, 1)
                    self.assertIn(ufa.MANIFEST_PATH, srv.files)

    def test_no_tar_flag_skips_tar_endpoint(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            dist = _write_dist(Path(td), {
                "index.html.gz": b"<html>notar</html>",
                "p/a.js.gz": b"a()",
            })
            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url, "--no-tar"])
            self.assertEqual(rc, 0)
            self.assertFalse(any(p == "/api/fs/tar" for _, p in srv.requests))
            puts = [path for method, path in srv.requests if method == "PUT"]
            self.assertEqual(
                puts,
                [
                    "/api/fs/p/a.js.gz",
                    "/api/fs/index.html.gz",
                    f"/api/fs/{ufa.MANIFEST_PATH}",
                ],
            )
            self.assertEqual(srv.connections, 1)

    def test_multi_board_concurrent_deploy(self) -> None:
        with (
            tempfile.TemporaryDirectory() as td,
            start_mock_board() as srv1,
            start_mock_board() as srv2,
        ):
            root = Path(td)
            dist = _write_dist(root / "dist", {
                "index.html.gz": b"<html>multi</html>",
                "p/bundle.js.gz": b"bundle()",
            })
            pex = root / "anker.c5.pex"
            pex.write_bytes(b"\x7fPEX" + b"\x01" * 64)

            rc, out = self._run_main([
                "--src", str(dist),
                "--file", f"{pex}:pex/anker.c5.pex",
                "--base", srv1.base_url,
                "--base", srv2.base_url,
            ])
            self.assertEqual(rc, 0)

            label1 = ufa._host_label(srv1.base_url)
            label2 = ufa._host_label(srv2.base_url)
            self.assertIn(f"[{label1}]", out)
            self.assertIn(f"[{label2}]", out)

            for srv in (srv1, srv2):
                self.assertEqual(srv.files["index.html.gz"], (dist / "index.html.gz").read_bytes())
                self.assertEqual(srv.files["p/bundle.js.gz"], (dist / "p/bundle.js.gz").read_bytes())
                self.assertEqual(srv.files["pex/anker.c5.pex"], pex.read_bytes())
                self.assertIn(ufa.MANIFEST_PATH, srv.files)

    def test_sync_deletes_stale_gz_and_preserves_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            dist = _write_dist(Path(td), {
                "index.html.gz": b"<html>v1</html>",
                "p/keep.js.gz": b"keep()",
                "p/stale.js.gz": b"stale()",
            })
            # Initial deploy writes all 3 files + .btgw-assets.json
            self._run_main(["--src", str(dist), "--base", srv.base_url])
            # Also seed non-asset files that must never be touched by --sync
            srv.files["pex/usb_meter.m33.pex"] = b"pex-bin"
            srv.files["js/pexui/usb/index.js.gz"] = b"pexui-gz"
            srv.files["cfg/wifi.json"] = b'{"ssid":"lab"}'

            # Remove p/stale.js.gz locally and deploy with --sync
            (dist / "p/stale.js.gz").unlink()
            srv.clear_log()

            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url, "--sync"])
            self.assertEqual(rc, 0)

            # Stale asset deleted; manifest + kept assets + non-assets preserved!
            self.assertNotIn("p/stale.js.gz", srv.files)
            self.assertIn("p/keep.js.gz", srv.files)
            self.assertIn("index.html.gz", srv.files)
            self.assertIn(ufa.MANIFEST_PATH, srv.files)
            self.assertIn("pex/usb_meter.m33.pex", srv.files)
            self.assertIn("js/pexui/usb/index.js.gz", srv.files)
            self.assertIn("cfg/wifi.json", srv.files)

            # Ensure DELETE was NEVER called on .btgw-assets.json
            deletes = [path for method, path in srv.requests if method == "DELETE"]
            self.assertEqual(deletes, ["/api/fs/p/stale.js.gz"])

            # Manifest updated to drop deleted stale file
            manifest = json.loads(srv.files[ufa.MANIFEST_PATH].decode("utf-8"))
            self.assertNotIn("p/stale.js.gz", manifest["files"])
            self.assertIn("p/keep.js.gz", manifest["files"])
            self.assertIn("index.html.gz", manifest["files"])

    def test_first_deploy_without_manifest_uses_size_then_get_fallback(self) -> None:
        with tempfile.TemporaryDirectory() as td, start_mock_board() as srv:
            dist = _write_dist(Path(td), {
                "index.html.gz": b"<html>v1</html>",
                "p/same.js.gz": b"unchanged-content",
                "p/diff_size.js.gz": b"brand-new-longer-content",
            })
            # Pre-seed board without .btgw-assets.json (legacy firmware state)
            srv.files["p/same.js.gz"] = (dist / "p/same.js.gz").read_bytes()
            srv.files["p/diff_size.js.gz"] = b"short"

            rc, _ = self._run_main(["--src", str(dist), "--base", srv.base_url])
            self.assertEqual(rc, 0)

            # Only p/same.js.gz matched size so ONLY it should be GET-verified;
            # p/diff_size.js.gz and index.html.gz should NOT be GET-fetched.
            file_gets = [p for m, p in srv.requests if m == "GET" and p.endswith(".gz")]
            self.assertEqual(file_gets, ["/api/fs/p/same.js.gz"])
            # Tar uploads only the missing/changed files + newly created manifest
            self.assertEqual(
                srv.tar_batches,
                [["p/diff_size.js.gz", "index.html.gz", ufa.MANIFEST_PATH]],
            )
            self.assertIn(ufa.MANIFEST_PATH, srv.files)

    def test_keepalive_reconnects_on_remote_disconnected(self) -> None:
        with start_mock_board() as srv:
            srv.files["a.txt"] = b"hello"
            srv.files["b.txt"] = b"world"
            with ufa.BoardHttp(srv.base_url) as http:
                st1, b1 = http.request("/api/fs/a.txt")
                self.assertEqual((st1, b1), (200, b"hello"))
                # Force the server to drop the keep-alive socket on the next request
                srv.drop_next_keepalive = True
                st2, b2 = http.request("/api/fs/b.txt")
                self.assertEqual((st2, b2), (200, b"world"))
                # Reconnected cleanly (2 TCP connections total)
                self.assertEqual(srv.connections, 2)


if __name__ == "__main__":
    unittest.main()
