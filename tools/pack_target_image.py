#!/usr/bin/env python3
"""Build pre-built LittleFS partition, combined _with_LFS2.bin / _with_LFS2.uf2,
non-device-specific _base.tar, and optional device-specific _device.tar.

Examples:
  # 1. Base non-device-specific firmware + web assets image & tar
  python3 tools/pack_target_image.py \
      --fw /tmp/build-picow-swd/btgw.bin \
      --out-dir /tmp/prov-out --name btgw-rp2040

  # 2. Optional device-specific tar (Wi-Fi + mDNS hostname + WireGuard)
  python3 tools/pack_target_image.py \
      --out-dir /tmp/prov-out --name btgw-rp2040 --device-only \
      --wifi-ssid "MyWiFi" --wifi-psk "MyPassword" \
      --hostname btgw-rp2040-test
"""
import argparse
import io
import json
import os
import struct
import subprocess
import tarfile
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_ASSETS = ROOT / "web-dist"
LFS_PACK_SRC = ROOT / "tools" / "lfs_pack.c"
LFS_PACK_BIN = ROOT / "build" / "host" / "lfs_pack"

UF2_MAGIC0 = 0x0A324655
UF2_MAGIC1 = 0x9E5D5157
UF2_FLAG_FAMILY = 0x00002000
UF2_MAGIC_END = 0x0AB16F30
UF2_FAMILIES = {
    "rp2040": 0xE48BFF56,
    "rp2350": 0xE48BFF59,
    "rp2350-abs": 0xE48BFF57,
}


def ensure_lfs_pack() -> Path:
    LFS_PACK_BIN.parent.mkdir(parents=True, exist_ok=True)
    need_build = not LFS_PACK_BIN.is_file()
    if not need_build:
        bin_m = LFS_PACK_BIN.stat().st_mtime
        src_m = max(
            LFS_PACK_SRC.stat().st_mtime,
            (ROOT / "src" / "fs" / "littlefs" / "lfs.c").stat().st_mtime,
        )
        need_build = src_m > bin_m
    if need_build:
        cmd = [
            "gcc", "-O2", "-Wall", "-Wextra",
            "-DLFS_NAME_MAX=64", "-DLFS_NO_DEBUG", "-DLFS_NO_WARN", "-DLFS_NO_ERROR",
            f"-I{ROOT / 'src' / 'fs' / 'littlefs'}",
            str(LFS_PACK_SRC),
            str(ROOT / "src" / "fs" / "littlefs" / "lfs.c"),
            str(ROOT / "src" / "fs" / "littlefs" / "lfs_util.c"),
            "-o", str(LFS_PACK_BIN),
        ]
        subprocess.check_call(cmd)
    return LFS_PACK_BIN


def collect_base_assets(src_dir: Path) -> list[tuple[Path, str]]:
    if not src_dir.is_dir():
        raise SystemExit(f"assets dir not found: {src_dir} (run tools/make_release.py first)")
    out: list[tuple[Path, str]] = []
    for p in sorted(src_dir.rglob("*.gz")):
        if not p.is_file():
            continue
        rel = p.relative_to(src_dir).as_posix()
        # Never accidentally pack device-specific cfg/ files into the base partition
        if rel.startswith("cfg/"):
            continue
        out.append((p, rel))
    if not out:
        raise SystemExit(f"no *.gz files under {src_dir}")
    return out


def find_non_ff_spans(data: bytes, page_align: int = 512, gap_merge: int = 4096) -> list[tuple[int, int]]:
    """Return merged (offset, length) spans covering all non-0xFF pages in data."""
    n = len(data)
    spans: list[tuple[int, int]] = []
    ff_page = b"\xff" * page_align
    cur_start: int | None = None
    cur_end = 0
    for off in range(0, n, page_align):
        chunk = data[off:off + page_align]
        is_empty = (chunk == ff_page) if len(chunk) == page_align else all(b == 0xFF for b in chunk)
        if not is_empty:
            end = min(n, off + page_align)
            if cur_start is None:
                cur_start = off
                cur_end = end
            elif off - cur_end <= gap_merge:
                cur_end = end
            else:
                spans.append((cur_start, cur_end - cur_start))
                cur_start = off
                cur_end = end
    if cur_start is not None:
        spans.append((cur_start, cur_end - cur_start))
    return spans


def build_uf2(regions: list[tuple[int, bytes]], family_id: int) -> bytes:
    """Convert sparse (flash_addr, data) regions into 512-byte UF2 blocks,
    skipping all-0xFF 256-byte pages while keeping the first sector aligned."""
    pages: list[tuple[int, bytes]] = []
    ff_page = b"\xff" * 256
    for base_addr, blob in regions:
        if base_addr & 0xFF:
            raise SystemExit(f"UF2 address 0x{base_addr:08x} must be 256-byte aligned")
        for i in range(0, len(blob), 256):
            piece = blob[i:i + 256]
            if len(piece) < 256:
                piece = piece + b"\xff" * (256 - len(piece))
            if piece == ff_page:
                continue
            pages.append((base_addr + i, piece))
    pages.sort(key=lambda x: x[0])
    total = len(pages)
    blocks = bytearray()
    for idx, (addr, piece) in enumerate(pages):
        hdr = struct.pack(
            "<IIIIIIII",
            UF2_MAGIC0,
            UF2_MAGIC1,
            UF2_FLAG_FAMILY,
            addr,
            256,
            idx,
            total,
            family_id,
        )
        blk = hdr + piece + (b"\x00" * (476 - 256)) + struct.pack("<I", UF2_MAGIC_END)
        blocks.extend(blk)
    return bytes(blocks)


def tar_add_bytes(tf: tarfile.TarFile, name: str, data: bytes) -> None:
    ti = tarfile.TarInfo(name=name)
    ti.size = len(data)
    ti.mode = 0o644
    ti.mtime = 0
    tf.addfile(ti, io.BytesIO(data))


def build_base_tar(out_tar: Path, bin_name: str, combined: bytes, xip_base: int,
                   fw_len: int, fs_off: int, fs_bytes: int, lfs_bin: bytes,
                   reset_after: bool) -> None:
    fw_erase_len = (fw_len + 4095) & ~4095
    verifies: list[dict] = [
        {"op": "verify_crc32", "addr": f"0x{xip_base:08x}", "size": fw_len,
         "crc32": f"0x{(zlib.crc32(combined[:fw_len]) & 0xFFFFFFFF):08x}"},
    ]
    steps: list[dict] = [
        {"op": "halt"},
        {"op": "erase_sectors", "addr": f"0x{xip_base:08x}", "size": fw_erase_len, "finish": False},
        {"op": "write_sectors", "file": bin_name, "offset": 0, "size": fw_len,
         "addr": f"0x{xip_base:08x}", "finish": False},
        {"op": "erase_sectors", "addr": f"0x{xip_base + fs_off:08x}", "size": fs_bytes, "finish": False},
    ]
    lfs_spans = find_non_ff_spans(lfs_bin, page_align=512, gap_merge=512)
    for sp_off, sp_len in lfs_spans:
        addr = xip_base + fs_off + sp_off
        chunk = lfs_bin[sp_off:sp_off + sp_len]
        steps.append({
            "op": "write_sectors",
            "file": bin_name,
            "offset": fs_off + sp_off,
            "size": sp_len,
            "addr": f"0x{addr:08x}",
            "finish": False,
        })
        verifies.append({
            "op": "verify_crc32",
            "addr": f"0x{addr:08x}",
            "size": sp_len,
            "crc32": f"0x{(zlib.crc32(chunk) & 0xFFFFFFFF):08x}",
        })
    steps.append({"op": "flash_finish"})
    steps.extend(verifies)
    if reset_after:
        steps.append({"op": "reset", "halt": False})

    manifest = json.dumps({"steps": steps}, separators=(",", ":")).encode("utf-8")
    with tarfile.open(out_tar, "w", format=tarfile.USTAR_FORMAT) as tf:
        tar_add_bytes(tf, "manifest.json", manifest)
        tar_add_bytes(tf, bin_name, combined)


def build_device_files(args: argparse.Namespace) -> dict[str, bytes]:
    files: dict[str, bytes] = {}
    if args.wifi_json:
        files["cfg/wifi.json"] = Path(args.wifi_json).read_bytes()
    elif args.wifi_ssid:
        wifi_obj = {
            "mode": args.wifi_mode,
            "coex": "window",
            "ap_ssid": args.ap_ssid,
            "ap_psk": args.ap_psk,
            "nets": [{"ssid": args.wifi_ssid, "psk": args.wifi_psk}],
        }
        files["cfg/wifi.json"] = json.dumps(wifi_obj, separators=(",", ":")).encode("utf-8")

    if args.hostname:
        files["cfg/hostname.json"] = json.dumps({"name": args.hostname}, separators=(",", ":")).encode("utf-8")

    if args.wireguard_json:
        files["cfg/wireguard.json"] = Path(args.wireguard_json).read_bytes()

    for spec in args.file:
        if ":" not in spec:
            raise SystemExit(f"--file expects HOST_SRC:VOL_DST, got {spec!r}")
        src_s, dst_s = spec.split(":", 1)
        files[dst_s.lstrip("/")] = Path(src_s).read_bytes()
    return files


def build_device_tar(out_tar: Path, files: dict[str, bytes], fs_off: int,
                     block_size: int, fs_blocks: int, reset_after: bool) -> None:
    steps: list[dict] = [
        {"op": "halt"},
        {"op": "lfs_mount", "offset": f"0x{fs_off:08x}",
         "block_size": block_size, "blocks": fs_blocks, "name_max": 64},
    ]
    for dst in sorted(files):
        steps.append({"op": "lfs_write", "file": dst, "dst": dst})
    steps.append({"op": "lfs_unmount"})
    if reset_after:
        steps.append({"op": "reset", "halt": False})

    manifest = json.dumps({"steps": steps}, separators=(",", ":")).encode("utf-8")
    with tarfile.open(out_tar, "w", format=tarfile.USTAR_FORMAT) as tf:
        tar_add_bytes(tf, "manifest.json", manifest)
        for dst in sorted(files):
            tar_add_bytes(tf, dst, files[dst])


def parse_file_specs(specs: list[str]) -> list[tuple[Path, str]]:
    out = []
    for spec in specs:
        if ":" not in spec:
            raise SystemExit(f"--file expects HOST_SRC:VOL_DST, got {spec!r}")
        src_s, dst_s = spec.split(":", 1)
        p = Path(src_s)
        if not p.is_file():
            raise SystemExit(f"missing --file source: {p}")
        out.append((p, dst_s.lstrip("/")))
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fw", type=Path, help="firmware .bin (required unless --device-only)")
    ap.add_argument("--assets-dir", type=Path, default=DEFAULT_ASSETS, help="gzipped web assets dir (default web-dist/)")
    ap.add_argument("--out-dir", type=Path, required=True, help="output directory")
    ap.add_argument("--name", default="btgw", help="output artifact basename prefix (default btgw)")
    ap.add_argument("--xip-base", default="0x10000000", help="target XIP flash base (default 0x10000000)")
    ap.add_argument("--fs-offset", default="0x100000", help="LittleFS offset from flash base (default 0x100000)")
    ap.add_argument("--fs-blocks", type=int, default=188, help="LittleFS block count (default 188 = 752 KiB)")
    ap.add_argument("--block-size", type=int, default=4096, help="LittleFS erase block size (default 4096)")
    ap.add_argument("--family", default="rp2040", choices=sorted(UF2_FAMILIES), help="UF2 family ID (default rp2040)")
    ap.add_argument("--reset-after-base", action="store_true", help="include reset step in base .tar")
    ap.add_argument("--no-reset-after-device", action="store_true", help="omit reset step in device .tar")
    ap.add_argument("--device-only", action="store_true", help="only emit _device.tar")

    # Device-specific flags (NOT included in base lfs2 unless --include-device-in-base is also set)
    ap.add_argument("--include-device-in-base", action="store_true",
                    help="explicitly include --wifi/--hostname/--wireguard/--file inside base lfs2 partition")
    ap.add_argument("--unified-uf2", action="store_true",
                    help="also emit a separate <name>_unified_with_LFS2.uf2 containing fw + base assets + device configs")
    ap.add_argument("--wifi-json", type=str, help="path to cfg/wifi.json")
    ap.add_argument("--wifi-ssid", type=str, help="Wi-Fi STA SSID")
    ap.add_argument("--wifi-psk", type=str, default="", help="Wi-Fi STA PSK")
    ap.add_argument("--wifi-mode", default="auto", choices=("auto", "sta", "ap", "both"))
    ap.add_argument("--ap-ssid", default="BTGW-SETUP")
    ap.add_argument("--ap-psk", default="btgw-setup")
    ap.add_argument("--hostname", type=str, help="mDNS hostname written to cfg/hostname.json")
    ap.add_argument("--wireguard-json", type=str, help="path to cfg/wireguard.json")
    ap.add_argument("--file", action="append", default=[], metavar="SRC:DST",
                    help="extra file HOST_SRC:VOL_DST")
    args = ap.parse_args()

    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    xip_base = int(args.xip_base, 0)
    fs_off = int(args.fs_offset, 0)
    fs_bytes = args.fs_blocks * args.block_size

    dev_files = build_device_files(args)

    if not args.device_only:
        if not args.fw or not args.fw.is_file():
            raise SystemExit(f"missing --fw binary: {args.fw}")
        fw_bytes = args.fw.read_bytes()
        if len(fw_bytes) > fs_off:
            raise SystemExit(f"firmware ({len(fw_bytes)} B) overlaps fs-offset (0x{fs_off:x})")

        lfs_pack = ensure_lfs_pack()
        base_entries = collect_base_assets(args.assets_dir)

        def pack_lfs2(out_bin: Path, extra_blobs: dict[str, bytes] | None) -> tuple[bytes, int]:
            entries = list(base_entries)
            tmp_paths: list[Path] = []
            try:
                if extra_blobs:
                    for dst, blob in sorted(extra_blobs.items()):
                        tf = tempfile.NamedTemporaryFile(delete=False)
                        tf.write(blob)
                        tf.close()
                        tmp_p = Path(tf.name)
                        tmp_paths.append(tmp_p)
                        entries.append((tmp_p, dst))
                cmd = [
                    str(lfs_pack),
                    "--blocks", str(args.fs_blocks),
                    "--block-size", str(args.block_size),
                    "--name-max", "64",
                    str(out_bin),
                    *[f"{src}:{dst}" for src, dst in entries],
                ]
                subprocess.check_call(cmd)
                return out_bin.read_bytes(), len(entries)
            finally:
                for p in tmp_paths:
                    p.unlink(missing_ok=True)

        lfs_bin_path = out_dir / f"{args.name}_lfs2.bin"
        extra_base = dev_files if args.include_device_in_base else None
        lfs_bin, base_count = pack_lfs2(lfs_bin_path, extra_base)

        pad_len = fs_off - len(fw_bytes)
        combined = fw_bytes + (b"\xff" * pad_len) + lfs_bin
        comb_bin_path = out_dir / f"{args.name}_with_LFS2.bin"
        comb_bin_path.write_bytes(combined)

        uf2_path = out_dir / f"{args.name}_with_LFS2.uf2"
        uf2_bytes = build_uf2([(xip_base, fw_bytes), (xip_base + fs_off, lfs_bin)], UF2_FAMILIES[args.family])
        uf2_path.write_bytes(uf2_bytes)

        tar_path = out_dir / f"{args.name}_base.tar"
        build_base_tar(tar_path, comb_bin_path.name, combined, xip_base,
                       len(fw_bytes), fs_off, fs_bytes, lfs_bin, args.reset_after_base)

        spans = find_non_ff_spans(lfs_bin, page_align=512, gap_merge=512)
        lfs_used_bytes = sum(ln for _, ln in spans)
        summary = {
            "lfs2_bin": str(lfs_bin_path),
            "lfs2_bytes": len(lfs_bin),
            "lfs2_non_ff_bytes": lfs_used_bytes,
            "with_lfs2_bin": str(comb_bin_path),
            "with_lfs2_bin_bytes": len(combined),
            "with_lfs2_uf2": str(uf2_path),
            "with_lfs2_uf2_bytes": len(uf2_bytes),
            "base_tar": str(tar_path),
            "base_tar_bytes": tar_path.stat().st_size,
            "assets_count": base_count,
        }
        if args.unified_uf2:
            uni_lfs_tmp = out_dir / f".{args.name}_unified_lfs2.tmp.bin"
            try:
                uni_lfs, uni_count = pack_lfs2(uni_lfs_tmp, dev_files or None)
            finally:
                uni_lfs_tmp.unlink(missing_ok=True)
            uni_uf2_path = out_dir / f"{args.name}_unified_with_LFS2.uf2"
            uni_uf2_bytes = build_uf2([(xip_base, fw_bytes), (xip_base + fs_off, uni_lfs)], UF2_FAMILIES[args.family])
            uni_uf2_path.write_bytes(uni_uf2_bytes)
            summary["unified_with_lfs2_uf2"] = str(uni_uf2_path)
            summary["unified_with_lfs2_uf2_bytes"] = len(uni_uf2_bytes)
            summary["unified_assets_count"] = uni_count
        print(json.dumps(summary, indent=2))

    if dev_files:
        dev_tar = out_dir / f"{args.name}_device.tar"
        build_device_tar(dev_tar, dev_files, fs_off, args.block_size, args.fs_blocks,
                         not args.no_reset_after_device)
        print(json.dumps({
            "device_tar": str(dev_tar),
            "device_tar_bytes": dev_tar.stat().st_size,
            "device_files": sorted(dev_files.keys()),
        }, indent=2))

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
