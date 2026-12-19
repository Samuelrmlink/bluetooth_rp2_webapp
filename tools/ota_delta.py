#!/usr/bin/env python3
"""Delta OTA (MCUboot-wrapped BTGD) and BLE/UDP File Management tool for BTGW.

Supports:
  - Sparse-extent BTGD v1 binary diffs (COPY + RLE-0 PATCH + LITERAL) for both
    firmware images (ESP32-C5/C6 and RP2350) and LittleFS files / PEX modules.
  - Standard MCUboot v1 outer envelopes (0x96f3b83d + IMAGE_TLV_SHA256) so
    unmodified nRF Connect / Device Manager can upload diffed and full images.
  - Smart OTA upgrades over BLE (--ble) or UDP (--ip):
      * Defaults to delta whenever a cached base image matches the board.
      * Supports --full to force a full image upload.
      * Automatically falls back to legacy raw (image || sig) full upload when
        upgrading older firmware that does not support delta/MCUboot yet.
  - Full bidirectional file management over BLE or UDP (ls, stat, hash, get,
    put, rm), defaulting to delta upload for regular files (with --full
    override) and full upload for .pex modules (with --delta opt-in).

Examples:
  # Smart OTA over BLE (delta by default, --full override, auto-fallback on legacy firmware):
  python3 tools/ota_delta.py ota --ble A0:F2:62:77:F3:92 esp32c5/build-xiao-c6/btgw-esp32c6.bin

  # Build a standalone FULL MCUboot image for nRF Connect (when you don't have the old base image):
  python3 tools/ota_delta.py wrap esp32c5/build-xiao-c6/btgw-esp32c6.bin --version 1.0.27 -o btgw-c6-1.0.27.mcuboot.bin

  # Generate an offline MCUboot-wrapped DELTA image for nRF Connect:
  python3 tools/ota_delta.py diff --firmware --version 1.0.27 base.smp.bin new.smp.bin -o update.delta.bin

  # Bidirectional BLE file management & delta PEX upload:
  python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 ls pex
  python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 put build/pex/ble_periph_demo.c6.pex pex/ble_periph_demo.c6.pex
  python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 get pex/ble_periph_demo.c6.pex /tmp/out.pex
"""
from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import os
import pathlib
import re
import socket
import struct
import sys
import time
from typing import Any, Callable, Optional

import cbor2

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

BTGD_MAGIC = b"BTGD"
BTGD_VERSION = 1
BTGD_F_HAS_SIG = 0x01
BTGD_F_BASE_BODY = 0x02
BTGD_OP_LITERAL = 0x01
BTGD_OP_COPY = 0x02
BTGD_OP_PATCH = 0x03
BTGD_BODY_SKIP = 4096

MCUBOOT_MAGIC = 0x96F3B83D
MCUBOOT_HDR_SIZE = 32
MCUBOOT_TLV_INFO_MAGIC = 0x6907
MCUBOOT_TLV_SHA256 = 0x0010

SIG_LEN = 64

SMP_SVC_UUID = "8d53dc1d-1db7-4cd3-868b-8a527460aa84"
SMP_CHR_UUID = "da2e7828-fbce-4e01-ae9e-261174997c48"

SMP_OP_READ = 0
SMP_OP_READ_RSP = 1
SMP_OP_WRITE = 2
SMP_OP_WRITE_RSP = 3
SMP_GROUP_OS = 0
SMP_GROUP_IMAGE = 1
SMP_GROUP_FS = 8

CACHE_ROOT = pathlib.Path(os.environ.get("BTGW_CACHE_DIR", pathlib.Path.home() / ".cache" / "btgw"))
RELEASE_CACHE = CACHE_ROOT / "releases"
FILE_CACHE = CACHE_ROOT / "files"


# ---------------------------------------------------------------------------
# Varint & BTGD binary encoder / decoder
# ---------------------------------------------------------------------------

def enc_varint(v: int) -> bytes:
    if v < 0:
        raise ValueError("negative varint")
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def dec_varint(buf: bytes | memoryview, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("truncated varint")
        b = buf[pos]
        pos += 1
        if shift >= 35 or (shift == 28 and (b & 0xF0)):
            raise ValueError("varint overflow")
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7


def _encode_patch_rle(base: memoryview, src: int, target: memoryview, dst: int, length: int) -> bytes:
    out = bytearray()
    i = 0
    while i < length:
        if target[dst + i] == base[src + i]:
            z = 1
            while i + z < length and target[dst + i + z] == base[src + i + z]:
                z += 1
            out.append(0)
            out.extend(enc_varint(z))
            i += z
        else:
            out.append((target[dst + i] - base[src + i]) & 0xFF)
            i += 1
    return bytes(out)


def _emit_gap(ops: bytearray, base_mv: memoryview, target_mv: memoryview,
              lit_start: int, lit_end: int, min_src: int,
              cand_srcs: list[int],
              index8: Optional[dict[bytes, list[int]]] = None) -> None:
    """Emit target[lit_start:lit_end] as PATCH (possibly split by dominant shift) or LITERAL."""
    length = lit_end - lit_start
    if length <= 0:
        return
    base_len = len(base_mv)

    # For large unmatched regions (e.g. shifted .text with frequent branch/call
    # relocations every 8-16 bytes), vote on dominant shift D = b - t using
    # 8-byte anchors in 4 KB windows. Probe consecutive 1-byte offsets around
    # sample points so ANY byte alignment (even odd shifts!) hits index8.
    if index8 is not None and length >= 256:
        WIN = 4096
        pos = lit_start
        while pos < lit_end:
            wend = min(lit_end, pos + WIN)
            wlen = wend - pos
            votes: dict[int, int] = {}
            stride = max(32, wlen // 16)
            for base_p in range(pos, wend - 16 + 1, stride):
                for p in range(base_p, min(base_p + 8, wend - 8 + 1)):
                    hits = index8.get(bytes(target_mv[p : p + 8]))
                    if hits:
                        for hb in hits:
                            d = hb - p
                            votes[d] = votes.get(d, 0) + 1
            cands = list(cand_srcs)
            if votes:
                for d, _cnt in sorted(votes.items(), key=lambda kv: kv[1], reverse=True)[:3]:
                    cands.append(pos + d)
            _emit_gap(ops, base_mv, target_mv, pos, wend, min_src, cands, None)
            pos = wend
        return

    lit_op = bytes([BTGD_OP_LITERAL]) + enc_varint(length) + bytes(target_mv[lit_start:lit_end])
    best = lit_op

    tried: set[int] = set()
    for src in cand_srcs:
        if src in tried:
            continue
        tried.add(src)
        if src < min_src or src + length > base_len:
            continue
        # Quick pre-filter: sample up to 64 evenly spaced bytes; if < 25% match, skip RLE.
        step = max(1, length // 64)
        same = 0
        total = 0
        for k in range(0, length, step):
            total += 1
            if target_mv[lit_start + k] == base_mv[src + k]:
                same += 1
        if total >= 4 and same * 4 < total:
            continue
        rle = _encode_patch_rle(base_mv, src, target_mv, lit_start, length)
        op = bytes([BTGD_OP_PATCH]) + enc_varint(src) + enc_varint(length) + enc_varint(len(rle)) + rle
        if len(op) < len(best):
            best = op

    ops.extend(best)


def make_btgd(base: bytes, target: bytes, *,
              sig: Optional[bytes] = None,
              new_file_sha256: Optional[bytes] = None,
              base_body: bool = False) -> bytes:
    """Create a BTGD v1 sparse-extent delta transforming `base` into `target`.

    If `sig` (64 bytes) is provided, sets BTGD_F_HAS_SIG and embeds the
    firmware signature trailer (used for firmware OTA).
    If `base_body` is True (RP2350), hashes base[4096:] and never references
    offsets < 4096 in COPY/PATCH ops.
    """
    flags = 0
    if sig is not None:
        if len(sig) != SIG_LEN:
            raise ValueError(f"signature must be {SIG_LEN} bytes")
        flags |= BTGD_F_HAS_SIG
        if new_file_sha256 is None:
            new_file_sha256 = hashlib.sha256(target + sig).digest()
    if base_body:
        flags |= BTGD_F_BASE_BODY

    min_src = BTGD_BODY_SKIP if base_body else 0
    base_hash_slice = base[min_src:] if (base_body and len(base) >= min_src) else base
    base_sha = hashlib.sha256(base_hash_slice).digest()
    new_sha = hashlib.sha256(target).digest()

    hdr = bytearray()
    hdr.extend(BTGD_MAGIC)
    hdr.extend(struct.pack("<BBHI", BTGD_VERSION, flags, 0, len(base)))
    hdr.extend(base_sha)
    hdr.extend(struct.pack("<I", len(target)))
    hdr.extend(new_sha)
    if sig is not None:
        hdr.extend(new_file_sha256)
        hdr.extend(sig)

    tlen = len(target)
    blen = len(base)
    if tlen == 0:
        return bytes(hdr)

    base_mv = memoryview(base)
    target_mv = memoryview(target)

    # Exact identity shortcut (only when base_body is False).
    if not base_body and base == target:
        return bytes(hdr) + bytes([BTGD_OP_COPY]) + enc_varint(0) + enc_varint(tlen)

    # Index base[min_src:] with 16-byte anchors every 16 bytes for COPY matches,
    # and 8-byte anchors every 8 bytes for shift-voting in PATCH regions.
    # Stepping target by 1 guarantees hitting an anchor for ANY shift alignment!
    ANCHOR = 16
    STEP = 8
    MAX_BUCKETS = 8
    index: dict[bytes, list[int]] = {}
    index8: dict[bytes, list[int]] = {}
    if blen >= min_src + ANCHOR:
        for pos in range(min_src, blen - ANCHOR + 1, STEP):
            if (pos & 15) == 0:
                key = base[pos : pos + ANCHOR]
                lst = index.get(key)
                if lst is None:
                    index[key] = [pos]
                elif len(lst) < MAX_BUCKETS:
                    lst.append(pos)
            k8 = base[pos : pos + 8]
            l8 = index8.get(k8)
            if l8 is None:
                index8[k8] = [pos]
            elif len(l8) < 4:
                l8.append(pos)

    # Collect exact COPY matches first as (target_start, base_start, length)
    # extents, then coalesce nearby extents that share the exact same shift
    # (b - t) into single RLE-0 PATCH spans to eliminate per-relocation header
    # overhead on shifted RISC-V/ARM code.
    matches: list[tuple[int, int, int]] = []
    t = 0
    lit_start = 0
    last_delta: Optional[int] = None  # b - t of last match

    def extend_match(b0: int, t0: int) -> tuple[int, int, int]:
        """Extend match backward (down to lit_start/min_src) and forward."""
        b_s, t_s = b0, t0
        while t_s > lit_start and b_s > min_src and target[t_s - 1] == base[b_s - 1]:
            t_s -= 1
            b_s -= 1
        b_e, t_e = b0 + ANCHOR, t0 + ANCHOR
        max_add = min(tlen - t_e, blen - b_e)
        while max_add >= 256 and target[t_e : t_e + 256] == base[b_e : b_e + 256]:
            t_e += 256
            b_e += 256
            max_add -= 256
        while max_add >= 32 and target[t_e : t_e + 32] == base[b_e : b_e + 32]:
            t_e += 32
            b_e += 32
            max_add -= 32
        while max_add > 0 and target[t_e] == base[b_e]:
            t_e += 1
            b_e += 1
            max_add -= 1
        return b_s, t_s, t_e - t_s

    while t + ANCHOR <= tlen:
        best_len = 0
        best_bs = 0
        best_ts = t
        if last_delta is not None:
            hb = t + last_delta
            if min_src <= hb <= blen - ANCHOR and target[t : t + ANCHOR] == base[hb : hb + ANCHOR]:
                bs, ts, ml = extend_match(hb, t)
                best_len, best_bs, best_ts = ml, bs, ts

        if best_len < 64:
            cands = index.get(target[t : t + ANCHOR])
            if cands:
                for cb in cands:
                    bs, ts, ml = extend_match(cb, t)
                    if ml > best_len:
                        best_len, best_bs, best_ts = ml, bs, ts
                        if ml >= 4096:
                            break

        if best_len >= 20:
            matches.append((best_ts, best_bs, best_len))
            t = best_ts + best_len
            lit_start = t
            last_delta = best_bs - best_ts
        else:
            t += 1

    # Emit ops, merging chains of matches with the SAME shift (b - t) separated
    # by small gaps (<= 128 B) into one continuous PATCH op (with long exact
    # stretches >= 64 B still kept as zero-overhead COPYs).
    ops = bytearray()
    cur_t = 0
    prev_b_end: Optional[int] = None
    prev_delta: Optional[int] = None
    idx = 0
    nm = len(matches)
    while idx < nm:
        ts, bs, ml = matches[idx]
        if ts > cur_t:
            gap_len = ts - cur_t
            cs: list[int] = []
            if prev_b_end is not None:
                cs.append(prev_b_end)
            cs.append(bs - gap_len)
            if prev_delta is not None:
                cs.append(cur_t + prev_delta)
            _emit_gap(ops, base_mv, target_mv, cur_t, ts, min_src, cs, index8)

        # Check if this match starts a same-shift chain with small gaps where
        # one PATCH op beats separate COPY + LITERAL/PATCH ops.
        shift = bs - ts
        j = idx
        while j + 1 < nm:
            nts, nbs, nml = matches[j + 1]
            cur_end = matches[j][0] + matches[j][2]
            gap = nts - cur_end
            if (nbs - nts) == shift and 0 < gap <= 128 and matches[j][2] < 256:
                j += 1
            elif (nbs - nts) == shift and 0 < gap <= 16:
                j += 1
            else:
                break

        if j > idx:
            span_end = matches[j][0] + matches[j][2]
            span_len = span_end - ts
            rle = _encode_patch_rle(base_mv, bs, target_mv, ts, span_len)
            ops.append(BTGD_OP_PATCH)
            ops.extend(enc_varint(bs))
            ops.extend(enc_varint(span_len))
            ops.extend(enc_varint(len(rle)))
            ops.extend(rle)
            cur_t = span_end
            prev_b_end = bs + span_len
            prev_delta = shift
            idx = j + 1
        else:
            ops.append(BTGD_OP_COPY)
            ops.extend(enc_varint(bs))
            ops.extend(enc_varint(ml))
            cur_t = ts + ml
            prev_b_end = bs + ml
            prev_delta = shift
            idx += 1

    if cur_t < tlen:
        cs = []
        if prev_b_end is not None:
            cs.append(prev_b_end)
        if prev_delta is not None:
            cs.append(cur_t + prev_delta)
        _emit_gap(ops, base_mv, target_mv, cur_t, tlen, min_src, cs, index8)

    return bytes(hdr) + bytes(ops)


def parse_btgd_header(data: bytes) -> dict[str, Any]:
    if len(data) < 80 or data[:4] != BTGD_MAGIC:
        raise ValueError("not a BTGD stream")
    ver, flags, res, base_len = struct.unpack_from("<BBHI", data, 4)
    if ver != BTGD_VERSION or res != 0:
        raise ValueError(f"unsupported BTGD version={ver}")
    base_sha = data[12:44]
    new_len, = struct.unpack_from("<I", data, 44)
    new_sha = data[48:80]
    hdr: dict[str, Any] = {
        "version": ver,
        "flags": flags,
        "base_len": base_len,
        "base_sha256": base_sha,
        "new_len": new_len,
        "new_sha256": new_sha,
        "hdr_len": 80,
    }
    if flags & BTGD_F_HAS_SIG:
        if len(data) < 176:
            raise ValueError("truncated BTGD firmware header")
        hdr["new_file_sha256"] = data[80:112]
        hdr["sig"] = data[112:176]
        hdr["hdr_len"] = 176
    return hdr


def apply_btgd(base: bytes, btgd: bytes) -> bytes:
    """Pure-Python reference decoder matching src/ota/delta.c."""
    hdr = parse_btgd_header(btgd)
    flags = hdr["flags"]
    min_src = BTGD_BODY_SKIP if (flags & BTGD_F_BASE_BODY) else 0
    if hdr["base_len"] != len(base):
        raise ValueError(f"base length mismatch: expected {hdr['base_len']}, got {len(base)}")
    base_slice = base[min_src:] if (flags & BTGD_F_BASE_BODY) else base
    if hashlib.sha256(base_slice).digest() != hdr["base_sha256"]:
        raise ValueError("base_sha256 mismatch")

    pos = hdr["hdr_len"]
    out = bytearray()
    mv = memoryview(btgd)
    while pos < len(btgd):
        op = btgd[pos]
        pos += 1
        if op == BTGD_OP_LITERAL:
            ln, pos = dec_varint(mv, pos)
            if pos + ln > len(btgd):
                raise ValueError("truncated LITERAL")
            out.extend(btgd[pos : pos + ln])
            pos += ln
        elif op == BTGD_OP_COPY:
            src, pos = dec_varint(mv, pos)
            ln, pos = dec_varint(mv, pos)
            if src < min_src or src + ln > len(base):
                raise ValueError("COPY out of bounds")
            out.extend(base[src : src + ln])
        elif op == BTGD_OP_PATCH:
            src, pos = dec_varint(mv, pos)
            ln, pos = dec_varint(mv, pos)
            rle_len, pos = dec_varint(mv, pos)
            if src < min_src or src + ln > len(base) or pos + rle_len > len(btgd):
                raise ValueError("PATCH out of bounds")
            rle_end = pos + rle_len
            bpos = src
            produced = 0
            while pos < rle_end:
                b = btgd[pos]
                pos += 1
                if b == 0:
                    z, pos = dec_varint(mv, pos)
                    if pos > rle_end or z == 0 or produced + z > ln:
                        raise ValueError("corrupt PATCH zero run")
                    out.extend(base[bpos : bpos + z])
                    bpos += z
                    produced += z
                else:
                    if produced >= ln:
                        raise ValueError("PATCH overflow")
                    out.append((base[bpos] + b) & 0xFF)
                    bpos += 1
                    produced += 1
            if produced != ln:
                raise ValueError(f"PATCH produced {produced} != {ln}")
        else:
            raise ValueError(f"unknown BTGD opcode {op:#x}")

    if len(out) != hdr["new_len"]:
        raise ValueError(f"output length {len(out)} != {hdr['new_len']}")
    if hashlib.sha256(out).digest() != hdr["new_sha256"]:
        raise ValueError("reconstructed new_sha256 mismatch")
    return bytes(out)


# ---------------------------------------------------------------------------
# MCUboot v1 outer envelope (nRF Connect / Device Manager compatible)
# ---------------------------------------------------------------------------

def parse_version_tuple(ver: str) -> tuple[int, int, int, int]:
    nums = [int(x) for x in re.findall(r"\d+", ver or "")]
    major = nums[0] if len(nums) > 0 else 0
    minor = nums[1] if len(nums) > 1 else 0
    rev = nums[2] if len(nums) > 2 else 0
    build = nums[3] if len(nums) > 3 else 0
    return (major & 0xFF, minor & 0xFF, rev & 0xFFFF, build & 0xFFFFFFFF)


def wrap_mcuboot(payload: bytes, version: str = "0.0.0") -> tuple[bytes, bytes]:
    """Wrap `payload` in a standard MCUboot v1 envelope + IMAGE_TLV_SHA256.

    Returns (wrapped_bytes, tlv_sha256_bytes). Unmodified nRF Connect / Device
    Manager parses this header, uploads the full envelope, and sends
    `tlv_sha256` to `image state-write`.
    """
    maj, mn, rev, bld = parse_version_tuple(version)
    hdr = struct.pack(
        "<IIHHIIBBHII",
        MCUBOOT_MAGIC,
        0,                 # ih_load_addr
        MCUBOOT_HDR_SIZE,  # ih_hdr_size
        0,                 # ih_protect_tlv_size
        len(payload),      # ih_img_size
        0,                 # ih_flags
        maj, mn, rev, bld, # ih_ver
        0,                 # _pad1
    )
    assert len(hdr) == MCUBOOT_HDR_SIZE
    body = hdr + payload
    tlv_sha = hashlib.sha256(body).digest()
    tlv = struct.pack("<HHHH", MCUBOOT_TLV_INFO_MAGIC, 40, MCUBOOT_TLV_SHA256, 32) + tlv_sha
    return body + tlv, tlv_sha


def unwrap_mcuboot(data: bytes) -> tuple[bytes, bytes, tuple[int, int, int, int]]:
    """Unwrap an MCUboot v1 envelope; verifies IMAGE_TLV_SHA256."""
    if len(data) < MCUBOOT_HDR_SIZE:
        raise ValueError("too short for MCUboot header")
    magic, _load, hdr_sz, prot_sz, img_sz, _flags, maj, mn, rev, bld, _pad = struct.unpack_from(
        "<IIHHIIBBHII", data, 0
    )
    if magic != MCUBOOT_MAGIC or hdr_sz < MCUBOOT_HDR_SIZE:
        raise ValueError("not an MCUboot envelope")
    tlv_off = hdr_sz + img_sz + prot_sz
    if tlv_off + 4 > len(data):
        raise ValueError("truncated MCUboot envelope")
    tmagic, ttot = struct.unpack_from("<HH", data, tlv_off)
    if tmagic != MCUBOOT_TLV_INFO_MAGIC or tlv_off + ttot > len(data):
        raise ValueError("invalid MCUboot TLV header")
    pos = tlv_off + 4
    tlv_sha = None
    while pos + 4 <= tlv_off + ttot:
        tt, tl = struct.unpack_from("<HH", data, pos)
        pos += 4
        if tt == MCUBOOT_TLV_SHA256 and tl == 32:
            tlv_sha = data[pos : pos + 32]
            break
        pos += tl
    if tlv_sha is None:
        raise ValueError("missing IMAGE_TLV_SHA256")
    if hashlib.sha256(data[:tlv_off]).digest() != tlv_sha:
        raise ValueError("MCUboot envelope SHA-256 mismatch")
    return data[hdr_sz : hdr_sz + img_sz], tlv_sha, (maj, mn, rev, bld)


def extract_esp_version(img: bytes) -> Optional[str]:
    """Read esp_app_desc_t.version from an ESP-IDF app .bin if present."""
    # esp_app_desc_t starts at offset 32 (24 B image hdr + 8 B segment hdr), magic 0xABCD5432
    if len(img) >= 96 and struct.unpack_from("<I", img, 32)[0] == 0xABCD5432:
        raw = img[32 + 16 : 32 + 48]
        s = raw.split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
        if s:
            return s
    return None


def looks_like_signed_release(data: bytes) -> bool:
    """Heuristic check: raw ESP32 images end with 32-byte SHA-256 (if appended)
    whereas signed releases have 64 bytes of ECDSA signature appended after
    the image."""
    # Check ESP-IDF image: magic 0xE9 at byte 0, segment count at byte 1
    if len(data) > SIG_LEN + 64 and data[0] == 0xE9:
        # Walk ESP image segments to compute exact unsigned image length.
        try:
            nseg = data[1]
            hash_appended = data[23]
            pos = 24
            for _ in range(nseg):
                if pos + 8 > len(data):
                    return False
                _addr, slen = struct.unpack_from("<II", data, pos)
                pos += 8 + slen
            # Checksum byte padded to 16-byte alignment
            pos = (pos + 16) & ~15
            if hash_appended == 1:
                pos += 32
            if pos == len(data) - SIG_LEN:
                return True
            if pos == len(data):
                return False
        except Exception:
            pass
    return False


# ---------------------------------------------------------------------------
# Local SHA-256 Cache (~/.cache/btgw/releases & ~/.cache/btgw/files)
# ---------------------------------------------------------------------------

def _load_release_index() -> dict[str, Any]:
    idx_path = RELEASE_CACHE / "index.json"
    if idx_path.exists():
        try:
            return json.loads(idx_path.read_text())
        except Exception:
            pass
    return {"by_hash": {}}


def _save_release_index(idx: dict[str, Any]) -> None:
    RELEASE_CACHE.mkdir(parents=True, exist_ok=True)
    tmp = RELEASE_CACHE / "index.json.tmp"
    tmp.write_text(json.dumps(idx, indent=2, sort_keys=True))
    tmp.replace(RELEASE_CACHE / "index.json")


def cache_release(signed_bytes: bytes, *, version: str = "", label: str = "") -> dict[str, str]:
    """Store a signed release (`image || sig(64)`) indexed by img, body, and file SHA-256."""
    if len(signed_bytes) <= SIG_LEN:
        raise ValueError("release too short to contain signature")
    img = signed_bytes[:-SIG_LEN]
    img_sha = hashlib.sha256(img).hexdigest()
    body_sha = hashlib.sha256(img[BTGD_BODY_SKIP:]).hexdigest() if len(img) > BTGD_BODY_SKIP else ""
    file_sha = hashlib.sha256(signed_bytes).hexdigest()

    RELEASE_CACHE.mkdir(parents=True, exist_ok=True)
    blob = RELEASE_CACHE / f"{img_sha}.smp.bin"
    if not blob.exists():
        blob.write_bytes(signed_bytes)

    idx = _load_release_index()
    entry = {
        "blob": blob.name,
        "img_len": len(img),
        "img_sha": img_sha,
        "body_sha": body_sha,
        "file_sha": file_sha,
        "version": version or extract_esp_version(img) or "",
        "label": label,
    }
    for h in (img_sha, body_sha, file_sha):
        if h:
            idx["by_hash"][h] = entry
    _save_release_index(idx)
    return entry


def find_cached_release(sha_hex: str) -> Optional[tuple[bytes, dict[str, Any]]]:
    idx = _load_release_index()
    entry = idx.get("by_hash", {}).get(sha_hex.lower())
    if not entry:
        return None
    blob = RELEASE_CACHE / entry["blob"]
    if not blob.exists():
        return None
    return blob.read_bytes(), entry


def cache_file(data: bytes) -> str:
    h = hashlib.sha256(data).hexdigest()
    FILE_CACHE.mkdir(parents=True, exist_ok=True)
    p = FILE_CACHE / f"{h}.blob"
    if not p.exists():
        p.write_bytes(data)
    return h


def find_cached_file(sha_hex: str) -> Optional[bytes]:
    p = FILE_CACHE / f"{sha_hex.lower()}.blob"
    return p.read_bytes() if p.exists() else None


# ---------------------------------------------------------------------------
# SMP v2 Transport (BLE via bleak + UDP via socket)
# ---------------------------------------------------------------------------

def _pack_smp(op: int, group: int, cmd_id: int, seq: int, payload: dict[str, Any]) -> bytes:
    body = cbor2.dumps(payload)
    # SMP v2 header: flags(ver=1<<3), op | 0, len(be16), group(be16), seq, id
    hdr = struct.pack(">BBHHBB", (1 << 3) | (op & 0x07), 0, len(body), group, seq & 0xFF, cmd_id)
    return hdr + body


def _unpack_smp(frame: bytes) -> tuple[int, int, int, int, dict[str, Any]]:
    if len(frame) < 8:
        raise ValueError(f"short SMP frame ({len(frame)} B)")
    b0, _flags, plen, group, seq, cmd_id = struct.unpack_from(">BBHHBB", frame, 0)
    op = b0 & 0x07
    body = cbor2.loads(frame[8 : 8 + plen])
    return op, group, cmd_id, seq, body


def _smp_err(rsp: dict[str, Any]) -> Optional[tuple[Optional[int], int]]:
    if "err" in rsp and isinstance(rsp["err"], dict):
        return rsp["err"].get("group"), int(rsp["err"].get("rc", 1))
    if "rc" in rsp and int(rsp["rc"]) != 0:
        return None, int(rsp["rc"])
    return None


class SMPTransport:
    mtu: int = 1200

    async def connect(self) -> None: ...
    async def close(self) -> None: ...
    async def exchange(self, frame: bytes, timeout: float = 10.0) -> bytes: ...

    def __init__(self) -> None:
        self._seq = 0

    async def call(self, op: int, group: int, cmd_id: int, payload: dict[str, Any],
                   timeout: float = 10.0) -> dict[str, Any]:
        self._seq = (self._seq + 1) & 0xFF
        seq = self._seq
        frame = _pack_smp(op, group, cmd_id, seq, payload)
        raw = await self.exchange(frame, timeout=timeout)
        _rop, _rg, _rid, rseq, body = _unpack_smp(raw)
        if rseq != seq:
            raise RuntimeError(f"SMP seq mismatch: sent {seq}, got {rseq}")
        return body

    async def probe_mtu(self) -> int:
        try:
            rsp = await self.call(SMP_OP_READ, SMP_GROUP_OS, 6, {}, timeout=5.0)
            if not _smp_err(rsp) and "buf_size" in rsp:
                self.mtu = min(self.mtu, int(rsp["buf_size"]))
        except Exception:
            pass
        return self.mtu


class UDPTransport(SMPTransport):
    def __init__(self, host: str, port: int = 1337, mtu: int = 1200) -> None:
        super().__init__()
        self.host = host
        self.port = port
        self.mtu = mtu
        self._sock: Optional[socket.socket] = None

    async def connect(self) -> None:
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.settimeout(2.5)
        self._sock.connect((self.host, self.port))

    async def close(self) -> None:
        if self._sock:
            self._sock.close()
            self._sock = None

    async def exchange(self, frame: bytes, timeout: float = 10.0) -> bytes:
        assert self._sock is not None
        deadline = time.monotonic() + timeout
        last_err: Optional[Exception] = None
        while time.monotonic() < deadline:
            try:
                self._sock.settimeout(min(2.5, max(0.3, deadline - time.monotonic())))
                self._sock.send(frame)
                return self._sock.recv(4096)
            except socket.timeout as e:
                last_err = e
        raise TimeoutError(f"UDP SMP timeout to {self.host}:{self.port}") from last_err


class BLETransport(SMPTransport):
    """Reliable BlueZ-friendly BLE SMP transport (no hanging AcquireWrite)."""

    def __init__(self, target: str, mtu: int = 1500) -> None:
        super().__init__()
        self.target = target
        self.mtu = mtu
        self._client = None
        self._chr = None
        self._write_chunk = 20
        self._rx = bytearray()
        self._rx_expected: Optional[int] = None
        self._rx_event = asyncio.Event()
        self._disconnected = asyncio.Event()

    def _on_disconnect(self, _client: Any) -> None:
        self._disconnected.set()
        self._rx_event.set()

    def _on_notify(self, _sender: Any, data: bytearray) -> None:
        if not self._rx:
            if len(data) < 8:
                return
            plen = struct.unpack_from(">H", data, 2)[0]
            self._rx_expected = 8 + plen
        self._rx.extend(data)
        if self._rx_expected is not None and len(self._rx) >= self._rx_expected:
            self._rx_event.set()

    async def connect(self) -> None:
        from bleak import BleakClient, BleakScanner

        dev = None
        for attempt in range(2):
            dev = await BleakScanner.find_device_by_address(self.target, timeout=8.0)
            if dev is None and ":" not in self.target:
                dev = await BleakScanner.find_device_by_name(self.target, timeout=6.0)
            if dev is not None:
                break
            await asyncio.sleep(1.0)
        if dev is None:
            raise RuntimeError(f"BLE device '{self.target}' not found")

        for conn_try in range(2):
            self._disconnected.clear()
            self._client = BleakClient(dev, disconnected_callback=self._on_disconnect, timeout=15.0)
            await self._client.connect()
            self._chr = self._client.services.get_characteristic(SMP_CHR_UUID)
            if self._chr is None:
                await self.close()
                raise RuntimeError("Target does not expose MCUmgr SMP characteristic")
            max_w = getattr(self._chr, "max_write_without_response_size", None)
            if max_w and max_w >= 20:
                self._write_chunk = int(max_w)
            else:
                self._write_chunk = max(20, getattr(self._client, "mtu_size", 23) - 3)
            await self._client.start_notify(self._chr, self._on_notify)
            # Brief settle so BlueZ finishes any immediate LL conn-param update.
            await asyncio.sleep(0.25)
            if self._client.is_connected and not self._disconnected.is_set():
                return
            await self.close()
            if conn_try == 0:
                await asyncio.sleep(0.8)
        raise ConnectionError("BLE link dropped immediately after connect")

    async def close(self) -> None:
        if self._client is not None:
            try:
                if self._client.is_connected:
                    await self._client.disconnect()
            except Exception:
                pass
            self._client = None

    async def exchange(self, frame: bytes, timeout: float = 15.0) -> bytes:
        if self._client is None or not self._client.is_connected or self._disconnected.is_set():
            raise ConnectionError("BLE link disconnected")
        self._rx.clear()
        self._rx_expected = None
        self._rx_event.clear()

        # Fragment SMP frame into ATT_MTU - 3 writes-without-response.
        step = self._write_chunk
        for off in range(0, len(frame), step):
            await self._client.write_gatt_char(self._chr, frame[off : off + step], response=False)

        try:
            await asyncio.wait_for(self._rx_event.wait(), timeout=timeout)
        except asyncio.TimeoutError:
            raise TimeoutError("BLE SMP response timed out")
        if self._disconnected.is_set() and (self._rx_expected is None or len(self._rx) < self._rx_expected):
            raise ConnectionError("BLE disconnected while awaiting SMP response")
        assert self._rx_expected is not None
        return bytes(self._rx[: self._rx_expected])


def _make_transport(args: argparse.Namespace) -> SMPTransport:
    if args.ble:
        return BLETransport(args.ble)
    if args.ip:
        return UDPTransport(args.ip, port=args.port)
    raise SystemExit("Specify either --ble <MAC/NAME> or --ip <HOST>")


# ---------------------------------------------------------------------------
# High-level OTA operations (delta default, --full override, legacy fallback)
# ---------------------------------------------------------------------------

def _load_or_sign_firmware(path: pathlib.Path) -> tuple[bytes, str]:
    """Return (signed_bytes `img || sig`, version_str)."""
    raw = path.read_bytes()
    # If already MCUboot-wrapped, unwrap to get inner signed image.
    if len(raw) >= 4 and struct.unpack_from("<I", raw, 0)[0] == MCUBOOT_MAGIC:
        inner, _sha, ver_t = unwrap_mcuboot(raw)
        if inner[:4] == BTGD_MAGIC:
            raise ValueError("Input is already a BTGD delta; use --raw-upload to send it directly")
        return inner, f"{ver_t[0]}.{ver_t[1]}.{ver_t[2]}"
    if looks_like_signed_release(raw) or path.name.endswith(".smp.bin"):
        ver = extract_esp_version(raw[:-SIG_LEN]) or ""
        return raw, ver
    # Raw unsigned image -> sign using ota_sign.py
    import ota_sign
    _digest, sig = ota_sign.sign(path)
    ver = extract_esp_version(raw) or ""
    return raw + sig, ver


async def _smp_upload_image(tr: SMPTransport, payload: bytes, label: str,
                            reconnect_ble: Optional[str] = None) -> tuple[bool, Optional[tuple[Optional[int], int]]]:
    """Upload firmware bytes via Group 1 ID 1 with SHA-based resume on BLE drop."""
    total = len(payload)
    file_sha = hashlib.sha256(payload).digest()
    off = 0
    t0 = time.monotonic()
    last_print = 0.0
    retries = 0

    while off < total:
        # Leave headroom for CBOR map keys + SMP header (~90 bytes on off=0, ~35 bytes later).
        overhead = 110 if off == 0 else 48
        chunk_max = max(64, tr.mtu - overhead)
        chunk = payload[off : off + chunk_max]
        req: dict[str, Any] = {"off": off, "data": chunk}
        if off == 0:
            req["len"] = total
            req["sha"] = file_sha
            req["image"] = 0
        try:
            rsp = await tr.call(SMP_OP_WRITE, SMP_GROUP_IMAGE, 1, req, timeout=20.0)
        except (ConnectionError, TimeoutError) as e:
            if not reconnect_ble or retries >= 5:
                raise
            retries += 1
            print(f"\n  [{label}] link interrupted at {off}/{total} ({e}); reconnecting ({retries}/5)...")
            await tr.close()
            await asyncio.sleep(1.5)
            await tr.connect()
            await tr.probe_mtu()
            # Resume: send off=0 with sha to ask board for its current offset!
            probe = await tr.call(SMP_OP_WRITE, SMP_GROUP_IMAGE, 1,
                                  {"off": 0, "len": total, "sha": file_sha, "data": b"", "image": 0},
                                  timeout=10.0)
            err = _smp_err(probe)
            if err:
                return False, err
            off = int(probe.get("off", 0))
            print(f"  [{label}] resumed at {off}/{total}")
            continue

        err = _smp_err(rsp)
        if err:
            return False, err
        off = int(rsp["off"])
        now = time.monotonic()
        if off >= total or now - last_print >= 0.5:
            dt = max(0.001, now - t0)
            rate = off / dt / 1024.0
            print(f"\r  [{label}] {off}/{total} B ({100.0 * off / total:5.1f}%) {rate:5.1f} KB/s", end="", flush=True)
            last_print = now

    dt = max(0.001, time.monotonic() - t0)
    print(f"\r  [{label}] {total}/{total} B (100.0%) in {dt:.2f}s ({total / dt / 1024.0:.1f} KB/s)   ")
    return True, None


async def cmd_ota(args: argparse.Namespace) -> int:
    fw_path = pathlib.Path(args.firmware)
    if args.raw_upload:
        upload_bytes = fw_path.read_bytes()
        signed_bytes = None
        target_ver = args.version or ""
    else:
        signed_bytes, detected_ver = _load_or_sign_firmware(fw_path)
        target_ver = args.version or detected_ver or "0.0.0"
        cache_release(signed_bytes, version=target_ver, label=fw_path.name)
        upload_bytes = None

    tr = _make_transport(args)
    await tr.connect()
    try:
        mtu = await tr.probe_mtu()
        print(f"Connected ({'BLE ' + args.ble if args.ble else args.ip}), SMP buf_size={mtu}")

        # 1. Read current slot state
        st = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {})
        err = _smp_err(st)
        if err:
            raise RuntimeError(f"image state-read failed: {err}")
        active = next((im for im in st.get("images", []) if im.get("active")), None)
        if active:
            print(f"Active slot {active['slot']}: v{active.get('version')} confirmed={active.get('confirmed')}")

        # 2. Probe delta capability (Group 1, ID 7)
        delta_supported = False
        delta_info: Optional[dict[str, Any]] = None
        if not args.raw_upload:
            di = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 7, {})
            if not _smp_err(di) and int(di.get("proto", 0)) >= 1:
                delta_supported = True
                delta_info = di
                print(f"Board supports BTGD delta v{di['proto']} (base len={di['len']}, "
                      f"body={di.get('body', False)}, sha={di['sha'].hex()[:12]}...)")
            else:
                print("Board runs legacy firmware (no delta/MCUboot support) -> using legacy full upload")

        # 3. Choose upload payload (delta by default when supported + base available)
        mode_label = "raw"
        expected_slot_hash: Optional[bytes] = None
        fallback_legacy: Optional[bytes] = signed_bytes

        if args.raw_upload:
            assert upload_bytes is not None
            mode_label = "raw-upload"
            if len(upload_bytes) >= 4 and struct.unpack_from("<I", upload_bytes, 0)[0] == MCUBOOT_MAGIC:
                _, expected_slot_hash, _ = unwrap_mcuboot(upload_bytes)
            else:
                expected_slot_hash = hashlib.sha256(upload_bytes).digest()
        elif delta_supported and delta_info is not None:
            assert signed_bytes is not None
            target_img = signed_bytes[:-SIG_LEN]
            target_sig = signed_bytes[-SIG_LEN:]
            base_bytes: Optional[bytes] = None
            base_body = bool(delta_info.get("body", False))

            if not args.full:
                if args.base:
                    braw, _ = _load_or_sign_firmware(pathlib.Path(args.base))
                    base_bytes = braw[:-SIG_LEN]
                else:
                    found = find_cached_release(delta_info["sha"].hex())
                    if found:
                        base_bytes = found[0][:-SIG_LEN]
                        print(f"Found matching cached base: v{found[1].get('version') or '?'} ({len(base_bytes)} B)")
                    else:
                        print(f"No cached base matching {delta_info['sha'].hex()[:12]}... -> uploading full image")

            if base_bytes is not None and not args.full:
                t_diff = time.monotonic()
                btgd = make_btgd(base_bytes, target_img, sig=target_sig,
                                 new_file_sha256=hashlib.sha256(signed_bytes).digest(),
                                 base_body=base_body)
                # Offline round-trip sanity check before touching the radio!
                assert apply_btgd(base_bytes, btgd) == target_img
                wrapped, tlv_sha = wrap_mcuboot(btgd, target_ver)
                pct = 100.0 * len(wrapped) / len(signed_bytes)
                print(f"Generated MCUboot+BTGD delta in {time.monotonic() - t_diff:.2f}s: "
                      f"{len(wrapped):,} B vs {len(signed_bytes):,} B full ({pct:.2f}%)")
                if len(wrapped) < len(signed_bytes):
                    upload_bytes = wrapped
                    expected_slot_hash = tlv_sha
                    mode_label = "mcuboot+delta"
                else:
                    print("Delta not smaller than full image -> uploading MCUboot+full")

            if upload_bytes is None:
                wrapped, tlv_sha = wrap_mcuboot(signed_bytes, target_ver)
                upload_bytes = wrapped
                expected_slot_hash = tlv_sha
                mode_label = "mcuboot+full"
        else:
            assert signed_bytes is not None
            upload_bytes = signed_bytes
            expected_slot_hash = hashlib.sha256(signed_bytes).digest()
            mode_label = "legacy-full"

        # 4. Upload (with automatic legacy fallback if board rejects MCUboot/BTGD magic)
        ok, uerr = await _smp_upload_image(tr, upload_bytes, mode_label, reconnect_ble=args.ble)
        if not ok and uerr in ((1, 23), (1, 22), (None, 8)) and fallback_legacy is not None and mode_label != "legacy-full":
            print(f"\nBoard rejected {mode_label} ({uerr}); falling back to legacy full upload...")
            upload_bytes = fallback_legacy
            expected_slot_hash = hashlib.sha256(fallback_legacy).digest()
            mode_label = "legacy-full"
            ok, uerr = await _smp_upload_image(tr, upload_bytes, mode_label, reconnect_ble=args.ble)
        if not ok:
            raise RuntimeError(f"Upload failed: {uerr}")

        # 5. Verify inactive slot hash & arm for test
        st2 = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {})
        inactive = next((im for im in st2.get("images", []) if not im.get("active")), None)
        if not inactive:
            raise RuntimeError("No inactive slot reported after upload")
        slot_hash = inactive["hash"]
        print(f"Inactive slot {inactive['slot']}: v{inactive.get('version')} hash={slot_hash.hex()[:16]}...")
        if expected_slot_hash and slot_hash != expected_slot_hash:
            print(f"  (note: slot reported {slot_hash.hex()[:12]}..., expected {expected_slot_hash.hex()[:12]}...)")

        if args.no_arm:
            return 0

        arm = await tr.call(SMP_OP_WRITE, SMP_GROUP_IMAGE, 0, {"hash": slot_hash, "confirm": False})
        err = _smp_err(arm)
        if err:
            raise RuntimeError(f"image state-write (arm) failed: {err}")
        print(f"Armed slot {inactive['slot']} for test boot")

        if args.no_reset:
            return 0

        # 6. Reset and reconnect to confirm
        await tr.call(SMP_OP_WRITE, SMP_GROUP_OS, 5, {})
        print("Sent os reset; waiting for board to reboot...")
        await tr.close()
        await asyncio.sleep(3.5)

        if args.no_confirm:
            return 0

        # Reconnect and poll image state-read with retries (UDP connect is
        # connectionless, so Wi-Fi/DHCP may still be coming up after reboot).
        st3: Optional[dict[str, Any]] = None
        for attempt in range(1, 16):
            try:
                await tr.connect()
                st3 = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {}, timeout=5.0)
                break
            except Exception as e:
                await tr.close()
                if attempt == 15:
                    raise RuntimeError(f"Failed to reconnect after reboot: {e}") from e
                await asyncio.sleep(2.0)
        assert st3 is not None
        now_active = next((im for im in st3.get("images", []) if im.get("active")), None)
        if not now_active:
            raise RuntimeError("No active slot after reboot")
        print(f"Rebooted into slot {now_active['slot']}: v{now_active.get('version')} "
              f"confirmed={now_active.get('confirmed')}")
        if not now_active.get("confirmed"):
            cfm = await tr.call(SMP_OP_WRITE, SMP_GROUP_IMAGE, 0,
                                {"hash": now_active["hash"], "confirm": True})
            err = _smp_err(cfm)
            if err:
                raise RuntimeError(f"confirm failed: {err}")
            print("Confirmed new firmware!")
        return 0
    finally:
        await tr.close()


# ---------------------------------------------------------------------------
# Bidirectional File Management over BLE / UDP (Group 8)
# ---------------------------------------------------------------------------

def _norm_remote(path: str) -> str:
    p = path.lstrip("/")
    if not p.startswith("lfs/"):
        return "/lfs/" + p if p else "/lfs"
    return "/" + p


async def _fs_download_bytes(tr: SMPTransport, remote: str, progress: bool = True) -> bytes:
    rname = _norm_remote(remote)
    out = bytearray()
    total: Optional[int] = None
    off = 0
    t0 = time.monotonic()
    while True:
        rsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 0, {"name": rname, "off": off}, timeout=15.0)
        err = _smp_err(rsp)
        if err:
            raise RuntimeError(f"fs download '{remote}' failed: {err}")
        if total is None and "len" in rsp:
            total = int(rsp["len"])
        chunk = rsp.get("data", b"")
        out.extend(chunk)
        off += len(chunk)
        if progress and total:
            dt = max(0.001, time.monotonic() - t0)
            print(f"\r  [get {remote}] {off}/{total} B ({100.0 * off / total:5.1f}%) {off / dt / 1024.0:5.1f} KB/s",
                  end="", flush=True)
        if not chunk or (total is not None and off >= total):
            break
    if progress:
        dt = max(0.001, time.monotonic() - t0)
        print(f"\r  [get {remote}] {len(out)} B in {dt:.2f}s ({len(out) / dt / 1024.0:.1f} KB/s)   ")
    return bytes(out)


async def _fs_upload_bytes(tr: SMPTransport, remote: str, data: bytes, label: str) -> tuple[bool, Optional[tuple[Optional[int], int]]]:
    rname = _norm_remote(remote)
    total = len(data)
    off = 0
    t0 = time.monotonic()
    while True:
        overhead = 64 + len(rname)
        chunk_max = max(64, tr.mtu - overhead)
        chunk = data[off : off + chunk_max]
        req: dict[str, Any] = {"name": rname, "off": off, "data": chunk}
        if off == 0:
            req["len"] = total
        rsp = await tr.call(SMP_OP_WRITE, SMP_GROUP_FS, 0, req, timeout=15.0)
        err = _smp_err(rsp)
        if err:
            return False, err
        off = int(rsp["off"])
        if total > 0:
            dt = max(0.001, time.monotonic() - t0)
            print(f"\r  [{label}] {off}/{total} B ({100.0 * off / total:5.1f}%) {off / dt / 1024.0:5.1f} KB/s",
                  end="", flush=True)
        if off >= total:
            break
    dt = max(0.001, time.monotonic() - t0)
    print(f"\r  [{label}] {total}/{total} B (100.0%) in {dt:.2f}s ({total / dt / 1024.0:.1f} KB/s)   ")
    return True, None


async def cmd_fs(args: argparse.Namespace) -> int:
    tr = _make_transport(args)
    await tr.connect()
    try:
        await tr.probe_mtu()
        sub = args.fs_cmd

        if sub == "ls":
            rdir = _norm_remote(args.dir or "")
            off = 0
            entries: list[dict[str, Any]] = []
            while True:
                rsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 5, {"name": rdir, "off": off})
                err = _smp_err(rsp)
                if err:
                    raise RuntimeError(f"fs ls failed: {err}")
                entries.extend(rsp.get("files", []))
                if not rsp.get("more"):
                    break
                off = int(rsp.get("next", len(entries)))
            for ent in sorted(entries, key=lambda x: (not x.get("dir", False), x.get("name", ""))):
                if ent.get("dir"):
                    print(f"  <DIR>        {ent['name']}/")
                else:
                    print(f"  {ent.get('size', 0):10d}   {ent['name']}")
            print(f"({len(entries)} entries)")
            return 0

        if sub == "stat":
            rsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 1, {"name": _norm_remote(args.remote)})
            err = _smp_err(rsp)
            if err:
                raise RuntimeError(f"fs stat failed: {err}")
            print(f"{args.remote}: {rsp['len']} bytes")
            return 0

        if sub == "hash":
            htype = args.type
            rsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 2, {"name": _norm_remote(args.remote), "type": htype})
            err = _smp_err(rsp)
            if err:
                raise RuntimeError(f"fs hash failed: {err}")
            out = rsp["output"]
            if isinstance(out, (bytes, bytearray)):
                print(f"{out.hex()}  {args.remote} ({rsp.get('len')} B)")
            else:
                print(f"{int(out):08x}  {args.remote} ({rsp.get('len')} B)")
            return 0

        if sub == "get":
            data = await _fs_download_bytes(tr, args.remote, progress=True)
            out_path = pathlib.Path(args.local)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(data)
            h = cache_file(data)
            print(f"Saved {out_path} ({len(data)} B, sha256={h[:16]}...)")
            return 0

        if sub == "rm":
            rsp = await tr.call(SMP_OP_WRITE, SMP_GROUP_FS, 6, {"name": _norm_remote(args.remote)})
            err = _smp_err(rsp)
            if err:
                raise RuntimeError(f"fs rm failed: {err}")
            print(f"Deleted {args.remote}")
            return 0

        if sub == "put":
            local_path = pathlib.Path(args.local)
            target_data = local_path.read_bytes()
            target_sha = hashlib.sha256(target_data).hexdigest()

            # Check remote hash first (default = delta unless --full).
            remote_sha: Optional[str] = None
            hrsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 2,
                                 {"name": _norm_remote(args.remote), "type": "sha256"})
            if not _smp_err(hrsp) and isinstance(hrsp.get("output"), (bytes, bytearray)):
                remote_sha = bytes(hrsp["output"]).hex()
                if remote_sha == target_sha and not args.force:
                    print(f"{args.remote} is already up to date (sha256={target_sha[:16]}..., 0 B sent)")
                    cache_file(target_data)
                    return 0

            is_pex = local_path.suffix.lower() == ".pex" or args.remote.lower().endswith(".pex")
            use_delta = (not args.full) and (args.delta or not is_pex)

            used_delta = False
            if use_delta and remote_sha is not None:
                base_data: Optional[bytes] = None
                if args.base:
                    cand = pathlib.Path(args.base).read_bytes()
                    if hashlib.sha256(cand).hexdigest() == remote_sha:
                        base_data = cand
                    else:
                        print(f"Warning: --base {args.base} does not match remote sha256; ignoring")
                if base_data is None:
                    base_data = find_cached_file(remote_sha)
                if base_data is None and args.fetch_base:
                    print(f"Base {remote_sha[:12]}... not cached; downloading remote file first...")
                    base_data = await _fs_download_bytes(tr, args.remote, progress=True)
                    cache_file(base_data)

                if base_data is not None:
                    btgd = make_btgd(base_data, target_data)
                    assert apply_btgd(base_data, btgd) == target_data
                    if len(btgd) < len(target_data):
                        pct = 100.0 * len(btgd) / max(1, len(target_data))
                        print(f"Sending BTGD file delta: {len(btgd):,} B vs {len(target_data):,} B full ({pct:.1f}%)")
                        ok, uerr = await _fs_upload_bytes(tr, args.remote, btgd, f"delta {args.remote}")
                        if ok:
                            used_delta = True
                        else:
                            print(f"\nDelta upload rejected ({uerr}); falling back to full upload...")
                    else:
                        print(f"Delta ({len(btgd)} B) >= full ({len(target_data)} B); sending full file")
                else:
                    print(f"Remote sha256 {remote_sha[:12]}... not in local cache; sending full file")

            if not used_delta:
                ok, uerr = await _fs_upload_bytes(tr, args.remote, target_data, f"full {args.remote}")
                if not ok:
                    raise RuntimeError(f"fs put '{args.remote}' failed: {uerr}")

            # Verify final remote hash matches!
            vrsp = await tr.call(SMP_OP_READ, SMP_GROUP_FS, 2,
                                 {"name": _norm_remote(args.remote), "type": "sha256"})
            if not _smp_err(vrsp) and bytes(vrsp["output"]).hex() != target_sha:
                raise RuntimeError("Post-upload remote SHA-256 verification FAILED!")
            cache_file(target_data)
            print(f"Verified {args.remote} ({len(target_data)} B, sha256={target_sha[:16]}...)")
            return 0

        raise SystemExit(f"Unknown fs subcommand: {sub}")
    finally:
        await tr.close()


# ---------------------------------------------------------------------------
# Offline CLI subcommands (diff, wrap, apply, cache-add, self-check)
# ---------------------------------------------------------------------------

def cmd_diff(args: argparse.Namespace) -> int:
    base_raw = pathlib.Path(args.base).read_bytes()
    new_raw = pathlib.Path(args.target).read_bytes()

    if args.firmware:
        if len(base_raw) > SIG_LEN and (looks_like_signed_release(base_raw) or args.base.endswith(".smp.bin")):
            base_img = base_raw[:-SIG_LEN]
        else:
            base_img = base_raw
        signed_new, det_ver = _load_or_sign_firmware(pathlib.Path(args.target))
        new_img = signed_new[:-SIG_LEN]
        sig = signed_new[-SIG_LEN:]
        ver = args.version or det_ver or "0.0.0"
        btgd = make_btgd(base_img, new_img, sig=sig,
                         new_file_sha256=hashlib.sha256(signed_new).digest(),
                         base_body=args.rp2350)
        assert apply_btgd(base_img, btgd) == new_img
        if args.no_mcuboot:
            out_bytes = btgd
            extra = "raw BTGD"
        else:
            out_bytes, tlv_sha = wrap_mcuboot(btgd, ver)
            extra = f"MCUboot+BTGD v{ver}, tlv_sha={tlv_sha.hex()[:16]}..."
        cache_release(signed_new, version=ver, label=pathlib.Path(args.target).name)
    else:
        btgd = make_btgd(base_raw, new_raw)
        assert apply_btgd(base_raw, btgd) == new_raw
        out_bytes = btgd
        extra = "raw BTGD file delta"

    out_path = pathlib.Path(args.out)
    out_path.write_bytes(out_bytes)
    pct = 100.0 * len(out_bytes) / max(1, len(new_raw))
    print(f"{out_path}: {len(out_bytes):,} B ({pct:.2f}% of {len(new_raw):,} B) [{extra}]")
    return 0


def cmd_wrap(args: argparse.Namespace) -> int:
    signed, det_ver = _load_or_sign_firmware(pathlib.Path(args.firmware))
    ver = args.version or det_ver or "0.0.0"
    wrapped, tlv_sha = wrap_mcuboot(signed, ver)
    out_path = pathlib.Path(args.out)
    out_path.write_bytes(wrapped)
    cache_release(signed, version=ver, label=pathlib.Path(args.firmware).name)
    print(f"{out_path}: {len(wrapped):,} B (MCUboot v{ver}, tlv_sha={tlv_sha.hex()})")
    return 0


def cmd_apply(args: argparse.Namespace) -> int:
    base = pathlib.Path(args.base).read_bytes()
    delta = pathlib.Path(args.delta).read_bytes()
    if len(delta) >= 4 and struct.unpack_from("<I", delta, 0)[0] == MCUBOOT_MAGIC:
        delta, tlv_sha, ver = unwrap_mcuboot(delta)
        print(f"Unwrapped MCUboot envelope v{ver[0]}.{ver[1]}.{ver[2]} (tlv_sha={tlv_sha.hex()[:16]}...)")
    if len(base) > SIG_LEN and (looks_like_signed_release(base) or args.base.endswith(".smp.bin")):
        hdr = parse_btgd_header(delta)
        if hdr["base_len"] == len(base) - SIG_LEN:
            base = base[:-SIG_LEN]
    out = apply_btgd(base, delta)
    pathlib.Path(args.out).write_bytes(out)
    print(f"Reconstructed {args.out}: {len(out):,} B (sha256={hashlib.sha256(out).hexdigest()[:16]}...)")
    return 0


def cmd_cache_add(args: argparse.Namespace) -> int:
    p = pathlib.Path(args.path)
    if args.file:
        h = cache_file(p.read_bytes())
        print(f"Cached file {p.name}: sha256={h}")
    else:
        signed, ver = _load_or_sign_firmware(p)
        ent = cache_release(signed, version=args.version or ver, label=p.name)
        print(f"Cached release {p.name} v{ent['version']}: img={ent['img_sha'][:16]}... body={ent['body_sha'][:16]}...")
    return 0


def self_check() -> int:
    import random
    rng = random.Random(42)
    base = bytes(rng.randrange(256) for _ in range(32768))
    # Create a realistic shifted & edited target
    buf = bytearray(base[:8000])
    buf.extend(b"\xAA\xBB\xCC\xDD" * 17)           # inserted block (shifts rest!)
    mid = bytearray(base[8000:24000])
    for off in (10, 500, 501, 4096, 12000, 15999):
        mid[off] = (mid[off] + 37) & 0xFF          # sparse edits
    buf.extend(mid)
    buf.extend(base[24000:])
    target = bytes(buf)

    # 1. Plain file delta
    d1 = make_btgd(base, target)
    assert apply_btgd(base, d1) == target
    assert len(d1) < 1024, f"expected compact delta, got {len(d1)}"

    # 2. Firmware delta + MCUboot envelope
    fake_sig = bytes(range(64))
    d2 = make_btgd(base, target, sig=fake_sig)
    env, tlv_sha = wrap_mcuboot(d2, "1.2.34")
    inner, tlv_sha2, ver = unwrap_mcuboot(env)
    assert tlv_sha == tlv_sha2 and ver[:3] == (1, 2, 34)
    assert apply_btgd(base, inner) == target

    # 3. RP2350 base_body=True (sector 0 changed, never referenced)
    rp_target = bytearray(target)
    rp_target[0:16] = b"\x55" * 16
    d3 = make_btgd(base, bytes(rp_target), sig=fake_sig, base_body=True)
    # Corrupt sector 0 of base to prove decoder NEVER reads base[0:4096]
    mutated_base = (b"\xFF" * 4096) + base[4096:]
    assert apply_btgd(mutated_base, d3) == bytes(rp_target)

    # 4. Empty target
    d4 = make_btgd(base, b"")
    assert apply_btgd(base, d4) == b""

    print(f"ota_delta.py self-check ok (32 KB diff = {len(d1)} B, rp2350 diff = {len(d3)} B)")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="BTGW Delta OTA & BLE/UDP File Management")
    p.add_argument("--self-check", action="store_true", help="Run offline encoder/decoder self-tests")
    sub = p.add_subparsers(dest="cmd")

    # ota
    po = sub.add_parser("ota", help="Upgrade firmware over BLE or UDP (delta by default)")
    po.add_argument("firmware", help="Firmware .bin or signed .smp.bin (or prebuilt delta with --raw-upload)")
    po.add_argument("--ble", help="BLE MAC address or device name")
    po.add_argument("--ip", help="Device IP address (UDP SMP :1337)")
    po.add_argument("--port", type=int, default=1337)
    po.add_argument("--base", help="Explicit base firmware file (default: lookup in local cache)")
    po.add_argument("--version", help="Override MCUboot header version string")
    po.add_argument("--full", action="store_true", help="Force full image upload instead of delta")
    po.add_argument("--raw-upload", action="store_true", help="Upload file bytes verbatim without wrapping/diffing")
    po.add_argument("--no-arm", action="store_true", help="Upload only; do not arm test boot")
    po.add_argument("--no-reset", action="store_true", help="Upload & arm; do not reset")
    po.add_argument("--no-confirm", action="store_true", help="Reset but do not reconnect to confirm")

    # fs
    pf = sub.add_parser("fs", help="Full file management over BLE or UDP (delta upload by default)")
    pf.add_argument("--ble", help="BLE MAC address or device name")
    pf.add_argument("--ip", help="Device IP address (UDP SMP :1337)")
    pf.add_argument("--port", type=int, default=1337)
    fsub = pf.add_subparsers(dest="fs_cmd", required=True)

    p_ls = fsub.add_parser("ls", help="List directory")
    p_ls.add_argument("dir", nargs="?", default="")

    p_stat = fsub.add_parser("stat", help="Get file size")
    p_stat.add_argument("remote")

    p_hash = fsub.add_parser("hash", help="Compute remote file sha256 or crc32")
    p_hash.add_argument("remote")
    p_hash.add_argument("--type", choices=("sha256", "crc32"), default="sha256")

    p_get = fsub.add_parser("get", help="Download remote file (and cache it for future deltas)")
    p_get.add_argument("remote")
    p_get.add_argument("local")

    p_put = fsub.add_parser("put", help="Upload file (delta default for files; full default for .pex)")
    p_put.add_argument("local")
    p_put.add_argument("remote")
    p_put.add_argument("--full", action="store_true", help="Force full file upload")
    p_put.add_argument("--delta", action="store_true", help="Force BTGD delta upload (e.g. opt-in for .pex)")
    p_put.add_argument("--force", action="store_true", help="Upload even if remote SHA-256 already matches")
    p_put.add_argument("--base", help="Explicit local base file for diffing")
    p_put.add_argument("--fetch-base", action="store_true", help="Download remote base if not in cache")

    p_rm = fsub.add_parser("rm", help="Delete remote file or empty directory")
    p_rm.add_argument("remote")

    # diff
    pd = sub.add_parser("diff", help="Create an offline BTGD delta (or MCUboot-wrapped firmware delta for nRF Connect)")
    pd.add_argument("base", help="Base image or file")
    pd.add_argument("target", help="Target image or file")
    pd.add_argument("-o", "--out", required=True, help="Output delta file path")
    pd.add_argument("--firmware", action="store_true", help="Firmware mode (embed ECDSA sig + MCUboot envelope)")
    pd.add_argument("--version", help="Version string for MCUboot header (e.g. 1.0.27)")
    pd.add_argument("--rp2350", action="store_true", help="RP2350 mode (exclude sector 0 from base)")
    pd.add_argument("--no-mcuboot", action="store_true", help="Emit raw BTGD without MCUboot envelope")

    # wrap
    pw = sub.add_parser("wrap", help="Wrap a full signed firmware image in an MCUboot envelope for nRF Connect")
    pw.add_argument("firmware", help="Firmware .bin or signed .smp.bin")
    pw.add_argument("-o", "--out", required=True)
    pw.add_argument("--version", help="Version string for MCUboot header")

    # apply
    pa = sub.add_parser("apply", help="Apply a BTGD or MCUboot+BTGD delta offline")
    pa.add_argument("base")
    pa.add_argument("delta")
    pa.add_argument("-o", "--out", required=True)

    # cache-add
    pc = sub.add_parser("cache-add", help="Add a firmware release or file to the local delta cache")
    pc.add_argument("path")
    pc.add_argument("--file", action="store_true", help="Cache as a regular file/PEX instead of firmware")
    pc.add_argument("--version", help="Optional version string for firmware release")

    return p


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    if args.self_check:
        return self_check()
    if args.cmd == "ota":
        return asyncio.run(cmd_ota(args))
    if args.cmd == "fs":
        return asyncio.run(cmd_fs(args))
    if args.cmd == "diff":
        return cmd_diff(args)
    if args.cmd == "wrap":
        return cmd_wrap(args)
    if args.cmd == "apply":
        return cmd_apply(args)
    if args.cmd == "cache-add":
        return cmd_cache_add(args)
    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
