#!/usr/bin/env python3
"""Pack Renesas RL78/L13 firmware (.mot / .s37 / .srec / .hex / .bin) into an
autonomous ustar `.tar` archive consumable by `rl78_tool0` (`rl78.flash start`)
and the webapp's MCU Flasher Editor tab (`pex://mcu-flasher`).

Automatically separates Code Flash (0x00000..0x1FFFF) and Data Flash
(0xF1000..0xF1FFF) segments, inspects RL78 Option Bytes (0x000C0..0x000C3),
and embeds the 16-bit RL78 two's-complement checksum for each segment.

Usage:
  python3 tools/pack_rl78_tar.py app.mot --out /tmp/rl78_app.tar
  python3 tools/pack_rl78_tar.py code.hex --out /tmp/rl78_app.tar --print-manifest
  python3 tools/pack_rl78_tar.py code.bin:0x00000 data.bin:0xF1000 --out /tmp/rl78_app.tar
"""
from __future__ import annotations

import argparse
import io
import json
import sys
import tarfile
from pathlib import Path

RL78_BLOCK_SIZE = 1024
RL78_DATA_FLASH_BASE = 0x0F1000


def rl78_checksum16(data: bytes) -> int:
    return (0 - sum(data)) & 0xFFFF


def parse_srec(text: str) -> list[tuple[int, bytes]]:
    """Parse Motorola S-Record (.mot/.s37/.srec) into (addr, bytes) chunks."""
    chunks: list[tuple[int, bytes]] = []
    ab_map = {"1": 2, "2": 3, "3": 4}
    for ln in text.splitlines():
        ln = ln.strip()
        if not ln or not ln.startswith("S"):
            continue
        rt = ln[1:2]
        if rt not in ab_map:
            continue
        ab = ab_map[rt]
        raw = bytes.fromhex(ln[2:])
        count = raw[0]
        if len(raw) != count + 1:
            raise ValueError(f"S-record length mismatch: {ln[:24]}")
        if (sum(raw) & 0xFF) != 0xFF:
            raise ValueError(f"S-record checksum mismatch: {ln[:24]}")
        addr = int.from_bytes(raw[1 : 1 + ab], "big")
        payload = raw[1 + ab : -1]
        if payload:
            chunks.append((addr, payload))
    if not chunks:
        raise ValueError("no S1/S2/S3 data records found")
    return chunks


def parse_ihex(text: str) -> list[tuple[int, bytes]]:
    """Parse Intel HEX (.hex) into (addr, bytes) chunks."""
    chunks: list[tuple[int, bytes]] = []
    upper = 0
    for ln in text.splitlines():
        ln = ln.strip()
        if not ln:
            continue
        if not ln.startswith(":"):
            raise ValueError(f"bad Intel HEX line: {ln[:24]}")
        raw = bytes.fromhex(ln[1:])
        if (sum(raw) & 0xFF) != 0:
            raise ValueError(f"Intel HEX checksum mismatch: {ln[:24]}")
        cnt = raw[0]
        addr16 = (raw[1] << 8) | raw[2]
        rtype = raw[3]
        data = raw[4 : 4 + cnt]
        if rtype == 0x00:
            if data:
                chunks.append((upper + addr16, data))
        elif rtype == 0x01:
            break
        elif rtype == 0x02:
            upper = ((data[0] << 8) | data[1]) << 4
        elif rtype == 0x04:
            upper = ((data[0] << 8) | data[1]) << 16
    if not chunks:
        raise ValueError("no Intel HEX data records found")
    return chunks


def load_firmware_chunks(spec: str, default_addr: int = 0) -> list[tuple[int, bytes]]:
    """Load .mot/.s37/.srec, .hex, or .bin[:0xADDR] into (addr, bytes) chunks."""
    addr = default_addr
    path_str = spec
    if ":" in spec and not Path(spec).is_file():
        lhs, rhs = spec.rsplit(":", 1)
        if Path(lhs).is_file():
            path_str = lhs
            addr = int(rhs, 0)
    p = Path(path_str)
    if not p.is_file():
        raise FileNotFoundError(f"firmware file not found: {p}")
    ext = p.suffix.lower()
    if ext in (".mot", ".s37", ".srec", ".s19", ".s28"):
        return parse_srec(p.read_text("ascii", errors="ignore"))
    if ext in (".hex", ".ihex"):
        return parse_ihex(p.read_text("ascii", errors="ignore"))
    return [(addr, p.read_bytes())]


def merge_rl78_segments(
    chunks: list[tuple[int, bytes]],
    max_gap: int = RL78_BLOCK_SIZE,
) -> list[tuple[int, bytes]]:
    """Merge chunks into contiguous 0xFF-padded segments, keeping Code Flash
    (< 0x0F1000) and Data Flash (>= 0x0F1000) strictly separate."""
    if not chunks:
        return []
    chunks = sorted(chunks, key=lambda x: x[0])
    segs: list[tuple[int, bytearray]] = []
    for addr, data in chunks:
        if not data:
            continue
        is_df = addr >= RL78_DATA_FLASH_BASE
        if segs:
            s_addr, s_buf = segs[-1]
            s_is_df = s_addr >= RL78_DATA_FLASH_BASE
            s_end = s_addr + len(s_buf)
            if is_df == s_is_df and addr <= s_end + max_gap:
                if addr > s_end:
                    s_buf.extend(b"\xff" * (addr - s_end))
                off = addr - s_addr
                end_off = off + len(data)
                if end_off > len(s_buf):
                    s_buf.extend(b"\xff" * (end_off - len(s_buf)))
                s_buf[off:end_off] = data
                continue
        segs.append((addr, bytearray(data)))

    # RL78 Protocol A (R01AN0815) Programming (0x40), Verify (0x13), and
    # Checksum (0xB0) require 256-byte page alignment (SA[7:0]=0x00, EA[7:0]=0xFF).
    # Pad leading/trailing partial pages with 0xFF (erased flash value).
    aligned: list[tuple[int, bytes]] = []
    for addr, buf in segs:
        lead = addr & 0xFF
        if lead:
            addr -= lead
            buf = bytearray(b"\xff" * lead) + buf
        rem = len(buf) & 0xFF
        if rem:
            buf.extend(b"\xff" * (256 - rem))
        aligned.append((addr, bytes(buf)))
    return aligned


def inspect_option_bytes(segments: list[tuple[int, bytes]]) -> str | None:
    """Decode RL78/L13 Option Bytes at 0x000C0..0x000C3 if present in segments."""
    for addr, data in segments:
        if addr <= 0x000C0 and addr + len(data) >= 0x000C4:
            ob = data[0x000C0 - addr : 0x000C4 - addr]
            ocd_byte = ob[3]
            ocd_mode = (
                "OCD enabled" if (ocd_byte & 0x80) else "OCD disabled (serial prog still OK)"
            )
            return (
                f"Option Bytes @ 0x000C0: {ob[0]:02x} {ob[1]:02x} {ob[2]:02x} {ob[3]:02x} "
                f"(WDT=0x{ob[0]:02x}, LVD=0x{ob[1]:02x}, HOCO=0x{ob[2]:02x}, {ocd_mode})"
            )
    return None


def _tar_add(tf: tarfile.TarFile, name: str, data: bytes) -> None:
    ti = tarfile.TarInfo(name=name)
    ti.size = len(data)
    ti.mode = 0o644
    ti.mtime = 0
    tf.addfile(ti, io.BytesIO(data))


def build_rl78_tar(
    inputs: list[str],
    out_path: Path,
    default_addr: int = 0,
    target: str = "rl78_l13",
) -> tuple[dict, list[tuple[int, bytes]]]:
    raw_chunks: list[tuple[int, bytes]] = []
    for spec in inputs:
        raw_chunks.extend(load_firmware_chunks(spec, default_addr=default_addr))
    segments = merge_rl78_segments(raw_chunks)
    if not segments:
        raise ValueError("no firmware bytes found")
    if len(segments) > 4:
        raise ValueError(f"too many disjoint segments ({len(segments)} > 4); use larger gap or combine regions")

    blobs: dict[str, bytes] = {}
    seg_meta: list[dict] = []
    code_idx = 0
    data_idx = 0
    for addr, data in segments:
        if addr >= RL78_DATA_FLASH_BASE:
            fname = "data.bin" if data_idx == 0 else f"data{data_idx}.bin"
            data_idx += 1
        else:
            fname = "code.bin" if code_idx == 0 else f"code{code_idx}.bin"
            code_idx += 1
        cs = rl78_checksum16(data)
        blobs[fname] = data
        seg_meta.append({
            "file": fname,
            "addr": f"0x{addr:05x}",
            "size": len(data),
            "checksum": f"0x{cs:04x}",
        })

    manifest = {"target": target, "segments": seg_meta}
    manifest_bytes = json.dumps(manifest, separators=(",", ":")).encode("utf-8")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(out_path, "w", format=tarfile.USTAR_FORMAT) as tf:
        _tar_add(tf, "manifest.json", manifest_bytes)
        for name, data in blobs.items():
            _tar_add(tf, name, data)

    return manifest, segments


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", help="Input firmware files (.mot/.s37/.hex/.bin[:0xADDR])")
    ap.add_argument("--out", required=True, help="Output .tar archive path")
    ap.add_argument("--addr", default="0x00000", help="Default base address for raw .bin inputs (default 0x00000)")
    ap.add_argument("--target", default="rl78_l13", help="Target label in manifest.json (default rl78_l13)")
    ap.add_argument("--print-manifest", action="store_true", help="Print manifest.json")
    a = ap.parse_args(argv)

    out_path = Path(a.out)
    manifest, segments = build_rl78_tar(a.inputs, out_path, int(a.addr, 0), a.target)
    print(f"Wrote {out_path} ({out_path.stat().st_size} bytes, {len(segments)} segment(s))")
    for s in manifest["segments"]:
        print(f"  {s['file']:10s} @ {s['addr']}  {s['size']:6d} B  checksum={s['checksum']}")
    ob = inspect_option_bytes(segments)
    if ob:
        print(f"  {ob}")
    if a.print_manifest:
        print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
