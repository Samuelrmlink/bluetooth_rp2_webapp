#!/usr/bin/env python3
"""Build an autonomous ustar .tar archive for Silicon Labs EFR32 Series 2
(EFR32MG21 / EFR32MG24) HSE DCI security provisioning over SWD.

The BTGW swd_efr32mg21 / swd_efr32mg24 PEX module executes manifest.json
directly from the .tar file on LFS2/SD without extracting files.

Examples:
  # 1. Safe read-only SE status check (mutates nothing)
  python3 tools/pack_efr32_security_tar.py \
      --read-only-check --out /tmp/efr32_ro_check.tar

  # 2. Full OTP provisioning + Secure Boot + Debug Lock (IRREVERSIBLE!)
  python3 tools/pack_efr32_security_tar.py \
      --target efr32mg21 \
      --command-pubkey cmd_pub.pem \
      --sign-pubkey sign_pub.pem \
      --aes-key aes128.bin \
      --secure-boot \
      --tamper-words 0x40440400,0x04040004,0x00000000,0x40040004,0x00000000 \
      --disable-device-erase \
      --lock-debug \
      --out /tmp/efr32_provision.tar
"""
from __future__ import annotations

import argparse
import base64
import io
import json
import re
import struct
import sys
import tarfile
import zlib
from pathlib import Path

TARGET_DEFAULTS = {
    "efr32mg21": {"flash_base": 0x00000000, "sector_size": 8192},
    "efr32mg24": {"flash_base": 0x08000000, "sector_size": 8192},
}

# Silicon Labs Series 2 HSE OTP MCU_FLAGS bits (cfg[0])
MCU_FLAG_SECURE_BOOT       = 1 << 16  # 0x00010000
MCU_FLAG_VERIFY_CERT       = 1 << 17  # 0x00020000
MCU_FLAG_ANTI_ROLLBACK     = 1 << 18  # 0x00040000
MCU_FLAG_PAGE_LOCK_NARROW  = 1 << 19  # 0x00080000
MCU_FLAG_PAGE_LOCK_FULL    = 1 << 20  # 0x00100000

# Standard ASN.1 DER prefix for P-256 SubjectPublicKeyInfo (26 bytes before 65-byte uncompressed point)
_P256_SPKI_PREFIX = bytes.fromhex(
    "3059301306072a8648ce3d020106082a8648ce3d030107034200"
)


def _parse_int(s: str) -> int:
    return int(s.strip(), 0)


def _strip_hex(s: str) -> str:
    s = s.strip()
    if s.lower().startswith("0x"):
        s = s[2:]
    return re.sub(r"[\s:_-]+", "", s)


def _extract_p256_from_der(der: bytes) -> bytes:
    """Extract raw 64-byte X||Y from an ECDSA P-256 SubjectPublicKeyInfo DER blob."""
    if len(der) == len(_P256_SPKI_PREFIX) + 65 and der.startswith(_P256_SPKI_PREFIX):
        pt = der[len(_P256_SPKI_PREFIX):]
        if pt[0] == 0x04:
            return pt[1:]
    # Fallback: locate DER BIT STRING (0x03 0x42 0x00 0x04 <64 bytes>)
    marker = b"\x03\x42\x00\x04"
    idx = der.find(marker)
    if idx >= 0 and idx + len(marker) + 64 <= len(der):
        return der[idx + len(marker):idx + len(marker) + 64]
    raise ValueError("PEM/DER does not contain an uncompressed ECDSA P-256 public key (65-byte 0x04||X||Y)")


def load_pubkey64(spec: str) -> bytes:
    """Load a 64-byte raw ECDSA P-256 public key (X||Y) from a .bin, .pem, .der, or hex string."""
    p = Path(spec)
    if p.is_file():
        raw = p.read_bytes()
        if len(raw) == 64:
            return raw
        if len(raw) == 65 and raw[0] == 0x04:
            return raw[1:]
        text = raw.decode("ascii", errors="ignore")
        if "-----BEGIN" in text:
            lines = [ln.strip() for ln in text.splitlines() if ln.strip() and not ln.startswith("-----")]
            der = base64.b64decode("".join(lines))
            return _extract_p256_from_der(der)
        if raw.startswith(b"\x30"):
            return _extract_p256_from_der(raw)
        # Allow hex text file
        hx = _strip_hex(text)
        if len(hx) in (128, 130):
            b = bytes.fromhex(hx)
            if len(b) == 65 and b[0] == 0x04:
                return b[1:]
            if len(b) == 64:
                return b
        raise ValueError(f"unsupported public key file format/length ({len(raw)} bytes): {spec}")

    hx = _strip_hex(spec)
    if len(hx) == 128:
        return bytes.fromhex(hx)
    if len(hx) == 130 and hx.startswith("04"):
        return bytes.fromhex(hx[2:])
    raise ValueError(f"public key must be a 64B .bin/.pem/.der file or 128-hex string, got: {spec!r}")


def load_aes128(spec: str) -> bytes:
    """Load a 16-byte AES-128 key from a 16B binary file, Commander key text file, or 32-hex string."""
    p = Path(spec)
    if p.is_file():
        raw = p.read_bytes()
        if len(raw) == 16:
            return raw
        text = raw.decode("ascii", errors="ignore").strip()
        # Handle Simplicity Commander key file format: TOKEN_MFG_SECURE_BOOTLOADER_KEY: <32 hex>
        m = re.search(r"([0-9a-fA-F]{32})", text)
        if m:
            return bytes.fromhex(m.group(1))
        hx = _strip_hex(text)
        if len(hx) == 32:
            return bytes.fromhex(hx)
        raise ValueError(f"AES-128 key file must be 16 raw bytes or 32 hex chars: {spec}")

    hx = _strip_hex(spec)
    if len(hx) == 32:
        return bytes.fromhex(hx)
    raise ValueError(f"AES-128 key must be a 16B file or 32-hex string, got: {spec!r}")


def load_otp_config(args: argparse.Namespace) -> list[int] | None:
    """Return 6 uint32 words for WRITE_OTP_CONFIG, or None if no OTP config requested."""
    has_flag_cfg = any([
        args.mcu_flags is not None,
        args.secure_boot,
        args.verify_cert,
        args.anti_rollback,
        args.page_lock_narrow,
        args.page_lock_full,
        args.tamper_words is not None,
    ])
    if args.otp_config is None and not has_flag_cfg:
        return None

    words = [0, 0, 0, 0, 0, 0]
    if args.otp_config is not None:
        spec = args.otp_config.strip()
        p = Path(spec)
        if p.is_file():
            raw = p.read_bytes()
            if len(raw) == 24:
                words = list(struct.unpack("<6I", raw))
            else:
                text = raw.decode("ascii", errors="ignore").strip()
                if "," in text:
                    parts = [_parse_int(x) for x in text.split(",") if x.strip()]
                    if len(parts) != 6:
                        raise ValueError(f"expected 6 words in {spec}, got {len(parts)}")
                    words = [w & 0xFFFFFFFF for w in parts]
                else:
                    hx = _strip_hex(text)
                    if len(hx) != 48:
                        raise ValueError(f"OTP config file must be 24 bytes or 48 hex chars: {spec}")
                    words = list(struct.unpack("<6I", bytes.fromhex(hx)))
        elif "," in spec:
            parts = [_parse_int(x) for x in spec.split(",") if x.strip()]
            if len(parts) != 6:
                raise ValueError(f"--otp-config expects 6 comma-separated 32-bit words, got {len(parts)}")
            words = [w & 0xFFFFFFFF for w in parts]
        else:
            hx = _strip_hex(spec)
            if len(hx) != 48:
                raise ValueError("--otp-config must be a 24B file, 48-hex string, or 6 comma-separated words")
            words = list(struct.unpack("<6I", bytes.fromhex(hx)))

    if args.mcu_flags is not None:
        words[0] = _parse_int(args.mcu_flags) & 0xFFFFFFFF
    if args.secure_boot:
        words[0] |= MCU_FLAG_SECURE_BOOT
    if args.verify_cert:
        words[0] |= MCU_FLAG_VERIFY_CERT
    if args.anti_rollback:
        words[0] |= MCU_FLAG_ANTI_ROLLBACK
    if args.page_lock_narrow:
        words[0] |= MCU_FLAG_PAGE_LOCK_NARROW
    if args.page_lock_full:
        words[0] |= MCU_FLAG_PAGE_LOCK_FULL

    if args.tamper_words is not None:
        tparts = [_parse_int(x) & 0xFFFFFFFF for x in args.tamper_words.split(",") if x.strip()]
        if len(tparts) != 5:
            raise ValueError(f"--tamper-words expects 5 comma-separated 32-bit words (cfg[1..5]), got {len(tparts)}")
        words[1:6] = tparts

    return words


def parse_srec(text: str) -> list[tuple[int, bytes]]:
    """Parse Motorola S-Record (.s37/.srec/.mot) into raw (addr, bytes) chunks."""
    chunks: list[tuple[int, bytes]] = []
    addr_bytes_map = {"1": 2, "2": 3, "3": 4}
    for ln in text.splitlines():
        ln = ln.strip()
        if not ln or not ln.startswith("S"):
            continue
        rtype = ln[1:2]
        if rtype not in addr_bytes_map:
            continue
        ab = addr_bytes_map[rtype]
        raw = bytes.fromhex(ln[2:])
        count = raw[0]
        if len(raw) != count + 1:
            raise ValueError(f"S-record length mismatch: {ln[:24]}")
        if (sum(raw) & 0xFF) != 0xFF:
            raise ValueError(f"S-record checksum mismatch: {ln[:24]}")
        addr = int.from_bytes(raw[1:1 + ab], "big")
        data = raw[1 + ab:-1]
        if data:
            chunks.append((addr, data))
    if not chunks:
        raise ValueError("S-record file contained no data records")
    return chunks


def parse_ihex(text: str) -> list[tuple[int, bytes]]:
    """Parse Intel HEX (.hex/.ihex) into raw (addr, bytes) chunks."""
    chunks: list[tuple[int, bytes]] = []
    upper = 0
    for ln in text.splitlines():
        ln = ln.strip()
        if not ln:
            continue
        if not ln.startswith(":"):
            continue
        raw = bytes.fromhex(ln[1:])
        if (sum(raw) & 0xFF) != 0:
            raise ValueError(f"Intel HEX checksum mismatch: {ln[:24]}")
        n = raw[0]
        addr16 = (raw[1] << 8) | raw[2]
        rtype = raw[3]
        data = raw[4:4 + n]
        if rtype == 0x00 and data:
            chunks.append((upper + addr16, data))
        elif rtype == 0x02 and n == 2:
            upper = ((data[0] << 8) | data[1]) << 4
        elif rtype == 0x04 and n == 2:
            upper = ((data[0] << 8) | data[1]) << 16
        elif rtype == 0x01:
            break
    if not chunks:
        raise ValueError("Intel HEX file contained no data records")
    return chunks


def merge_flash_segments(chunks: list[tuple[int, bytes]], sector_size: int = 8192) -> list[tuple[int, bytes]]:
    """Sort and coalesce flash chunks; fill gaps <= sector_size with 0xFF, split larger gaps.
    Aligns each segment start down to 4 bytes and pads tail to 4 bytes with 0xFF."""
    chunks = sorted(chunks, key=lambda x: x[0])
    segs: list[tuple[int, bytearray]] = []
    for addr, data in chunks:
        if not segs:
            segs.append((addr, bytearray(data)))
            continue
        base, buf = segs[-1]
        end = base + len(buf)
        if addr < end:
            # Overlap: overwrite existing bytes and extend if needed
            off = addr - base
            if off + len(data) > len(buf):
                buf.extend(b"\xff" * (off + len(data) - len(buf)))
            buf[off:off + len(data)] = data
        elif addr - end <= sector_size:
            buf.extend(b"\xff" * (addr - end))
            buf.extend(data)
        else:
            segs.append((addr, bytearray(data)))

    out: list[tuple[int, bytes]] = []
    for base, buf in segs:
        if base & 3:
            pad = base & 3
            base -= pad
            buf = bytearray(b"\xff" * pad) + buf
        if len(buf) & 3:
            buf.extend(b"\xff" * (4 - (len(buf) & 3)))
        out.append((base, bytes(buf)))
    return out


def load_firmware_segments(spec: str, default_base: int, sector_size: int) -> list[tuple[int, bytes]]:
    """Load .bin, .s37/.srec, or .hex firmware (optional ':0xADDR' override for .bin)."""
    override_addr: int | None = None
    path_s = spec
    if ":" in spec and not Path(spec).is_file():
        p_part, a_part = spec.rsplit(":", 1)
        if Path(p_part).is_file():
            path_s = p_part
            override_addr = _parse_int(a_part)
    p = Path(path_s)
    if not p.is_file():
        raise SystemExit(f"firmware file not found: {p}")
    ext = p.suffix.lower()
    if ext in (".s37", ".srec", ".mot"):
        chunks = parse_srec(p.read_text("ascii"))
        return merge_flash_segments(chunks, sector_size=sector_size)
    if ext in (".hex", ".ihex"):
        chunks = parse_ihex(p.read_text("ascii"))
        return merge_flash_segments(chunks, sector_size=sector_size)
    raw = p.read_bytes()
    if not raw:
        raise SystemExit(f"firmware file is empty: {p}")
    addr = override_addr if override_addr is not None else default_base
    return merge_flash_segments([(addr, raw)], sector_size=sector_size)


def tar_add_bytes(tf: tarfile.TarFile, name: str, data: bytes) -> None:
    ti = tarfile.TarInfo(name=name)
    ti.size = len(data)
    ti.mode = 0o644
    ti.mtime = 0
    tf.addfile(ti, io.BytesIO(data))


def build_security_tar(args: argparse.Namespace) -> tuple[dict, dict[str, bytes], list[str]]:
    tgt = TARGET_DEFAULTS[args.target]
    steps: list[dict] = []
    blobs: dict[str, bytes] = {}
    warnings: list[str] = []
    verify_flag = not args.no_verify
    otp_oe = {"on_error": "continue"} if args.otp_on_error == "continue" else {}

    if args.read_only_check:
        steps.append({"op": "dci_se_status"})
        return {"target": args.target, "steps": steps}, blobs, warnings

    if args.erase_first:
        steps.append({"op": "dci_erase_device", "confirm": True, **otp_oe})
        steps.append({"op": "wait_ready", "mode": "unlocked", "timeout_ms": 3000, "interval_ms": 25, "settle_ms": 0})
        warnings.append("dci_erase_device: mass-erases target main flash and user data")

    # Informational pre-flash SE status (non-fatal: blank Secure-Boot chips return se_status=0x0005)
    steps.append({"op": "dci_se_status", "on_error": "continue"})

    if args.erase_chip:
        steps.append({"op": "halt"})
        steps.append({"op": "erase_chip"})

    if args.fw:
        ssz = tgt["sector_size"]
        default_addr = _parse_int(args.fw_addr) if args.fw_addr is not None else tgt["flash_base"]
        raw_chunks: list[tuple[int, bytes]] = []
        for spec in args.fw:
            raw_chunks.extend(load_firmware_segments(spec, default_addr, ssz))
        segments = merge_flash_segments(raw_chunks, sector_size=ssz)
        if not args.erase_chip:
            steps.append({"op": "reset", "halt": True})
            # Compute minimal non-overlapping sector-aligned erase ranges
            erase_ranges: list[tuple[int, int]] = []
            for base, data in segments:
                s_start = (base // ssz) * ssz
                s_end = ((base + len(data) + ssz - 1) // ssz) * ssz
                if erase_ranges and s_start <= erase_ranges[-1][1]:
                    erase_ranges[-1] = (erase_ranges[-1][0], max(erase_ranges[-1][1], s_end))
                else:
                    erase_ranges.append((s_start, s_end))
            for s_start, s_end in erase_ranges:
                steps.append({"op": "erase_sectors", "addr": f"0x{s_start:08x}", "size": s_end - s_start, "finish": False})
        for idx, (base, data) in enumerate(segments):
            fname = "firmware.bin" if len(segments) == 1 else f"fw_{idx}.bin"
            blobs[fname] = data
            steps.append({
                "op": "write_sectors",
                "file": fname,
                "offset": 0,
                "size": len(data),
                "addr": f"0x{base:08x}",
                "finish": (idx == len(segments) - 1),
            })
        for base, data in segments:
            steps.append({
                "op": "verify_crc32",
                "addr": f"0x{base:08x}",
                "size": len(data),
                "crc32": f"0x{(zlib.crc32(data) & 0xFFFFFFFF):08x}",
            })

    if args.command_pubkey:
        key64 = load_pubkey64(args.command_pubkey)
        blobs["cmd_pubkey.bin"] = key64
        steps.append({
            "op": "dci_write_pubkey",
            "slot": "command",
            "file": "cmd_pubkey.bin",
            "confirm": True,
            "verify": verify_flag,
            **otp_oe,
        })
        warnings.append("dci_write_pubkey(command): PERMANENT one-time OTP burn of Command ECDSA-P256 public key")

    if args.sign_pubkey:
        key64 = load_pubkey64(args.sign_pubkey)
        blobs["sign_pubkey.bin"] = key64
        steps.append({
            "op": "dci_write_pubkey",
            "slot": "sign",
            "file": "sign_pubkey.bin",
            "confirm": True,
            "verify": verify_flag,
            **otp_oe,
        })
        warnings.append("dci_write_pubkey(sign): PERMANENT one-time OTP burn of Secure Boot Sign ECDSA-P256 public key")

    if args.aes_key:
        key16 = load_aes128(args.aes_key)
        blobs["aes128_key.bin"] = key16
        steps.append({
            "op": "dci_write_aes_key",
            "file": "aes128_key.bin",
            "confirm": True,
            **otp_oe,
        })
        warnings.append("dci_write_aes_key: PERMANENT one-time OTP burn of write-only AES-128 key")

    otp_words = load_otp_config(args)
    if otp_words is not None:
        blobs["otp_config.bin"] = struct.pack("<6I", *otp_words)
        steps.append({
            "op": "dci_write_otp_config",
            "file": "otp_config.bin",
            "confirm": True,
            "verify": verify_flag,
            **otp_oe,
        })
        sb = "Secure Boot ENABLED" if (otp_words[0] & MCU_FLAG_SECURE_BOOT) else "Secure Boot disabled"
        warnings.append(
            f"dci_write_otp_config: PERMANENT one-time OTP config ({sb}, "
            f"words={[f'0x{w:08x}' for w in otp_words]})"
        )

    if len(steps) > 1 and not args.reset_after:
        steps.append({"op": "dci_se_status", "on_error": "continue"})

    # Reset MUST run BEFORE dci_lock_debug (AP #0 AIRCR.SYSRESETREQ is unavailable once locked)
    if args.reset_after:
        steps.append({"op": "reset", "halt": False})
        steps.append({"op": "wait_ready", "mode": "dci", "timeout_ms": 2000, "interval_ms": 25, "settle_ms": 20})
        steps.append({"op": "dci_se_status", "on_error": "continue"})

    if args.disable_device_erase:
        steps.append({"op": "dci_disable_device_erase", "confirm": True, **otp_oe})
        warnings.append("dci_disable_device_erase: IRREVERSIBLE — permanently disables mass-erase debug recovery!")

    if args.enable_secure_debug:
        steps.append({"op": "dci_enable_secure_debug", "confirm": True, **otp_oe})
        warnings.append("dci_enable_secure_debug: enables Secure Debug unlock via Command key challenge-response")

    if args.lock_debug:
        steps.append({"op": "dci_lock_debug", "confirm": True, **otp_oe})
        steps.append({"op": "dci_se_status", "on_error": "continue"})
        warnings.append("dci_lock_debug: locks SWD debug access (requires Command key challenge or Device Erase to reopen)")

    return {"target": args.target, "steps": steps}, blobs, warnings


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, help="Output .tar archive path")
    ap.add_argument("--target", choices=sorted(TARGET_DEFAULTS), default="efr32mg21",
                    help="Target EFR32 Series 2 family (default: efr32mg21)")
    ap.add_argument("--read-only-check", action="store_true",
                    help="Emit a safe read-only manifest containing only dci_se_status")
    ap.add_argument("--erase-first", action="store_true",
                    help="Prepend dci_erase_device before provisioning (for locked chips)")
    ap.add_argument("--erase-chip", action="store_true",
                    help="Full MSC mass erase (ERASEMAIN0) before flashing (keeps SW-DP active)")
    ap.add_argument("--fw", action="append",
                    help="Firmware image (.bin[:0xADDR], .s37/.srec, or .hex); may be repeated for bootloader + app")
    ap.add_argument("--fw-addr", help="Firmware flash base address (default: 0x00000000 MG21, 0x08000000 MG24)")
    ap.add_argument("--command-pubkey", help="Command ECDSA-P256 public key (.bin 64B/65B, .pem, .der, or 128-hex)")
    ap.add_argument("--sign-pubkey", help="Secure Boot Sign ECDSA-P256 public key (.bin 64B/65B, .pem, .der, or 128-hex)")
    ap.add_argument("--aes-key", help="Symmetric AES-128 key (.bin 16B, Commander key txt, or 32-hex)")
    ap.add_argument("--otp-config", help="Full 24-byte OTP config (.bin, 48-hex, or 6 comma-separated 32-bit words)")
    ap.add_argument("--mcu-flags", help="Explicit 32-bit hex value for OTP cfg[0] (MCU_FLAGS)")
    ap.add_argument("--secure-boot", action="store_true", help="Set ENABLE_SECURE_BOOT (bit 16) in OTP cfg[0]")
    ap.add_argument("--verify-cert", action="store_true", help="Set VERIFY_SECURE_BOOT_CERTIFICATE (bit 17) in OTP cfg[0]")
    ap.add_argument("--anti-rollback", action="store_true", help="Set ENABLE_ANTI_ROLLBACK (bit 18) in OTP cfg[0]")
    ap.add_argument("--page-lock-narrow", action="store_true", help="Set SECURE_BOOT_PAGE_LOCK_NARROW (bit 19) in OTP cfg[0]")
    ap.add_argument("--page-lock-full", action="store_true", help="Set SECURE_BOOT_PAGE_LOCK_FULL (bit 20) in OTP cfg[0]")
    ap.add_argument("--tamper-words", help="5 comma-separated 32-bit hex words for OTP cfg[1..5] (tamper levels + flags)")
    ap.add_argument("--no-verify", action="store_true", help="Skip DCI readback verification after pubkey/OTP writes")
    ap.add_argument("--otp-on-error", choices=("halt", "continue"), default="halt",
                    help="Error policy for OTP/lock DCI steps: 'halt' (default) or 'continue' (skip already-burned OTP)")
    ap.add_argument("--disable-device-erase", action="store_true", help="Permanently disable DCI Device Erase (IRREVERSIBLE)")
    ap.add_argument("--enable-secure-debug", action="store_true", help="Enable Secure Debug challenge-response unlock before locking debug")
    ap.add_argument("--lock-debug", action="store_true", help="Lock SWD debug port at the end of provisioning")
    ap.add_argument("--reset-after", action="store_true", help="Reset target to run firmware (automatically placed before lock_debug)")
    ap.add_argument("--print-manifest", action="store_true", help="Print manifest.json to stdout")
    args = ap.parse_args(argv)

    manifest_obj, blobs, warnings = build_security_tar(args)
    manifest_bytes = json.dumps(manifest_obj, separators=(",", ":")).encode("utf-8")

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(out_path, "w", format=tarfile.USTAR_FORMAT) as tf:
        tar_add_bytes(tf, "manifest.json", manifest_bytes)
        for name, data in blobs.items():
            tar_add_bytes(tf, name, data)

    print(f"Wrote {out_path} ({out_path.stat().st_size} bytes, {len(manifest_obj['steps'])} steps, {len(blobs)} payloads)")
    for i, st in enumerate(manifest_obj["steps"]):
        print(f"  [{i}] {st}")
    if warnings:
        print("\nWARNING — archive contains destructive / one-time OTP steps:", file=sys.stderr)
        for w in warnings:
            print(f"  * {w}", file=sys.stderr)
    if args.print_manifest:
        print(json.dumps(manifest_obj, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
