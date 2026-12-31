#!/usr/bin/env python3
"""BTGW-OTA v1 (.ota.tar) Packer, Verifier, Mode-C Splitter, Deployer & Factory Builder.

Implements Phase 1 & Phase 4 of docs/OTA_PACKAGE_SPEC.md:
  - pack    : Build canonical-ordered uncompressed POSIX ustar `.ota.tar`
              (and optional MCUboot v1 `.ota.mcuboot.bin`) and cache full
              releases in `~/.cache/btgw/ota-releases/`.
  - diff-tar: Diff two full `.ota.tar` archives completely in memory into a
              compact signed delta `.ota.tar` (FW, web assets, binary PEX).
  - inspect : Inspect `.ota.tar` or `.ota.mcuboot.bin` manifest, members, and steps.
  - verify  : Validate canonical member order, manifest schema/size, ECDSA P-256
              signature, member sizes/SHA-256, firmware inner sig, and optional
              offline BTGD delta reconstruction against base assets/firmware/tar.
  - split   : Mode C splitter — split a `.ota.tar` into N valid chained stages
              sized under a `--max-lfs-free` LittleFS budget.
  - deploy  : Single-command uploader & progress monitor (`--host` HTTP + WS,
              or `--ws` / `--ble` / `--serial` via tools/ota_delta.py) with
              automatic version-matched delta generation from the PC release cache.
  - factory : Single-file factory provisioning image builder:
              * Exact LittleFS image via compiled tools/mklfs_host.c (linked
                directly against src/fs/littlefs/lfs.c) + ota/last_completed.json
              * Optional pre-populated PEX XIP partition image (or --pex-bin)
              * RP2350 / RP2040 pure-Python absolute-addressed .uf2 (no picotool
                required; verifies non-TBYB firmware)
              * ESP32 merged factory .bin @ 0x0 + flasher_args.json
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import http.client
import json
import os
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zlib
from typing import Any, Optional

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
sys.path.insert(0, str(TOOLS_DIR))

import ota_delta  # noqa: E402
import ota_sign  # noqa: E402

# ---------------------------------------------------------------------------
# Specification constants (docs/OTA_PACKAGE_SPEC.md)
# ---------------------------------------------------------------------------

SCHEMA_VERSION = "btgw.ota.v1"
COMPLETED_SCHEMA = "btgw.ota.completed.v1"
CACHE_INDEX_SCHEMA = "btgw.ota.cache.v1"
MAX_MANIFEST_BYTES = 8192
MANIFEST_SIG_BYTES = 64
MAX_TAR_PATH = 127
MAX_PKG_ID_LEN = 48
MAX_STEPS = 32
SIG_LEN = 64
LFS_BLOCK_SIZE = 4096

PKG_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,48}$")

DEFAULT_KEY_PATH = pathlib.Path(
    os.environ.get("BTGW_OTA_KEY", os.path.expanduser("~/.config/btgw/ota-signing.pem"))
)
DEFAULT_PUBKEY_HEADER = REPO_ROOT / "src" / "ota" / "ota_pubkey.h"
DEFAULT_TAR_CACHE_DIR = pathlib.Path(
    os.environ.get("BTGW_OTA_TAR_CACHE", os.path.expanduser("~/.cache/btgw/ota-releases"))
)

# P-256 uncompressed SubjectPublicKeyInfo DER header (27 bytes before 64-byte X||Y)
P256_SPKI_PREFIX = bytes.fromhex(
    "3059301306072a8648ce3d020106082a8648ce3d03010703420004"
)

# Canonical member ordering (Section 2.1)
CANONICAL_RANKS = {
    "manifest.json": 0,
    "manifest.sig": 1,
    "cfg/": 2,
    "assets/": 3,
    "pex/": 4,
    "coproc/": 5,
    "fw/": 6,
}

# Step operation rules (Section 4.2)
OP_RULES: dict[str, dict[str, Any]] = {
    "cfg_put": {
        "phases": {"pre_reboot", "post_confirm"},
        "encodings": {"raw", "btgd"},
        "needs_file": True,
        "file_prefix": "cfg/",
    },
    "file_put": {
        "phases": {"pre_reboot", "post_confirm"},
        "encodings": {"raw"},
        "needs_file": True,
        "file_prefix": "assets/",
    },
    "file_delta": {
        "phases": {"post_confirm"},
        "encodings": {"btgd"},
        "needs_file": True,
        "file_prefix": "assets/",
    },
    "file_delete": {
        "phases": {"post_confirm"},
        "encodings": set(),
        "needs_file": False,
        "file_prefix": "",
    },
    "pex_install": {
        "phases": {"post_confirm"},
        "encodings": {"raw", "btgd"},
        "needs_file": True,
        "file_prefix": "pex/",
    },
    "pex_uninstall": {
        "phases": {"post_confirm"},
        "encodings": set(),
        "needs_file": False,
        "file_prefix": "",
    },
    "coproc_flash": {
        "phases": {"pre_confirm", "post_confirm"},
        "encodings": {"raw", "zlib"},
        "needs_file": True,
        "file_prefix": "coproc/",
    },
    "fw_flash": {
        "phases": {"flash_slot"},
        "encodings": {"raw", "btgd"},
        "needs_file": True,
        "file_prefix": "fw/",
    },
}

COPROC_TARGETS = {"esp32c6", "cyw43439"}

# UF2 constants
UF2_MAGIC0 = 0x0A324655
UF2_MAGIC1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30
UF2_FLAG_FAMILY = 0x00002000
UF2_FAMILY_RP2040 = 0xE48BFF56
UF2_FAMILY_ABSOLUTE = 0xE48BFF57
UF2_FAMILY_CYW43 = 0xE48BFF55
XIP_BASE = 0x10000000

# RP2350 PICOBIN constants
PICOBIN_BLOCK_MARKER_START = 0xFFFFDED3
PICOBIN_BLOCK_MARKER_END = 0xAB123579
PICOBIN_ITEM_PARTITION_TABLE = 0x0A
PICOBIN_ITEM_1BS_IMAGE_TYPE = 0x42
PICOBIN_ITEM_1BS_HASH_DEF = 0x47
PICOBIN_ITEM_1BS_VERSION = 0x48
PICOBIN_ITEM_1BS_HASH_VALUE = 0x4B
PICOBIN_ITEM_LAST = 0xFF
PICOBIN_IMAGE_TYPE_TBYB_BIT = 0x8000

# PEX XIP constants (pex/runtime/pex_xip.c, pex/sdk/include/pex.h)
PEX_MAGIC = 0x1A584550
PEX_HEADER_SIZE = 92
PEX_F_PIC = 1 << 0
PEX_SEC_META = 4
PEX_SEC_SIG = 0xF0
PEX_TARGET_RV32IMAC_C5 = 0x0103
PEX_TARGET_RV32IMAC_C6 = 0x0104
PEX_RAM_ONLY_TARGETS = {PEX_TARGET_RV32IMAC_C5, PEX_TARGET_RV32IMAC_C6}
PEX_IX_MAGIC = 0x31495850  # "PXI1"
PEX_IX_MAX = 32
PEX_IX_HDR_SIZE = 64
PEX_IX_ENT_SIZE = 88
PEX_IX_BYTES = ((PEX_IX_HDR_SIZE + PEX_IX_MAX * PEX_IX_ENT_SIZE + 255) & ~255)  # 3072


# ---------------------------------------------------------------------------
# Helpers: paths, SHA-256, sizes, canonical ordering
# ---------------------------------------------------------------------------

def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_size_str(v: Any) -> int:
    if isinstance(v, int):
        return v
    s = str(v).strip()
    if s.endswith(("K", "k")):
        return int(s[:-1], 0) * 1024
    if s.endswith(("M", "m")):
        return int(s[:-1], 0) * 1024 * 1024
    return int(s, 0)


def validate_tar_path(path: str) -> None:
    if not path:
        raise ValueError("empty tar member path")
    raw = path.encode("utf-8")
    if len(raw) > MAX_TAR_PATH:
        raise ValueError(f"tar path exceeds {MAX_TAR_PATH} bytes: {path!r}")
    if path.startswith("/"):
        raise ValueError(f"tar path must be relative (no leading '/'): {path!r}")
    if "\\" in path:
        raise ValueError(f"tar path must use POSIX '/' separators: {path!r}")
    for ch in raw:
        if ch < 0x20 or ch == 0x7F:
            raise ValueError(f"control character in tar path: {path!r}")
    for seg in path.split("/"):
        if seg in ("", ".", ".."):
            raise ValueError(f"unsafe segment {seg!r} in tar path: {path!r}")


def member_rank(path: str) -> int:
    if path == "manifest.json":
        return 0
    if path == "manifest.sig":
        return 1
    for prefix, rank in (
        ("cfg/", 2),
        ("assets/", 3),
        ("pex/", 4),
        ("coproc/", 5),
        ("fw/", 6),
    ):
        if path.startswith(prefix):
            return rank
    raise ValueError(f"member path outside canonical BTGW-OTA namespaces: {path!r}")


def sanitize_step_id(prefix: str, rel: str, used: set[str]) -> str:
    base = re.sub(r"[^A-Za-z0-9._-]+", "-", f"{prefix}-{rel}".strip("-"))[:40]
    if not base:
        base = prefix
    cand = base
    n = 2
    while cand in used:
        suffix = f"-{n}"
        cand = base[: 44 - len(suffix)] + suffix
        n += 1
    used.add(cand)
    return cand


def make_pkg_id(board: str, version: str, prefix_date: Optional[str] = None) -> str:
    date_s = prefix_date or datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d")
    b = re.sub(r"[^A-Za-z0-9._-]+", "-", board or "btgw").strip("-")
    v = re.sub(r"[^A-Za-z0-9._-]+", "-", version or "0.0.0").strip("-")
    pid = f"{date_s}-{b}-{v}"
    return pid[:MAX_PKG_ID_LEN]


# ---------------------------------------------------------------------------
# Strict POSIX ustar archive writer & reader (matches src/fs/fs_untar.c)
# ---------------------------------------------------------------------------

def _split_ustar_name(path_bytes: bytes) -> tuple[bytes, bytes]:
    if len(path_bytes) <= 100:
        return b"", path_bytes
    # Find a '/' split where prefix <= 155 and name <= 100
    idx = path_bytes.rfind(b"/", 0, 156)
    while idx > 0:
        prefix = path_bytes[:idx]
        name = path_bytes[idx + 1 :]
        if len(prefix) <= 155 and len(name) <= 100:
            return prefix, name
        idx = path_bytes.rfind(b"/", 0, idx)
    raise ValueError(f"cannot split path into ustar prefix+name: {path_bytes!r}")


def make_ustar_header(path: str, size: int, mtime: int = 0) -> bytes:
    validate_tar_path(path)
    if size < 0 or size > 0o77777777777:
        raise ValueError(f"invalid tar member size: {size}")
    prefix, name = _split_ustar_name(path.encode("utf-8"))
    hdr = bytearray(512)
    hdr[0 : len(name)] = name
    hdr[100:108] = b"0000644\x00"
    hdr[108:116] = b"0000000\x00"
    hdr[116:124] = b"0000000\x00"
    hdr[124:136] = f"{size:011o}\x00".encode("ascii")
    hdr[136:148] = f"{mtime:011o}\x00".encode("ascii")
    hdr[148:156] = b"        "
    hdr[156:157] = b"0"
    hdr[257:263] = b"ustar\x00"
    hdr[263:265] = b"00"
    hdr[265:269] = b"root"
    hdr[297:301] = b"root"
    hdr[329:337] = b"0000000\x00"
    hdr[337:345] = b"0000000\x00"
    hdr[345 : 345 + len(prefix)] = prefix
    chksum = sum(hdr)
    hdr[148:156] = f"{chksum:06o}\x00 ".encode("ascii")
    return bytes(hdr)


def build_ustar(members: list[tuple[str, bytes]], mtime: int = 0) -> bytes:
    out = bytearray()
    for path, payload in members:
        out.extend(make_ustar_header(path, len(payload), mtime=mtime))
        out.extend(payload)
        rem = len(payload) % 512
        if rem:
            out.extend(b"\x00" * (512 - rem))
    out.extend(b"\x00" * 1024)
    return bytes(out)


def _parse_octal(field: bytes) -> int:
    s = field.strip(b" \x00")
    if not s:
        return 0
    for b in s:
        if b < ord("0") or b > ord("7"):
            raise ValueError(f"invalid octal field: {field!r}")
    return int(s, 8)


def parse_ustar(data: bytes) -> list[tuple[str, bytes]]:
    """Parse an uncompressed POSIX ustar archive strictly matching src/fs/fs_untar.c."""
    if len(data) < 1024 or (len(data) % 512) != 0:
        raise ValueError(f"invalid tar length ({len(data)} bytes; must be >= 1024 and 512-byte aligned)")
    pos = 0
    zero_blocks = 0
    members: list[tuple[str, bytes]] = []
    n = len(data)
    while pos + 512 <= n:
        hdr = data[pos : pos + 512]
        pos += 512
        if hdr == b"\x00" * 512:
            zero_blocks += 1
            if zero_blocks >= 2:
                return members
            continue
        zero_blocks = 0

        # Verify checksum
        expected_chk = _parse_octal(hdr[148:156])
        calc_chk = sum(hdr[:148]) + (8 * ord(" ")) + sum(hdr[156:])
        if calc_chk != expected_chk:
            raise ValueError(f"bad tar header checksum at offset {pos - 512:#x}")

        magic = hdr[257:263]
        if magic not in (b"ustar\x00", b"ustar "):
            raise ValueError(f"missing POSIX ustar magic at offset {pos - 512 + 257:#x}: {magic!r}")

        typeflag = hdr[156:157]
        size = _parse_octal(hdr[124:136])
        name_raw = hdr[0:100].split(b"\x00", 1)[0]
        prefix_raw = hdr[345:500].split(b"\x00", 1)[0] if magic == b"ustar\x00" else b""
        if prefix_raw:
            full_raw = prefix_raw.rstrip(b"/") + b"/" + name_raw.lstrip(b"/")
        else:
            full_raw = name_raw
        path = full_raw.decode("utf-8")

        padded = (size + 511) & ~511
        if pos + padded > n:
            raise ValueError(f"truncated tar payload for {path!r}")
        payload = data[pos : pos + size]
        pos += padded

        if typeflag == b"5":
            # Directory entry: validate path (strip trailing '/') and skip
            dpath = path.rstrip("/")
            if dpath and dpath != ".":
                validate_tar_path(dpath)
            continue
        if typeflag not in (b"0", b"\x00"):
            raise ValueError(f"unsupported tar entry type {typeflag!r} for {path!r}")

        validate_tar_path(path)
        members.append((path, payload))

    raise ValueError("truncated tar archive (missing two zero EOF blocks)")


def is_mcuboot_wrapped(data: bytes) -> bool:
    return len(data) >= ota_delta.MCUBOOT_HDR_SIZE and struct.unpack_from("<I", data, 0)[0] == ota_delta.MCUBOOT_MAGIC


def unwrap_if_mcuboot(data: bytes) -> tuple[bytes, Optional[dict[str, Any]]]:
    """Return (tar_bytes, mcuboot_info_or_None)."""
    if not is_mcuboot_wrapped(data):
        return data, None
    payload, tlv_sha, ver = ota_delta.unwrap_mcuboot(data)
    if len(payload) < 263 or payload[257:262] != b"ustar":
        raise ValueError("MCUboot payload does not contain a POSIX ustar archive at offset 32+257")
    return payload, {
        "version": f"{ver[0]}.{ver[1]}.{ver[2]}" + (f".{ver[3]}" if ver[3] else ""),
        "tlv_sha256": tlv_sha.hex(),
        "envelope_size": len(data),
        "payload_size": len(payload),
    }


# ---------------------------------------------------------------------------
# Cryptographic signing & verification (ECDSA P-256 raw r||s)
# ---------------------------------------------------------------------------

def raw_sig_to_der(raw_sig: bytes) -> bytes:
    if len(raw_sig) != 64:
        raise ValueError(f"raw ECDSA signature must be 64 bytes, got {len(raw_sig)}")

    def enc_int(b: bytes) -> bytes:
        v = b.lstrip(b"\x00") or b"\x00"
        if v[0] & 0x80:
            v = b"\x00" + v
        return bytes([0x02, len(v)]) + v

    body = enc_int(raw_sig[:32]) + enc_int(raw_sig[32:])
    return bytes([0x30, len(body)]) + body


def sign_digest(digest32: bytes, key_path: str | pathlib.Path) -> bytes:
    if len(digest32) != 32:
        raise ValueError("digest must be 32 bytes")
    kp = pathlib.Path(key_path)
    if not kp.exists():
        raise FileNotFoundError(f"signing private key not found: {kp}")
    with tempfile.NamedTemporaryFile(suffix=".sha", delete=False) as tf:
        tf.write(digest32)
        tname = tf.name
    try:
        der = subprocess.check_output(
            [
                "openssl", "pkeyutl", "-sign",
                "-inkey", str(kp),
                "-in", tname,
                "-pkeyopt", "digest:sha256",
            ],
            stderr=subprocess.PIPE,
        )
    finally:
        if os.path.exists(tname):
            os.unlink(tname)
    return ota_sign.der_to_raw(der)


def sign_bytes(data: bytes, key_path: str | pathlib.Path) -> bytes:
    return sign_digest(hashlib.sha256(data).digest(), key_path)


def load_pubkey_raw(path: str | pathlib.Path) -> bytes:
    """Load 64-byte raw P-256 uncompressed X||Y from ota_pubkey.h, PEM, or raw file."""
    p = pathlib.Path(path)
    raw_file = p.read_bytes()
    if len(raw_file) == 64:
        return raw_file
    if len(raw_file) == 65 and raw_file[0] == 0x04:
        return raw_file[1:]

    text = raw_file.decode("utf-8", errors="ignore")
    if "-----BEGIN" in text:
        # Try public key first, then private key
        for cmd in (
            ["openssl", "pkey", "-pubin", "-in", str(p), "-outform", "DER"],
            ["openssl", "ec", "-in", str(p), "-pubout", "-outform", "DER"],
        ):
            proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            if proc.returncode == 0 and len(proc.stdout) >= 65 and proc.stdout[-65] == 0x04:
                return proc.stdout[-64:]
        raise ValueError(f"failed to extract P-256 public key from PEM: {p}")

    # Parse C header array (src/ota/ota_pubkey.h)
    m = re.search(r"OTA_PUBKEY\s*\[\s*64\s*\]\s*=\s*\{([^}]+)\}", text, re.S)
    if not m:
        raise ValueError(f"could not parse OTA_PUBKEY[64] from {p}")
    hex_bytes = re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))
    if len(hex_bytes) != 64:
        raise ValueError(f"expected 64 hex bytes in {p}, got {len(hex_bytes)}")
    return bytes(int(h, 16) for h in hex_bytes)


def verify_digest_sig(digest32: bytes, raw_sig: bytes, pubkey_raw: bytes) -> bool:
    if len(digest32) != 32 or len(raw_sig) != 64 or len(pubkey_raw) != 64:
        return False
    spki_der = P256_SPKI_PREFIX + pubkey_raw
    sig_der = raw_sig_to_der(raw_sig)
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        pub_f = tdp / "pub.der"
        sig_f = tdp / "sig.der"
        sha_f = tdp / "msg.sha"
        pub_f.write_bytes(spki_der)
        sig_f.write_bytes(sig_der)
        sha_f.write_bytes(digest32)
        proc = subprocess.run(
            [
                "openssl", "pkeyutl", "-verify",
                "-pubin", "-keyform", "DER",
                "-inkey", str(pub_f),
                "-sigfile", str(sig_f),
                "-in", str(sha_f),
                "-pkeyopt", "digest:sha256",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return proc.returncode == 0


def verify_sig(data: bytes, raw_sig: bytes, pubkey_raw: bytes) -> bool:
    return verify_digest_sig(hashlib.sha256(data).digest(), raw_sig, pubkey_raw)


# ---------------------------------------------------------------------------
# Staging budget calculation
# ---------------------------------------------------------------------------

def _lfs_alloc_bytes(size: int) -> int:
    if size <= 0:
        return LFS_BLOCK_SIZE
    return ((size + LFS_BLOCK_SIZE - 1) // LFS_BLOCK_SIZE) * LFS_BLOCK_SIZE


def compute_min_lfs_free_bytes(steps: list[dict[str, Any]]) -> int:
    """Compute exact Mode-B LittleFS headroom needed to stage & apply steps."""
    staged = 0
    peak_tmp = 0
    touches_lfs = False
    for st in steps:
        op = st["op"]
        sz = int(st.get("size", 0))
        if op == "cfg_put":
            touches_lfs = True
            # Existing backup + staged copy
            staged += 2 * _lfs_alloc_bytes(sz)
        elif op == "file_put":
            touches_lfs = True
            staged += _lfs_alloc_bytes(sz)
            peak_tmp = max(peak_tmp, _lfs_alloc_bytes(sz))
        elif op == "file_delta":
            touches_lfs = True
            staged += _lfs_alloc_bytes(sz)
            target_sz = int(st.get("target_size", sz))
            peak_tmp = max(peak_tmp, _lfs_alloc_bytes(target_sz))
        elif op == "pex_install":
            touches_lfs = True
            staged += _lfs_alloc_bytes(sz)
        elif op == "coproc_flash":
            touches_lfs = True
            staged += _lfs_alloc_bytes(sz)
        elif op in ("file_delete", "pex_uninstall"):
            touches_lfs = True
    if not touches_lfs:
        # Still needs 1 block for ota/state.json when fw_flash is present
        return LFS_BLOCK_SIZE if any(s["op"] == "fw_flash" for s in steps) else 0
    # 2 blocks (8192 B) metadata headroom for ota/state.json + staging/backup dirs
    return staged + peak_tmp + 2 * LFS_BLOCK_SIZE


def compute_min_sd_free_bytes(tar_size: int) -> int:
    return ((tar_size + LFS_BLOCK_SIZE - 1) // LFS_BLOCK_SIZE) * LFS_BLOCK_SIZE + 65536


# ---------------------------------------------------------------------------
# Firmware helpers (signing, RP2350 TBYB detection, RP2350 partition table)
# ---------------------------------------------------------------------------

def is_rp2350_tbyb(fw_bytes: bytes) -> bool:
    """Inspect RP2350 PICOBIN block in first 4 KB; True if IMAGE_TYPE TBYB bit is set."""
    limit = min(len(fw_bytes), 4096)
    nwords = limit // 4
    if nwords < 4:
        return False
    words = struct.unpack_from(f"<{nwords}I", fw_bytes, 0)
    for i in range(nwords - 3):
        if words[i] != PICOBIN_BLOCK_MARKER_START:
            continue
        j = i + 1
        while j < nwords - 1:
            h = words[j]
            if (h & 0xFF) == PICOBIN_ITEM_LAST:
                break
            itype = h & 0x7F
            sz = ((h >> 8) & 0xFF) if (h & 0x40) else ((h >> 8) & 0xFFFF)
            if sz == 0:
                break
            if itype == PICOBIN_ITEM_1BS_IMAGE_TYPE:
                img_type = (h >> 16) & 0xFFFF
                return (img_type & PICOBIN_IMAGE_TYPE_TBYB_BIT) != 0
            j += sz
        return False
    return False


def looks_like_rp2350_image(fw_bytes: bytes) -> bool:
    limit = min(len(fw_bytes), 4096)
    nwords = limit // 4
    if nwords < 4:
        return False
    words = struct.unpack_from(f"<{nwords}I", fw_bytes, 0)
    return PICOBIN_BLOCK_MARKER_START in words


def split_signed_firmware(
    path: pathlib.Path,
    *,
    key_path: Optional[pathlib.Path] = None,
    force_signed: bool = False,
    allow_unsigned_raw: bool = False,
) -> tuple[bytes, bytes]:
    """Return (raw_img_bytes, sig64_bytes) for a firmware file.

    If the file ends with `.smp.bin`, `force_signed` is True, or it matches
    `ota_delta.looks_like_signed_release`, treats the last 64 bytes as ECDSA sig.
    Otherwise signs the raw image with `key_path`.
    """
    data = path.read_bytes()
    if len(data) < 64:
        raise ValueError(f"firmware file too small: {path} ({len(data)} bytes)")
    already_signed = (
        force_signed
        or path.name.endswith(".smp.bin")
        or ota_delta.looks_like_signed_release(data)
    )
    if already_signed:
        return data[:-SIG_LEN], data[-SIG_LEN:]
    if key_path is not None and key_path.exists():
        sig = sign_bytes(data, key_path)
        return data, sig
    if allow_unsigned_raw:
        return data, b"\x00" * SIG_LEN
    raise FileNotFoundError(
        f"firmware {path} is unsigned and signing key not found ({key_path}); "
        "pass --key <pem> or provide a pre-signed .smp.bin"
    )


def strip_fw_base_sig(path: pathlib.Path) -> bytes:
    """Load base firmware image bytes (stripping trailing 64-byte signature if present)."""
    data = path.read_bytes()
    if path.name.endswith(".smp.bin") or ota_delta.looks_like_signed_release(data):
        return data[:-SIG_LEN]
    return data


# ---------------------------------------------------------------------------
# Package assembly (pack)
# ---------------------------------------------------------------------------

def _assemble_ota_tar(
    manifest: dict[str, Any],
    payloads: dict[str, bytes],
    *,
    key_path: Optional[pathlib.Path] = None,
    unsigned: bool = False,
    mtime: int = 0,
    enforce_step_limit: bool = True,
) -> bytes:
    """Assemble and sign a canonical-ordered `.ota.tar` archive.

    Performs a 2-pass size convergence so `staging.min_sd_free_bytes` reflects
    the exact final archive size.
    """
    steps = manifest.get("steps", [])
    if enforce_step_limit and len(steps) > MAX_STEPS:
        raise ValueError(
            f"package has {len(steps)} steps, exceeding OTA_PKG_MAX_STEPS ({MAX_STEPS}); "
            "use `ota_pack.py split` for Mode C multi-stage delivery"
        )

    has_fw_or_coproc = any(s["op"] in ("fw_flash", "coproc_flash") for s in steps)
    if unsigned and has_fw_or_coproc:
        raise ValueError(
            "Security policy (Spec Section 3): --unsigned is forbidden for packages "
            "containing fw_flash or coproc_flash"
        )

    # Order non-manifest payloads strictly by canonical rank, then step/path order
    ordered_paths: list[str] = []
    seen_paths: set[str] = set()
    for st in steps:
        fp = st.get("file")
        if fp:
            if fp not in payloads:
                raise ValueError(f"missing payload bytes for step {st.get('id')!r}: {fp!r}")
            if fp not in seen_paths:
                seen_paths.add(fp)
                ordered_paths.append(fp)

    ordered_paths.sort(key=member_rank)

    # Ensure min_lfs_free_bytes is populated
    staging = manifest.setdefault("staging", {})
    staging.setdefault("prefer", "sd")
    staging.setdefault("allow_streaming", True)
    staging["min_lfs_free_bytes"] = compute_min_lfs_free_bytes(steps)

    # 2-pass convergence for min_sd_free_bytes
    tar_bytes = b""
    prev_sd = -1
    for _ in range(4):
        if prev_sd < 0:
            est_size = sum(512 + ((len(payloads[p]) + 511) & ~511) for p in ordered_paths) + 4096
            staging["min_sd_free_bytes"] = compute_min_sd_free_bytes(est_size)
        else:
            staging["min_sd_free_bytes"] = compute_min_sd_free_bytes(len(tar_bytes))

        manifest_bytes = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
        if len(manifest_bytes) > MAX_MANIFEST_BYTES:
            # Retry compact JSON before failing
            manifest_bytes = (
                json.dumps(manifest, separators=(",", ":"), ensure_ascii=False) + "\n"
            ).encode("utf-8")
        if len(manifest_bytes) > MAX_MANIFEST_BYTES:
            raise ValueError(
                f"manifest.json is {len(manifest_bytes)} bytes, exceeding {MAX_MANIFEST_BYTES}-byte limit"
            )

        members: list[tuple[str, bytes]] = [("manifest.json", manifest_bytes)]
        if not unsigned:
            if key_path is None:
                raise ValueError("signing key required unless --unsigned is passed")
            sig = sign_bytes(manifest_bytes, key_path)
            members.append(("manifest.sig", sig))
        for p in ordered_paths:
            members.append((p, payloads[p]))

        tar_bytes = build_ustar(members, mtime=mtime)
        cur_sd = compute_min_sd_free_bytes(len(tar_bytes))
        if cur_sd == staging["min_sd_free_bytes"]:
            break
        prev_sd = cur_sd

    return tar_bytes


def pack_package(
    *,
    version: Optional[str] = None,
    pkg_id: Optional[str] = None,
    board: str = "",
    arch: str = "",
    pex_arch: str = "",
    min_fw_version: str = "",
    stage_index: int = 1,
    stage_total: int = 1,
    requires_pkg_id: str = "",
    prefer_stage: str = "sd",
    allow_streaming: bool = True,
    tbyb: Optional[dict[str, Any]] = None,
    cfg_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    assets_dir: Optional[pathlib.Path] = None,
    assets_base: Optional[pathlib.Path] = None,
    assets_prefix: str = "web",
    extra_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    deletes: Optional[list[str]] = None,
    pex_files: Optional[list[dict[str, Any]]] = None,
    pex_base_dir: Optional[pathlib.Path] = None,
    pex_uninstalls: Optional[list[str]] = None,
    coproc_path: Optional[pathlib.Path] = None,
    coproc_zlib: bool = False,
    coproc_phase: str = "pre_confirm",
    coproc_target: str = "esp32c6",
    fw_path: Optional[pathlib.Path] = None,
    fw_base_path: Optional[pathlib.Path] = None,
    fw_signed: bool = False,
    rp2350_body: Optional[bool] = None,
    fw_arm: bool = True,
    fw_reboot: bool = True,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
    unsigned: bool = False,
    mtime: int = 0,
    enforce_step_limit: bool = True,
) -> tuple[bytes, dict[str, Any]]:
    """Build a canonical BTGW-OTA v1 `.ota.tar` archive in memory and return (tar_bytes, manifest)."""
    steps: list[dict[str, Any]] = []
    payloads: dict[str, bytes] = {}
    used_ids: set[str] = set()
    target: dict[str, Any] = {}
    if board:
        target["board"] = board
    if arch:
        target["arch"] = arch
    if pex_arch:
        target["pex_arch"] = pex_arch
    if min_fw_version:
        target["min_fw_version"] = min_fw_version

    # Pre-inspect firmware to auto-detect version if needed
    fw_img_bytes: Optional[bytes] = None
    fw_sig_bytes: Optional[bytes] = None
    if fw_path is not None:
        fw_img_bytes, fw_sig_bytes = split_signed_firmware(
            fw_path, key_path=key_path, force_signed=fw_signed
        )
        if not version:
            version = ota_delta.extract_firmware_version(fw_img_bytes) or "0.0.0"

    if not version:
        version = "0.0.0"

    if not pkg_id:
        pkg_id = make_pkg_id(board, version)
    if not PKG_ID_RE.match(pkg_id):
        raise ValueError(f"invalid pkg_id {pkg_id!r} (must match {PKG_ID_RE.pattern})")

    # 1. cfg/*
    for local_p, dst in (cfg_files or []):
        dst_norm = dst.lstrip("/")
        if not dst_norm.startswith("cfg/"):
            dst_norm = "cfg/" + dst_norm
        arc_path = dst_norm
        raw = local_p.read_bytes()
        payloads[arc_path] = raw
        steps.append({
            "id": sanitize_step_id("cfg", dst_norm[4:], used_ids),
            "phase": "pre_reboot",
            "op": "cfg_put",
            "file": arc_path,
            "dst": dst_norm,
            "encoding": "raw",
            "size": len(raw),
            "sha256": sha256_hex(raw),
            "backup": True,
            "optional": False,
        })

    # 2. assets/* (with auto BTGD delta & file_delete against assets_base)
    if assets_dir is not None:
        aprefix = assets_prefix.strip("/")
        cur_files: dict[str, pathlib.Path] = {}
        for p in sorted(assets_dir.rglob("*")):
            if p.is_file():
                rel = p.relative_to(assets_dir).as_posix()
                cur_files[rel] = p

        base_files: dict[str, pathlib.Path] = {}
        if assets_base is not None:
            for p in sorted(assets_base.rglob("*")):
                if p.is_file():
                    rel = p.relative_to(assets_base).as_posix()
                    base_files[rel] = p

        for rel, cur_p in cur_files.items():
            cur_bytes = cur_p.read_bytes()
            dst_path = f"{aprefix}/{rel}" if aprefix else rel
            if rel in base_files:
                base_bytes = base_files[rel].read_bytes()
                if base_bytes == cur_bytes:
                    continue  # Unchanged asset — omit!
                delta_bytes = ota_delta.make_btgd(base_bytes, cur_bytes)
                if len(delta_bytes) < len(cur_bytes):
                    arc_path = f"assets/{rel}.btgd"
                    payloads[arc_path] = delta_bytes
                    steps.append({
                        "id": sanitize_step_id("asset", rel, used_ids),
                        "phase": "post_confirm",
                        "op": "file_delta",
                        "file": arc_path,
                        "dst": dst_path,
                        "encoding": "btgd",
                        "size": len(delta_bytes),
                        "sha256": sha256_hex(delta_bytes),
                        "base_sha256": sha256_hex(base_bytes),
                        "target_sha256": sha256_hex(cur_bytes),
                        "target_size": len(cur_bytes),
                    })
                    continue

            arc_path = f"assets/{rel}"
            payloads[arc_path] = cur_bytes
            steps.append({
                "id": sanitize_step_id("asset", rel, used_ids),
                "phase": "post_confirm",
                "op": "file_put",
                "file": arc_path,
                "dst": dst_path,
                "encoding": "raw",
                "size": len(cur_bytes),
                "sha256": sha256_hex(cur_bytes),
            })

        # Deleted assets present in base but removed in new release
        for rel in sorted(base_files.keys()):
            if rel not in cur_files:
                dst_path = f"{aprefix}/{rel}" if aprefix else rel
                steps.append({
                    "id": sanitize_step_id("del", rel, used_ids),
                    "phase": "post_confirm",
                    "op": "file_delete",
                    "dst": dst_path,
                    "optional": True,
                })

    # Extra explicit LittleFS files
    for local_p, dst in (extra_files or []):
        dst_norm = dst.lstrip("/")
        raw = local_p.read_bytes()
        arc_path = f"assets/{dst_norm}"
        payloads[arc_path] = raw
        steps.append({
            "id": sanitize_step_id("file", dst_norm, used_ids),
            "phase": "post_confirm",
            "op": "file_put",
            "file": arc_path,
            "dst": dst_norm,
            "encoding": "raw",
            "size": len(raw),
            "sha256": sha256_hex(raw),
        })

    # Explicit deletes
    for dst in (deletes or []):
        dst_norm = dst.lstrip("/")
        steps.append({
            "id": sanitize_step_id("del", dst_norm, used_ids),
            "phase": "post_confirm",
            "op": "file_delete",
            "dst": dst_norm,
            "optional": True,
        })

    # 3. pex/*
    for pspec in (pex_files or []):
        local_p = pathlib.Path(pspec["path"])
        raw = local_p.read_bytes()
        mod_name = pspec.get("name") or local_p.name.split(".", 1)[0]
        start_after = bool(pspec.get("start_after", False))
        autostart = bool(pspec.get("autostart", False))

        used_delta = False
        if pex_base_dir is not None:
            cand_base = pex_base_dir / local_p.name
            if cand_base.is_file():
                base_raw = cand_base.read_bytes()
                if base_raw != raw:
                    delta_bytes = ota_delta.make_btgd(base_raw, raw)
                    if len(delta_bytes) < len(raw):
                        arc_path = f"pex/{local_p.name}.btgd"
                        payloads[arc_path] = delta_bytes
                        steps.append({
                            "id": sanitize_step_id("pex", mod_name, used_ids),
                            "phase": "post_confirm",
                            "op": "pex_install",
                            "file": arc_path,
                            "name": mod_name,
                            "encoding": "btgd",
                            "size": len(delta_bytes),
                            "sha256": sha256_hex(delta_bytes),
                            "base_sha256": sha256_hex(base_raw),
                            "target_sha256": sha256_hex(raw),
                            "target_size": len(raw),
                            "start_after": start_after,
                            "autostart": autostart,
                        })
                        used_delta = True

        if not used_delta:
            arc_path = f"pex/{local_p.name}"
            payloads[arc_path] = raw
            steps.append({
                "id": sanitize_step_id("pex", mod_name, used_ids),
                "phase": "post_confirm",
                "op": "pex_install",
                "file": arc_path,
                "name": mod_name,
                "encoding": "raw",
                "size": len(raw),
                "sha256": sha256_hex(raw),
                "start_after": start_after,
                "autostart": autostart,
            })

    for pname in (pex_uninstalls or []):
        steps.append({
            "id": sanitize_step_id("pex-rm", pname, used_ids),
            "phase": "post_confirm",
            "op": "pex_uninstall",
            "name": pname,
            "optional": True,
        })

    # 4. coproc/*
    if coproc_path is not None:
        if coproc_phase not in OP_RULES["coproc_flash"]["phases"]:
            raise ValueError(f"invalid coproc_phase {coproc_phase!r} (expected pre_confirm or post_confirm)")
        if coproc_target not in COPROC_TARGETS:
            raise ValueError(f"invalid coproc_target {coproc_target!r} (expected one of {sorted(COPROC_TARGETS)})")
        raw_c = coproc_path.read_bytes()
        if coproc_zlib:
            comp = zlib.compress(raw_c, 9)
            fname = coproc_path.name if coproc_path.name.endswith(".z") else coproc_path.name + ".z"
            arc_path = f"coproc/{fname}"
            payloads[arc_path] = comp
            steps.append({
                "id": sanitize_step_id("coproc", coproc_path.stem, used_ids),
                "phase": coproc_phase,
                "op": "coproc_flash",
                "target": coproc_target,
                "file": arc_path,
                "encoding": "zlib",
                "size": len(comp),
                "sha256": sha256_hex(comp),
                "uncomp_size": len(raw_c),
                "uncomp_sha256": sha256_hex(raw_c),
            })
        else:
            arc_path = f"coproc/{coproc_path.name}"
            payloads[arc_path] = raw_c
            steps.append({
                "id": sanitize_step_id("coproc", coproc_path.stem, used_ids),
                "phase": coproc_phase,
                "op": "coproc_flash",
                "target": coproc_target,
                "file": arc_path,
                "encoding": "raw",
                "size": len(raw_c),
                "sha256": sha256_hex(raw_c),
                "uncomp_size": len(raw_c),
            })

    # 5. fw/* (ALWAYS LAST!)
    if fw_img_bytes is not None and fw_sig_bytes is not None:
        full_signed = fw_img_bytes + fw_sig_bytes
        if fw_base_path is not None:
            base_img = strip_fw_base_sig(fw_base_path)
            if rp2350_body is None:
                use_body = arch.startswith("rp2350") or looks_like_rp2350_image(fw_img_bytes)
            else:
                use_body = rp2350_body
            btgd = ota_delta.make_btgd(base_img, fw_img_bytes, sig=fw_sig_bytes, base_body=use_body)
            hdr = ota_delta.parse_btgd_header(btgd)
            base_sha_hex = hdr["base_sha256"].hex()
            if len(btgd) < len(full_signed):
                target["base_fw_sha256"] = base_sha_hex
                arc_path = f"fw/btgw-{version}.btgd"
                payloads[arc_path] = btgd
                steps.append({
                    "id": sanitize_step_id("fw", "host", used_ids),
                    "phase": "flash_slot",
                    "op": "fw_flash",
                    "file": arc_path,
                    "encoding": "btgd",
                    "size": len(btgd),
                    "sha256": sha256_hex(btgd),
                    "base_sha256": base_sha_hex,
                    "target_sha256": sha256_hex(fw_img_bytes),
                    "target_size": len(fw_img_bytes),
                    "arm": fw_arm,
                    "reboot": fw_reboot,
                })
            else:
                arc_path = f"fw/btgw-{version}.smp.bin"
                payloads[arc_path] = full_signed
                steps.append({
                    "id": sanitize_step_id("fw", "host", used_ids),
                    "phase": "flash_slot",
                    "op": "fw_flash",
                    "file": arc_path,
                    "encoding": "raw",
                    "size": len(full_signed),
                    "sha256": sha256_hex(full_signed),
                    "target_sha256": sha256_hex(fw_img_bytes),
                    "target_size": len(fw_img_bytes),
                    "arm": fw_arm,
                    "reboot": fw_reboot,
                })
        else:
            arc_path = f"fw/btgw-{version}.smp.bin"
            payloads[arc_path] = full_signed
            steps.append({
                "id": sanitize_step_id("fw", "host", used_ids),
                "phase": "flash_slot",
                "op": "fw_flash",
                "file": arc_path,
                "encoding": "raw",
                "size": len(full_signed),
                "sha256": sha256_hex(full_signed),
                "target_sha256": sha256_hex(fw_img_bytes),
                "target_size": len(fw_img_bytes),
                "arm": fw_arm,
                "reboot": fw_reboot,
            })

    manifest: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "pkg_id": pkg_id,
        "version": version,
        "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "target": target,
        "staging": {
            "prefer": prefer_stage,
            "allow_streaming": allow_streaming,
            "min_lfs_free_bytes": 0,
            "min_sd_free_bytes": 0,
        },
        "stage_chain": {
            "index": stage_index,
            "total": stage_total,
            "requires_pkg_id": requires_pkg_id,
        },
    }
    if tbyb is not None:
        manifest["tbyb"] = tbyb
    manifest["steps"] = steps

    tar_bytes = _assemble_ota_tar(
        manifest,
        payloads,
        key_path=key_path,
        unsigned=unsigned,
        mtime=mtime,
        enforce_step_limit=enforce_step_limit,
    )
    return tar_bytes, manifest


# ---------------------------------------------------------------------------
# PC Full-Tar Release Cache (~/.cache/btgw/ota-releases/)
# ---------------------------------------------------------------------------

def get_tar_cache_dir(cache_dir: Optional[str | pathlib.Path] = None) -> pathlib.Path:
    """Resolve the PC full-tar release cache directory."""
    if cache_dir is not None and str(cache_dir).strip():
        return pathlib.Path(cache_dir).expanduser()
    env = os.environ.get("BTGW_OTA_TAR_CACHE", "").strip()
    if env:
        return pathlib.Path(env).expanduser()
    return pathlib.Path.home() / ".cache" / "btgw" / "ota-releases"


def _sanitize_cache_component(val: str, default: str = "any") -> str:
    s = re.sub(r"[^A-Za-z0-9._-]+", "-", (val or "").strip()).strip("-")
    return s or default


def is_full_ota_package(manifest: dict[str, Any]) -> bool:
    """Return True if `manifest` represents a standalone full (non-delta) `.ota.tar`."""
    chain = manifest.get("stage_chain", {})
    if isinstance(chain, dict) and int(chain.get("total", 1)) > 1:
        return False
    target = manifest.get("target", {})
    if isinstance(target, dict) and target.get("base_fw_sha256"):
        return False
    for st in manifest.get("steps", []):
        if not isinstance(st, dict):
            continue
        if st.get("op") == "file_delta" or st.get("encoding") == "btgd":
            return False
    return True


def _load_cache_index(cdir: pathlib.Path) -> dict[str, Any]:
    idx_path = cdir / "index.json"
    if idx_path.is_file():
        try:
            data = json.loads(idx_path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                data.setdefault("schema", CACHE_INDEX_SCHEMA)
                data.setdefault("releases", {})
                data.setdefault("by_pkg_id", {})
                data.setdefault("by_fw_sha256", {})
                return data
        except Exception:
            pass
    return {
        "schema": CACHE_INDEX_SCHEMA,
        "releases": {},
        "by_pkg_id": {},
        "by_fw_sha256": {},
    }


def _save_cache_index(cdir: pathlib.Path, index: dict[str, Any]) -> None:
    cdir.mkdir(parents=True, exist_ok=True)
    idx_path = cdir / "index.json"
    tmp_path = cdir / "index.json.tmp"
    tmp_path.write_text(json.dumps(index, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    os.replace(tmp_path, idx_path)


def _extract_full_tar_fw_hashes(
    manifest: dict[str, Any], member_map: dict[str, bytes]
) -> tuple[str, str, str]:
    """Return (fw_sha256, fw_body_sha256, fw_signed_sha256) for a full tar's raw fw_flash."""
    for st in manifest.get("steps", []):
        if st.get("op") == "fw_flash" and st.get("encoding") == "raw":
            fpath = st.get("file", "")
            raw = member_map.get(fpath)
            if raw and len(raw) > SIG_LEN:
                img = raw[:-SIG_LEN]
                fw_sha = sha256_hex(img)
                signed_sha = sha256_hex(raw)
                body_sha = ""
                if len(img) > 2 * ota_delta.BTGD_BODY_SKIP:
                    body_sha = sha256_hex(img[ota_delta.BTGD_BODY_SKIP : -ota_delta.BTGD_BODY_SKIP])
                return fw_sha, body_sha, signed_sha
            return str(st.get("target_sha256", "")), "", str(st.get("sha256", ""))
    return "", "", ""


def cache_full_ota_tar(
    pkg_bytes: bytes,
    *,
    cache_dir: Optional[str | pathlib.Path] = None,
    manifest: Optional[dict[str, Any]] = None,
) -> pathlib.Path:
    """Archive a full (non-delta) `.ota.tar` into the PC release cache and update `index.json`.

    File name: `<board>__<arch>__<version>.full.ota.tar`
    """
    tar_bytes, _ = unwrap_if_mcuboot(pkg_bytes)
    members = parse_ustar(tar_bytes)
    member_map = dict(members)
    if manifest is None:
        manifest = json.loads(member_map["manifest.json"].decode("utf-8"))
    if not is_full_ota_package(manifest):
        raise ValueError("cannot cache delta or multi-stage package as a full release")

    target = manifest.get("target", {}) if isinstance(manifest.get("target"), dict) else {}
    board = str(target.get("board", "") or "")
    arch = str(target.get("arch", "") or "")
    version = str(manifest.get("version", "") or "0.0.0")
    pkg_id = str(manifest.get("pkg_id", "") or "")

    rel_key = (
        f"{_sanitize_cache_component(board)}__"
        f"{_sanitize_cache_component(arch)}__"
        f"{_sanitize_cache_component(version)}"
    )
    fname = f"{rel_key}.full.ota.tar"

    cdir = get_tar_cache_dir(cache_dir)
    cdir.mkdir(parents=True, exist_ok=True)
    dst_path = cdir / fname
    tmp_tar = cdir / f".{fname}.tmp"
    tmp_tar.write_bytes(tar_bytes)
    os.replace(tmp_tar, dst_path)

    fw_sha, fw_body_sha, fw_signed_sha = _extract_full_tar_fw_hashes(manifest, member_map)

    index = _load_cache_index(cdir)
    releases: dict[str, Any] = index.setdefault("releases", {})
    by_pkg_id: dict[str, str] = index.setdefault("by_pkg_id", {})
    by_fw: dict[str, str] = index.setdefault("by_fw_sha256", {})

    # Clean stale reverse-pointers if this (board, arch, version) entry is being replaced
    prev = releases.get(rel_key)
    if isinstance(prev, dict):
        old_pid = prev.get("pkg_id", "")
        if old_pid and old_pid != pkg_id and by_pkg_id.get(old_pid) == fname:
            by_pkg_id.pop(old_pid, None)
        for hk in ("fw_sha256", "fw_body_sha256", "fw_signed_sha256"):
            old_h = prev.get(hk, "")
            if old_h and by_fw.get(old_h) == fname:
                by_fw.pop(old_h, None)

    releases[rel_key] = {
        "file": fname,
        "board": board,
        "arch": arch,
        "version": version,
        "pkg_id": pkg_id,
        "tar_sha256": sha256_hex(tar_bytes),
        "tar_size": len(tar_bytes),
        "fw_sha256": fw_sha,
        "fw_body_sha256": fw_body_sha,
        "fw_signed_sha256": fw_signed_sha,
        "cached_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    if pkg_id:
        by_pkg_id[pkg_id] = fname
    for hval in (fw_sha, fw_body_sha, fw_signed_sha):
        if hval:
            by_fw[hval.lower()] = fname

    _save_cache_index(cdir, index)
    return dst_path


def lookup_cached_full_tar(
    *,
    board: str = "",
    arch: str = "",
    version: str = "",
    fw_sha256: str = "",
    pkg_id: str = "",
    cache_dir: Optional[str | pathlib.Path] = None,
) -> Optional[pathlib.Path]:
    """Look up a cached full `.ota.tar` by `fw_sha256`, `pkg_id`, or `(board, arch, version)`.

    Priority:
      1. Exact `fw_sha256` match (raw FW, RP2350 body hash, or signed `.smp.bin` hash)
      2. Exact `pkg_id` match
      3. `(board, arch, version)` match (exact first, then wildcard-board/arch match)
    """
    cdir = get_tar_cache_dir(cache_dir)
    if not cdir.is_dir():
        return None

    index = _load_cache_index(cdir)
    by_fw: dict[str, str] = index.get("by_fw_sha256", {})
    by_pkg_id: dict[str, str] = index.get("by_pkg_id", {})
    releases: dict[str, Any] = index.get("releases", {})

    def _existing(fname: Optional[str]) -> Optional[pathlib.Path]:
        if not fname:
            return None
        p = cdir / fname
        return p if p.is_file() else None

    # 1. Exact firmware SHA-256 lookup
    fw_q = (fw_sha256 or "").strip().lower()
    if fw_q:
        hit = _existing(by_fw.get(fw_q))
        if hit is not None:
            return hit

    # 2. Exact pkg_id lookup
    pid_q = (pkg_id or "").strip()
    if pid_q:
        hit = _existing(by_pkg_id.get(pid_q))
        if hit is not None:
            return hit

    # 3. (board, arch, version) lookup
    ver_q = (version or "").strip()
    if not ver_q:
        return None
    board_q = (board or "").strip()
    arch_q = (arch or "").strip()

    exact_key = (
        f"{_sanitize_cache_component(board_q)}__"
        f"{_sanitize_cache_component(arch_q)}__"
        f"{_sanitize_cache_component(ver_q)}"
    )
    entry = releases.get(exact_key)
    if isinstance(entry, dict):
        hit = _existing(entry.get("file"))
        if hit is not None:
            return hit
    direct_file = _existing(f"{exact_key}.full.ota.tar")
    if direct_file is not None:
        return direct_file

    # Scan indexed entries for compatible (board, arch, version) where empty/"any" acts as wildcard
    best: Optional[tuple[int, pathlib.Path]] = None
    for ent in releases.values():
        if not isinstance(ent, dict):
            continue
        if str(ent.get("version", "")).strip() != ver_q:
            continue
        eb = str(ent.get("board", "") or "").strip()
        ea = str(ent.get("arch", "") or "").strip()
        if board_q and eb and eb != board_q:
            continue
        if arch_q and ea and ea != arch_q:
            continue
        cand = _existing(ent.get("file"))
        if cand is None:
            continue
        score = (2 if (board_q and eb == board_q) else 0) + (2 if (arch_q and ea == arch_q) else 0)
        if best is None or score > best[0]:
            best = (score, cand)
    if best is not None:
        return best[1]

    return None


# ---------------------------------------------------------------------------
# In-Memory Full-Tar Diff (diff-tar)
# ---------------------------------------------------------------------------

def _index_full_tar_contents(
    pkg_bytes: bytes,
) -> tuple[dict[str, Any], dict[str, bytes], dict[str, bytes], dict[str, bytes], dict[str, bytes], Optional[bytes]]:
    """Parse a full `.ota.tar` in memory into structured lookup tables.

    Returns:
      (manifest, member_map, assets_by_dst, pex_by_name, pex_by_filename, fw_raw_img)
    """
    tar_bytes, _ = unwrap_if_mcuboot(pkg_bytes)
    members = parse_ustar(tar_bytes)
    member_map = dict(members)
    if "manifest.json" not in member_map:
        raise ValueError("archive missing manifest.json")
    manifest = json.loads(member_map["manifest.json"].decode("utf-8"))

    assets_by_dst: dict[str, bytes] = {}
    pex_by_name: dict[str, bytes] = {}
    pex_by_filename: dict[str, bytes] = {}
    fw_raw_img: Optional[bytes] = None

    for st in manifest.get("steps", []):
        op = st.get("op")
        enc = st.get("encoding", "")
        fpath = st.get("file", "")
        if op == "file_put" and enc == "raw" and fpath in member_map:
            dst = st.get("dst", "")
            if dst:
                assets_by_dst[dst] = member_map[fpath]
        elif op == "pex_install" and enc == "raw" and fpath in member_map:
            raw_pex = member_map[fpath]
            pname = st.get("name", "")
            if pname:
                pex_by_name[pname] = raw_pex
            pex_by_filename[pathlib.PurePosixPath(fpath).name] = raw_pex
        elif op == "fw_flash" and enc == "raw" and fpath in member_map:
            raw_fw = member_map[fpath]
            if len(raw_fw) <= SIG_LEN:
                raise ValueError(f"base/target firmware {fpath!r} too short for inner signature")
            fw_raw_img = raw_fw[:-SIG_LEN]

    return manifest, member_map, assets_by_dst, pex_by_name, pex_by_filename, fw_raw_img


def diff_ota_tars(
    base_pkg_bytes: bytes,
    target_pkg_bytes: bytes,
    *,
    pkg_id: Optional[str] = None,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
    unsigned: bool = False,
    rp2350_body: Optional[bool] = None,
    mtime: int = 0,
    enforce_step_limit: bool = True,
) -> tuple[bytes, dict[str, Any]]:
    """Diff two full `.ota.tar` archives completely in memory into a compact signed delta `.ota.tar`.

    - `fw/*`: emits BTGD v1 delta (with `base_fw_sha256` & `target_sha256`, including RP2350
      `base_body` support) when smaller than full signed firmware.
    - `assets/*`: emits `file_delta` (BTGD with exact `base_sha256` & `target_sha256`) when
      smaller, `file_put` for new/incompressible files, skips unchanged identical files
      completely (0 bytes sent), and emits `file_delete` for assets removed from base.
    - `pex/*`: emits `pex_install` (`encoding: "btgd"` with `base_sha256` & `target_sha256`)
      when smaller, skips identical unchanged PEX modules, or emits raw `pex_install` for new ones.
    - Carries forward `cfg/*`, `coproc/*`, `tbyb`, `staging`, and `target` metadata from target,
      recomputes `min_lfs_free_bytes` & `min_sd_free_bytes`, and signs `manifest.json`.
    """
    (
        base_manifest,
        _base_members,
        base_assets_by_dst,
        base_pex_by_name,
        base_pex_by_filename,
        base_fw_img,
    ) = _index_full_tar_contents(base_pkg_bytes)
    (
        target_manifest,
        target_members,
        _target_assets,
        _target_pex_name,
        _target_pex_file,
        _target_fw_img,
    ) = _index_full_tar_contents(target_pkg_bytes)

    if not is_full_ota_package(base_manifest):
        raise ValueError("base package for diff-tar must be a full (non-delta) .ota.tar")
    if not is_full_ota_package(target_manifest):
        raise ValueError("target package for diff-tar must be a full (non-delta) .ota.tar")

    base_tgt = base_manifest.get("target", {}) if isinstance(base_manifest.get("target"), dict) else {}
    target_tgt = dict(target_manifest.get("target", {})) if isinstance(target_manifest.get("target"), dict) else {}
    if base_tgt.get("board") and target_tgt.get("board") and base_tgt["board"] != target_tgt["board"]:
        raise ValueError(
            f"board mismatch between base ({base_tgt['board']!r}) and target ({target_tgt['board']!r})"
        )
    if base_tgt.get("arch") and target_tgt.get("arch") and base_tgt["arch"] != target_tgt["arch"]:
        raise ValueError(
            f"arch mismatch between base ({base_tgt['arch']!r}) and target ({target_tgt['arch']!r})"
        )

    target_version = str(target_manifest.get("version", "0.0.0"))
    out_pkg_id = pkg_id or str(target_manifest.get("pkg_id") or make_pkg_id(target_tgt.get("board", ""), target_version))
    if not PKG_ID_RE.match(out_pkg_id):
        raise ValueError(f"invalid pkg_id {out_pkg_id!r} (must match {PKG_ID_RE.pattern})")

    used_ids: set[str] = {
        str(st.get("id", "")) for st in target_manifest.get("steps", []) if st.get("id")
    }

    new_steps: list[dict[str, Any]] = []
    new_payloads: dict[str, bytes] = {}
    seen_target_asset_dsts: set[str] = set()
    existing_delete_dsts: set[str] = set()
    target_tgt.pop("base_fw_sha256", None)

    for st in target_manifest.get("steps", []):
        op = st.get("op")
        fpath = st.get("file", "")

        if op == "cfg_put":
            raw_cfg = target_members[fpath]
            new_payloads[fpath] = raw_cfg
            new_steps.append(dict(st))

        elif op == "file_put":
            dst = st.get("dst", "")
            raw_asset = target_members[fpath]
            seen_target_asset_dsts.add(dst)
            if dst in base_assets_by_dst:
                base_asset = base_assets_by_dst[dst]
                if base_asset == raw_asset:
                    continue  # Identical unchanged asset — 0 bytes sent!
                delta_bytes = ota_delta.make_btgd(base_asset, raw_asset)
                delta_arc = f"{fpath}.btgd"
                if len(delta_bytes) < len(raw_asset) and len(delta_arc.encode("utf-8")) <= MAX_TAR_PATH:
                    new_payloads[delta_arc] = delta_bytes
                    new_steps.append({
                        "id": st["id"],
                        "phase": "post_confirm",
                        "op": "file_delta",
                        "file": delta_arc,
                        "dst": dst,
                        "encoding": "btgd",
                        "size": len(delta_bytes),
                        "sha256": sha256_hex(delta_bytes),
                        "base_sha256": sha256_hex(base_asset),
                        "target_sha256": sha256_hex(raw_asset),
                        "target_size": len(raw_asset),
                    })
                    continue
            new_payloads[fpath] = raw_asset
            new_steps.append(dict(st))

        elif op == "file_delete":
            existing_delete_dsts.add(st.get("dst", ""))
            new_steps.append(dict(st))

        elif op == "pex_install":
            raw_pex = target_members[fpath]
            pname = st.get("name", "")
            pfile = pathlib.PurePosixPath(fpath).name
            base_pex = base_pex_by_name.get(pname)
            if base_pex is None:
                base_pex = base_pex_by_filename.get(pfile)
            if base_pex is not None:
                if base_pex == raw_pex:
                    continue  # Identical unchanged PEX module — 0 bytes sent!
                delta_bytes = ota_delta.make_btgd(base_pex, raw_pex)
                delta_arc = f"{fpath}.btgd"
                if len(delta_bytes) < len(raw_pex) and len(delta_arc.encode("utf-8")) <= MAX_TAR_PATH:
                    new_payloads[delta_arc] = delta_bytes
                    new_st = dict(st)
                    new_st.update({
                        "file": delta_arc,
                        "encoding": "btgd",
                        "size": len(delta_bytes),
                        "sha256": sha256_hex(delta_bytes),
                        "base_sha256": sha256_hex(base_pex),
                        "target_sha256": sha256_hex(raw_pex),
                        "target_size": len(raw_pex),
                    })
                    new_steps.append(new_st)
                    continue
            new_payloads[fpath] = raw_pex
            new_steps.append(dict(st))

        elif op == "pex_uninstall":
            new_steps.append(dict(st))

        elif op == "coproc_flash":
            raw_coproc = target_members[fpath]
            new_payloads[fpath] = raw_coproc
            new_steps.append(dict(st))

        elif op == "fw_flash":
            full_signed = target_members[fpath]
            if len(full_signed) <= SIG_LEN:
                raise ValueError(f"target firmware {fpath!r} too short for inner signature")
            fw_img = full_signed[:-SIG_LEN]
            fw_sig = full_signed[-SIG_LEN:]
            used_fw_delta = False
            if base_fw_img is not None:
                arch_str = str(target_tgt.get("arch", "") or "")
                if rp2350_body is None:
                    use_body = arch_str.startswith("rp2350") or looks_like_rp2350_image(fw_img)
                else:
                    use_body = rp2350_body
                btgd = ota_delta.make_btgd(base_fw_img, fw_img, sig=fw_sig, base_body=use_body)
                hdr = ota_delta.parse_btgd_header(btgd)
                base_sha_hex = hdr["base_sha256"].hex()
                if len(btgd) < len(full_signed):
                    target_tgt["base_fw_sha256"] = base_sha_hex
                    arc_path = f"fw/btgw-{target_version}.btgd"
                    new_payloads[arc_path] = btgd
                    new_st = dict(st)
                    new_st.update({
                        "file": arc_path,
                        "encoding": "btgd",
                        "size": len(btgd),
                        "sha256": sha256_hex(btgd),
                        "base_sha256": base_sha_hex,
                        "target_sha256": sha256_hex(fw_img),
                        "target_size": len(fw_img),
                    })
                    new_steps.append(new_st)
                    used_fw_delta = True
            if not used_fw_delta:
                new_payloads[fpath] = full_signed
                new_steps.append(dict(st))

        else:
            if fpath and fpath in target_members:
                new_payloads[fpath] = target_members[fpath]
            new_steps.append(dict(st))

    # Emit file_delete for assets present in base tar but removed in target tar
    auto_deletes: list[dict[str, Any]] = []
    for base_dst in sorted(base_assets_by_dst.keys()):
        if base_dst not in seen_target_asset_dsts and base_dst not in existing_delete_dsts:
            auto_deletes.append({
                "id": sanitize_step_id("del", base_dst, used_ids),
                "phase": "post_confirm",
                "op": "file_delete",
                "dst": base_dst,
                "optional": True,
            })

    if auto_deletes:
        # Insert deletes cleanly before pex/coproc/fw steps (matching pack_package ordering)
        insert_idx = len(new_steps)
        for i, st in enumerate(new_steps):
            if st.get("op") in ("pex_install", "pex_uninstall", "coproc_flash", "fw_flash"):
                insert_idx = i
                break
        new_steps[insert_idx:insert_idx] = auto_deletes

    tgt_staging = dict(target_manifest.get("staging", {}))
    tgt_staging["min_lfs_free_bytes"] = 0
    tgt_staging["min_sd_free_bytes"] = 0

    delta_manifest: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "pkg_id": out_pkg_id,
        "version": target_version,
        "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "target": target_tgt,
        "staging": tgt_staging,
        "stage_chain": dict(
            target_manifest.get(
                "stage_chain",
                {"index": 1, "total": 1, "requires_pkg_id": ""},
            )
        ),
    }
    if "tbyb" in target_manifest:
        delta_manifest["tbyb"] = dict(target_manifest["tbyb"])
    delta_manifest["steps"] = new_steps

    delta_tar_bytes = _assemble_ota_tar(
        delta_manifest,
        new_payloads,
        key_path=key_path,
        unsigned=unsigned,
        mtime=mtime,
        enforce_step_limit=enforce_step_limit,
    )
    return delta_tar_bytes, delta_manifest


# ---------------------------------------------------------------------------
# Inspect & Verify
# ---------------------------------------------------------------------------

def verify_package(
    pkg_bytes: bytes,
    *,
    pubkey_path: pathlib.Path = DEFAULT_PUBKEY_HEADER,
    allow_unsigned: bool = False,
    assets_base: Optional[pathlib.Path] = None,
    assets_prefix: str = "web",
    pex_base: Optional[pathlib.Path] = None,
    fw_base: Optional[pathlib.Path] = None,
    base_tar: Optional[bytes | pathlib.Path] = None,
    verify_fw_inner_sig: bool = True,
) -> dict[str, Any]:
    """Thoroughly verify a `.ota.tar` or `.ota.mcuboot.bin` package.

    Raises ValueError on any spec violation, tampering, bad order, or hash/sig error.
    Returns a summary dictionary on success.
    """
    tar_bytes, mcuboot_info = unwrap_if_mcuboot(pkg_bytes)
    members = parse_ustar(tar_bytes)
    if not members:
        raise ValueError("empty archive")

    base_tar_assets: dict[str, bytes] = {}
    base_tar_pex_name: dict[str, bytes] = {}
    base_tar_pex_file: dict[str, bytes] = {}
    base_tar_fw_img: Optional[bytes] = None
    if base_tar is not None:
        bt_bytes = base_tar.read_bytes() if isinstance(base_tar, pathlib.Path) else base_tar
        (
            _bm,
            _bmm,
            base_tar_assets,
            base_tar_pex_name,
            base_tar_pex_file,
            base_tar_fw_img,
        ) = _index_full_tar_contents(bt_bytes)

    # 1. manifest.json must be first & <= 8192 B
    if members[0][0] != "manifest.json":
        raise ValueError(f"first tar member must be 'manifest.json', got {members[0][0]!r}")
    manifest_raw = members[0][1]
    if len(manifest_raw) > MAX_MANIFEST_BYTES:
        raise ValueError(f"manifest.json size {len(manifest_raw)} exceeds {MAX_MANIFEST_BYTES} bytes")
    try:
        manifest = json.loads(manifest_raw.decode("utf-8"))
    except Exception as exc:
        raise ValueError(f"invalid UTF-8 JSON in manifest.json: {exc}") from exc
    if not isinstance(manifest, dict):
        raise ValueError("manifest.json root must be a JSON object")

    # 2. Canonical member ordering & duplicate check
    last_rank = -1
    member_map: dict[str, bytes] = {}
    for idx, (mpath, mdata) in enumerate(members):
        if mpath in member_map:
            raise ValueError(f"duplicate tar member: {mpath!r}")
        r = member_rank(mpath)
        if r < last_rank:
            raise ValueError(
                f"non-canonical tar member order: {mpath!r} (rank {r}) follows rank {last_rank}"
            )
        if mpath == "manifest.sig" and idx != 1:
            raise ValueError(f"manifest.sig must be member index 1, got index {idx}")
        last_rank = r
        member_map[mpath] = mdata

    # 3. Manifest schema validation
    if manifest.get("schema") != SCHEMA_VERSION:
        raise ValueError(f"unsupported manifest schema: {manifest.get('schema')!r}")
    pkg_id = manifest.get("pkg_id")
    if not isinstance(pkg_id, str) or not PKG_ID_RE.match(pkg_id):
        raise ValueError(f"invalid pkg_id: {pkg_id!r}")
    version = manifest.get("version")
    if not isinstance(version, str) or not version.strip():
        raise ValueError("manifest missing non-empty 'version'")

    steps = manifest.get("steps")
    if not isinstance(steps, list):
        raise ValueError("manifest 'steps' must be a list")
    if len(steps) > MAX_STEPS:
        raise ValueError(f"manifest has {len(steps)} steps, exceeding max {MAX_STEPS}")

    has_fw = any(isinstance(s, dict) and s.get("op") == "fw_flash" for s in steps)
    has_coproc = any(isinstance(s, dict) and s.get("op") == "coproc_flash" for s in steps)

    # 4. Signature verification
    pubkey_raw = load_pubkey_raw(pubkey_path) if pubkey_path.exists() else None
    has_sig = "manifest.sig" in member_map
    if has_sig:
        sig_bytes = member_map["manifest.sig"]
        if len(sig_bytes) != MANIFEST_SIG_BYTES:
            raise ValueError(f"manifest.sig must be {MANIFEST_SIG_BYTES} bytes, got {len(sig_bytes)}")
        if pubkey_raw is None:
            raise ValueError(f"public key not found: {pubkey_path}")
        if not verify_sig(manifest_raw, sig_bytes, pubkey_raw):
            raise ValueError("manifest.sig ECDSA P-256 verification FAILED")
    else:
        if not allow_unsigned:
            raise ValueError("missing manifest.sig (and --allow-unsigned not set)")
        if has_fw or has_coproc:
            raise ValueError("unsigned package forbidden when fw_flash or coproc_flash is present")

    # 5. Validate steps & member hashes
    referenced_files: set[str] = set()
    fw_count = 0
    seen_step_ids: set[str] = set()
    deltas_verified = 0

    for i, st in enumerate(steps):
        if not isinstance(st, dict):
            raise ValueError(f"step[{i}] must be a JSON object")
        sid = st.get("id")
        if not isinstance(sid, str) or not sid:
            raise ValueError(f"step[{i}] missing 'id'")
        if sid in seen_step_ids:
            raise ValueError(f"duplicate step id: {sid!r}")
        seen_step_ids.add(sid)

        op = st.get("op")
        if op not in OP_RULES:
            raise ValueError(f"step {sid!r}: unknown op {op!r}")
        rule = OP_RULES[op]
        phase = st.get("phase")
        if phase not in rule["phases"]:
            raise ValueError(f"step {sid!r}: op {op!r} not allowed in phase {phase!r}")

        if rule["needs_file"]:
            enc = st.get("encoding")
            if enc not in rule["encodings"]:
                raise ValueError(f"step {sid!r}: invalid encoding {enc!r} for op {op!r}")
            fpath = st.get("file")
            if not isinstance(fpath, str) or not fpath.startswith(rule["file_prefix"]):
                raise ValueError(
                    f"step {sid!r}: file {fpath!r} must start with {rule['file_prefix']!r}"
                )
            if fpath not in member_map:
                raise ValueError(f"step {sid!r}: referenced member {fpath!r} missing from tar")
            referenced_files.add(fpath)
            mdata = member_map[fpath]
            if st.get("size") != len(mdata):
                raise ValueError(
                    f"step {sid!r}: size mismatch for {fpath!r} (manifest={st.get('size')}, tar={len(mdata)})"
                )
            actual_sha = sha256_hex(mdata)
            if st.get("sha256") != actual_sha:
                raise ValueError(
                    f"step {sid!r}: SHA-256 mismatch for {fpath!r} "
                    f"(manifest={st.get('sha256')}, actual={actual_sha})"
                )

            if op == "coproc_flash":
                ctgt = st.get("target", "esp32c6")
                if ctgt not in COPROC_TARGETS:
                    raise ValueError(f"step {sid!r}: invalid coproc target {ctgt!r}")
                if enc == "zlib":
                    uncomp = zlib.decompress(mdata)
                    if "uncomp_size" in st and len(uncomp) != st["uncomp_size"]:
                        raise ValueError(f"step {sid!r}: zlib uncomp_size mismatch")

            if op == "file_delta":
                hdr = ota_delta.parse_btgd_header(mdata)
                if st.get("base_sha256") != hdr["base_sha256"].hex():
                    raise ValueError(f"step {sid!r}: BTGD base_sha256 mismatch vs manifest")
                if st.get("target_sha256") != hdr["new_sha256"].hex():
                    raise ValueError(f"step {sid!r}: BTGD target_sha256 mismatch vs manifest")
                if st.get("target_size") != hdr["new_len"]:
                    raise ValueError(f"step {sid!r}: BTGD target_size mismatch vs manifest")
                dst = st.get("dst", "")
                base_asset_bytes: Optional[bytes] = None
                if assets_base is not None:
                    aprefix = assets_prefix.strip("/")
                    rel = dst[len(aprefix) + 1 :] if (aprefix and dst.startswith(aprefix + "/")) else dst
                    base_file = assets_base / rel
                    if not base_file.is_file():
                        raise ValueError(f"step {sid!r}: missing base asset for delta verify: {base_file}")
                    base_asset_bytes = base_file.read_bytes()
                elif base_tar is not None:
                    if dst not in base_tar_assets:
                        raise ValueError(f"step {sid!r}: missing base asset {dst!r} in base tar")
                    base_asset_bytes = base_tar_assets[dst]
                if base_asset_bytes is not None:
                    recon = ota_delta.apply_btgd(base_asset_bytes, mdata)
                    if len(recon) != st["target_size"] or sha256_hex(recon) != st["target_sha256"]:
                        raise ValueError(f"step {sid!r}: reconstructed asset hash/size mismatch")
                    deltas_verified += 1

            if op == "pex_install" and enc == "btgd":
                hdr = ota_delta.parse_btgd_header(mdata)
                if st.get("base_sha256") != hdr["base_sha256"].hex():
                    raise ValueError(f"step {sid!r}: PEX BTGD base_sha256 mismatch vs manifest")
                if st.get("target_sha256") != hdr["new_sha256"].hex():
                    raise ValueError(f"step {sid!r}: PEX BTGD target_sha256 mismatch vs manifest")
                if st.get("target_size") != hdr["new_len"]:
                    raise ValueError(f"step {sid!r}: PEX BTGD target_size mismatch vs manifest")
                base_pex_bytes: Optional[bytes] = None
                orig_pex_fname = pathlib.PurePosixPath(fpath).name
                if orig_pex_fname.endswith(".btgd"):
                    orig_pex_fname = orig_pex_fname[:-5]
                if pex_base is not None:
                    cand = pex_base / orig_pex_fname
                    if not cand.is_file():
                        raise ValueError(f"step {sid!r}: missing base PEX for delta verify: {cand}")
                    base_pex_bytes = cand.read_bytes()
                elif base_tar is not None:
                    pname = st.get("name", "")
                    base_pex_bytes = base_tar_pex_name.get(pname)
                    if base_pex_bytes is None:
                        base_pex_bytes = base_tar_pex_file.get(orig_pex_fname)
                    if base_pex_bytes is None:
                        raise ValueError(f"step {sid!r}: missing base PEX {pname!r} in base tar")
                if base_pex_bytes is not None:
                    recon = ota_delta.apply_btgd(base_pex_bytes, mdata)
                    if len(recon) != st["target_size"] or sha256_hex(recon) != st["target_sha256"]:
                        raise ValueError(f"step {sid!r}: reconstructed PEX hash/size mismatch")
                    deltas_verified += 1

            if op == "fw_flash":
                fw_count += 1
                if fw_count > 1:
                    raise ValueError("multiple fw_flash steps in one package are not allowed")
                if enc == "raw":
                    if len(mdata) <= SIG_LEN:
                        raise ValueError(f"step {sid!r}: raw firmware too short for inner signature")
                    fw_body = mdata[:-SIG_LEN]
                    fw_sig = mdata[-SIG_LEN:]
                    if verify_fw_inner_sig and pubkey_raw is not None:
                        if not verify_sig(fw_body, fw_sig, pubkey_raw):
                            raise ValueError(f"step {sid!r}: inner firmware ECDSA signature FAILED")
                elif enc == "btgd":
                    hdr = ota_delta.parse_btgd_header(mdata)
                    if not (hdr["flags"] & ota_delta.BTGD_F_HAS_SIG):
                        raise ValueError(f"step {sid!r}: firmware BTGD delta missing embedded signature")
                    tgt_base_sha = manifest.get("target", {}).get("base_fw_sha256", "")
                    if not tgt_base_sha or tgt_base_sha != hdr["base_sha256"].hex():
                        raise ValueError(f"step {sid!r}: target.base_fw_sha256 mismatch vs BTGD header")
                    if st.get("base_sha256") != hdr["base_sha256"].hex():
                        raise ValueError(f"step {sid!r}: step base_sha256 mismatch vs BTGD header")
                    if st.get("target_sha256") != hdr["new_sha256"].hex():
                        raise ValueError(f"step {sid!r}: step target_sha256 mismatch vs BTGD header")
                    if verify_fw_inner_sig and pubkey_raw is not None:
                        if not verify_digest_sig(hdr["new_sha256"], hdr["sig"], pubkey_raw):
                            raise ValueError(f"step {sid!r}: BTGD firmware inner ECDSA signature FAILED")
                    base_img: Optional[bytes] = None
                    if fw_base is not None:
                        base_img = strip_fw_base_sig(fw_base)
                    elif base_tar is not None:
                        if base_tar_fw_img is None:
                            raise ValueError(f"step {sid!r}: base tar has no firmware image for delta verify")
                        base_img = base_tar_fw_img
                    if base_img is not None:
                        recon = ota_delta.apply_btgd(base_img, mdata)
                        if len(recon) != st["target_size"] or sha256_hex(recon) != st["target_sha256"]:
                            raise ValueError(f"step {sid!r}: reconstructed firmware hash/size mismatch")
                        if verify_fw_inner_sig and pubkey_raw is not None:
                            if not verify_sig(recon, hdr["sig"], pubkey_raw):
                                raise ValueError(f"step {sid!r}: reconstructed firmware ECDSA sig FAILED")
                        deltas_verified += 1
        else:
            if "file" in st:
                raise ValueError(f"step {sid!r}: op {op!r} must not reference a tar file")

    # 6. Reject orphan members not referenced by manifest
    for mpath in member_map:
        if mpath in ("manifest.json", "manifest.sig"):
            continue
        if mpath not in referenced_files:
            raise ValueError(f"unreferenced orphan tar member: {mpath!r}")

    return {
        "ok": True,
        "pkg_id": pkg_id,
        "version": version,
        "signed": has_sig,
        "mcuboot": mcuboot_info,
        "manifest_bytes": len(manifest_raw),
        "tar_bytes": len(tar_bytes),
        "member_count": len(members),
        "step_count": len(steps),
        "deltas_verified": deltas_verified,
        "manifest": manifest,
        "members": [(p, len(b), sha256_hex(b)) for p, b in members],
    }


# ---------------------------------------------------------------------------
# Mode C Splitter (split)
# ---------------------------------------------------------------------------

def split_package(
    pkg_bytes: bytes,
    *,
    max_lfs_free: int,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
    unsigned: bool = False,
    mtime: int = 0,
) -> list[tuple[str, bytes, dict[str, Any]]]:
    """Split a `.ota.tar` into N valid chained stages under `max_lfs_free` bytes.

    Stage 1: all `file_delete` + `cfg_put` + `fw_flash` steps (retains `tbyb`).
    Stages 2..N: remaining `post_confirm` steps batched to stay <= `max_lfs_free`
                 and <= `MAX_STEPS`, with `fw_flash` omitted (zero extra reboots).
    """
    tar_bytes, _ = unwrap_if_mcuboot(pkg_bytes)
    members = parse_ustar(tar_bytes)
    member_map = dict(members)
    manifest = json.loads(member_map["manifest.json"].decode("utf-8"))
    steps: list[dict[str, Any]] = manifest.get("steps", [])

    stage1_steps: list[dict[str, Any]] = []
    rest_steps: list[dict[str, Any]] = []
    for st in steps:
        if st["op"] in ("file_delete", "cfg_put", "fw_flash"):
            stage1_steps.append(dict(st))
        else:
            rest_steps.append(dict(st))

    # Verify Stage 1 fits budget
    s1_need = compute_min_lfs_free_bytes(stage1_steps)
    if s1_need > max_lfs_free:
        raise ValueError(
            f"Stage 1 (deletes + cfg_put + fw_flash) requires {s1_need} B LittleFS free, "
            f"exceeding --max-lfs-free {max_lfs_free}"
        )

    # Batch remaining steps greedily under max_lfs_free and MAX_STEPS
    batches: list[list[dict[str, Any]]] = []
    if stage1_steps:
        batches.append(stage1_steps)

    cur_batch: list[dict[str, Any]] = []
    for st in rest_steps:
        single_need = compute_min_lfs_free_bytes([st])
        if single_need > max_lfs_free:
            raise ValueError(
                f"step {st['id']!r} ({st['op']}, file={st.get('file')}) alone requires "
                f"{single_need} B LittleFS free, exceeding --max-lfs-free {max_lfs_free}"
            )
        trial = cur_batch + [st]
        if len(trial) <= MAX_STEPS and compute_min_lfs_free_bytes(trial) <= max_lfs_free:
            cur_batch = trial
        else:
            if cur_batch:
                batches.append(cur_batch)
            cur_batch = [st]
    if cur_batch:
        batches.append(cur_batch)

    if not batches:
        batches = [[]]

    total = len(batches)
    base_pkg_id = manifest["pkg_id"]
    results: list[tuple[str, bytes, dict[str, Any]]] = []
    prev_id = ""

    for idx, bsteps in enumerate(batches, start=1):
        suffix = f"-s{idx}of{total}"
        stage_pid = base_pkg_id[: MAX_PKG_ID_LEN - len(suffix)] + suffix

        st_target = dict(manifest.get("target", {}))
        has_fw = any(s["op"] == "fw_flash" for s in bsteps)
        if not has_fw:
            st_target.pop("base_fw_sha256", None)

        st_manifest: dict[str, Any] = {
            "schema": SCHEMA_VERSION,
            "pkg_id": stage_pid,
            "version": manifest["version"],
            "created_utc": manifest.get(
                "created_utc",
                datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            ),
            "target": st_target,
            "staging": {
                "prefer": manifest.get("staging", {}).get("prefer", "sd"),
                "allow_streaming": True,
                "min_lfs_free_bytes": 0,
                "min_sd_free_bytes": 0,
            },
            "stage_chain": {
                "index": idx,
                "total": total,
                "requires_pkg_id": prev_id,
            },
        }
        if idx == 1 and "tbyb" in manifest:
            st_manifest["tbyb"] = manifest["tbyb"]
        st_manifest["steps"] = bsteps

        st_payloads = {s["file"]: member_map[s["file"]] for s in bsteps if "file" in s}
        stage_unsigned = unsigned and not any(
            s["op"] in ("fw_flash", "coproc_flash") for s in bsteps
        )
        stage_tar = _assemble_ota_tar(
            st_manifest,
            st_payloads,
            key_path=key_path,
            unsigned=stage_unsigned,
            mtime=mtime,
        )
        results.append((stage_pid, stage_tar, st_manifest))
        prev_id = stage_pid

    return results


# ---------------------------------------------------------------------------
# Pure-Python RP2350 Partition Table Encoder (bit-exact with picotool)
# ---------------------------------------------------------------------------

_PERM_BITS = {
    "secure": (26, 27),
    "nonsecure": (28, 29),
    "bootloader": (30, 31),
}

_DEFAULT_FAMILY_FLAGS = {
    "rp2040": 1 << 14,
    "absolute": 1 << 15,
    "data": 1 << 16,
    "rp2350-arm-s": 1 << 17,
    "rp2350-riscv": 1 << 18,
    "rp2350-arm-ns": 1 << 19,
}

_EXTRA_FAMILY_IDS = {
    "cyw43-firmware": UF2_FAMILY_CYW43,
}


def _encode_permissions(perms: dict[str, str]) -> int:
    val = 0
    for domain, (rbit, wbit) in _PERM_BITS.items():
        p = perms.get(domain, "").lower()
        if "r" in p:
            val |= 1 << rbit
        if "w" in p:
            val |= 1 << wbit
    return val


def _encode_family_flags(families: list[str]) -> tuple[int, list[int]]:
    flags = 0
    extras: list[int] = []
    for fam in families:
        if fam in _DEFAULT_FAMILY_FLAGS:
            flags |= _DEFAULT_FAMILY_FLAGS[fam]
        elif fam in _EXTRA_FAMILY_IDS:
            extras.append(_EXTRA_FAMILY_IDS[fam])
        else:
            extras.append(int(fam, 0))
    if len(extras) > 3:
        raise ValueError(f"too many extra UF2 family IDs ({len(extras)} > 3)")
    flags |= (len(extras) & 0x3) << 13
    return flags, extras


def build_rp2350_partition_table(pt_cfg: dict[str, Any]) -> bytes:
    """Encode a partitions.json dict into an RP2350 PICOBIN partition table binary.

    Matches `picotool partition create <json> <out.bin> -t bin` byte-for-byte.
    """
    unp = pt_cfg.get("unpartitioned", {})
    unp_perms = _encode_permissions(unp.get("permissions", {}))
    unp_fflags, unp_extras = _encode_family_flags(unp.get("families", ["absolute"]))
    if unp_extras:
        raise ValueError("unpartitioned extra family IDs not supported")
    unp_word = unp_perms | unp_fflags

    parts = pt_cfg.get("partitions", [])
    if len(parts) > 16:
        raise ValueError("RP2350 partition table supports at most 16 partitions")

    pt_words: list[int] = [unp_word]
    cursor_off = 0
    for idx, p in enumerate(parts):
        if "start" in p:
            start_off = parse_size_str(p["start"])
        else:
            start_off = cursor_off
        size = parse_size_str(p["size"])
        if (start_off % 4096) != 0 or (size % 4096) != 0 or size == 0:
            raise ValueError(f"partition {p.get('name')!r} must be 4 KB aligned and non-empty")
        first_sec = start_off // 4096
        last_sec = (start_off + size) // 4096 - 1
        cursor_off = start_off + size

        perms = _encode_permissions(p.get("permissions", {}))
        loc_word = perms | ((last_sec & 0x1FFF) << 13) | (first_sec & 0x1FFF)

        fflags, extras = _encode_family_flags(p.get("families", []))
        flags_word = perms | fflags

        has_id = "id" in p
        if has_id:
            flags_word |= 1 << 0

        link = p.get("link")
        if link:
            ltype_str, lval = link[0], int(link[1])
            ltype = {"a": 1, "owner": 2}.get(str(ltype_str).lower(), 0)
            flags_word |= (ltype & 0x3) << 1
            flags_word |= (lval & 0xF) << 3

        if p.get("no_reboot_on_uf2_download"):
            flags_word |= 1 << 7
        if p.get("ignored_during_arm_boot"):
            flags_word |= 1 << 9
        if p.get("ignored_during_riscv_boot"):
            flags_word |= 1 << 10

        name = p.get("name", "")
        if name:
            flags_word |= 1 << 12

        pt_words.append(loc_word)
        pt_words.append(flags_word)

        if has_id:
            pid = parse_size_str(p["id"])
            pt_words.append(pid & 0xFFFFFFFF)
            pt_words.append((pid >> 32) & 0xFFFFFFFF)

        for ex in extras:
            pt_words.append(ex & 0xFFFFFFFF)

        if name:
            nb = name.encode("utf-8")
            if len(nb) > 127:
                raise ValueError(f"partition name too long: {name!r}")
            packed = bytes([len(nb)]) + nb
            pad = (-len(packed)) % 4
            packed += b"\x00" * pad
            for k in range(0, len(packed), 4):
                pt_words.append(struct.unpack_from("<I", packed, k)[0])

    # Build PICOBIN block
    pt_item_words = 1 + len(pt_words)  # header + payload
    # Item 0x0A is 2-byte size (bit 6 = 0): [7:0]=0x0A, [23:8]=size_words, [31:24]=nparts|(has_singleton<<4)
    pt_hdr = PICOBIN_ITEM_PARTITION_TABLE | ((pt_item_words & 0xFFFF) << 8) | ((len(parts) & 0xF) << 24)

    words: list[int] = [PICOBIN_BLOCK_MARKER_START, pt_hdr] + pt_words

    # VERSION item (1BS, size=2): version [major, minor] -> (major << 16) | minor
    ver = pt_cfg.get("version", [1, 0])
    ver_word = ((int(ver[0]) & 0xFFFF) << 16) | (int(ver[1]) & 0xFFFF)
    words.append(PICOBIN_ITEM_1BS_VERSION | (2 << 8))
    words.append(ver_word)

    # HASH_DEF item (1BS, size=2, hash_type=1 SHA256 in bits 24..31): hashes preceding N words including HASH_DEF
    hash_word_count = len(words) + 2  # words before HASH_VALUE
    words.append(PICOBIN_ITEM_1BS_HASH_DEF | (2 << 8) | (1 << 24))
    words.append(hash_word_count)

    hashed_bytes = struct.pack(f"<{len(words)}I", *words)
    digest = hashlib.sha256(hashed_bytes).digest()

    # HASH_VALUE item (1BS, size=9: 1 header + 8 sha256 words)
    words.append(PICOBIN_ITEM_1BS_HASH_VALUE | (9 << 8))
    words.extend(struct.unpack("<8I", digest))

    # LAST item: [7:0]=0xFF, [23:8]=sum of item words before LAST
    item_words_total = len(words) - 1  # exclude MARKER_START
    words.append(PICOBIN_ITEM_LAST | ((item_words_total & 0xFFFF) << 8))
    words.append(0)  # relative link = 0 (self-loop)
    words.append(PICOBIN_BLOCK_MARKER_END)

    return struct.pack(f"<{len(words)}I", *words)


# ---------------------------------------------------------------------------
# Pure-Python UF2 packer & decoder
# ---------------------------------------------------------------------------

def build_uf2(chunks: list[tuple[int, bytes]], family_id: int) -> bytes:
    """Pack (address, bytes) regions into a non-overlapping sorted UF2 image."""
    pages: list[tuple[int, bytes]] = []
    for addr, data in chunks:
        if addr & 255:
            raise ValueError(f"UF2 address {addr:#010x} is not 256-byte aligned")
        for off in range(0, len(data), 256):
            piece = data[off : off + 256]
            if len(piece) < 256:
                piece = piece + b"\xFF" * (256 - len(piece))
            pages.append((addr + off, piece))
    pages.sort(key=lambda x: x[0])
    for (a, _), (b, _) in zip(pages, pages[1:]):
        if a + 256 > b:
            raise ValueError(f"UF2 regions overlap at {a:#010x} and {b:#010x}")
    n = len(pages)
    out = bytearray(n * 512)
    pad = b"\x00" * (476 - 256)
    end_magic = struct.pack("<I", UF2_MAGIC_END)
    for i, (addr, piece) in enumerate(pages):
        base = i * 512
        struct.pack_into(
            "<IIIIIIII", out, base,
            UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY,
            addr, 256, i, n, family_id,
        )
        out[base + 32 : base + 288] = piece
        out[base + 288 : base + 508] = pad
        out[base + 508 : base + 512] = end_magic
    return bytes(out)


def decode_uf2(uf2_bytes: bytes) -> tuple[int, dict[int, bytes]]:
    """Decode and validate a UF2 image; returns (family_id, {addr: 256B_page})."""
    if len(uf2_bytes) == 0 or (len(uf2_bytes) % 512) != 0:
        raise ValueError(f"UF2 length {len(uf2_bytes)} is not a positive multiple of 512")
    nblocks = len(uf2_bytes) // 512
    pages: dict[int, bytes] = {}
    fam_seen: Optional[int] = None
    for i in range(nblocks):
        off = i * 512
        m0, m1, flags, addr, psz, bno, total, fam = struct.unpack_from("<IIIIIIII", uf2_bytes, off)
        mend, = struct.unpack_from("<I", uf2_bytes, off + 508)
        if m0 != UF2_MAGIC0 or m1 != UF2_MAGIC1 or mend != UF2_MAGIC_END:
            raise ValueError(f"bad UF2 magic at block {i}")
        if bno != i or total != nblocks:
            raise ValueError(f"bad UF2 block index {bno}/{total} at block {i}/{nblocks}")
        if psz > 476:
            raise ValueError(f"invalid UF2 payload size {psz} at block {i}")
        if flags & UF2_FLAG_FAMILY:
            if fam_seen is None:
                fam_seen = fam
            elif fam != fam_seen:
                raise ValueError(f"mixed UF2 family IDs: {fam_seen:#x} vs {fam:#x}")
        if addr in pages:
            raise ValueError(f"duplicate UF2 block address {addr:#010x}")
        pages[addr] = uf2_bytes[off + 32 : off + 32 + psz]
    return fam_seen or 0, pages


def _sparse_flash_chunks(base_addr: int, image: bytes, *, keep_head_sectors: int = 2) -> list[tuple[int, bytes]]:
    """Emit all non-0xFF 4 KB sectors (plus first `keep_head_sectors` sectors) as contiguous chunks."""
    chunks: list[tuple[int, bytes]] = []
    cur_start: Optional[int] = None
    cur_buf = bytearray()
    n_sec = (len(image) + 4095) // 4096
    erased = b"\xFF" * 4096
    for s in range(n_sec):
        sec = image[s * 4096 : (s + 1) * 4096]
        keep = (s < keep_head_sectors) or (sec != erased[: len(sec)])
        if keep:
            if cur_start is None:
                cur_start = base_addr + s * 4096
            cur_buf.extend(sec)
        else:
            if cur_start is not None:
                chunks.append((cur_start, bytes(cur_buf)))
                cur_start = None
                cur_buf.clear()
    if cur_start is not None:
        chunks.append((cur_start, bytes(cur_buf)))
    return chunks


# ---------------------------------------------------------------------------
# mklfs_host auto-builder & runner
# ---------------------------------------------------------------------------

def ensure_mklfs_host(explicit_bin: Optional[pathlib.Path] = None) -> pathlib.Path:
    """Ensure tools/mklfs_host.c is compiled against src/fs/littlefs/lfs.c and up to date."""
    if explicit_bin is not None:
        return explicit_bin
    src_c = TOOLS_DIR / "mklfs_host.c"
    lfs_c = REPO_ROOT / "src" / "fs" / "littlefs" / "lfs.c"
    lfs_util_c = REPO_ROOT / "src" / "fs" / "littlefs" / "lfs_util.c"
    lfs_inc = REPO_ROOT / "src" / "fs" / "littlefs"

    h = hashlib.sha256(str(REPO_ROOT).encode()).hexdigest()[:12]
    out_bin = pathlib.Path(tempfile.gettempdir()) / f"btgw-mklfs-host-{h}"

    sources = [src_c, lfs_c, lfs_util_c, lfs_inc / "lfs.h", lfs_inc / "lfs_util.h"]
    newest_src = max(p.stat().st_mtime for p in sources)
    if out_bin.exists() and out_bin.stat().st_mtime >= newest_src:
        return out_bin

    tmp_bin = out_bin.with_suffix(".tmp")
    cmd = [
        "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", str(lfs_inc),
        "-DLFS_NAME_MAX=64", "-DLFS_NO_DEBUG", "-DLFS_NO_WARN", "-DLFS_NO_ERROR",
        str(src_c), str(lfs_c), str(lfs_util_c),
        "-o", str(tmp_bin),
    ]
    subprocess.check_call(cmd)
    os.replace(tmp_bin, out_bin)
    return out_bin


def build_littlefs_image(
    *,
    out_path: pathlib.Path,
    size_bytes: int,
    file_map: dict[str, pathlib.Path],
    block_size: int = 4096,
    mklfs_bin: Optional[pathlib.Path] = None,
) -> dict[str, Any]:
    """Pack `file_map` ({vol_path: host_path}) into a bit-exact LittleFS binary."""
    exe = ensure_mklfs_host(mklfs_bin)
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as mf:
        json.dump({k: str(v) for k, v in sorted(file_map.items())}, mf)
        map_path = pathlib.Path(mf.name)
    try:
        out = subprocess.check_output(
            [
                str(exe), "pack",
                "--out", str(out_path),
                "--size", str(size_bytes),
                "--block-size", str(block_size),
                "--map", str(map_path),
                "--json",
            ],
            text=True,
        )
        return json.loads(out)
    finally:
        if map_path.exists():
            map_path.unlink()


def verify_littlefs_image(
    img_path: pathlib.Path,
    *,
    size_bytes: Optional[int] = None,
    block_size: int = 4096,
    mklfs_bin: Optional[pathlib.Path] = None,
) -> dict[str, Any]:
    exe = ensure_mklfs_host(mklfs_bin)
    cmd = [str(exe), "verify", str(img_path), "--block-size", str(block_size), "--json"]
    if size_bytes is not None:
        cmd.extend(["--size", str(size_bytes)])
    out = subprocess.check_output(cmd, text=True)
    return json.loads(out)


# ---------------------------------------------------------------------------
# Optional PEX XIP Partition Builder (pex/runtime/pex_xip.c PXI1 format)
# ---------------------------------------------------------------------------

def build_pex_xip_image(pex_paths: list[pathlib.Path], part_size: int) -> bytes:
    """Build a PXI1 PEX partition image for PIC (Model B) or RAM-only (c5/c6) .pex modules."""
    if part_size < 3 * 4096 or (part_size % 4096) != 0:
        raise ValueError(f"PEX partition size must be >= 12 KB and 4 KB aligned, got {part_size}")
    total_sectors = part_size // 4096
    img = bytearray(b"\xFF" * part_size)
    entries_raw = bytearray()
    cur_sec = 2  # sectors 0 & 1 hold the dual-copy PXI1 index

    for p in pex_paths:
        raw = p.read_bytes()
        if len(raw) < PEX_HEADER_SIZE:
            raise ValueError(f"PEX file too small: {p}")
        magic, fmaj, fmin, hsize, target, file_size = struct.unpack_from("<IHHHHI", raw, 0)
        if magic != PEX_MAGIC or file_size != len(raw):
            raise ValueError(f"invalid .pex header in {p}")
        _feat, _amaj, _amin, flags, version, _img_sz, text, ro, data_sz, bss, _stk, _ent, nsec, sec_off, image_off, _crc = struct.unpack_from(
            "<IHHIIIIIIIIIIIII", raw, 16
        )
        build_id = raw[76:92]
        if not (flags & PEX_F_PIC) and target not in PEX_RAM_ONLY_TARGETS:
            raise ValueError(
                f"PEX module {p.name} is Model A XIP (non-PIC, target={target:#x}); "
                "offline relocation requires runtime install or --pex-bin"
            )
        has_sig = False
        mod_name = p.name.split(".", 1)[0]
        for s_i in range(nsec):
            stype, _sflags, soff, ssz = struct.unpack_from("<HHII", raw, sec_off + 12 * s_i)
            if stype == PEX_SEC_SIG:
                has_sig = True
            elif stype == PEX_SEC_META and soff + ssz <= len(raw):
                # META section begins with NUL-terminated module name string
                cand = raw[soff : soff + min(ssz, 24)].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
                if cand:
                    mod_name = cand

        need_secs = (len(raw) + 4095) // 4096
        if cur_sec + need_secs > total_sectors:
            raise ValueError(f"PEX partition full ({part_size} B) while adding {p.name}")
        off = cur_sec * 4096
        img[off : off + len(raw)] = raw

        name_b = mod_name.encode("ascii", errors="ignore")[:23].ljust(24, b"\x00")
        state = 0x03 if has_sig else 0x02  # ES_VERIFIED | (ES_SIGNED if sig)
        ent = struct.pack(
            "<16s24sIIIIIIIIIIII",
            build_id,
            name_b,
            cur_sec,
            len(raw),
            version,
            flags,
            target,
            image_off,
            text + ro,
            data_sz + bss,
            0,  # code_base (0 = Model B / ram-only)
            0,  # rw_base
            0,  # aoff
            state,
        )
        assert len(ent) == PEX_IX_ENT_SIZE
        entries_raw.extend(ent)
        cur_sec += need_secs

    n_ent = len(pex_paths)
    if n_ent > PEX_IX_MAX:
        raise ValueError(f"too many PEX modules ({n_ent} > {PEX_IX_MAX})")

    hdr_no_crc = struct.pack(
        "<IIHHI7I4II",
        PEX_IX_MAGIC, 1, n_ent, PEX_IX_ENT_SIZE, total_sectors,
        0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0,
        0,
    )
    assert len(hdr_no_crc) == PEX_IX_HDR_SIZE
    crc = zlib.crc32(hdr_no_crc)
    crc = zlib.crc32(entries_raw, crc) & 0xFFFFFFFF
    hdr = hdr_no_crc[:-4] + struct.pack("<I", crc)
    ix_buf = (hdr + bytes(entries_raw)).ljust(PEX_IX_BYTES, b"\x00")
    img[0:PEX_IX_BYTES] = ix_buf
    return bytes(img)


# ---------------------------------------------------------------------------
# ESP32 Partition Table CSV parser, Binary encoder & Merged Factory Builder
# ---------------------------------------------------------------------------

_ESP_TYPES = {"app": 0x00, "data": 0x01}
_ESP_SUBTYPES_APP = {
    "factory": 0x00,
    **{f"ota_{i}": 0x10 + i for i in range(16)},
    "test": 0x20,
}
_ESP_SUBTYPES_DATA = {
    "ota": 0x00, "phy": 0x01, "nvs": 0x02, "coredump": 0x03, "nvs_keys": 0x04,
    "efuse": 0x05, "undefined": 0x06, "esphttpd": 0x80, "fat": 0x81, "spiffs": 0x82,
    "littlefs": 0x82,
}


def parse_esp_partitions_csv(csv_text: str) -> list[dict[str, Any]]:
    parts: list[dict[str, Any]] = []
    cur_off = 0x9000
    for raw_line in csv_text.splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        cols = [c.strip() for c in line.split(",")]
        if len(cols) < 5:
            raise ValueError(f"invalid partitions.csv row: {raw_line!r}")
        name, t_str, st_str, off_str, sz_str = cols[:5]
        flags_str = cols[5] if len(cols) > 5 else ""

        ptype = _ESP_TYPES[t_str.lower()] if t_str.lower() in _ESP_TYPES else int(t_str, 0)
        if ptype == 0x00 and st_str.lower() in _ESP_SUBTYPES_APP:
            subtype = _ESP_SUBTYPES_APP[st_str.lower()]
        elif ptype == 0x01 and st_str.lower() in _ESP_SUBTYPES_DATA:
            subtype = _ESP_SUBTYPES_DATA[st_str.lower()]
        else:
            subtype = int(st_str, 0)

        size = parse_size_str(sz_str)
        if off_str:
            offset = parse_size_str(off_str)
        else:
            align = 0x10000 if ptype == 0x00 else 0x1000
            offset = (cur_off + align - 1) & ~(align - 1)
        cur_off = offset + size

        flags = 0
        if "encrypted" in flags_str.lower():
            flags |= 1 << 0
        if "readonly" in flags_str.lower():
            flags |= 1 << 1

        parts.append({
            "name": name,
            "type": ptype,
            "subtype": subtype,
            "offset": offset,
            "size": size,
            "flags": flags,
        })
    return parts


def build_esp_partition_table_bin(parts: list[dict[str, Any]]) -> bytes:
    entries = bytearray()
    for p in parts:
        label = p["name"].encode("utf-8")[:15].ljust(16, b"\x00")
        entries.extend(
            struct.pack("<2sBBII16sI", b"\xAA\x50", p["type"], p["subtype"], p["offset"], p["size"], label, p["flags"])
        )
    md5_digest = hashlib.md5(entries).digest()
    entries.extend(b"\xEB\xEB" + b"\xFF" * 14 + md5_digest)
    if len(entries) > 0xC00:
        raise ValueError("ESP partition table exceeds 3072 bytes")
    return bytes(entries).ljust(0xC00, b"\xFF")


def default_esp_bootloader_offset(chip: str) -> int:
    c = chip.lower()
    if c == "esp32c5":
        return 0x2000
    if c in ("esp32", "esp32s2"):
        return 0x1000
    return 0x0  # esp32c6, esp32c3, esp32s3, esp32h2


# ---------------------------------------------------------------------------
# Factory image builder (RP2350 / RP2040 / ESP32)
# ---------------------------------------------------------------------------

def _collect_factory_lfs_files(
    *,
    assets_dir: Optional[pathlib.Path],
    assets_prefix: str,
    cfg_files: list[tuple[pathlib.Path, str]],
    lua_dir: Optional[pathlib.Path],
    extra_files: list[tuple[pathlib.Path, str]],
    pkg_id: str,
    version: str,
    board: str,
    arch: str,
    fw_sha256: str,
    tmp_dir: pathlib.Path,
) -> tuple[dict[str, pathlib.Path], dict[str, Any]]:
    file_map: dict[str, pathlib.Path] = {}
    manifest_files: dict[str, dict[str, Any]] = {}

    def add_file(vol_path: str, host_path: pathlib.Path) -> None:
        vp = vol_path.lstrip("/")
        file_map[vp] = host_path
        raw = host_path.read_bytes()
        manifest_files[vp] = {"size": len(raw), "sha256": sha256_hex(raw)}

    if assets_dir is not None:
        aprefix = assets_prefix.strip("/")
        for p in sorted(assets_dir.rglob("*")):
            if p.is_file():
                rel = p.relative_to(assets_dir).as_posix()
                add_file(f"{aprefix}/{rel}" if aprefix else rel, p)

    for host_p, dst in cfg_files:
        dst_norm = dst.lstrip("/")
        if not dst_norm.startswith("cfg/"):
            dst_norm = "cfg/" + dst_norm
        add_file(dst_norm, host_p)

    if lua_dir is not None:
        for p in sorted(lua_dir.rglob("*")):
            if p.is_file():
                rel = p.relative_to(lua_dir).as_posix()
                add_file(f"lua/{rel}", p)

    for host_p, dst in extra_files:
        add_file(dst.lstrip("/"), host_p)

    last_completed = {
        "schema": COMPLETED_SCHEMA,
        "pkg_id": pkg_id,
        "version": version,
        "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "factory": True,
        "board": board,
        "arch": arch,
        "fw_sha256": fw_sha256,
        "files": manifest_files,
    }
    lc_path = tmp_dir / "last_completed.json"
    lc_path.write_text(json.dumps(last_completed, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    file_map["ota/last_completed.json"] = lc_path
    return file_map, last_completed


def build_factory_rp2350(
    *,
    partitions_json: pathlib.Path,
    fw_path: pathlib.Path,
    out_uf2: pathlib.Path,
    wifi_blob_path: Optional[pathlib.Path] = None,
    pt_bin_path: Optional[pathlib.Path] = None,
    assets_dir: Optional[pathlib.Path] = None,
    assets_prefix: str = "web",
    cfg_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    lua_dir: Optional[pathlib.Path] = None,
    extra_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    pex_bin_path: Optional[pathlib.Path] = None,
    pex_files: Optional[list[pathlib.Path]] = None,
    out_lfs_path: Optional[pathlib.Path] = None,
    version: Optional[str] = None,
    pkg_id: Optional[str] = None,
    board: str = "",
    arch: str = "rp2350",
    allow_tbyb: bool = False,
    sparse_lfs: bool = True,
    mklfs_bin: Optional[pathlib.Path] = None,
) -> dict[str, Any]:
    pt_cfg = json.loads(partitions_json.read_text(encoding="utf-8"))
    parts = pt_cfg["partitions"]

    main_a = next((p for p in parts if p.get("name") == "Main A"), None)
    if main_a is None:
        raise ValueError(f"{partitions_json}: missing 'Main A' partition")
    a_off = parse_size_str(main_a["start"])
    a_size = parse_size_str(main_a["size"])

    lfs_part = next((p for p in parts if p.get("name") == "LittleFS"), None)
    if lfs_part is None:
        raise ValueError(f"{partitions_json}: missing 'LittleFS' partition")
    lfs_off = parse_size_str(lfs_part["start"])
    lfs_size = parse_size_str(lfs_part["size"])

    wifi_part = next((p for p in parts if "cyw43-firmware" in p.get("families", [])), None)
    pex_part = next((p for p in parts if p.get("name") == "PEX"), None)

    fw_bytes = fw_path.read_bytes()
    if len(fw_bytes) > a_size:
        raise ValueError(f"firmware ({len(fw_bytes)} B) exceeds Main A size ({a_size} B)")
    if not allow_tbyb and is_rp2350_tbyb(fw_bytes):
        raise ValueError(
            f"{fw_path} is a try-before-you-buy (TBYB) image; it will not boot on a normal "
            "factory boot. Rebuild with -DBTGW_TBYB=OFF!"
        )

    if not version:
        version = ota_delta.extract_firmware_version(fw_bytes) or "0.0.0"
    if not pkg_id:
        pkg_id = make_pkg_id(board or partitions_json.stem, version)

    pt_bytes = pt_bin_path.read_bytes() if pt_bin_path else build_rp2350_partition_table(pt_cfg)
    if len(pt_bytes) > a_off:
        raise ValueError(f"partition table ({len(pt_bytes)} B) exceeds unpartitioned area ({a_off} B)")

    chunks: list[tuple[int, bytes]] = [
        (XIP_BASE, pt_bytes),
        (XIP_BASE + a_off, fw_bytes),
    ]

    if wifi_part is not None:
        w_off = parse_size_str(wifi_part["start"])
        w_size = parse_size_str(wifi_part["size"])
        if wifi_blob_path is not None:
            wb = wifi_blob_path.read_bytes()
            if len(wb) > w_size:
                raise ValueError(f"Wi-Fi blob ({len(wb)} B) exceeds partition size ({w_size} B)")
            chunks.append((XIP_BASE + w_off, wb))

    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        file_map, _lc = _collect_factory_lfs_files(
            assets_dir=assets_dir,
            assets_prefix=assets_prefix,
            cfg_files=cfg_files or [],
            lua_dir=lua_dir,
            extra_files=extra_files or [],
            pkg_id=pkg_id,
            version=version,
            board=board,
            arch=arch,
            fw_sha256=sha256_hex(fw_bytes),
            tmp_dir=tdp,
        )
        lfs_img_path = out_lfs_path or (tdp / "littlefs.bin")
        lfs_info = build_littlefs_image(
            out_path=lfs_img_path,
            size_bytes=lfs_size,
            file_map=file_map,
            mklfs_bin=mklfs_bin,
        )
        lfs_verify = verify_littlefs_image(lfs_img_path, size_bytes=lfs_size, mklfs_bin=mklfs_bin)
        lfs_bytes = lfs_img_path.read_bytes()

    if sparse_lfs:
        chunks.extend(_sparse_flash_chunks(XIP_BASE + lfs_off, lfs_bytes, keep_head_sectors=2))
    else:
        chunks.append((XIP_BASE + lfs_off, lfs_bytes))

    pex_included = False
    if pex_bin_path is not None or pex_files:
        if pex_part is None:
            raise ValueError(f"{partitions_json}: no 'PEX' partition defined")
        pex_off = parse_size_str(pex_part["start"])
        pex_size = parse_size_str(pex_part["size"])
        if pex_bin_path is not None:
            pex_bytes = pex_bin_path.read_bytes()
            if len(pex_bytes) > pex_size:
                raise ValueError(f"PEX image ({len(pex_bytes)} B) exceeds PEX partition ({pex_size} B)")
        else:
            pex_bytes = build_pex_xip_image(pex_files or [], pex_size)
        chunks.extend(_sparse_flash_chunks(XIP_BASE + pex_off, pex_bytes, keep_head_sectors=2))
        pex_included = True

    uf2 = build_uf2(chunks, UF2_FAMILY_ABSOLUTE)
    out_uf2.parent.mkdir(parents=True, exist_ok=True)
    out_uf2.write_bytes(uf2)

    return {
        "ok": True,
        "target": "rp2350",
        "out": str(out_uf2),
        "uf2_bytes": len(uf2),
        "uf2_blocks": len(uf2) // 512,
        "pkg_id": pkg_id,
        "version": version,
        "regions": {
            "partition_table": {"addr": f"0x{XIP_BASE:08x}", "size": len(pt_bytes)},
            "main_a": {"addr": f"0x{XIP_BASE + a_off:08x}", "size": len(fw_bytes)},
            "wifi_blob": (
                {"addr": f"0x{XIP_BASE + parse_size_str(wifi_part['start']):08x}", "size": wifi_blob_path.stat().st_size}
                if (wifi_part and wifi_blob_path) else None
            ),
            "littlefs": {
                "addr": f"0x{XIP_BASE + lfs_off:08x}",
                "size": lfs_size,
                "used_blocks": lfs_info["used_blocks"],
                "files": len(lfs_verify["files"]),
            },
            "pex": (
                {"addr": f"0x{XIP_BASE + parse_size_str(pex_part['start']):08x}", "size": parse_size_str(pex_part["size"])}
                if (pex_included and pex_part) else None
            ),
        },
    }


def build_factory_rp2040(
    *,
    boot_path: pathlib.Path,
    fw_path: pathlib.Path,
    out_uf2: pathlib.Path,
    wifi_blob_path: Optional[pathlib.Path] = None,
    assets_dir: Optional[pathlib.Path] = None,
    assets_prefix: str = "web",
    cfg_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    lua_dir: Optional[pathlib.Path] = None,
    extra_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    pex_bin_path: Optional[pathlib.Path] = None,
    pex_files: Optional[list[pathlib.Path]] = None,
    out_lfs_path: Optional[pathlib.Path] = None,
    version: Optional[str] = None,
    pkg_id: Optional[str] = None,
    board: str = "pico_w",
    sparse_lfs: bool = True,
    mklfs_bin: Optional[pathlib.Path] = None,
) -> dict[str, Any]:
    import rp2040_pack  # noqa: E402

    m = rp2040_pack.load_map()
    xip = m["RP2040_XIP_BASE"]
    boot = boot_path.read_bytes()
    slot0 = fw_path.read_bytes()
    if len(boot) > m["RP2040_BOOT_CODE_BYTES"]:
        raise ValueError("RP2040 bootloader exceeds RP2040_BOOT_CODE_BYTES")
    if len(slot0) > m["RP2040_IMAGE_MAX"]:
        raise ValueError("RP2040 slot0 exceeds RP2040_IMAGE_MAX")

    major, minor = rp2040_pack.find_version(slot0, m["RP2040_VER_MAGIC"])
    ver_str = version or rp2040_pack.format_version(major, minor)
    if not pkg_id:
        pkg_id = make_pkg_id(board, ver_str)

    digest = hashlib.sha256(slot0).digest()
    trailer = rp2040_pack.seal_trailer(m, major, minor, slot0, digest)
    trailer_page = trailer + b"\xFF" * (256 - len(trailer))
    state = rp2040_pack.seal_state(m)

    chunks: list[tuple[int, bytes]] = [
        (xip, boot),
        (xip + m["RP2040_BOOT_STATE0"], state),
        (xip + m["RP2040_SLOT0_OFF"], slot0),
        (xip + m["RP2040_SLOT0_OFF"] + m["RP2040_TRAILER_SKIP"], trailer_page),
    ]
    if wifi_blob_path is not None:
        wb = wifi_blob_path.read_bytes()
        chunks.append((xip + m["RP2040_CYW43_OFF"], wb))

    lfs_off = m["RP2040_FS_OFF"]
    lfs_size = m["RP2040_FS_BYTES"]
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        file_map, _lc = _collect_factory_lfs_files(
            assets_dir=assets_dir,
            assets_prefix=assets_prefix,
            cfg_files=cfg_files or [],
            lua_dir=lua_dir,
            extra_files=extra_files or [],
            pkg_id=pkg_id,
            version=ver_str,
            board=board,
            arch="rp2040-arm",
            fw_sha256=digest.hex(),
            tmp_dir=tdp,
        )
        lfs_img_path = out_lfs_path or (tdp / "littlefs.bin")
        lfs_info = build_littlefs_image(out_path=lfs_img_path, size_bytes=lfs_size, file_map=file_map, mklfs_bin=mklfs_bin)
        lfs_verify = verify_littlefs_image(lfs_img_path, size_bytes=lfs_size, mklfs_bin=mklfs_bin)
        lfs_bytes = lfs_img_path.read_bytes()

    if sparse_lfs:
        chunks.extend(_sparse_flash_chunks(xip + lfs_off, lfs_bytes, keep_head_sectors=2))
    else:
        chunks.append((xip + lfs_off, lfs_bytes))

    if pex_bin_path is not None or pex_files:
        pex_size = m["RP2040_PEX_BYTES"]
        pex_bytes = pex_bin_path.read_bytes() if pex_bin_path else build_pex_xip_image(pex_files or [], pex_size)
        chunks.extend(_sparse_flash_chunks(xip + m["RP2040_PEX_OFF"], pex_bytes, keep_head_sectors=2))

    uf2 = build_uf2(chunks, UF2_FAMILY_RP2040)
    out_uf2.parent.mkdir(parents=True, exist_ok=True)
    out_uf2.write_bytes(uf2)
    return {
        "ok": True,
        "target": "rp2040",
        "out": str(out_uf2),
        "uf2_bytes": len(uf2),
        "uf2_blocks": len(uf2) // 512,
        "pkg_id": pkg_id,
        "version": ver_str,
        "littlefs_files": len(lfs_verify["files"]),
        "littlefs_used_blocks": lfs_info["used_blocks"],
    }


def build_factory_esp32(
    *,
    partitions_csv: pathlib.Path,
    bootloader_path: pathlib.Path,
    app_path: pathlib.Path,
    out_bin: pathlib.Path,
    ota_data_path: Optional[pathlib.Path] = None,
    partition_table_path: Optional[pathlib.Path] = None,
    flasher_args_out: Optional[pathlib.Path] = None,
    assets_dir: Optional[pathlib.Path] = None,
    assets_prefix: str = "web",
    cfg_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    lua_dir: Optional[pathlib.Path] = None,
    extra_files: Optional[list[tuple[pathlib.Path, str]]] = None,
    pex_bin_path: Optional[pathlib.Path] = None,
    pex_files: Optional[list[pathlib.Path]] = None,
    out_lfs_path: Optional[pathlib.Path] = None,
    chip: str = "esp32c5",
    bootloader_offset: Optional[int] = None,
    partition_table_offset: int = 0x8000,
    flash_mode: str = "dio",
    flash_size: str = "4MB",
    flash_freq: str = "80m",
    version: Optional[str] = None,
    pkg_id: Optional[str] = None,
    board: str = "",
    mklfs_bin: Optional[pathlib.Path] = None,
) -> dict[str, Any]:
    parts = parse_esp_partitions_csv(partitions_csv.read_text(encoding="utf-8"))
    by_name = {p["name"]: p for p in parts}

    app_part = by_name.get("ota_0") or by_name.get("factory") or next((p for p in parts if p["type"] == 0x00), None)
    if app_part is None:
        raise ValueError(f"{partitions_csv}: no app/ota_0 partition found")
    ota_data_part = by_name.get("otadata") or next((p for p in parts if p["type"] == 0x01 and p["subtype"] == 0x00), None)
    lfs_part = by_name.get("littlefs")
    pex_part = by_name.get("pex")

    bl_off = bootloader_offset if bootloader_offset is not None else default_esp_bootloader_offset(chip)
    bl_bytes = bootloader_path.read_bytes()
    pt_bytes = partition_table_path.read_bytes() if partition_table_path else build_esp_partition_table_bin(parts)
    app_bytes = app_path.read_bytes()
    if len(app_bytes) > app_part["size"]:
        raise ValueError(f"app ({len(app_bytes)} B) exceeds {app_part['name']} size ({app_part['size']} B)")

    if not version:
        version = ota_delta.extract_firmware_version(app_bytes) or "0.0.0"
    if not pkg_id:
        pkg_id = make_pkg_id(board or chip, version)

    segments: list[tuple[str, int, bytes]] = [
        ("bootloader", bl_off, bl_bytes),
        ("partition-table", partition_table_offset, pt_bytes),
    ]
    if ota_data_part is not None:
        if ota_data_path is not None:
            od_bytes = ota_data_path.read_bytes()
        else:
            od_bytes = b"\xFF" * ota_data_part["size"]
        if len(od_bytes) > ota_data_part["size"]:
            raise ValueError(f"ota_data ({len(od_bytes)} B) exceeds otadata partition ({ota_data_part['size']} B)")
        segments.append(("otadata", ota_data_part["offset"], od_bytes))

    segments.append(("app", app_part["offset"], app_bytes))

    lfs_verify: Optional[dict[str, Any]] = None
    if lfs_part is not None:
        with tempfile.TemporaryDirectory() as td:
            tdp = pathlib.Path(td)
            file_map, _lc = _collect_factory_lfs_files(
                assets_dir=assets_dir,
                assets_prefix=assets_prefix,
                cfg_files=cfg_files or [],
                lua_dir=lua_dir,
                extra_files=extra_files or [],
                pkg_id=pkg_id,
                version=version,
                board=board or chip,
                arch=chip,
                fw_sha256=sha256_hex(app_bytes),
                tmp_dir=tdp,
            )
            lfs_img_path = out_lfs_path or (tdp / "littlefs.bin")
            build_littlefs_image(out_path=lfs_img_path, size_bytes=lfs_part["size"], file_map=file_map, mklfs_bin=mklfs_bin)
            lfs_verify = verify_littlefs_image(lfs_img_path, size_bytes=lfs_part["size"], mklfs_bin=mklfs_bin)
            lfs_bytes = lfs_img_path.read_bytes()
        segments.append(("littlefs", lfs_part["offset"], lfs_bytes))

    if pex_bin_path is not None or pex_files:
        if pex_part is None:
            raise ValueError(f"{partitions_csv}: no 'pex' partition defined")
        pex_bytes = pex_bin_path.read_bytes() if pex_bin_path else build_pex_xip_image(pex_files or [], pex_part["size"])
        if len(pex_bytes) > pex_part["size"]:
            raise ValueError(f"PEX image ({len(pex_bytes)} B) exceeds pex partition ({pex_part['size']} B)")
        segments.append(("pex", pex_part["offset"], pex_bytes))

    # Validate no overlapping segments & assemble merged binary at offset 0x0
    segments.sort(key=lambda x: x[1])
    for (n1, o1, b1), (n2, o2, _b2) in zip(segments, segments[1:]):
        if o1 + len(b1) > o2:
            raise ValueError(f"ESP32 segments overlap: {n1} ({o1:#x}..{o1+len(b1):#x}) and {n2} ({o2:#x})")

    total_len = max(off + len(blob) for _, off, blob in segments)
    merged = bytearray(b"\xFF" * total_len)
    for _name, off, blob in segments:
        merged[off : off + len(blob)] = blob

    out_bin.parent.mkdir(parents=True, exist_ok=True)
    out_bin.write_bytes(bytes(merged))

    fa_path = flasher_args_out or out_bin.with_name("flasher_args.json")
    flasher_args = {
        "write_flash_args": [
            "--flash-mode", flash_mode,
            "--flash-size", flash_size,
            "--flash-freq", flash_freq,
        ],
        "flash_settings": {
            "flash_mode": flash_mode,
            "flash_size": flash_size,
            "flash_freq": flash_freq,
        },
        "flash_files": {
            "0x0": out_bin.name,
        },
        "factory_image": {
            "offset": "0x0",
            "file": out_bin.name,
            "size": len(merged),
            "sha256": sha256_hex(bytes(merged)),
            "pkg_id": pkg_id,
            "version": version,
        },
        "partitions": {
            name: {"offset": f"0x{off:x}", "size": len(blob), "sha256": sha256_hex(blob)}
            for name, off, blob in segments
        },
        "extra_esptool_args": {
            "after": "hard-reset",
            "before": "default-reset",
            "stub": True,
            "chip": chip,
        },
    }
    fa_path.write_text(json.dumps(flasher_args, indent=2) + "\n", encoding="utf-8")

    return {
        "ok": True,
        "target": chip,
        "out": str(out_bin),
        "flasher_args": str(fa_path),
        "merged_bytes": len(merged),
        "pkg_id": pkg_id,
        "version": version,
        "littlefs_files": len(lfs_verify["files"]) if lfs_verify else 0,
        "segments": {name: {"offset": f"0x{off:x}", "size": len(blob)} for name, off, blob in segments},
    }


# ---------------------------------------------------------------------------
# Deployer (HTTP POST /api/ota + WS monitor, or fallback via ota_delta.py)
# ---------------------------------------------------------------------------

def _parse_host_port(host_str: str, default_port: int = 80) -> tuple[str, int]:
    s = host_str.strip()
    if "://" in s:
        u = urllib.parse.urlparse(s)
        return u.hostname or s, u.port or default_port
    if ":" in s and not s.startswith("["):
        h, p = s.rsplit(":", 1)
        return h, int(p)
    return s, default_port


def _ws_rpc(ws: Any, op: str, params: Optional[dict[str, Any]] = None, req_id: int = 1, timeout: float = 8.0) -> dict[str, Any]:
    req: dict[str, Any] = {"id": req_id, "op": op}
    if params is not None:
        req["params"] = params
    ws.send(req)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        raw = ws.recv(timeout=max(0.2, deadline - time.monotonic()))
        if raw is None:
            continue
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            continue
        if msg.get("id") == req_id:
            return msg
    raise TimeoutError(f"timed out waiting for RPC {op}")


def query_device_ota_identity(hostname: str, port: int, timeout: float = 5.0) -> dict[str, Any]:
    """Query `sys.info`, `ota.status`, and `sd.status` over Pipe WebSocket."""
    import wsapi  # noqa: E402

    info_res: dict[str, Any] = {}
    ota_res: dict[str, Any] = {}
    sd_res: dict[str, Any] = {}

    ws = wsapi.WS(hostname, port=port, timeout=timeout)
    try:
        try:
            info_res = _ws_rpc(ws, "sys.info", req_id=1, timeout=timeout).get("result", {}) or {}
        except Exception:
            info_res = {}
        try:
            ota_res = _ws_rpc(ws, "ota.status", req_id=2, timeout=timeout).get("result", {}) or {}
        except Exception:
            ota_res = {}
        try:
            sd_res = _ws_rpc(ws, "sd.status", req_id=3, timeout=timeout).get("result", {}) or {}
        except Exception:
            sd_res = {}
    finally:
        ws.close()

    build_info = info_res.get("build", {}) if isinstance(info_res.get("build"), dict) else {}
    pkg_info = ota_res.get("pkg", {}) if isinstance(ota_res.get("pkg"), dict) else {}

    board = str(info_res.get("board") or "")
    arch = str(info_res.get("arch") or build_info.get("arch") or ota_res.get("arch") or "")
    version = str(ota_res.get("version") or info_res.get("version") or "")
    running_fw_sha256 = str(
        ota_res.get("running_fw_sha256")
        or ota_res.get("active_fw_sha256")
        or ota_res.get("fw_sha256")
        or ota_res.get("file_sha256")
        or pkg_info.get("running_fw_sha256")
        or pkg_info.get("fw_sha256")
        or info_res.get("running_fw_sha256")
        or info_res.get("fw_sha256")
        or ""
    ).strip().lower()
    pkg_id = str(
        pkg_info.get("last_pkg_id")
        or (pkg_info.get("pkg_id") if pkg_info.get("phase") in ("complete", "idle", "", None) else "")
        or ota_res.get("last_pkg_id")
        or ota_res.get("pkg_id")
        or ""
    ).strip()

    return {
        "board": board,
        "arch": arch,
        "version": version,
        "running_fw_sha256": running_fw_sha256,
        "pkg_id": pkg_id,
        "sd_mounted": bool(sd_res.get("mounted", False)),
        "sys_info": info_res,
        "ota_status": ota_res,
    }


def prepare_deploy_payload(
    pkg_bytes: bytes,
    device_info: Optional[dict[str, Any]],
    *,
    cache_dir: Optional[str | pathlib.Path] = None,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
    unsigned: bool = False,
    auto_delta: bool = True,
) -> tuple[bytes, dict[str, Any], dict[str, Any]]:
    """Automatically build an in-memory delta `.ota.tar` against the PC release cache.

    When `pkg_bytes` is a full `.ota.tar` and `auto_delta` is True:
      - Looks up the board's currently running release in the PC full-tar cache by
        `running_fw_sha256`, `pkg_id`, or `(board, arch, version)`.
      - If found and target version != running version, runs `diff_ota_tars()` in memory
        and returns the minimal signed delta `.ota.tar` if smaller than the full tar.
      - Otherwise gracefully falls back to returning the original full `.ota.tar`.
    """
    tar_bytes, _ = unwrap_if_mcuboot(pkg_bytes)
    member_map = dict(parse_ustar(tar_bytes))
    manifest = json.loads(member_map["manifest.json"].decode("utf-8"))

    meta: dict[str, Any] = {
        "auto_delta": False,
        "base_tar": None,
        "full_bytes": len(tar_bytes),
        "upload_bytes": len(tar_bytes),
        "reason": "full",
    }
    if not auto_delta:
        meta["reason"] = "disabled"
        return tar_bytes, manifest, meta
    if not is_full_ota_package(manifest):
        meta["reason"] = "already_delta"
        return tar_bytes, manifest, meta
    if not device_info:
        meta["reason"] = "no_device_info"
        return tar_bytes, manifest, meta

    target = manifest.get("target", {}) if isinstance(manifest.get("target"), dict) else {}
    target_version = str(manifest.get("version", "") or "")
    run_version = str(device_info.get("version", "") or "")
    run_board = str(device_info.get("board", "") or target.get("board", "") or "")
    run_arch = str(device_info.get("arch", "") or target.get("arch", "") or "")
    run_fw_sha = str(device_info.get("running_fw_sha256", "") or "")
    run_pkg_id = str(device_info.get("pkg_id", "") or "")

    if run_version and target_version and run_version == target_version:
        meta["reason"] = "same_version"
        return tar_bytes, manifest, meta

    base_path = lookup_cached_full_tar(
        board=run_board,
        arch=run_arch,
        version=run_version,
        fw_sha256=run_fw_sha,
        pkg_id=run_pkg_id,
        cache_dir=cache_dir,
    )
    if base_path is None:
        meta["reason"] = "cache_miss"
        return tar_bytes, manifest, meta

    base_bytes = base_path.read_bytes()
    base_tar_raw, _ = unwrap_if_mcuboot(base_bytes)
    base_manifest = json.loads(dict(parse_ustar(base_tar_raw))["manifest.json"].decode("utf-8"))
    if base_manifest.get("version") and base_manifest.get("version") == target_version:
        meta["reason"] = "same_version"
        return tar_bytes, manifest, meta

    try:
        delta_tar, delta_manifest = diff_ota_tars(
            base_tar_raw,
            tar_bytes,
            key_path=key_path,
            unsigned=unsigned,
        )
    except Exception as exc:
        meta["reason"] = f"diff_failed:{exc}"
        return tar_bytes, manifest, meta

    if len(delta_tar) < len(tar_bytes):
        meta["auto_delta"] = True
        meta["base_tar"] = str(base_path)
        meta["upload_bytes"] = len(delta_tar)
        meta["reason"] = "ok"
        return delta_tar, delta_manifest, meta

    meta["reason"] = "delta_not_smaller"
    return tar_bytes, manifest, meta


def deploy_http(
    pkg_path: pathlib.Path,
    *,
    host: str,
    stage: str = "auto",
    arm: bool = True,
    reboot: bool = True,
    allow_unsigned: bool = False,
    monitor: bool = True,
    auto_confirm: bool = False,
    timeout_s: float = 300.0,
    cache_dir: Optional[str | pathlib.Path] = None,
    auto_delta: bool = True,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
) -> int:
    import wsapi  # noqa: E402

    hostname, port = _parse_host_port(host, 80)
    raw = pkg_path.read_bytes()

    # 1. Inspect device via WS sys.info + ota.status + sd.status
    dev_info: Optional[dict[str, Any]] = None
    sd_mounted = False
    try:
        dev_info = query_device_ota_identity(hostname, port, timeout=5.0)
        sd_mounted = bool(dev_info.get("sd_mounted", False))
        print(
            f"target: {hostname}:{port} board={dev_info.get('board') or '?'} "
            f"arch={dev_info.get('arch') or '?'} ver={dev_info.get('version') or '?'} "
            f"sd_mounted={sd_mounted}"
        )
    except Exception as exc:
        print(f"warning: pre-flight WS inspect skipped ({exc})", file=sys.stderr)

    # 1b. Auto-delta against PC full-tar release cache when deploying a full .ota.tar
    tar_bytes, _final_manifest, dmeta = prepare_deploy_payload(
        raw,
        dev_info,
        cache_dir=cache_dir,
        key_path=key_path,
        unsigned=allow_unsigned,
        auto_delta=auto_delta,
    )
    upload_label = pkg_path.name
    if dmeta["auto_delta"]:
        saved_pct = 100.0 * (1.0 - (dmeta["upload_bytes"] / max(1, dmeta["full_bytes"])))
        base_name = pathlib.Path(dmeta["base_tar"]).name if dmeta["base_tar"] else "?"
        print(
            f"auto-delta: diffed against cached {base_name} "
            f"({dmeta['upload_bytes']} B delta vs {dmeta['full_bytes']} B full, {saved_pct:.1f}% saved)"
        )
        upload_label = f"{pkg_path.stem}.auto-delta.ota.tar"
    elif auto_delta and dmeta["reason"].startswith("diff_failed:"):
        print(
            f"warning: auto-delta skipped ({dmeta['reason']}); pushing full .ota.tar",
            file=sys.stderr,
        )

    eff_stage = stage
    if stage == "auto":
        eff_stage = "sd" if sd_mounted else "auto"

    # 2. Upload via HTTP POST /api/ota
    qs = urllib.parse.urlencode({
        "stage": eff_stage,
        "arm": "1" if arm else "0",
        "reboot": "1" if reboot else "0",
        "allow_unsigned": "1" if allow_unsigned else "0",
    })
    url_path = f"/api/ota?{qs}"
    print(f"uploading {upload_label} ({len(tar_bytes)} B) -> http://{hostname}:{port}{url_path} ...")
    t0 = time.monotonic()
    conn = http.client.HTTPConnection(hostname, port, timeout=max(60.0, timeout_s))
    try:
        conn.request(
            "POST",
            url_path,
            body=tar_bytes,
            headers={
                "Content-Type": "application/x-tar",
                "Content-Length": str(len(tar_bytes)),
            },
        )
        resp = conn.getresponse()
        body = resp.read().decode("utf-8", errors="replace")
    finally:
        conn.close()

    elapsed = time.monotonic() - t0
    rate = (len(tar_bytes) / 1024.0) / max(0.01, elapsed)
    print(f"HTTP {resp.status} in {elapsed:.1f}s ({rate:.1f} KB/s): {body.strip()}")
    if resp.status < 200 or resp.status >= 300:
        return 1

    try:
        rj = json.loads(body)
    except json.JSONDecodeError:
        rj = {}
    if rj and rj.get("ok") is False:
        print(f"ERROR: device rejected OTA: {rj}", file=sys.stderr)
        return 1

    pkg_id = rj.get("pkg_id", "")
    if not monitor or rj.get("phase") == "complete":
        return 0

    has_coproc = any(
        isinstance(s, dict) and s.get("op") == "coproc_flash"
        for s in (final_manifest.get("steps", []) if isinstance(final_manifest, dict) else [])
    )
    eff_timeout_s = max(float(timeout_s), 300.0) if has_coproc else float(timeout_s)

    # 3. Monitor ota.progress / ota.state / ota.done (+ esp_flasher.* when RF
    #    co-processor is flashing) over WS across reboot — fully autonomous.
    deadline = time.monotonic() + eff_timeout_s
    confirmed_sent = False
    last_phase = rj.get("phase", "")
    last_wait_log = 0.0
    print(
        f"monitoring OTA progress (pkg_id={pkg_id or '?'}, "
        f"coproc={'yes' if has_coproc else 'no'}, timeout={eff_timeout_s:.0f}s)..."
    )

    while time.monotonic() < deadline:
        try:
            ws = wsapi.WS(hostname, port=port, timeout=5)
        except OSError:
            now_m = time.monotonic()
            if now_m - last_wait_log >= 10.0:
                note = "rebooting / flashing RF co-processor" if has_coproc else "rebooting"
                print(f"[waiting] device unreachable ({note}; reconnecting...)")
                last_wait_log = now_m
            time.sleep(1.5)
            continue

        try:
            sub_events = ["ota.progress", "ota.state", "ota.done"]
            if has_coproc:
                sub_events.extend(["esp_flasher.progress", "esp_flasher.event"])
            _ws_rpc(ws, "sys.sub", {"events": sub_events}, req_id=10, timeout=5)
            st_rsp = _ws_rpc(ws, "ota.status", req_id=11, timeout=5)
            st_res = st_rsp.get("result", {})
            if st_res:
                ph = st_res.get("phase", "")
                if ph and ph != last_phase:
                    print(f"[state] phase={ph} tbyb_remaining={st_res.get('tbyb_remaining_s', '-')}")
                    last_phase = ph
                if ph == "complete":
                    print("OTA complete!")
                    return 0
                if ph in ("reverted", "error"):
                    print(f"OTA failed: phase={ph} error={st_res.get('error', '')}", file=sys.stderr)
                    return 1
                if ph == "awaiting_confirm" and not confirmed_sent:
                    if auto_confirm:
                        _ws_rpc(ws, "ota.confirm", {"pkg_id": pkg_id} if pkg_id else {}, req_id=12, timeout=5)
                        print("sent ota.confirm")
                        confirmed_sent = True

            while time.monotonic() < deadline:
                msg_raw = ws.recv(timeout=2.0)
                if msg_raw is None:
                    continue
                try:
                    ev = json.loads(msg_raw)
                except json.JSONDecodeError:
                    continue
                ev_name = ev.get("ev")
                if ev_name == "ota.progress":
                    print(
                        f"[progress] phase={ev.get('phase')} step={ev.get('step')}/{ev.get('step_count')} "
                        f"{ev.get('step_id','')} ({ev.get('pct',0)}%)"
                    )
                elif ev_name == "esp_flasher.progress":
                    print(
                        f"[coproc] phase={ev.get('phase','?')} "
                        f"({ev.get('pct',0)}% {ev.get('bytes',0)}/{ev.get('total',0)} B)"
                    )
                elif ev_name == "esp_flasher.event":
                    print(f"[coproc] event={ev.get('event','?')} detail={ev.get('detail','')}")
                elif ev_name == "ota.state":
                    ph = ev.get("phase", "")
                    last_phase = ph
                    gates = ev.get("gates", [])
                    g_str = " ".join(f"{g.get('type')}={g.get('state')}" for g in gates)
                    print(f"[state] phase={ph} rem={ev.get('tbyb_remaining_s','-')}s {g_str}".strip())
                    if ph == "awaiting_confirm" and not confirmed_sent:
                        do_confirm = auto_confirm
                        if not do_confirm and sys.stdin.isatty():
                            ans = input("Confirm TBYB update? [y/N]: ").strip().lower()
                            do_confirm = ans in ("y", "yes")
                        if do_confirm:
                            _ws_rpc(ws, "ota.confirm", {"pkg_id": pkg_id} if pkg_id else {}, req_id=13, timeout=5)
                            print("sent ota.confirm")
                            confirmed_sent = True
                elif ev_name == "ota.done":
                    ok = bool(ev.get("ok"))
                    print(f"[done] ok={ok} phase={ev.get('phase')} version={ev.get('version')} err={ev.get('error','')}")
                    return 0 if ok else 1
        except Exception:
            time.sleep(1.5)
        finally:
            ws.close()

    print("ERROR: timed out waiting for OTA completion", file=sys.stderr)
    return 1


def deploy_smp_fallback(
    pkg_path: pathlib.Path,
    *,
    ws: Optional[str] = None,
    ble: Optional[str] = None,
    serial: Optional[str] = None,
    baud: int = 115200,
    no_confirm: bool = False,
    cache_dir: Optional[str | pathlib.Path] = None,
    auto_delta: bool = True,
    key_path: Optional[pathlib.Path] = DEFAULT_KEY_PATH,
    allow_unsigned: bool = False,
) -> int:
    raw = pkg_path.read_bytes()
    tmp_path: Optional[pathlib.Path] = None
    upload_path = pkg_path
    try:
        if ws and auto_delta:
            try:
                ws_host, ws_port = _parse_host_port(ws, 80)
                dev_info = query_device_ota_identity(ws_host, ws_port, timeout=5.0)
                tar_bytes, final_manifest, dmeta = prepare_deploy_payload(
                    raw,
                    dev_info,
                    cache_dir=cache_dir,
                    key_path=key_path,
                    unsigned=allow_unsigned,
                    auto_delta=True,
                )
                if dmeta["auto_delta"]:
                    saved_pct = 100.0 * (1.0 - (dmeta["upload_bytes"] / max(1, dmeta["full_bytes"])))
                    base_name = pathlib.Path(dmeta["base_tar"]).name if dmeta["base_tar"] else "?"
                    print(
                        f"auto-delta: diffed against cached {base_name} "
                        f"({dmeta['upload_bytes']} B delta vs {dmeta['full_bytes']} B full, {saved_pct:.1f}% saved)"
                    )
                    wrapped, _ = ota_delta.wrap_mcuboot(tar_bytes, final_manifest.get("version", "0.0.0"))
                    tf = tempfile.NamedTemporaryFile(suffix=".ota.mcuboot.bin", delete=False)
                    tf.write(wrapped)
                    tf.close()
                    tmp_path = pathlib.Path(tf.name)
                    upload_path = tmp_path
            except Exception as exc:
                print(f"warning: WS auto-delta skipped ({exc})", file=sys.stderr)

        if tmp_path is None and not is_mcuboot_wrapped(raw):
            members = parse_ustar(raw)
            manifest = json.loads(dict(members)["manifest.json"].decode("utf-8"))
            wrapped, _ = ota_delta.wrap_mcuboot(raw, manifest.get("version", "0.0.0"))
            tf = tempfile.NamedTemporaryFile(suffix=".ota.mcuboot.bin", delete=False)
            tf.write(wrapped)
            tf.close()
            tmp_path = pathlib.Path(tf.name)
            upload_path = tmp_path

        cmd = [sys.executable, str(TOOLS_DIR / "ota_delta.py"), "ota", "--raw-upload"]
        if ws:
            cmd.extend(["--ws", ws])
        if ble:
            cmd.extend(["--ble", ble])
        if serial:
            cmd.extend(["--serial", serial, "--baud", str(baud)])
        if no_confirm:
            cmd.append("--no-confirm")
        cmd.append(str(upload_path))
        return subprocess.call(cmd)
    finally:
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink()


# ---------------------------------------------------------------------------
# CLI Parsing & Subcommand Dispatch
# ---------------------------------------------------------------------------

def _parse_local_dst_arg(spec: str, default_prefix: str = "") -> tuple[pathlib.Path, str]:
    if ":" in spec:
        local_s, dst = spec.split(":", 1)
        return pathlib.Path(local_s), dst.lstrip("/")
    p = pathlib.Path(spec)
    dst = f"{default_prefix}/{p.name}" if default_prefix else p.name
    return p, dst.lstrip("/")


def _parse_pex_arg(spec: str, default_start: bool, default_autostart: bool) -> dict[str, Any]:
    parts = spec.split(":")
    p = pathlib.Path(parts[0])
    name = parts[1] if len(parts) >= 2 and parts[1] else p.name.split(".", 1)[0]
    return {
        "path": p,
        "name": name,
        "start_after": default_start,
        "autostart": default_autostart,
    }


def _build_tbyb_from_args(args: argparse.Namespace) -> Optional[dict[str, Any]]:
    if args.tbyb_json:
        p = pathlib.Path(args.tbyb_json)
        if p.is_file():
            return json.loads(p.read_text(encoding="utf-8"))
        return json.loads(args.tbyb_json)

    has_tbyb_flags = any([
        args.tbyb_mode is not None,
        args.tbyb_ping,
        args.tbyb_uplink,
        args.tbyb_ble_ready,
        args.tbyb_timeout is not None,
    ])
    if not has_tbyb_flags and not args.fw:
        return None

    gates: list[dict[str, Any]] = []
    for iface in (args.tbyb_uplink or []):
        gates.append({"type": "uplink", "interface": iface, "timeout_s": 45})
    for host in (args.tbyb_ping or []):
        gates.append({"type": "icmp_ping", "host": host, "count": 2, "timeout_s": 60})
    if args.tbyb_ble_ready:
        gates.append({"type": "ble_ready", "timeout_s": 30})

    return {
        "mode": args.tbyb_mode or "auto",
        "timeout_s": args.tbyb_timeout if args.tbyb_timeout is not None else 180,
        "min_uptime_s": args.tbyb_min_uptime,
        "revert_configs_on_fail": not args.no_revert_configs,
        "gates": gates,
        "manual_channels": ["pipe", "mcumgr_ble", "mcumgr_udp"],
    }


def cmd_pack(args: argparse.Namespace) -> int:
    cfg_files: list[tuple[pathlib.Path, str]] = []
    for spec in (args.cfg or []):
        cfg_files.append(_parse_local_dst_arg(spec, "cfg"))
    if args.cfg_dir:
        cdir = pathlib.Path(args.cfg_dir)
        for p in sorted(cdir.rglob("*")):
            if p.is_file():
                cfg_files.append((p, "cfg/" + p.relative_to(cdir).as_posix()))

    extra_files = [_parse_local_dst_arg(s) for s in (args.file or [])]
    pex_files = [_parse_pex_arg(s, args.pex_start_after, args.pex_autostart) for s in (args.pex or [])]

    rp2350_body: Optional[bool] = None
    if args.rp2350_body:
        rp2350_body = True
    elif args.no_rp2350_body:
        rp2350_body = False

    tbyb = _build_tbyb_from_args(args)
    key_path = pathlib.Path(args.key) if args.key else DEFAULT_KEY_PATH

    tar_bytes, manifest = pack_package(
        version=args.version,
        pkg_id=args.pkg_id,
        board=args.board or "",
        arch=args.arch or "",
        pex_arch=args.pex_arch or "",
        min_fw_version=args.min_fw_version or "",
        stage_index=args.stage_index,
        stage_total=args.stage_total,
        requires_pkg_id=args.requires_pkg_id or "",
        prefer_stage=args.prefer_stage,
        allow_streaming=not args.no_streaming,
        tbyb=tbyb,
        cfg_files=cfg_files,
        assets_dir=pathlib.Path(args.assets_dir) if args.assets_dir else None,
        assets_base=pathlib.Path(args.assets_base) if args.assets_base else None,
        assets_prefix=args.assets_prefix,
        extra_files=extra_files,
        deletes=args.delete or [],
        pex_files=pex_files,
        pex_base_dir=pathlib.Path(args.pex_base) if args.pex_base else None,
        pex_uninstalls=args.pex_uninstall or [],
        coproc_path=pathlib.Path(args.coproc) if args.coproc else None,
        coproc_zlib=(
            args.coproc_zlib
            if args.coproc_zlib is not None
            else (args.coproc_target == "esp32c6" and bool(args.coproc) and not str(args.coproc).endswith((".z", ".zlib")))
        ),
        coproc_phase=args.coproc_phase,
        coproc_target=args.coproc_target,
        fw_path=pathlib.Path(args.fw) if args.fw else None,
        fw_base_path=pathlib.Path(args.fw_base) if args.fw_base else None,
        fw_signed=args.fw_signed,
        rp2350_body=rp2350_body,
        fw_arm=not args.no_arm,
        fw_reboot=not args.no_reboot,
        key_path=key_path,
        unsigned=args.unsigned,
        mtime=args.mtime,
        enforce_step_limit=not args.no_step_limit,
    )

    out_p = pathlib.Path(args.out)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(tar_bytes)
    print(
        f"packed {out_p} ({len(tar_bytes)} B, pkg_id={manifest['pkg_id']}, "
        f"steps={len(manifest['steps'])}, min_lfs={manifest['staging']['min_lfs_free_bytes']} B, "
        f"min_sd={manifest['staging']['min_sd_free_bytes']} B)"
    )

    is_full_build = (
        not args.fw_base
        and not args.assets_base
        and not args.pex_base
        and is_full_ota_package(manifest)
    )
    if not args.no_cache and is_full_build:
        cached_p = cache_full_ota_tar(
            tar_bytes,
            cache_dir=args.cache_dir,
            manifest=manifest,
        )
        print(f"cached full release: {cached_p}")

    if args.mcuboot or args.mcuboot_out:
        wrapped, tlv_sha = ota_delta.wrap_mcuboot(tar_bytes, manifest["version"])
        mc_out = pathlib.Path(args.mcuboot_out) if args.mcuboot_out else pathlib.Path(str(out_p) + ".mcuboot.bin")
        mc_out.parent.mkdir(parents=True, exist_ok=True)
        mc_out.write_bytes(wrapped)
        print(f"wrapped {mc_out} ({len(wrapped)} B, tlv_sha256={tlv_sha.hex()})")

    return 0


def cmd_diff_tar(args: argparse.Namespace) -> int:
    base_bytes = pathlib.Path(args.base_tar).read_bytes()
    target_bytes = pathlib.Path(args.target_tar).read_bytes()
    key_path = pathlib.Path(args.key) if args.key else DEFAULT_KEY_PATH

    rp2350_body: Optional[bool] = None
    if args.rp2350_body:
        rp2350_body = True
    elif args.no_rp2350_body:
        rp2350_body = False

    delta_tar, manifest = diff_ota_tars(
        base_bytes,
        target_bytes,
        pkg_id=args.pkg_id,
        key_path=key_path,
        unsigned=args.unsigned,
        rp2350_body=rp2350_body,
        mtime=args.mtime,
        enforce_step_limit=not args.no_step_limit,
    )

    out_p = pathlib.Path(args.out)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(delta_tar)
    saved_pct = 100.0 * (1.0 - (len(delta_tar) / max(1, len(target_bytes))))
    print(
        f"diffed {out_p} ({len(delta_tar)} B vs {len(target_bytes)} B full, {saved_pct:.1f}% saved, "
        f"pkg_id={manifest['pkg_id']}, steps={len(manifest['steps'])}, "
        f"min_lfs={manifest['staging']['min_lfs_free_bytes']} B)"
    )

    if args.mcuboot or args.mcuboot_out:
        wrapped, tlv_sha = ota_delta.wrap_mcuboot(delta_tar, manifest["version"])
        mc_out = pathlib.Path(args.mcuboot_out) if args.mcuboot_out else pathlib.Path(str(out_p) + ".mcuboot.bin")
        mc_out.parent.mkdir(parents=True, exist_ok=True)
        mc_out.write_bytes(wrapped)
        print(f"wrapped {mc_out} ({len(wrapped)} B, tlv_sha256={tlv_sha.hex()})")

    return 0


def cmd_inspect(args: argparse.Namespace) -> int:
    raw = pathlib.Path(args.package).read_bytes()
    tar_bytes, mcuboot_info = unwrap_if_mcuboot(raw)
    members = parse_ustar(tar_bytes)
    member_map = dict(members)
    manifest = json.loads(member_map["manifest.json"].decode("utf-8"))

    if args.json:
        print(json.dumps({
            "mcuboot": mcuboot_info,
            "tar_bytes": len(tar_bytes),
            "manifest": manifest,
            "members": [{"path": p, "size": len(b), "sha256": sha256_hex(b)} for p, b in members],
        }, indent=2))
        return 0

    if mcuboot_info:
        print(
            f"MCUboot envelope: v{mcuboot_info['version']} "
            f"({mcuboot_info['envelope_size']} B, tlv_sha256={mcuboot_info['tlv_sha256'][:16]}...)"
        )
    print(f"Package : {manifest.get('pkg_id')}  version={manifest.get('version')}  schema={manifest.get('schema')}")
    print(f"Target  : {json.dumps(manifest.get('target', {}))}")
    print(f"Staging : {json.dumps(manifest.get('staging', {}))}")
    print(f"Chain   : {json.dumps(manifest.get('stage_chain', {}))}")
    if "tbyb" in manifest:
        print(f"TBYB    : {json.dumps(manifest['tbyb'])}")
    print(f"Members ({len(members)}, {len(tar_bytes)} B):")
    for idx, (p, b) in enumerate(members):
        print(f"  [{idx}] {p:<42} {len(b):>8} B  {sha256_hex(b)[:16]}...")
    print(f"Steps ({len(manifest.get('steps', []))}):")
    for idx, st in enumerate(manifest.get("steps", [])):
        print(
            f"  [{idx}] {st.get('id'):<22} {st.get('phase'):<12} {st.get('op'):<13} "
            f"enc={st.get('encoding','-'):<5} dst={st.get('dst', st.get('name', st.get('file', '-')))}"
        )
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    raw = pathlib.Path(args.package).read_bytes()
    pubkey = pathlib.Path(args.pubkey) if args.pubkey else DEFAULT_PUBKEY_HEADER
    try:
        res = verify_package(
            raw,
            pubkey_path=pubkey,
            allow_unsigned=args.allow_unsigned,
            assets_base=pathlib.Path(args.assets_base) if args.assets_base else None,
            assets_prefix=args.assets_prefix,
            pex_base=pathlib.Path(args.pex_base) if args.pex_base else None,
            fw_base=pathlib.Path(args.fw_base) if args.fw_base else None,
            base_tar=pathlib.Path(args.base_tar) if args.base_tar else None,
            verify_fw_inner_sig=not args.skip_fw_sig,
        )
    except Exception as exc:
        print(f"VERIFY FAILED: {exc}", file=sys.stderr)
        return 1

    if args.json:
        out = {k: v for k, v in res.items() if k != "manifest"}
        print(json.dumps(out, indent=2))
    else:
        sig_str = "ECDSA-P256 OK" if res["signed"] else "UNSIGNED (allowed)"
        mc_str = f", MCUboot v{res['mcuboot']['version']}" if res["mcuboot"] else ""
        print(
            f"VERIFY OK: {res['pkg_id']} v{res['version']} ({sig_str}{mc_str}, "
            f"{res['member_count']} members, {res['step_count']} steps, "
            f"deltas_verified={res['deltas_verified']})"
        )
    return 0


def cmd_split(args: argparse.Namespace) -> int:
    raw = pathlib.Path(args.package).read_bytes()
    key_path = pathlib.Path(args.key) if args.key else DEFAULT_KEY_PATH
    stages = split_package(
        raw,
        max_lfs_free=parse_size_str(args.max_lfs_free),
        key_path=key_path,
        unsigned=args.unsigned,
        mtime=args.mtime,
    )

    out_target = pathlib.Path(args.out)
    if out_target.is_dir() or str(args.out).endswith("/"):
        out_target.mkdir(parents=True, exist_ok=True)
        prefix = out_target / pathlib.Path(args.package).stem.replace(".ota", "")
    else:
        out_target.parent.mkdir(parents=True, exist_ok=True)
        prefix = out_target

    written: list[dict[str, Any]] = []
    for idx, (stage_pid, stage_tar, stage_manifest) in enumerate(stages, start=1):
        out_file = pathlib.Path(f"{prefix}-stage{idx}.ota.tar")
        out_file.write_bytes(stage_tar)
        info = {
            "stage": idx,
            "pkg_id": stage_pid,
            "file": str(out_file),
            "bytes": len(stage_tar),
            "steps": len(stage_manifest["steps"]),
            "min_lfs_free_bytes": stage_manifest["staging"]["min_lfs_free_bytes"],
            "requires_pkg_id": stage_manifest["stage_chain"]["requires_pkg_id"],
        }
        if args.mcuboot:
            wrapped, _ = ota_delta.wrap_mcuboot(stage_tar, stage_manifest["version"])
            mc_file = pathlib.Path(str(out_file) + ".mcuboot.bin")
            mc_file.write_bytes(wrapped)
            info["mcuboot_file"] = str(mc_file)
        written.append(info)
        print(
            f"stage {idx}/{len(stages)}: {out_file} ({len(stage_tar)} B, "
            f"{len(stage_manifest['steps'])} steps, min_lfs={info['min_lfs_free_bytes']} B, "
            f"requires={info['requires_pkg_id'] or 'none'})"
        )
    return 0


def cmd_deploy(args: argparse.Namespace) -> int:
    key_path = pathlib.Path(args.key) if args.key else DEFAULT_KEY_PATH
    for pkg in args.packages:
        p = pathlib.Path(pkg)
        if args.host:
            rc = deploy_http(
                p,
                host=args.host,
                stage=args.stage,
                arm=not args.no_arm,
                reboot=not args.no_reboot,
                allow_unsigned=args.allow_unsigned,
                monitor=not args.no_monitor,
                auto_confirm=args.confirm,
                timeout_s=args.timeout,
                cache_dir=args.cache_dir,
                auto_delta=not args.no_auto_delta,
                key_path=key_path,
            )
        elif args.ws or args.ble or args.serial:
            rc = deploy_smp_fallback(
                p,
                ws=args.ws,
                ble=args.ble,
                serial=args.serial,
                baud=args.baud,
                no_confirm=not args.confirm,
                cache_dir=args.cache_dir,
                auto_delta=not args.no_auto_delta,
                key_path=key_path,
                allow_unsigned=args.allow_unsigned,
            )
        else:
            print("ERROR: deploy requires --host <ip> or one of --ws / --ble / --serial", file=sys.stderr)
            return 2
        if rc != 0:
            return rc
    return 0


def cmd_factory(args: argparse.Namespace) -> int:
    cfg_files: list[tuple[pathlib.Path, str]] = []
    for spec in (args.cfg or []):
        cfg_files.append(_parse_local_dst_arg(spec, "cfg"))
    if args.cfg_dir:
        cdir = pathlib.Path(args.cfg_dir)
        for p in sorted(cdir.rglob("*")):
            if p.is_file():
                cfg_files.append((p, "cfg/" + p.relative_to(cdir).as_posix()))

    extra_files = [_parse_local_dst_arg(s) for s in (args.file or [])]
    pex_paths = [pathlib.Path(p) for p in (args.pex or [])]
    mklfs_bin = pathlib.Path(args.mklfs_bin) if args.mklfs_bin else None

    if args.esp_partitions:
        if not args.bootloader or not args.app:
            print("ERROR: ESP32 factory requires --bootloader and --app", file=sys.stderr)
            return 2
        res = build_factory_esp32(
            partitions_csv=pathlib.Path(args.esp_partitions),
            bootloader_path=pathlib.Path(args.bootloader),
            app_path=pathlib.Path(args.app),
            out_bin=pathlib.Path(args.out),
            ota_data_path=pathlib.Path(args.ota_data) if args.ota_data else None,
            partition_table_path=pathlib.Path(args.partition_table) if args.partition_table else None,
            flasher_args_out=pathlib.Path(args.flasher_args) if args.flasher_args else None,
            assets_dir=pathlib.Path(args.assets_dir) if args.assets_dir else None,
            assets_prefix=args.assets_prefix,
            cfg_files=cfg_files,
            lua_dir=pathlib.Path(args.lua_dir) if args.lua_dir else None,
            extra_files=extra_files,
            pex_bin_path=pathlib.Path(args.pex_bin) if args.pex_bin else None,
            pex_files=pex_paths,
            out_lfs_path=pathlib.Path(args.out_lfs) if args.out_lfs else None,
            chip=args.chip,
            bootloader_offset=int(args.bootloader_offset, 0) if args.bootloader_offset else None,
            partition_table_offset=int(args.partition_table_offset, 0),
            flash_mode=args.flash_mode,
            flash_size=args.flash_size,
            flash_freq=args.flash_freq,
            version=args.version,
            pkg_id=args.pkg_id,
            board=args.board or "",
            mklfs_bin=mklfs_bin,
        )
    elif args.target == "rp2040":
        if not args.boot or not args.fw:
            print("ERROR: RP2040 factory requires --boot and --fw", file=sys.stderr)
            return 2
        res = build_factory_rp2040(
            boot_path=pathlib.Path(args.boot),
            fw_path=pathlib.Path(args.fw),
            out_uf2=pathlib.Path(args.out),
            wifi_blob_path=pathlib.Path(args.wifi_blob) if args.wifi_blob else None,
            assets_dir=pathlib.Path(args.assets_dir) if args.assets_dir else None,
            assets_prefix=args.assets_prefix,
            cfg_files=cfg_files,
            lua_dir=pathlib.Path(args.lua_dir) if args.lua_dir else None,
            extra_files=extra_files,
            pex_bin_path=pathlib.Path(args.pex_bin) if args.pex_bin else None,
            pex_files=pex_paths,
            out_lfs_path=pathlib.Path(args.out_lfs) if args.out_lfs else None,
            version=args.version,
            pkg_id=args.pkg_id,
            board=args.board or "pico_w",
            sparse_lfs=not args.full_lfs,
            mklfs_bin=mklfs_bin,
        )
    else:
        if not args.fw:
            print("ERROR: RP2350 factory requires --fw <btgw.bin>", file=sys.stderr)
            return 2
        pt_json = pathlib.Path(args.partitions) if args.partitions else (REPO_ROOT / "partitions.json")
        res = build_factory_rp2350(
            partitions_json=pt_json,
            fw_path=pathlib.Path(args.fw),
            out_uf2=pathlib.Path(args.out),
            wifi_blob_path=pathlib.Path(args.wifi_blob) if args.wifi_blob else None,
            pt_bin_path=pathlib.Path(args.pt_bin) if args.pt_bin else None,
            assets_dir=pathlib.Path(args.assets_dir) if args.assets_dir else None,
            assets_prefix=args.assets_prefix,
            cfg_files=cfg_files,
            lua_dir=pathlib.Path(args.lua_dir) if args.lua_dir else None,
            extra_files=extra_files,
            pex_bin_path=pathlib.Path(args.pex_bin) if args.pex_bin else None,
            pex_files=pex_paths,
            out_lfs_path=pathlib.Path(args.out_lfs) if args.out_lfs else None,
            version=args.version,
            pkg_id=args.pkg_id,
            board=args.board or "",
            arch=args.arch or "rp2350",
            allow_tbyb=args.allow_tbyb,
            sparse_lfs=not args.full_lfs,
            mklfs_bin=mklfs_bin,
        )

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"factory image OK: {res['out']} (target={res['target']}, pkg_id={res['pkg_id']}, v{res['version']})")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="BTGW-OTA v1 (.ota.tar) Packer, Verifier, Splitter, Deployer & Factory Builder")
    sub = p.add_subparsers(dest="cmd", required=True)

    # pack
    pp = sub.add_parser("pack", help="Build a canonical-ordered POSIX ustar .ota.tar package")
    pp.add_argument("-o", "--out", required=True, help="Output .ota.tar path")
    pp.add_argument("--version", help="Release version (auto-detected from --fw if omitted)")
    pp.add_argument("--pkg-id", help="Unique package ID (<=48 chars, [A-Za-z0-9._-])")
    pp.add_argument("--board", help="Target board (e.g. adafruit_fruit_jam, pico2_w)")
    pp.add_argument("--arch", help="Target arch (e.g. rp2350-riscv, rp2350-arm, esp32c5)")
    pp.add_argument("--pex-arch", help="Target PEX arch (h3, m33, m0, c5, c6)")
    pp.add_argument("--min-fw-version", help="Minimum running firmware version required")
    pp.add_argument("--stage-index", type=int, default=1)
    pp.add_argument("--stage-total", type=int, default=1)
    pp.add_argument("--requires-pkg-id", default="")
    pp.add_argument("--prefer-stage", choices=("sd", "stream"), default="sd")
    pp.add_argument("--no-streaming", action="store_true", help="Set staging.allow_streaming=false")
    pp.add_argument("--key", help="ECDSA P-256 signing private key PEM")
    pp.add_argument("--unsigned", action="store_true", help="Omit manifest.sig (dev non-FW/non-coproc only)")
    pp.add_argument("--mtime", type=int, default=0, help="Deterministic tar member mtime (default 0)")
    pp.add_argument("--no-step-limit", action="store_true", help="Allow >32 steps (e.g. before split)")
    # TBYB
    pp.add_argument("--tbyb-json", help="TBYB policy JSON file path or inline JSON string")
    pp.add_argument("--tbyb-mode", choices=("auto", "manual", "hybrid"))
    pp.add_argument("--tbyb-ping", action="append", help="Add icmp_ping gate for IPv4 host (repeatable)")
    pp.add_argument("--tbyb-uplink", action="append", help="Add uplink gate for interface (repeatable)")
    pp.add_argument("--tbyb-ble-ready", action="store_true", help="Add ble_ready gate")
    pp.add_argument("--tbyb-timeout", type=int, help="TBYB timeout in seconds (default 180)")
    pp.add_argument("--tbyb-min-uptime", type=int, default=10, help="TBYB min_uptime_s (default 10)")
    pp.add_argument("--no-revert-configs", action="store_true", help="Disable config rollback on TBYB fail")
    # Payloads
    pp.add_argument("--cfg", action="append", help="Config file LOCAL[:cfg/DST] (repeatable)")
    pp.add_argument("--cfg-dir", help="Directory of config files mapped under cfg/")
    pp.add_argument("--assets-dir", help="Directory of web/LittleFS assets")
    pp.add_argument("--assets-base", help="Previous release assets dir (enables BTGD deltas + file_delete)")
    pp.add_argument("--assets-prefix", default="web", help="LittleFS destination prefix for --assets-dir (default: web)")
    pp.add_argument("--file", action="append", help="Extra LittleFS file LOCAL:DST (repeatable)")
    pp.add_argument("--delete", action="append", help="Obsolete LittleFS file path to delete (repeatable)")
    pp.add_argument("--pex", action="append", help="PEX module PATH[:NAME] (repeatable)")
    pp.add_argument("--pex-base", help="Previous PEX directory for BTGD PEX deltas")
    pp.add_argument("--pex-start-after", action="store_true")
    pp.add_argument("--pex-autostart", action="store_true")
    pp.add_argument("--pex-uninstall", action="append", help="Obsolete PEX module name to uninstall (repeatable)")
    pp.add_argument("--coproc", help="Co-processor / RF module firmware binary")
    pp.add_argument("--coproc-zlib", action=argparse.BooleanOptionalAction, default=None,
                    help="Compress co-processor binary with zlib (default: auto-on for esp32c6, off for cyw43439)")
    pp.add_argument("--coproc-phase", choices=("pre_confirm", "post_confirm"), default="pre_confirm",
                    help="Execution phase for coproc_flash (default: pre_confirm)")
    pp.add_argument("--coproc-target", choices=("esp32c6", "cyw43439"), default="esp32c6",
                    help="RF module target for coproc_flash (default: esp32c6)")
    pp.add_argument("--fw", help="Host firmware .bin or signed .smp.bin")
    pp.add_argument("--fw-base", help="Base host firmware for BTGD firmware delta")
    pp.add_argument("--fw-signed", action="store_true", help="Treat --fw as already containing trailing 64 B ECDSA sig")
    pp.add_argument("--rp2350-body", action="store_true", help="Force RP2350 base_body=True for FW delta")
    pp.add_argument("--no-rp2350-body", action="store_true", help="Disable RP2350 base_body for FW delta")
    pp.add_argument("--no-arm", action="store_true")
    pp.add_argument("--no-reboot", action="store_true")
    pp.add_argument("--mcuboot", action="store_true", help="Also write MCUboot-wrapped .ota.mcuboot.bin")
    pp.add_argument("--mcuboot-out", help="Explicit output path for MCUboot-wrapped envelope")
    pp.add_argument("--cache-dir", help="PC full-tar release cache dir (default: ~/.cache/btgw/ota-releases/)")
    pp.add_argument("--no-cache", action="store_true", help="Do not archive a copy of full .ota.tar into the PC release cache")

    # diff-tar
    pdt = sub.add_parser("diff-tar", help="Diff two full .ota.tar archives in memory into a compact signed delta .ota.tar")
    pdt.add_argument("base_tar", help="Base full .ota.tar (currently running release)")
    pdt.add_argument("target_tar", help="Target full .ota.tar (new release)")
    pdt.add_argument("-o", "--out", required=True, help="Output delta .ota.tar path")
    pdt.add_argument("--pkg-id", help="Override package ID (default: target full tar pkg_id)")
    pdt.add_argument("--key", help="ECDSA P-256 signing private key PEM")
    pdt.add_argument("--unsigned", action="store_true", help="Omit manifest.sig (dev non-FW/non-coproc only)")
    pdt.add_argument("--rp2350-body", action="store_true", help="Force RP2350 base_body=True for FW delta")
    pdt.add_argument("--no-rp2350-body", action="store_true", help="Disable RP2350 base_body for FW delta")
    pdt.add_argument("--mcuboot", action="store_true", help="Also write MCUboot-wrapped .ota.mcuboot.bin")
    pdt.add_argument("--mcuboot-out", help="Explicit output path for MCUboot-wrapped envelope")
    pdt.add_argument("--mtime", type=int, default=0, help="Deterministic tar member mtime (default 0)")
    pdt.add_argument("--no-step-limit", action="store_true", help="Allow >32 steps (e.g. before split)")

    # inspect
    pi = sub.add_parser("inspect", help="Inspect a .ota.tar or .ota.mcuboot.bin package")
    pi.add_argument("package")
    pi.add_argument("--json", action="store_true")

    # verify
    pv = sub.add_parser("verify", help="Verify canonical order, schema, ECDSA sig, hashes, and optional deltas")
    pv.add_argument("package")
    pv.add_argument("--pubkey", help="Public key (ota_pubkey.h, PEM, or 64 B raw; default src/ota/ota_pubkey.h)")
    pv.add_argument("--allow-unsigned", action="store_true", help="Allow missing manifest.sig for non-FW dev packages")
    pv.add_argument("--assets-base", help="Verify file_delta reconstruction against this base assets directory")
    pv.add_argument("--assets-prefix", default="web")
    pv.add_argument("--pex-base", help="Verify binary PEX BTGD delta reconstruction against this base PEX directory")
    pv.add_argument("--fw-base", help="Verify fw_flash BTGD delta reconstruction against this base firmware")
    pv.add_argument("--base-tar", help="Verify all FW/asset/PEX BTGD deltas directly against a base full .ota.tar")
    pv.add_argument("--skip-fw-sig", action="store_true", help="Skip inner firmware ECDSA signature verification")
    pv.add_argument("--json", action="store_true")

    # split
    ps = sub.add_parser("split", help="Mode C: split a .ota.tar into N chained stages under a LittleFS budget")
    ps.add_argument("package")
    ps.add_argument("--max-lfs-free", required=True, help="Maximum LittleFS free bytes per stage (e.g. 65536 or 64K)")
    ps.add_argument("-o", "--out", required=True, help="Output directory or filename prefix")
    ps.add_argument("--key", help="Signing private key PEM")
    ps.add_argument("--unsigned", action="store_true")
    ps.add_argument("--mcuboot", action="store_true")
    ps.add_argument("--mtime", type=int, default=0)

    # deploy
    pd = sub.add_parser("deploy", help="Upload .ota.tar to a device and monitor progress across reboot")
    pd.add_argument("packages", nargs="+", help="One or more .ota.tar (or .ota.mcuboot.bin) packages")
    pd.add_argument("--host", help="Device IP[:port] for HTTP POST /api/ota + WS monitoring")
    pd.add_argument("--stage", choices=("auto", "sd", "stream"), default="auto")
    pd.add_argument("--ws", help="Fallback: Pipe WS smp.call via tools/ota_delta.py")
    pd.add_argument("--ble", help="Fallback: BLE SMP via tools/ota_delta.py")
    pd.add_argument("--serial", help="Fallback: USB CDC / UART SMP via tools/ota_delta.py")
    pd.add_argument("--baud", type=int, default=115200)
    pd.add_argument("--allow-unsigned", action="store_true")
    pd.add_argument("--no-arm", action="store_true")
    pd.add_argument("--no-reboot", action="store_true")
    pd.add_argument("--no-monitor", action="store_true")
    pd.add_argument("--confirm", action="store_true", help="Auto-confirm manual/hybrid TBYB updates")
    pd.add_argument("--timeout", type=float, default=300.0)
    pd.add_argument("--cache-dir", help="PC full-tar release cache dir for auto-delta (default: ~/.cache/btgw/ota-releases/)")
    pd.add_argument("--no-auto-delta", action="store_true", help="Disable automatic cache-based delta generation and push full .ota.tar")
    pd.add_argument("--key", help="ECDSA P-256 signing private key PEM for signing auto-generated delta .ota.tar")

    # factory
    pf = sub.add_parser("factory", help="Build a single-file factory provisioning image (RP2350/RP2040 UF2 or ESP32 merged bin)")
    pf.add_argument("-o", "--out", required=True, help="Output factory .uf2 (RP2) or merged .bin (ESP32)")
    pf.add_argument("--target", choices=("rp2350", "rp2040", "esp32"), default="rp2350")
    pf.add_argument("--partitions", help="RP2350 partitions.json / partitions_fruit_jam.json")
    pf.add_argument("--pt-bin", help="Optional pre-built RP2350 partition table binary (default: built in pure Python)")
    pf.add_argument("--boot", help="RP2040 Stage-2 boot selector binary")
    pf.add_argument("--fw", help="RP2350/RP2040 non-TBYB firmware binary (btgw.bin)")
    pf.add_argument("--allow-tbyb", action="store_true", help="Bypass non-TBYB safety check (debug only)")
    pf.add_argument("--wifi-blob", help="CYW43439 Wi-Fi firmware blob binary")
    pf.add_argument("--full-lfs", action="store_true", help="Emit all LittleFS sectors (including 0xFF) into UF2")
    # ESP32 options
    pf.add_argument("--esp-partitions", help="ESP-IDF partitions.csv (enables ESP32 merged .bin + flasher_args.json)")
    pf.add_argument("--bootloader", help="ESP32 bootloader.bin")
    pf.add_argument("--bootloader-offset", help="Override ESP32 bootloader flash offset (default 0x2000 for c5, 0x0 for c6)")
    pf.add_argument("--partition-table", help="Optional pre-built ESP32 partition-table.bin (default: generated from CSV)")
    pf.add_argument("--partition-table-offset", default="0x8000")
    pf.add_argument("--ota-data", help="ESP32 ota_data_initial.bin")
    pf.add_argument("--app", help="ESP32 application binary")
    pf.add_argument("--chip", default="esp32c5")
    pf.add_argument("--flash-mode", default="dio")
    pf.add_argument("--flash-size", default="4MB")
    pf.add_argument("--flash-freq", default="80m")
    pf.add_argument("--flasher-args", help="Output path for flasher_args.json")
    # Common LittleFS & PEX options
    pf.add_argument("--assets-dir", help="Web assets directory packed into LittleFS")
    pf.add_argument("--assets-prefix", default="web")
    pf.add_argument("--cfg", action="append", help="Config file LOCAL[:cfg/DST] (repeatable)")
    pf.add_argument("--cfg-dir", help="Config directory packed under cfg/")
    pf.add_argument("--lua-dir", help="Lua scripts directory packed under lua/")
    pf.add_argument("--file", action="append", help="Extra LittleFS file LOCAL:DST (repeatable)")
    pf.add_argument("--pex-bin", help="Pre-built PEX XIP partition binary")
    pf.add_argument("--pex", action="append", help="PIC / RAM-only .pex module to pack into PEX partition (repeatable)")
    pf.add_argument("--out-lfs", help="Also save standalone LittleFS binary image to this path")
    pf.add_argument("--mklfs-bin", help="Path to compiled mklfs_host binary (default: auto-compile)")
    pf.add_argument("--version", help="Release version recorded in ota/last_completed.json")
    pf.add_argument("--pkg-id", help="Package ID recorded in ota/last_completed.json")
    pf.add_argument("--board", help="Board name recorded in ota/last_completed.json")
    pf.add_argument("--arch", help="Arch name recorded in ota/last_completed.json")
    pf.add_argument("--json", action="store_true")

    return p


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.cmd == "pack":
        return cmd_pack(args)
    if args.cmd == "diff-tar":
        return cmd_diff_tar(args)
    if args.cmd == "inspect":
        return cmd_inspect(args)
    if args.cmd == "verify":
        return cmd_verify(args)
    if args.cmd == "split":
        return cmd_split(args)
    if args.cmd == "deploy":
        return cmd_deploy(args)
    if args.cmd == "factory":
        return cmd_factory(args)
    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
