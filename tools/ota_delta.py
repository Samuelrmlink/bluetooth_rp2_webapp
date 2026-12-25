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
import base64
import hashlib
import json
import os
import pathlib
import re
import socket
import struct
import sys
import time
import zlib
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

BTGB_MAGIC = b"BTGB"
BTGB_VERSION = 1
BTGB_HDR_SIZE = 128
BTGB_HDR_SIGNED_LEN = 64
BTGB_ENTRY_SIZE = 96
BTGB_MAX_ENTRIES = 8
BTGB_BOARD_MAX = 16
BTGB_PATH_MAX = 48
BTGB_F_SIGNED = 0x01
BTGB_KIND_HOST_FW = 1
BTGB_KIND_COPROC_FW = 2
BTGB_KIND_LFS_FILE = 3
BTGB_EF_DELTA = 0x01
BTGB_EF_ZLIB = 0x02
BTGB_EF_OPTIONAL = 0x04
BTGB_KIND_NAMES = {
    BTGB_KIND_HOST_FW: "host_fw",
    BTGB_KIND_COPROC_FW: "coproc_fw",
    BTGB_KIND_LFS_FILE: "lfs_file",
}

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

SMP_SERIAL_START = b"\x06\x09"
SMP_SERIAL_CONT = b"\x04\x14"
SMP_SERIAL_LINE_RAW_MAX = 90  # 90 raw -> 120 b64 + 2 hdr + 1 '\n' = 123 <= 127 B/line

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
    max_src = (len(base) - BTGD_BODY_SKIP) if (base_body and len(base) > 2 * BTGD_BODY_SKIP) else len(base)
    base_hash_slice = base[min_src:max_src] if (base_body and max_src >= min_src) else base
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
    blen = max_src
    if tlen == 0:
        return bytes(hdr)

    base_mv = memoryview(base)[:max_src]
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
            # Cap each COPY extent to 32 KB so streaming flash writes can be
            # paced per SMP chunk without stalling BLE/Wi-Fi or the watchdog.
            c_bs, c_rem = bs, ml
            while c_rem > 0:
                step = min(c_rem, 32768)
                ops.append(BTGD_OP_COPY)
                ops.extend(enc_varint(c_bs))
                ops.extend(enc_varint(step))
                c_bs += step
                c_rem -= step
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
    max_src = (len(base) - BTGD_BODY_SKIP) if ((flags & BTGD_F_BASE_BODY) and len(base) > 2 * BTGD_BODY_SKIP) else len(base)
    if hdr["base_len"] != len(base):
        raise ValueError(f"base length mismatch: expected {hdr['base_len']}, got {len(base)}")
    base_slice = base[min_src:max_src] if (flags & BTGD_F_BASE_BODY) else base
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
            if src < min_src or src + ln > max_src:
                raise ValueError("COPY out of bounds")
            out.extend(base[src : src + ln])
        elif op == BTGD_OP_PATCH:
            src, pos = dec_varint(mv, pos)
            ln, pos = dec_varint(mv, pos)
            rle_len, pos = dec_varint(mv, pos)
            if src < min_src or src + ln > max_src or pos + rle_len > len(btgd):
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
    """Parse MAJOR.MINOR[.REV[.BUILD]] with strict MCUboot v1 bounds (u8.u8.u16.u32).

    Raises ValueError on empty/malformed strings or out-of-range components
    rather than silently truncating (e.g. legacy 1.404.0 overflows u8 minor).
    """
    s = (ver or "").strip()
    if s.startswith(("v", "V")):
        s = s[1:].strip()
    if not s or not re.fullmatch(r"\d+(?:\.\d+){0,3}", s):
        raise ValueError(f"invalid version string: {ver!r}")
    nums = [int(x) for x in s.split(".")]
    major = nums[0] if len(nums) > 0 else 0
    minor = nums[1] if len(nums) > 1 else 0
    rev = nums[2] if len(nums) > 2 else 0
    build = nums[3] if len(nums) > 3 else 0
    if not (0 <= major <= 0xFF):
        raise ValueError(f"version major {major} out of u8 range (0..255) in {ver!r}")
    if not (0 <= minor <= 0xFF):
        raise ValueError(f"version minor {minor} out of u8 range (0..255) in {ver!r}")
    if not (0 <= rev <= 0xFFFF):
        raise ValueError(f"version patch/rev {rev} out of u16 range (0..65535) in {ver!r}")
    if not (0 <= build <= 0xFFFFFFFF):
        raise ValueError(f"version build {build} out of u32 range in {ver!r}")
    return (major, minor, rev, build)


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


def decode_rp2_version(ma: int, mi: int) -> str:
    """Decode RP2350 picobin / RP2040 BRV2 u16.u16 into MAJOR.MINOR.PATCH.

    Packed unified versions have ma = (MAJOR << 8) | MINOR >= 256, mi = PATCH.
    Legacy versions have ma < 256 (e.g. 1.399 -> "1.399.0").
    """
    if ma >= 256:
        return f"{ma >> 8}.{ma & 0xFF}.{mi}"
    return f"{ma}.{mi}.0"


def extract_esp_version(img: bytes) -> Optional[str]:
    """Read esp_app_desc_t.version from an ESP-IDF app .bin if present."""
    # esp_app_desc_t starts at offset 32 (24 B image hdr + 8 B segment hdr), magic 0xABCD5432
    if len(img) >= 96 and struct.unpack_from("<I", img, 32)[0] == 0xABCD5432:
        raw = img[32 + 16 : 32 + 48]
        s = raw.split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
        if s:
            return s
    return None


def extract_rp2350_version(img: bytes) -> Optional[str]:
    """Read VERSION item (0x48) from an RP2350 picobin block in the first 4 KB."""
    limit = min(len(img), 4096)
    nwords = limit // 4
    if nwords < 6:
        return None
    words = struct.unpack_from(f"<{nwords}I", img, 0)
    for i in range(nwords - 4):
        if words[i] != 0xFFFFDED3:
            continue
        j = i + 1
        while j < nwords - 2:
            h = words[j]
            if (h & 0xFF) == 0xFF:
                break
            itype = h & 0x7F
            sz = ((h >> 8) & 0xFF) if (h & 0x40) else ((h >> 8) & 0xFFFF)
            if sz == 0:
                break
            if itype == 0x48 and sz >= 2 and j + 1 < nwords:
                v = words[j + 1]
                return decode_rp2_version((v >> 16) & 0xFFFF, v & 0xFFFF)
            j += sz
        return None
    return None


def extract_rp2040_version(img: bytes) -> Optional[str]:
    """Read BRV2 + ~BRV2 version marker from an RP2040 OTA slot image."""
    if len(img) < 12:
        return None
    want = struct.pack("<II", 0x42525632, (~0x42525632) & 0xFFFFFFFF)
    pos = img.find(want)
    while pos >= 0 and pos + 12 <= len(img):
        if (pos & 3) == 0:
            ma, mi = struct.unpack_from("<HH", img, pos + 8)
            return decode_rp2_version(ma, mi)
        pos = img.find(want, pos + 1)
    return None


def extract_firmware_version(img: bytes) -> Optional[str]:
    """Extract firmware version from ESP-IDF, RP2350 picobin, or RP2040 BRV2 images."""
    return extract_esp_version(img) or extract_rp2350_version(img) or extract_rp2040_version(img)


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
    body_sha = (
        hashlib.sha256(img[BTGD_BODY_SKIP:-BTGD_BODY_SKIP]).hexdigest()
        if len(img) > 2 * BTGD_BODY_SKIP else ""
    )
    legacy_body_sha = (
        hashlib.sha256(img[BTGD_BODY_SKIP:]).hexdigest()
        if len(img) > BTGD_BODY_SKIP else ""
    )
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
        "version": version or extract_firmware_version(img) or "",
        "label": label,
    }
    for h in (img_sha, body_sha, legacy_body_sha, file_sha):
        if h:
            idx["by_hash"][h] = entry
    _save_release_index(idx)
    return entry


def find_cached_release(sha_hex: str) -> Optional[tuple[bytes, dict[str, Any]]]:
    want = sha_hex.lower()
    idx = _load_release_index()
    entry = idx.get("by_hash", {}).get(want)
    if entry:
        blob = RELEASE_CACHE / entry["blob"]
        if blob.exists():
            return blob.read_bytes(), entry
    # Fallback: scan cached blobs for updated body_sha [4096:-4096]
    seen: set[str] = set()
    for ent in list(idx.get("by_hash", {}).values()):
        bname = ent.get("blob", "")
        if not bname or bname in seen:
            continue
        seen.add(bname)
        blob = RELEASE_CACHE / bname
        if not blob.exists():
            continue
        raw = blob.read_bytes()
        img = raw[:-SIG_LEN] if len(raw) > SIG_LEN else raw
        if len(img) > 2 * BTGD_BODY_SKIP:
            bsha = hashlib.sha256(img[BTGD_BODY_SKIP:-BTGD_BODY_SKIP]).hexdigest()
            if bsha == want:
                idx["by_hash"][want] = ent
                _save_release_index(idx)
                return raw, ent
    return None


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
        want_op = (frame[0] & 7) + 1
        want_grp = frame[4:6]
        want_seq = frame[6]
        want_id = frame[7]
        deadline = time.monotonic() + timeout
        last_err: Optional[Exception] = None
        while time.monotonic() < deadline:
            try:
                self._sock.send(frame)
                attempt_end = min(deadline, time.monotonic() + 4.0)
                while time.monotonic() < attempt_end:
                    self._sock.settimeout(max(0.05, attempt_end - time.monotonic()))
                    raw = self._sock.recv(4096)
                    if (len(raw) >= 8 and raw[6] == want_seq and
                            raw[4:6] == want_grp and raw[7] == want_id and
                            (raw[0] & 7) == want_op):
                        return raw
                    # Discard stale duplicate reply from an earlier sequence number.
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
            # Brief settle so BlueZ finishes any per-connection Service Changed
            # GATT refresh and immediate LL conn-param update before subscribing.
            await asyncio.sleep(0.35)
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
            await asyncio.sleep(0.10)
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


def crc16_xmodem(data: bytes) -> int:
    """CRC-16/XMODEM (ITU-T, poly 0x1021, init 0x0000). Check vector: b'123456789' -> 0x31C3."""
    crc = 0x0000
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def encode_smp_serial(frame: bytes) -> list[bytes]:
    """Encode raw SMP v2 frame into 1+ standard MCUmgr serial lines (each <= 123 B)."""
    if len(frame) < 8:
        raise ValueError(f"SMP frame too short ({len(frame)} B)")
    total = len(frame) + 2
    crc = crc16_xmodem(frame)
    wire = struct.pack(">H", total) + frame + struct.pack(">H", crc)
    lines: list[bytes] = []
    for off in range(0, len(wire), SMP_SERIAL_LINE_RAW_MAX):
        chunk = wire[off : off + SMP_SERIAL_LINE_RAW_MAX]
        prefix = SMP_SERIAL_START if off == 0 else SMP_SERIAL_CONT
        lines.append(prefix + base64.b64encode(chunk) + b"\n")
    return lines


class SmpSerialDecoder:
    """Stateful Zephyr MCUmgr serial packet reassembler with CRC-16/XMODEM check."""

    def __init__(self) -> None:
        self._buf = bytearray()
        self._expected: Optional[int] = None
        self._active = False

    def reset(self) -> None:
        self._buf.clear()
        self._expected = None
        self._active = False

    def feed(self, line: bytes) -> Optional[bytes]:
        raw = line.rstrip(b"\r\n")
        if len(raw) < 2:
            return None
        hdr = raw[:2]
        if hdr == SMP_SERIAL_START:
            self.reset()
            self._active = True
        elif hdr == SMP_SERIAL_CONT:
            if not self._active:
                return None
        else:
            return None

        b64 = raw[2:]
        if not b64:
            self.reset()
            return None
        try:
            dec = base64.b64decode(b64, validate=True)
        except Exception:
            self.reset()
            return None
        if not dec:
            self.reset()
            return None

        self._buf.extend(dec)
        if self._expected is None and len(self._buf) >= 2:
            total = struct.unpack_from(">H", self._buf, 0)[0]
            if total < 10 or total > 4098:
                self.reset()
                return None
            self._expected = 2 + total

        if self._expected is None or len(self._buf) < self._expected:
            return None
        if len(self._buf) > self._expected:
            self.reset()
            return None

        frame = bytes(self._buf[2 : self._expected - 2])
        got_crc = struct.unpack_from(">H", self._buf, self._expected - 2)[0]
        self.reset()
        if got_crc != crc16_xmodem(frame):
            return None
        return frame


class WSSMPTransport(SMPTransport):
    """MCUmgr SMP tunneled over BTGW JSON-RPC `smp.call` (WebSocket + optional --node peer)."""

    def __init__(self, target: str, node: Optional[str] = None, mtu: int = 1600) -> None:
        super().__init__()
        clean = target.strip()
        if "://" in clean:
            clean = clean.split("://", 1)[1]
        clean = clean.split("/", 1)[0]
        if ":" in clean:
            h, p = clean.rsplit(":", 1)
            self.host = h
            self.port = int(p)
        else:
            self.host = clean
            self.port = 80
        self.node = node or None
        # Peer-forwarded JSON-RPC frames ride through peer_fwd's 1600 B PEND / 2048 B RX buffers;
        # capping SMP frames at 700 B (~936 B base64 + JSON envelope) keeps every call comfortably inside.
        self.mtu = min(mtu, 700) if self.node else mtu
        self._ws = None
        self._rpc_id = 1

    def _next_id(self) -> int:
        rid = self._rpc_id
        self._rpc_id += 1
        return rid

    def _rpc(self, op: str, params: dict[str, Any], timeout: float = 15.0) -> dict[str, Any]:
        assert self._ws is not None
        rid = self._next_id()
        req: dict[str, Any] = {}
        if self.node:
            req["node"] = self.node
        req["id"] = rid
        req["op"] = op
        req["params"] = params
        self._ws.send(req)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw = self._ws.recv(timeout=max(0.05, deadline - time.monotonic()))
            if raw is None:
                continue
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            if "evt" in msg:
                continue
            if msg.get("id") != rid:
                continue
            if not msg.get("ok"):
                err = msg.get("error") or {}
                raise RuntimeError(f"{op} failed: {err.get('message') or err}")
            return msg.get("result") or {}
        raise TimeoutError(f"WS {op} timed out ({self.host}:{self.port})")

    async def connect(self) -> None:
        from wsapi import WS

        self._ws = WS(self.host, port=self.port, timeout=10)
        try:
            info = self._rpc("sys.info", {}, timeout=5.0)
            if isinstance(info.get("smp_max"), int) and info["smp_max"] > 0:
                self.mtu = min(self.mtu, int(info["smp_max"]))
        except Exception:
            pass

    async def close(self) -> None:
        if self._ws is not None:
            try:
                self._ws.close()
            except Exception:
                pass
            self._ws = None

    async def exchange(self, frame: bytes, timeout: float = 20.0) -> bytes:
        if self._ws is None:
            raise ConnectionError("WebSocket not connected")
        res = self._rpc("smp.call", {"frame": base64.b64encode(frame).decode("ascii")}, timeout=timeout)
        b64 = res.get("frame")
        if not isinstance(b64, str):
            raise RuntimeError("smp.call reply missing frame")
        return base64.b64decode(b64)


class SerialTransport(SMPTransport):
    """MCUmgr SMP over multiplexed USB CDC-ACM / UART serial (0x06 0x09 / 0x04 0x14)."""

    def __init__(self, port: str, baud: int = 115200, mtu: int = 1600) -> None:
        super().__init__()
        self.port = port
        self.baud = int(baud)
        self.mtu = mtu
        self._ser = None
        self._dec = SmpSerialDecoder()
        self._rx_buf = bytearray()

    async def connect(self) -> None:
        import serial

        ser = serial.Serial()
        ser.port = self.port
        ser.baudrate = self.baud
        ser.timeout = 0.05
        # Assert DTR=True, RTS=False BEFORE open so ESP32 USB-Serial/JTAG and RP2
        # TinyUSB CDC see the host without triggering ESP32 DevKit auto-reset.
        ser.dtr = True
        ser.rts = False
        ser.open()
        try:
            ser.dtr = True
            ser.rts = False
        except Exception:
            pass
        try:
            ser.reset_input_buffer()
        except Exception:
            pass
        self._ser = ser
        self._dec.reset()
        self._rx_buf.clear()
        await asyncio.sleep(0.1)

    async def close(self) -> None:
        if self._ser is not None:
            try:
                self._ser.dtr = False
                self._ser.rts = False
            except Exception:
                pass
            try:
                self._ser.close()
            except Exception:
                pass
            self._ser = None

    async def exchange(self, frame: bytes, timeout: float = 20.0) -> bytes:
        if self._ser is None or not self._ser.is_open:
            raise ConnectionError("Serial port not connected")
        self._dec.reset()
        lines = encode_smp_serial(frame)
        try:
            for ln in lines:
                self._ser.write(ln)
            self._ser.flush()
        except Exception as e:
            raise ConnectionError(f"Serial write failed: {e}") from e

        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            while True:
                idx = self._rx_buf.find(b"\n")
                if idx < 0:
                    break
                raw_line = bytes(self._rx_buf[:idx])
                del self._rx_buf[: idx + 1]
                decoded = self._dec.feed(raw_line)
                if decoded is not None:
                    return decoded
            rem = deadline - time.monotonic()
            if rem <= 0:
                break
            try:
                self._ser.timeout = min(0.05, rem)
                chunk = self._ser.read(max(1, self._ser.in_waiting or 1))
            except Exception as e:
                raise ConnectionError(f"Serial read failed: {e}") from e
            if chunk:
                self._rx_buf.extend(chunk)
        raise TimeoutError(f"Serial SMP timeout on {self.port}")


def _make_transport(args: argparse.Namespace) -> SMPTransport:
    if getattr(args, "serial", None):
        return SerialTransport(args.serial, baud=getattr(args, "baud", 115200))
    if getattr(args, "ws", None):
        return WSSMPTransport(args.ws, node=getattr(args, "node", None))
    if args.ble:
        return BLETransport(args.ble)
    if args.ip:
        return UDPTransport(args.ip, port=args.port)
    raise SystemExit("Specify one of --ble <MAC/NAME>, --ip <HOST>, --ws <HOST[:PORT]>, or --serial <DEV>")


def _transport_desc(args: argparse.Namespace) -> str:
    if getattr(args, "serial", None):
        return f"Serial {args.serial} @ {getattr(args, 'baud', 115200)}"
    if getattr(args, "ws", None):
        node = getattr(args, "node", None)
        return f"WS {args.ws}" + (f" (node={node})" if node else "")
    if args.ble:
        return f"BLE {args.ble}"
    return f"UDP {args.ip}:{args.port}"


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
        ver = extract_firmware_version(raw[:-SIG_LEN]) or ""
        return raw, ver
    # Raw unsigned image -> sign using ota_sign.py
    import ota_sign
    _digest, sig = ota_sign.sign(path)
    ver = extract_firmware_version(raw) or ""
    return raw + sig, ver


def _btgd_op_spans(payload: bytes) -> list[tuple[int, int, int]]:
    """Return [(start_off, end_off, expanded_bytes), ...] for a raw or MCUboot-wrapped BTGD stream."""
    base_off = 0
    end_lim = len(payload)
    if len(payload) >= MCUBOOT_HDR_SIZE and struct.unpack_from("<I", payload, 0)[0] == MCUBOOT_MAGIC:
        hdr_sz = struct.unpack_from("<H", payload, 8)[0]
        img_sz = struct.unpack_from("<I", payload, 12)[0]
        base_off = hdr_sz
        end_lim = min(len(payload), hdr_sz + img_sz)
    if end_lim - base_off < 80 or payload[base_off : base_off + 4] != BTGD_MAGIC:
        return []
    hdr = parse_btgd_header(payload[base_off:end_lim])
    pos = base_off + hdr["hdr_len"]
    mv = memoryview(payload)
    spans: list[tuple[int, int, int]] = [(0, pos, 0)]
    while pos < end_lim:
        op_start = pos
        op = payload[pos]
        pos += 1
        if op == BTGD_OP_LITERAL:
            ln, pos = dec_varint(mv, pos)
            pos = min(end_lim, pos + ln)
            spans.append((op_start, pos, ln))
        elif op == BTGD_OP_COPY:
            _src, pos = dec_varint(mv, pos)
            ln, pos = dec_varint(mv, pos)
            spans.append((op_start, pos, ln))
        elif op == BTGD_OP_PATCH:
            _src, pos = dec_varint(mv, pos)
            ln, pos = dec_varint(mv, pos)
            rle_len, pos = dec_varint(mv, pos)
            pos = min(end_lim, pos + rle_len)
            spans.append((op_start, pos, ln))
        else:
            break
    if pos < len(payload):
        spans.append((pos, len(payload), 0))
    return spans


async def _smp_upload_image(tr: SMPTransport, payload: bytes, label: str,
                            reconnect_ble: Optional[str] = None,
                            flash_bytes: Optional[int] = None) -> tuple[bool, Optional[tuple[Optional[int], int]]]:
    """Upload firmware bytes via Group 1 ID 1 with SHA-based resume on BLE drop."""
    total = len(payload)
    file_sha = hashlib.sha256(payload).digest()
    off = 0
    t0 = time.monotonic()
    last_print = 0.0
    retries = 0
    # Pace BTGD delta chunks to <= 32 KB of expanded flash writes per SMP call
    # so a tiny delta copying hundreds of KB from the active slot never stalls
    # BLE/Wi-Fi or trips the RP2350 watchdog.
    delta_spans = _btgd_op_spans(payload) if "delta" in label else []
    span_idx = 0

    while off < total:
        # Leave headroom for CBOR map keys + SMP header (~90 bytes on off=0, ~35 bytes later).
        overhead = 110 if off == 0 else 48
        chunk_max = max(64, tr.mtu - overhead)
        end = min(total, off + chunk_max)
        if delta_spans:
            while span_idx < len(delta_spans) and delta_spans[span_idx][1] <= off:
                span_idx += 1
            exp_acc = 0
            paced_end = off
            k = span_idx
            while k < len(delta_spans):
                s_start, s_end, s_exp = delta_spans[k]
                if s_end > off + chunk_max:
                    if paced_end == off:
                        paced_end = min(total, off + chunk_max)
                    break
                if exp_acc > 0 and exp_acc + s_exp > 32768:
                    break
                paced_end = s_end
                exp_acc += s_exp
                k += 1
            if paced_end > off:
                end = paced_end
        chunk = payload[off:end]
        req: dict[str, Any] = {"off": off, "data": chunk}
        if off == 0:
            req["len"] = total
            req["sha"] = file_sha
            req["image"] = 0
        try:
            chunk_timeout = 30.0 if "delta" in label else 20.0
            rsp = await tr.call(SMP_OP_WRITE, SMP_GROUP_IMAGE, 1, req, timeout=chunk_timeout)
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
    print(f"\r  [{label}] {total:,}/{total:,} B (100.0%) in {dt:.2f}s ({total / dt / 1024.0:.1f} KB/s)   ")
    return True, None


async def cmd_ota(args: argparse.Namespace) -> int:
    fw_path = pathlib.Path(args.firmware)
    raw_file_bytes = fw_path.read_bytes()
    auto_bundle = is_btgb_image(raw_file_bytes)
    has_c6_arg = bool(getattr(args, "c6", None) or getattr(args, "c6_build_dir", None))
    if args.raw_upload or auto_bundle:
        upload_bytes = raw_file_bytes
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
        print(f"Connected ({_transport_desc(args)}), SMP buf_size={mtu}")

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
        if not args.raw_upload and not auto_bundle:
            di = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 7, {})
            if not _smp_err(di) and int(di.get("proto", 0)) >= 1:
                delta_supported = True
                delta_info = di
                b_str = f", bundle=v{di['bundle']}" if di.get("bundle") else ""
                c_str = f", coproc={di['coproc']}" if di.get("coproc") else ""
                print(f"Board supports BTGD delta v{di['proto']}{b_str}{c_str} (base len={di['len']}, "
                      f"body={di.get('body', False)}, sha={di['sha'].hex()[:12]}...)")
            else:
                print("Board runs legacy firmware (no delta/MCUboot support) -> using legacy full upload")

        # 3. Choose upload payload (delta by default when supported + base available)
        mode_label = "raw"
        expected_slot_hash: Optional[bytes] = None
        fallback_legacy: Optional[bytes] = signed_bytes
        flash_bytes: Optional[int] = None
        bundle_has_host = True

        if args.raw_upload or auto_bundle:
            assert upload_bytes is not None
            mode_label = "mcuboot+bundle" if auto_bundle else "raw-upload"
            inner_probe = upload_bytes
            if len(upload_bytes) >= 4 and struct.unpack_from("<I", upload_bytes, 0)[0] == MCUBOOT_MAGIC:
                inner_probe, expected_slot_hash, _ = unwrap_mcuboot(upload_bytes)
            else:
                expected_slot_hash = hashlib.sha256(upload_bytes).digest()
            if inner_probe[:4] == BTGB_MAGIC:
                bhdr, bents = parse_btgb(inner_probe)
                bundle_has_host = any(e["kind"] == BTGB_KIND_HOST_FW for e, _ in bents)
                print(f"Uploading BTGB bundle ({bhdr['entry_count']} entries, board={bhdr['board'] or 'any'}, "
                      f"host_fw={bundle_has_host})")
                for e, _ in bents:
                    if e["kind"] == BTGB_KIND_HOST_FW and e.get("uncomp_len"):
                        flash_bytes = int(e["uncomp_len"])
            elif inner_probe[:4] == BTGD_MAGIC:
                flash_bytes = int(parse_btgd_header(inner_probe)["new_len"])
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

            host_payload = signed_bytes
            host_is_delta = False
            if base_bytes is not None and not args.full:
                t_diff = time.monotonic()
                btgd = make_btgd(base_bytes, target_img, sig=target_sig,
                                 new_file_sha256=hashlib.sha256(signed_bytes).digest(),
                                 base_body=base_body)
                # Offline round-trip sanity check before touching the radio!
                assert apply_btgd(base_bytes, btgd) == target_img
                if len(btgd) < len(signed_bytes):
                    host_payload = btgd
                    host_is_delta = True
                    pct = 100.0 * len(btgd) / len(signed_bytes)
                    print(f"Generated BTGD delta in {time.monotonic() - t_diff:.2f}s: "
                          f"{len(btgd):,} B vs {len(signed_bytes):,} B full ({pct:.2f}%)")
                else:
                    print("Delta not smaller than full image -> using full host image")

            if has_c6_arg:
                c6_raw = (merge_esp_c6_build_dir(pathlib.Path(args.c6_build_dir))
                          if getattr(args, "c6_build_dir", None)
                          else pathlib.Path(args.c6).read_bytes())
                c6_z = zlib.compress(c6_raw, 9)
                b_entries = [
                    {
                        "kind": BTGB_KIND_HOST_FW,
                        "flags": BTGB_EF_DELTA if host_is_delta else 0,
                        "payload": host_payload,
                        "uncomp_len": len(target_img),
                    },
                    {
                        "kind": BTGB_KIND_COPROC_FW,
                        "flags": BTGB_EF_ZLIB,
                        "payload": c6_z,
                        "uncomp_len": len(c6_raw),
                        "target_off": 0,
                        "path": "fw/c6/update.bin.z",
                    },
                ]
                btgb = make_btgb(b_entries, board=getattr(args, "board", "") or "")
                wrapped, tlv_sha = wrap_mcuboot(btgb, target_ver)
                upload_bytes = wrapped
                expected_slot_hash = tlv_sha
                mode_label = "mcuboot+bundle+delta" if host_is_delta else "mcuboot+bundle"
                flash_bytes = len(target_img)
                fallback_legacy = None
                print(f"Built MCUboot+BTGB bundle: host={len(host_payload):,} B + c6_zlib={len(c6_z):,} B "
                      f"(raw {len(c6_raw):,} B) -> total {len(wrapped):,} B")
            else:
                wrapped, tlv_sha = wrap_mcuboot(host_payload, target_ver)
                upload_bytes = wrapped
                expected_slot_hash = tlv_sha
                mode_label = "mcuboot+delta" if host_is_delta else "mcuboot+full"
                if host_is_delta:
                    flash_bytes = len(target_img)
        else:
            if has_c6_arg:
                raise RuntimeError("Board does not report BTGB bundle support; cannot bundle --c6")
            assert signed_bytes is not None
            upload_bytes = signed_bytes
            expected_slot_hash = hashlib.sha256(signed_bytes).digest()
            mode_label = "legacy-full"

        # 4. Upload (with automatic legacy fallback if board rejects MCUboot/BTGD magic)
        ok, uerr = await _smp_upload_image(tr, upload_bytes, mode_label,
                                           reconnect_ble=args.ble, flash_bytes=flash_bytes)
        if not ok and uerr in ((1, 23), (1, 22), (None, 8)) and fallback_legacy is not None and mode_label != "legacy-full":
            print(f"\nBoard rejected {mode_label} ({uerr}); falling back to legacy full upload...")
            upload_bytes = fallback_legacy
            expected_slot_hash = hashlib.sha256(fallback_legacy).digest()
            mode_label = "legacy-full"
            ok, uerr = await _smp_upload_image(tr, upload_bytes, mode_label, reconnect_ble=args.ble)
        if not ok:
            raise RuntimeError(f"Upload failed: {uerr}")

        if not bundle_has_host:
            print("Bundle staged non-host payloads (e.g. co-processor update); no host slot to arm.")
            if not args.no_reset:
                print("Resetting board so esp_flasher applies staged co-processor update...")
                try:
                    await tr.call(SMP_OP_WRITE, SMP_GROUP_OS, 5, {})
                except (ConnectionError, TimeoutError, RuntimeError):
                    pass
            return 0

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
        try:
            await tr.call(SMP_OP_WRITE, SMP_GROUP_OS, 5, {})
        except (ConnectionError, TimeoutError, RuntimeError):
            # USB CDC and peer-forwarded targets often drop immediately on reset before replying.
            if not getattr(args, "serial", None) and not getattr(args, "node", None):
                raise
        print("Sent os reset; waiting for board to reboot...")
        await tr.close()
        if getattr(args, "serial", None):
            # Give USB CDC-ACM time to disconnect and re-enumerate after reset.
            await asyncio.sleep(1.5)
            for _ in range(30):
                if os.path.exists(args.serial):
                    break
                await asyncio.sleep(0.5)
            await asyncio.sleep(1.0)
        else:
            await asyncio.sleep(3.5)

        if args.no_confirm:
            return 0

        # Reconnect and poll image state-read with retries (UDP connect is
        # connectionless, so Wi-Fi/DHCP, mDNS peer re-announce, or USB CDC may still be coming up).
        st3: Optional[dict[str, Any]] = None
        max_attempts = 25 if getattr(args, "node", None) else 15
        for attempt in range(1, max_attempts + 1):
            try:
                if getattr(args, "serial", None) and not os.path.exists(args.serial):
                    raise FileNotFoundError(f"waiting for {args.serial}")
                await tr.connect()
                st3 = await tr.call(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {}, timeout=5.0)
                break
            except Exception as e:
                await tr.close()
                if attempt == max_attempts:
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
    print(f"\r  [{label}] {total:,}/{total:,} B (100.0%) in {dt:.2f}s ({total / dt / 1024.0:.1f} KB/s)   ")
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


def _sign_sha256_digest(digest: bytes) -> bytes:
    """Sign a 32-byte SHA-256 digest with the local OTA P-256 private key (raw r||s)."""
    import subprocess
    import tempfile
    import ota_sign  # noqa: E402
    assert len(digest) == 32
    with tempfile.NamedTemporaryFile(suffix=".sha", delete=False) as tf:
        tf.write(digest)
        tname = tf.name
    try:
        der = subprocess.check_output([
            "openssl", "pkeyutl", "-sign", "-inkey", ota_sign.KEY,
            "-in", tname, "-pkeyopt", "digest:sha256",
        ])
    finally:
        os.unlink(tname)
    return ota_sign.der_to_raw(der)


def merge_esp_c6_build_dir(build_dir: pathlib.Path) -> bytes:
    """Merge bootloader (0x0), partition table (0x8000), and app (0x10000) into one flat image."""
    flash_args = build_dir / "flash_args"
    parts: list[tuple[int, bytes]] = []
    if flash_args.exists():
        for line in flash_args.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("-"):
                continue
            toks = line.split(None, 1)
            if len(toks) == 2 and toks[0].lower().startswith("0x"):
                off = int(toks[0], 16)
                p = build_dir / toks[1].strip()
                parts.append((off, p.read_bytes()))
    if not parts:
        for off, rel in (
            (0x0, "bootloader/bootloader.bin"),
            (0x8000, "partition_table/partition-table.bin"),
            (0x10000, "btgw-c6-coproc.bin"),
        ):
            p = build_dir / rel
            if not p.exists():
                raise FileNotFoundError(f"Missing C6 image component: {p}")
            parts.append((off, p.read_bytes()))
    parts.sort(key=lambda x: x[0])
    total = max(off + len(blob) for off, blob in parts)
    merged = bytearray(b"\xff" * total)
    for off, blob in parts:
        merged[off : off + len(blob)] = blob
    return bytes(merged)


def make_btgb(
    entries: list[dict[str, Any]],
    board: str = "",
    sign_fn: Optional[Callable[[bytes], bytes]] = None,
) -> bytes:
    """Build a signed BTGB v1 multi-image bundle.

    Each entry dict contains:
      kind: BTGB_KIND_HOST_FW | BTGB_KIND_COPROC_FW | BTGB_KIND_LFS_FILE
      payload: bytes
      flags: bitmask of BTGB_EF_* (default 0)
      uncomp_len: int (default 0)
      target_off: int (default 0)
      path: str (default "")
    """
    if not (1 <= len(entries) <= BTGB_MAX_ENTRIES):
        raise ValueError(f"BTGB entry_count must be 1..{BTGB_MAX_ENTRIES}")
    board_b = board.encode("ascii")
    if len(board_b) > BTGB_BOARD_MAX:
        raise ValueError(f"board name too long (max {BTGB_BOARD_MAX} B)")
    board_padded = board_b.ljust(BTGB_BOARD_MAX, b"\x00")
    manifest_size = BTGB_HDR_SIZE + len(entries) * BTGB_ENTRY_SIZE

    hdr_pre = bytearray(BTGB_HDR_SIGNED_LEN)
    hdr_pre[0:4] = BTGB_MAGIC
    hdr_pre[4] = BTGB_VERSION
    hdr_pre[5] = BTGB_F_SIGNED
    hdr_pre[6] = len(entries)
    hdr_pre[7] = 0
    struct.pack_into("<II", hdr_pre, 8, manifest_size, 0)
    hdr_pre[16:32] = board_padded

    entry_table = bytearray()
    payload_buf = bytearray()
    for ent in entries:
        kind = int(ent["kind"])
        eflags = int(ent.get("flags", 0))
        payload = bytes(ent["payload"])
        if not payload:
            raise ValueError("BTGB entry payload cannot be empty")
        uncomp_len = int(ent.get("uncomp_len", 0))
        target_off = int(ent.get("target_off", 0))
        path_b = str(ent.get("path", "")).encode("ascii")
        if len(path_b) >= BTGB_PATH_MAX:
            raise ValueError(f"BTGB entry path too long: {ent.get('path')!r}")
        path_padded = path_b.ljust(BTGB_PATH_MAX, b"\x00")
        psha = hashlib.sha256(payload).digest()

        eb = bytearray(BTGB_ENTRY_SIZE)
        struct.pack_into("<BBHIII", eb, 0, kind, eflags, 0, len(payload), uncomp_len, target_off)
        eb[16:48] = psha
        eb[48:96] = path_padded
        entry_table.extend(eb)
        payload_buf.extend(payload)

    manifest_sha = hashlib.sha256(bytes(hdr_pre) + bytes(entry_table)).digest()
    signer = sign_fn or _sign_sha256_digest
    sig = signer(manifest_sha)
    if len(sig) != SIG_LEN:
        raise ValueError(f"BTGB signature must be {SIG_LEN} bytes")

    return bytes(hdr_pre) + sig + bytes(entry_table) + bytes(payload_buf)


def parse_btgb(data: bytes) -> tuple[dict[str, Any], list[tuple[dict[str, Any], bytes]]]:
    """Parse and SHA-256 verify a raw BTGB v1 bundle."""
    if len(data) < BTGB_HDR_SIZE or data[0:4] != BTGB_MAGIC:
        raise ValueError("Not a BTGB bundle")
    ver, flags, count, rsv = data[4], data[5], data[6], data[7]
    if ver != BTGB_VERSION:
        raise ValueError(f"Unsupported BTGB version {ver}")
    if rsv != 0 or not (1 <= count <= BTGB_MAX_ENTRIES):
        raise ValueError("Invalid BTGB header")
    manifest_size, bundle_flags = struct.unpack_from("<II", data, 8)
    expect_msz = BTGB_HDR_SIZE + count * BTGB_ENTRY_SIZE
    if manifest_size != expect_msz or len(data) < manifest_size:
        raise ValueError("Invalid BTGB manifest size")
    board = data[16:32].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    sig = data[64:128]
    entry_bytes = data[BTGB_HDR_SIZE:manifest_size]
    manifest_sha = hashlib.sha256(data[0:BTGB_HDR_SIGNED_LEN] + entry_bytes).digest()

    pos = manifest_size
    parsed: list[tuple[dict[str, Any], bytes]] = []
    for i in range(count):
        eb = entry_bytes[i * BTGB_ENTRY_SIZE : (i + 1) * BTGB_ENTRY_SIZE]
        kind, eflags, ersv, plen, ulen, toff = struct.unpack_from("<BBHIII", eb, 0)
        if ersv != 0 or plen == 0 or pos + plen > len(data):
            raise ValueError(f"Invalid BTGB entry {i}")
        psha = eb[16:48]
        epath = eb[48:96].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        payload = data[pos : pos + plen]
        pos += plen
        if hashlib.sha256(payload).digest() != psha:
            raise ValueError(f"BTGB entry {i} SHA-256 mismatch")
        parsed.append(({
            "kind": kind,
            "kind_name": BTGB_KIND_NAMES.get(kind, f"unknown({kind})"),
            "flags": eflags,
            "payload_len": plen,
            "uncomp_len": ulen,
            "target_off": toff,
            "sha256": psha,
            "path": epath,
        }, payload))
    if pos != len(data):
        raise ValueError(f"BTGB trailing bytes: {len(data) - pos}")
    header = {
        "version": ver,
        "flags": flags,
        "entry_count": count,
        "manifest_size": manifest_size,
        "bundle_flags": bundle_flags,
        "board": board,
        "sig": sig,
        "manifest_sha256": manifest_sha,
    }
    return header, parsed


def is_btgb_image(data: bytes) -> bool:
    """Return True if data is a raw BTGB bundle or MCUboot-wrapped BTGB bundle."""
    if len(data) >= 4 and data[:4] == BTGB_MAGIC:
        return True
    if len(data) >= MCUBOOT_HDR_SIZE + 4 and struct.unpack_from("<I", data, 0)[0] == MCUBOOT_MAGIC:
        hdr_size = struct.unpack_from("<H", data, 8)[0]
        if hdr_size >= MCUBOOT_HDR_SIZE and len(data) >= hdr_size + 4:
            return data[hdr_size : hdr_size + 4] == BTGB_MAGIC
    return False


def cmd_bundle(args: argparse.Namespace) -> int:
    if args.inspect:
        raw = pathlib.Path(args.inspect).read_bytes()
        if len(raw) >= 4 and struct.unpack_from("<I", raw, 0)[0] == MCUBOOT_MAGIC:
            inner, tlv_sha, ver = unwrap_mcuboot(raw)
            print(f"MCUboot v{ver[0]}.{ver[1]}.{ver[2]} envelope ({len(raw):,} B, tlv_sha={tlv_sha.hex()})")
        else:
            inner = raw
            print(f"Raw BTGB bundle ({len(raw):,} B)")
        hdr, ents = parse_btgb(inner)
        print(f"  board={hdr['board'] or 'any'} entries={hdr['entry_count']} "
              f"signed={bool(hdr['flags'] & BTGB_F_SIGNED)} manifest_sha={hdr['manifest_sha256'].hex()[:16]}...")
        for i, (e, _) in enumerate(ents):
            fl = []
            if e["flags"] & BTGB_EF_DELTA: fl.append("delta")
            if e["flags"] & BTGB_EF_ZLIB: fl.append("zlib")
            if e["flags"] & BTGB_EF_OPTIONAL: fl.append("optional")
            fl_s = f" [{','.join(fl)}]" if fl else ""
            extra = f" uncomp={e['uncomp_len']:,}" if e["uncomp_len"] else ""
            if e["target_off"]:
                extra += f" off=0x{e['target_off']:x}"
            if e["path"]:
                extra += f" path={e['path']}"
            print(f"  [{i}] {e['kind_name']}{fl_s}: {e['payload_len']:,} B{extra} sha={e['sha256'].hex()[:16]}...")
        return 0

    if not args.out:
        raise SystemExit("bundle requires -o/--out (or --inspect <file>)")

    entries: list[dict[str, Any]] = []
    det_ver: Optional[str] = None

    if args.host:
        signed_new, h_ver = _load_or_sign_firmware(pathlib.Path(args.host))
        det_ver = det_ver or h_ver
        cache_release(signed_new, version=args.version or h_ver or "0.0.0", label=pathlib.Path(args.host).name)
        if args.host_base:
            base_raw = pathlib.Path(args.host_base).read_bytes()
            base_img = base_raw[:-SIG_LEN] if (len(base_raw) > SIG_LEN and (looks_like_signed_release(base_raw) or args.host_base.endswith(".smp.bin"))) else base_raw
            new_img = signed_new[:-SIG_LEN]
            sig = signed_new[-SIG_LEN:]
            btgd = make_btgd(base_img, new_img, sig=sig,
                             new_file_sha256=hashlib.sha256(signed_new).digest(),
                             base_body=not args.no_rp2350_body)
            assert apply_btgd(base_img, btgd) == new_img
            entries.append({
                "kind": BTGB_KIND_HOST_FW,
                "flags": BTGB_EF_DELTA,
                "payload": btgd,
                "uncomp_len": len(new_img),
            })
        else:
            entries.append({
                "kind": BTGB_KIND_HOST_FW,
                "flags": 0,
                "payload": signed_new,
                "uncomp_len": len(signed_new) - SIG_LEN,
            })

    c6_raw: Optional[bytes] = None
    if args.c6_build_dir:
        c6_raw = merge_esp_c6_build_dir(pathlib.Path(args.c6_build_dir))
    elif args.c6:
        c6_raw = pathlib.Path(args.c6).read_bytes()

    if c6_raw is not None:
        eflags = BTGB_EF_OPTIONAL if args.c6_optional else 0
        if args.no_compress:
            c6_payload = c6_raw
            c6_path = args.c6_path or "fw/c6/update.bin"
        else:
            c6_payload = zlib.compress(c6_raw, 9)
            eflags |= BTGB_EF_ZLIB
            c6_path = args.c6_path or "fw/c6/update.bin.z"
        entries.append({
            "kind": BTGB_KIND_COPROC_FW,
            "flags": eflags,
            "payload": c6_payload,
            "uncomp_len": len(c6_raw),
            "target_off": int(args.c6_offset, 0),
            "path": c6_path,
        })

    for spec in (args.file or []):
        if ":" not in spec:
            raise SystemExit(f"--file must be LOCAL:REMOTE, got {spec!r}")
        local_s, remote_s = spec.split(":", 1)
        data = pathlib.Path(local_s).read_bytes()
        entries.append({
            "kind": BTGB_KIND_LFS_FILE,
            "flags": 0,
            "payload": data,
            "path": remote_s.lstrip("/"),
        })

    if not entries:
        raise SystemExit("bundle requires at least one component (--host, --c6, --c6-build-dir, or --file)")

    ver = args.version or det_ver or "0.0.0"
    btgb = make_btgb(entries, board=args.board or "")
    # Verify offline before writing!
    parse_btgb(btgb)

    if args.no_mcuboot:
        out_bytes = btgb
        extra = f"raw BTGB ({len(entries)} entries)"
    else:
        out_bytes, tlv_sha = wrap_mcuboot(btgb, ver)
        extra = f"MCUboot+BTGB v{ver} ({len(entries)} entries), tlv_sha={tlv_sha.hex()[:16]}..."

    out_path = pathlib.Path(args.out)
    out_path.write_bytes(out_bytes)
    print(f"{out_path}: {len(out_bytes):,} B [{extra}]")
    for i, e in enumerate(entries):
        kname = BTGB_KIND_NAMES.get(e["kind"], str(e["kind"]))
        print(f"  [{i}] {kname}: {len(e['payload']):,} B"
              + (f" (uncomp {e['uncomp_len']:,} B)" if e.get("uncomp_len") else "")
              + (f" -> {e['path']}" if e.get("path") else ""))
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

    # 3. RP2350 base_body=True (first AND last 4 KB changed, never referenced)
    rp_target = bytearray(target)
    rp_target[0:16] = b"\x55" * 16
    rp_target[-16:] = b"\x66" * 16
    d3 = make_btgd(base, bytes(rp_target), sig=fake_sig, base_body=True)
    # Corrupt first AND last 4 KB of base to prove decoder NEVER reads them
    mutated_base = (b"\xFF" * 4096) + base[4096:-4096] + (b"\xEE" * 4096)
    assert apply_btgd(mutated_base, d3) == bytes(rp_target)

    # 4. Empty target
    d4 = make_btgd(base, b"")
    assert apply_btgd(base, d4) == b""

    # 5. MCUmgr serial CRC-16/XMODEM + framing round-trip (small + 1600 B multi-line + bad CRC)
    assert crc16_xmodem(b"123456789") == 0x31C3
    dec = SmpSerialDecoder()
    for sz in (12, 1600):
        sample = bytes((i * 37 + 11) & 0xFF for i in range(sz))
        lines = encode_smp_serial(sample)
        assert all(len(ln) <= 127 for ln in lines)
        got = None
        for ln in lines:
            got = dec.feed(ln)
        assert got == sample
    bad_lines = encode_smp_serial(b"\x08\x00\x00\x04\x00\x00\x01\x00\xa1\x61d\x00")
    corrupt = bytearray(bad_lines[0])
    corrupt[8] = ord("B") if corrupt[8] == ord("A") else ord("A")
    assert dec.feed(bytes(corrupt)) is None

    # 6. Strict version tuple bounds + cross-MCU binary version extraction
    assert parse_version_tuple("2.0.4040") == (2, 0, 4040, 0)
    assert parse_version_tuple("0.0.0") == (0, 0, 0, 0)
    for bad in ("1.404.0", "256.0.0", "2.0.70000", "", "unknown"):
        try:
            parse_version_tuple(bad)
            raise AssertionError(f"parse_version_tuple({bad!r}) should have raised ValueError")
        except ValueError:
            pass

    # ESP-IDF synthetic esp_app_desc_t
    esp_img = bytearray(128)
    esp_img[0] = 0xE9
    struct.pack_into("<I", esp_img, 32, 0xABCD5432)
    esp_img[48:56] = b"2.0.4040"
    assert extract_firmware_version(bytes(esp_img)) == "2.0.4040"

    # RP2350 synthetic picobin block (packed 2.0.4040 and legacy 1.399.0)
    def _mk_picobin(ma: int, mi: int) -> bytes:
        blk = bytearray(512)
        struct.pack_into("<IIIII", blk, 64,
                         0xFFFFDED3,
                         0x00000248, (ma << 16) | mi,
                         0x000000FF, 0xAB123579)
        return bytes(blk)

    assert extract_firmware_version(_mk_picobin((2 << 8) | 0, 4040)) == "2.0.4040"
    assert extract_firmware_version(_mk_picobin(1, 399)) == "1.399.0"

    # RP2040 synthetic BRV2 marker (packed 2.0.4040 and legacy 1.399.0)
    def _mk_brv2(ma: int, mi: int) -> bytes:
        blk = bytearray(64)
        struct.pack_into("<IIHH", blk, 16, 0x42525632, (~0x42525632) & 0xFFFFFFFF, ma, mi)
        return bytes(blk)

    assert extract_firmware_version(_mk_brv2((2 << 8) | 0, 4040)) == "2.0.4040"
    assert extract_firmware_version(_mk_brv2(1, 399)) == "1.399.0"

    # 7. Multi-image BTGB bundle (host delta + zlib coproc + lfs file) inside MCUboot envelope
    c6_fake = b"ESP32C6_FAKE_IMG" * 200
    c6_z = zlib.compress(c6_fake, 9)
    lfs_fake = b'{"bundle_test":true}\n'
    btgb = make_btgb([
        {"kind": BTGB_KIND_HOST_FW, "flags": BTGB_EF_DELTA, "payload": d3, "uncomp_len": len(rp_target)},
        {"kind": BTGB_KIND_COPROC_FW, "flags": BTGB_EF_ZLIB, "payload": c6_z, "uncomp_len": len(c6_fake),
         "target_off": 0, "path": "fw/c6/update.bin.z"},
        {"kind": BTGB_KIND_LFS_FILE, "flags": 0, "payload": lfs_fake, "path": "cfg/bundle_test.json"},
    ], board="fruit_jam", sign_fn=lambda d: bytes((b ^ 0x5A) for b in (d + d)))
    b_env, b_sha = wrap_mcuboot(btgb, "2.0.4201")
    assert is_btgb_image(btgb) and is_btgb_image(b_env)
    b_inner, b_sha2, b_ver = unwrap_mcuboot(b_env)
    assert b_sha == b_sha2 and b_ver[:3] == (2, 0, 4201)
    bhdr, bents = parse_btgb(b_inner)
    assert bhdr["board"] == "fruit_jam" and bhdr["entry_count"] == 3
    assert bents[0][0]["kind"] == BTGB_KIND_HOST_FW and bents[0][1] == d3
    assert bents[1][0]["kind"] == BTGB_KIND_COPROC_FW and zlib.decompress(bents[1][1]) == c6_fake
    assert bents[2][0]["kind"] == BTGB_KIND_LFS_FILE and bents[2][1] == lfs_fake
    # Tamper detection
    bad_btgb = bytearray(btgb)
    bad_btgb[-1] ^= 0x01
    try:
        parse_btgb(bytes(bad_btgb))
        raise AssertionError("parse_btgb should reject corrupted payload")
    except ValueError:
        pass

    print(f"ota_delta.py self-check ok (32 KB diff = {len(d1)} B, rp2350 diff = {len(d3)} B, "
          f"bundle = {len(b_env)} B, serial crc16=0x31c3, ver=ok)")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="BTGW Delta OTA & BLE/UDP File Management")
    p.add_argument("--self-check", action="store_true", help="Run offline encoder/decoder self-tests")
    sub = p.add_subparsers(dest="cmd")

    # ota
    po = sub.add_parser("ota", help="Upgrade firmware over BLE, UDP, WebSocket, or Serial (delta by default)")
    po.add_argument("firmware", help="Firmware .bin or signed .smp.bin (or prebuilt delta with --raw-upload)")
    po.add_argument("--ble", help="BLE MAC address or device name")
    po.add_argument("--ip", help="Device IP address (UDP SMP :1337)")
    po.add_argument("--port", type=int, default=1337)
    po.add_argument("--ws", help="WebSocket host[:port] for smp.call over /ws")
    po.add_argument("--node", help="Optional peer mDNS name when forwarding through --ws")
    po.add_argument("--serial", help="USB CDC-ACM / UART serial device (e.g. /dev/ttyACM0)")
    po.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200)")
    po.add_argument("--base", help="Explicit base firmware file (default: lookup in local cache)")
    po.add_argument("--c6", help="Bundle a merged ESP32-C6 co-processor image alongside the host firmware")
    po.add_argument("--c6-build-dir", help="Merge & bundle an ESP32-C6 co-processor build dir alongside host firmware")
    po.add_argument("--board", help="Optional BTGB board filter when bundling (e.g. fruit_jam)")
    po.add_argument("--version", help="Override MCUboot header version string")
    po.add_argument("--full", action="store_true", help="Force full image upload instead of delta")
    po.add_argument("--raw-upload", action="store_true", help="Upload file bytes verbatim without wrapping/diffing")
    po.add_argument("--no-arm", action="store_true", help="Upload only; do not arm test boot")
    po.add_argument("--no-reset", action="store_true", help="Upload & arm; do not reset")
    po.add_argument("--no-confirm", action="store_true", help="Reset but do not reconnect to confirm")

    # fs
    pf = sub.add_parser("fs", help="Full file management over BLE, UDP, WebSocket, or Serial (delta upload by default)")
    pf.add_argument("--ble", help="BLE MAC address or device name")
    pf.add_argument("--ip", help="Device IP address (UDP SMP :1337)")
    pf.add_argument("--port", type=int, default=1337)
    pf.add_argument("--ws", help="WebSocket host[:port] for smp.call over /ws")
    pf.add_argument("--node", help="Optional peer mDNS name when forwarding through --ws")
    pf.add_argument("--serial", help="USB CDC-ACM / UART serial device (e.g. /dev/ttyACM0)")
    pf.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200)")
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

    # bundle
    pb = sub.add_parser("bundle", help="Pack or inspect an MCUmgr-deployable multi-image BTGB bundle (RP2350 + ESP32-C6 + files)")
    pb.add_argument("--host", help="Host MCU firmware (.bin or signed .smp.bin)")
    pb.add_argument("--host-base", help="Optional base host firmware to embed a BTGD delta instead of full image")
    pb.add_argument("--no-rp2350-body", action="store_true", help="Do not use RP2350 base_body=True for --host-base delta")
    pb.add_argument("--c6", help="Pre-merged ESP32-C6 co-processor firmware image (.bin)")
    pb.add_argument("--c6-build-dir", help="ESP32-C6 co-processor build directory (auto-merges 0x0 + 0x8000 + 0x10000)")
    pb.add_argument("--c6-offset", default="0", help="Co-processor flash offset metadata (default: 0)")
    pb.add_argument("--c6-path", help="Override LittleFS staging path for C6 image (default: fw/c6/update.bin[.z])")
    pb.add_argument("--c6-optional", action="store_true", help="Mark C6 image optional (skipped on boards without C6)")
    pb.add_argument("--no-compress", action="store_true", help="Store C6 image uncompressed instead of zlib (.z)")
    pb.add_argument("--file", action="append", help="Embed a LittleFS file (LOCAL:REMOTE, repeatable)")
    pb.add_argument("--board", help="Optional board filter in BTGB header (e.g. fruit_jam)")
    pb.add_argument("--version", help="Override MCUboot outer envelope version string")
    pb.add_argument("--no-mcuboot", action="store_true", help="Emit raw BTGB without MCUboot outer envelope")
    pb.add_argument("--inspect", help="Inspect and verify an existing BTGB or MCUboot+BTGB bundle file")
    pb.add_argument("-o", "--out", help="Output bundle file path")

    # cache-add
    pc = sub.add_parser("cache-add", help="Add a firmware release or file to the local delta cache")
    pc.add_argument("path")
    pc.add_argument("--file", action="store_true", help="Cache as a regular file/PEX instead of firmware")
    pc.add_argument("--version", help="Optional version string for firmware release")

    # self-check
    sub.add_parser("self-check", help="Run offline encoder/decoder and version self-tests")

    return p


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    if args.self_check or args.cmd == "self-check":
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
    if args.cmd == "bundle":
        return cmd_bundle(args)
    if args.cmd == "cache-add":
        return cmd_cache_add(args)
    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
