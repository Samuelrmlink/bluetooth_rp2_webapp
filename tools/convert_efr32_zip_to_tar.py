#!/usr/bin/env python3
"""Convert a Silicon Labs Simplicity Commander EFR32 provisioning .zip package
(such as v3.1.14.zip containing `[combined].hex` and `Signing_Keys/`) into an
autonomous BTGW SWD ustar `.tar` bundle consumable by `swd_efr32mg21` /
`swd_efr32mg24` (`swd.job`, `mcu.flash`, or `tools/swd_efr32_provision.py`).

NOTE: Output `.tar` archives contain your device provisioning keys (AES-128 key,
public keys, OTP config). Store them in a gitignored path (e.g. `keys/`), never
commit them to git.

Usage:
  # Standard full provisioning (matches provision.py default: flash + keys + OTP
  # + enable secure debug + lock debug + reset, with on_error:continue for OTP):
  python3 tools/convert_efr32_zip_to_tar.py ~/Desktop/v3.1.14.zip \
      --out keys/v3.1.14_efr32mg21.tar

  # Flash + keys + OTP without locking debug (for bench testing):
  python3 tools/convert_efr32_zip_to_tar.py ~/Desktop/v3.1.14.zip \
      --no-lock --out keys/v3.1.14_efr32mg21_unlocked.tar

  # Firmware-only .tar (no OTP keys/config/lock):
  python3 tools/convert_efr32_zip_to_tar.py ~/Desktop/v3.1.14.zip \
      --fw-only --out keys/v3.1.14_fw_only.tar
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_efr32_security_tar as packer  # noqa: E402

# Verified Simplicity Commander default Series 2 HSE tamper words when se_config.json
# specifies only mcu_flags (matches live read_otp_config on commander-provisioned MG21)
DEFAULT_MG21_TAMPER_WORDS = "0x40440400,0x04040004,0x00000000,0x40040004,0x00000000"


def _find_one(root: Path, predicates: list) -> Path | None:
    files = [p for p in root.rglob("*") if p.is_file()]
    for pred in predicates:
        hits = sorted(p for p in files if pred(p))
        if hits:
            return hits[0]
    return None


def _detect_target(root: Path) -> str:
    prov = _find_one(root, [lambda p: p.name.lower() == "provision.py"])
    if prov:
        txt = prov.read_text("utf-8", errors="ignore")
        m = re.search(r"targetProcessor\s*=\s*['\"]([^'\"]+)['\"]", txt)
        if m:
            proc = m.group(1).upper()
            if "MG24" in proc or "BG24" in proc:
                return "efr32mg24"
            if "MG21" in proc or "BG21" in proc:
                return "efr32mg21"
    return "efr32mg21"


def _parse_se_config_flags(cfg_path: Path) -> list[str]:
    cfg = json.loads(cfg_path.read_text("utf-8"))
    mf = cfg.get("mcu_flags", cfg)
    flags: list[str] = []
    if mf.get("SECURE_BOOT_ENABLE"):
        flags.append("--secure-boot")
    if mf.get("SECURE_BOOT_VERIFY_CERTIFICATE"):
        flags.append("--verify-cert")
    if mf.get("SECURE_BOOT_ANTI_ROLLBACK"):
        flags.append("--anti-rollback")
    if mf.get("SECURE_BOOT_PAGE_LOCK_NARROW"):
        flags.append("--page-lock-narrow")
    if mf.get("SECURE_BOOT_PAGE_LOCK_FULL"):
        flags.append("--page-lock-full")
    return flags


def convert_package(src: Path, a: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory(prefix="efr32_zip_") as td:
        if src.is_file() and zipfile.is_zipfile(src):
            work = Path(td)
            with zipfile.ZipFile(src) as zf:
                zf.extractall(work)
        elif src.is_dir():
            work = src
        else:
            sys.exit(f"error: {src} is neither a .zip file nor a directory")

        target = a.target or _detect_target(work)

        # Locate firmware image
        if a.insecure:
            fw = _find_one(work, [
                lambda p: "unsigned" in p.name.lower() and p.suffix.lower() in (".hex", ".s37", ".srec", ".bin"),
            ])
        else:
            fw = _find_one(work, [
                lambda p: "[combined]" in p.name.lower() and "unsigned" not in p.name.lower() and p.suffix.lower() in (".hex", ".s37", ".srec"),
                lambda p: p.suffix.lower() in (".hex", ".s37", ".srec") and "unsigned" not in p.name.lower(),
                lambda p: p.suffix.lower() == ".bin",
            ])
        if not fw:
            sys.exit(f"error: could not find firmware image (.hex/.s37/.bin) inside {src}")

        print(f"Package:  {src}")
        print(f"Target:   {target}")
        print(f"Firmware: {fw.relative_to(work)}")

        argv: list[str] = [
            "--target", target,
            "--fw", str(fw),
            "--out", str(a.out),
        ]

        if a.erase_first:
            argv.append("--erase-first")
        if a.erase_chip:
            argv.append("--erase-chip")

        if not a.fw_only and not a.insecure:
            cmd_pub = _find_one(work, [
                lambda p: "command" in p.name.lower() and "pub" in p.name.lower(),
                lambda p: p.name.lower() in ("commandkeypublic.txt", "command_pubkey.pem", "cmd_pubkey.bin"),
            ])
            sign_pub = _find_one(work, [
                lambda p: "sign" in p.name.lower() and "pub" in p.name.lower(),
                lambda p: p.name.lower() in ("signkeypublic.txt", "sign_pubkey.pem", "sign_pubkey.bin"),
            ])
            aes_key = _find_one(work, [
                lambda p: "encrypt" in p.name.lower() or "aes" in p.name.lower() or "decrypt" in p.name.lower(),
            ])
            se_cfg = _find_one(work, [
                lambda p: p.name.lower() == "se_config.json",
            ])

            if cmd_pub:
                print(f"Cmd key:  {cmd_pub.relative_to(work)}")
                argv += ["--command-pubkey", str(cmd_pub)]
            if sign_pub:
                print(f"Sign key: {sign_pub.relative_to(work)}")
                argv += ["--sign-pubkey", str(sign_pub)]
            if aes_key:
                print(f"AES key:  {aes_key.relative_to(work)}")
                argv += ["--aes-key", str(aes_key)]
            if se_cfg:
                print(f"SE cfg:   {se_cfg.relative_to(work)}")
                argv += _parse_se_config_flags(se_cfg)
                tamper = a.tamper_words if a.tamper_words is not None else (
                    DEFAULT_MG21_TAMPER_WORDS if target == "efr32mg21" else None
                )
                if tamper:
                    argv += ["--tamper-words", tamper]

            argv += ["--otp-on-error", a.otp_on_error]

            if not a.no_lock:
                if not a.no_secure_debug:
                    argv.append("--enable-secure-debug")
                if a.disable_device_erase:
                    argv.append("--disable-device-erase")
                argv.append("--lock-debug")

        if not a.no_reset:
            argv.append("--reset-after")
        if a.no_verify:
            argv.append("--no-verify")
        if a.print_manifest:
            argv.append("--print-manifest")

        print()
        return packer.main(argv)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("package", help="Path to EFR32 provisioning .zip file or extracted directory")
    ap.add_argument("--out", required=True, help="Output .tar archive path (store outside git, e.g. keys/...)")
    ap.add_argument("--target", choices=("efr32mg21", "efr32mg24"),
                    help="Override target family (auto-detected from provision.py by default)")
    ap.add_argument("--fw-only", action="store_true",
                    help="Pack firmware flashing + reset only (omit OTP keys, OTP config, and lock steps)")
    ap.add_argument("--insecure", action="store_true",
                    help="Use [combined unsigned].hex and omit OTP/lock steps")
    ap.add_argument("--erase-first", action="store_true",
                    help="Prepend dci_erase_device (for locked chips where Device Erase is still enabled)")
    ap.add_argument("--erase-chip", action="store_true",
                    help="Use MSC mass erase (ERASEMAIN0) instead of per-sector erase")
    ap.add_argument("--otp-on-error", choices=("continue", "halt"), default="continue",
                    help="Error policy for OTP/lock DCI steps (default: continue, safe for reflashing)")
    ap.add_argument("--tamper-words",
                    help=f"Override 5 comma-separated tamper words (default MG21: {DEFAULT_MG21_TAMPER_WORDS})")
    ap.add_argument("--no-secure-debug", action="store_true",
                    help="Omit dci_enable_secure_debug step (default matches provision.py and enables it)")
    ap.add_argument("--disable-device-erase", action="store_true",
                    help="Also burn IRREVERSIBLE dci_disable_device_erase (OFF by default, matching provision.py)")
    ap.add_argument("--no-lock", action="store_true",
                    help="Do not lock SWD debug port at the end of provisioning")
    ap.add_argument("--no-reset", action="store_true", help="Omit target reset step")
    ap.add_argument("--no-verify", action="store_true", help="Skip DCI readback verification")
    ap.add_argument("--print-manifest", action="store_true", help="Print generated manifest.json")
    a = ap.parse_args(argv)
    return convert_package(Path(a.package).expanduser(), a)


if __name__ == "__main__":
    raise SystemExit(main())
