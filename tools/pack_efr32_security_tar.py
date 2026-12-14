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

    if args.read_only_check:
        steps.append({"op": "dci_se_status"})
        return {"target": args.target, "steps": steps}, blobs, warnings

    if args.erase_first:
        steps.append({"op": "dci_erase_device", "confirm": True})
        warnings.append("dci_erase_device: mass-erases target main flash and user data")

    steps.append({"op": "dci_se_status"})

    if args.fw:
        fw_path = Path(args.fw)
        if not fw_path.is_file():
            raise SystemExit(f"firmware file not found: {fw_path}")
        fw_bytes = fw_path.read_bytes()
        if not fw_bytes:
            raise SystemExit(f"firmware file is empty: {fw_path}")
        fw_addr = _parse_int(args.fw_addr) if args.fw_addr is not None else tgt["flash_base"]
        ssz = tgt["sector_size"]
        erase_sz = ((len(fw_bytes) + ssz - 1) // ssz) * ssz
        blobs["firmware.bin"] = fw_bytes
        steps.extend([
            {"op": "halt"},
            {"op": "erase_sectors", "addr": f"0x{fw_addr:08x}", "size": erase_sz, "finish": False},
            {"op": "write_sectors", "file": "firmware.bin", "offset": 0, "size": len(fw_bytes),
             "addr": f"0x{fw_addr:08x}", "finish": True},
            {"op": "verify_crc32", "addr": f"0x{fw_addr:08x}", "size": len(fw_bytes),
             "crc32": f"0x{(zlib.crc32(fw_bytes) & 0xFFFFFFFF):08x}"},
        ])

    verify_flag = not args.no_verify

    if args.command_pubkey:
        key64 = load_pubkey64(args.command_pubkey)
        blobs["cmd_pubkey.bin"] = key64
        steps.append({
            "op": "dci_write_pubkey",
            "slot": "command",
            "file": "cmd_pubkey.bin",
            "confirm": True,
            "verify": verify_flag,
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
        })
        warnings.append("dci_write_pubkey(sign): PERMANENT one-time OTP burn of Secure Boot Sign ECDSA-P256 public key")

    if args.aes_key:
        key16 = load_aes128(args.aes_key)
        blobs["aes128_key.bin"] = key16
        steps.append({
            "op": "dci_write_aes_key",
            "file": "aes128_key.bin",
            "confirm": True,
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
        })
        sb = "Secure Boot ENABLED" if (otp_words[0] & MCU_FLAG_SECURE_BOOT) else "Secure Boot disabled"
        warnings.append(
            f"dci_write_otp_config: PERMANENT one-time OTP config ({sb}, "
            f"words={[f'0x{w:08x}' for w in otp_words]})"
        )

    if len(steps) > 1:
        steps.append({"op": "dci_se_status"})

    if args.reset_after and not args.lock_debug:
        steps.append({"op": "reset", "halt": False})

    if args.disable_device_erase:
        steps.append({"op": "dci_disable_device_erase", "confirm": True})
        warnings.append("dci_disable_device_erase: IRREVERSIBLE — permanently disables mass-erase debug recovery!")

    if args.lock_debug:
        steps.append({"op": "dci_lock_debug", "confirm": True})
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
                    help="Prepend dci_erase_device before provisioning")
    ap.add_argument("--fw", help="Optional firmware .bin to flash & CRC32-verify before locking")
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
    ap.add_argument("--disable-device-erase", action="store_true", help="Permanently disable DCI Device Erase (IRREVERSIBLE)")
    ap.add_argument("--lock-debug", action="store_true", help="Lock SWD debug port at the end of provisioning")
    ap.add_argument("--reset-after", action="store_true", help="Reset target to run firmware (when not locking debug)")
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
