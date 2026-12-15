#!/usr/bin/env python3
"""Pack an EFR32 Series 2 firmware directory into a temporary ustar .tar and
stream it directly to the target MCU over a BTGW board — with ZERO writes to
BTGW flash or SD storage.

Auto-discovers the firmware image (.hex/.s37/.srec/.bin), Signing_Keys/
(command pubkey, sign pubkey, AES-128 key), se_config.json, and target family
using tools/convert_efr32_zip_to_tar.py, then streams all flash writes and
inline DCI/OTP/reset steps over WebSocket RAM via tools/swd_efr32_provision.py.

Usage:
  # Full provisioning + flash (streamed via RAM, temp .tar deleted on exit):
  python3 tools/efr32_flash_dir.py btgw-swdtest.local /path/to/firmware_dir

  # Firmware-only flash + reset (omit OTP keys/config/lock):
  python3 tools/efr32_flash_dir.py 10.0.0.102 /path/to/firmware_dir --fw-only

  # Provision & flash without locking SWD debug:
  python3 tools/efr32_flash_dir.py 10.0.0.102 /path/to/firmware_dir --no-lock

  # Unlock a currently debug-locked chip via Command private key, then stream:
  python3 tools/efr32_flash_dir.py btgw-swdtest.local /path/to/firmware_dir \
      --command-key /path/to/command_key.pem

  # Preview discovered files & manifest without touching the board:
  python3 tools/efr32_flash_dir.py btgw-swdtest.local /path/to/firmware_dir --dry-run
"""
from __future__ import annotations

import argparse
import shutil
import sys
import tempfile
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))

import convert_efr32_zip_to_tar as converter  # noqa: E402
import efr32_secure_debug as secdbg           # noqa: E402
import swd_efr32_provision as prov            # noqa: E402


def _ensure_swd_module(host: str, port: int, target: str) -> None:
    """Ensure the required swd_efr32mg21 / swd_efr32mg24 PEX module is active."""
    want_mod = f"swd_{target}"
    rpc = prov.Rpc(host, port=port)
    try:
        caps = rpc.call("swd.ctl", {"action": "caps"})
        if caps.get("ok") and caps.get("result", {}).get("target") == target:
            return
        # Stop any other competing SWD / RL78 module before loading target module
        for other in ("swd_efr32mg21", "swd_efr32mg24", "swd_rp2040", "swd_rp2350",
                      "swd_samd21", "rl78_tool0"):
            if other != want_mod:
                rpc.call("pex.stop", {"name": other})
                rpc.call("pex.unload", {"name": other})
        r_load = rpc.call("pex.load", {"name": want_mod})
        r_start = rpc.call("pex.start", {"name": want_mod})
        if not r_start.get("ok"):
            raise RuntimeError(
                f"failed to start {want_mod} on {host}: load={r_load} start={r_start}"
            )
    finally:
        rpc.close()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("host", help="BTGW IP address or mDNS hostname (e.g. 10.0.0.102 or btgw-swdtest.local)")
    ap.add_argument("firmware_dir", help="Path to directory containing EFR32 firmware (.hex/.s37/.bin) and optional keys/config")

    # Packaging options (forwarded to convert_efr32_zip_to_tar.py)
    ap.add_argument("--target", choices=("efr32mg21", "efr32mg24"),
                    help="Override target family (auto-detected from provision.py by default)")
    ap.add_argument("--fw-only", action="store_true",
                    help="Flash firmware + reset only (omit OTP keys, OTP config, and lock steps)")
    ap.add_argument("--insecure", action="store_true",
                    help="Use unsigned combined image and omit OTP/lock steps")
    ap.add_argument("--no-lock", action="store_true",
                    help="Do not lock SWD debug port at the end of provisioning")
    ap.add_argument("--no-secure-debug", action="store_true",
                    help="Omit dci_enable_secure_debug step")
    ap.add_argument("--disable-device-erase", action="store_true",
                    help="Also burn IRREVERSIBLE dci_disable_device_erase")
    ap.add_argument("--erase-first", action="store_true",
                    help="Prepend dci_erase_device before flashing (for locked chips)")
    ap.add_argument("--erase-chip", action="store_true",
                    help="Use MSC mass erase (ERASEMAIN0) instead of per-sector erase")
    ap.add_argument("--otp-on-error", choices=("continue", "halt"), default="continue",
                    help="Error policy for OTP/lock DCI steps (default: continue)")
    ap.add_argument("--tamper-words",
                    help="Override 5 comma-separated tamper words (cfg[1..5])")
    ap.add_argument("--no-reset", action="store_true", help="Omit target reset step")
    ap.add_argument("--no-verify", action="store_true", help="Skip DCI readback verification")

    # Streaming / SWD connection options
    ap.add_argument("--port", type=int, default=80, help="BTGW HTTP/WS port (default: 80)")
    ap.add_argument("--driver", choices=("pio", "gpio"), default="pio", help="SWD PHY driver (default: pio)")
    ap.add_argument("--swclk", type=int, default=21, help="SWDCLK GPIO pin (default: 21)")
    ap.add_argument("--swdio", type=int, default=20, help="SWDIO GPIO pin (default: 20)")
    ap.add_argument("--freq-khz", type=int, default=4000, help="SWD clock kHz (default: 4000)")
    ap.add_argument("--chunk-bytes", type=int, default=512, help="Stream chunk size in bytes (default: 512)")
    ap.add_argument("--no-flasher-stub", action="store_true", help="Disable SRAM flasher/CRC32 stubs")
    ap.add_argument("--command-key",
                    help="Optional ECDSA P-256 command private key (.pem) to unlock Secure Debug before streaming")

    # Diagnostics
    ap.add_argument("--keep-tar", help="Optional path to copy the generated temporary .tar archive")
    ap.add_argument("--dry-run", action="store_true",
                    help="Build the temporary .tar and print manifest.json without connecting to BTGW")

    a = ap.parse_args(argv)

    fw_dir = Path(a.firmware_dir).expanduser().resolve()
    if not fw_dir.exists():
        sys.exit(f"error: directory does not exist: {fw_dir}")
    if not fw_dir.is_dir():
        sys.exit(f"error: expected a directory (not a file/zip): {fw_dir}")

    target = a.target or converter._detect_target(fw_dir)

    with tempfile.TemporaryDirectory(prefix="efr32_stream_") as td:
        tmp_tar = Path(td) / f"{fw_dir.name}_{target}.tar"

        conv_args = argparse.Namespace(
            out=str(tmp_tar),
            target=target,
            fw_only=a.fw_only,
            insecure=a.insecure,
            erase_first=a.erase_first,
            erase_chip=a.erase_chip,
            otp_on_error=a.otp_on_error,
            tamper_words=a.tamper_words,
            no_secure_debug=a.no_secure_debug,
            disable_device_erase=a.disable_device_erase,
            no_lock=a.no_lock,
            no_reset=a.no_reset,
            no_verify=a.no_verify,
            print_manifest=a.dry_run,
        )

        rc = converter.convert_package(fw_dir, conv_args)
        if rc != 0:
            return rc

        if a.keep_tar:
            dest = Path(a.keep_tar).expanduser()
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(tmp_tar, dest)
            print(f"Saved copy of .tar -> {dest}")

        if a.dry_run:
            print("\nDry run complete (temporary .tar discarded; BTGW untouched).")
            return 0

        print(f"\nEnsuring swd_{target} is active on {a.host}...")
        _ensure_swd_module(a.host, a.port, target)

        if a.command_key:
            print(f"\nUnlocking Secure Debug on {a.host} using {a.command_key}...")
            urc = secdbg.main([
                "--host", a.host,
                "--port", str(a.port),
                "--target", target,
                "--driver", a.driver,
                "--swclk", str(a.swclk),
                "--swdio", str(a.swdio),
                "--freq-khz", str(min(a.freq_khz, 1000)),
                "unlock",
                "--command-key", str(Path(a.command_key).expanduser()),
            ])
            if urc != 0:
                return urc

        print(f"\nStreaming {tmp_tar.name} to {a.host} (RAM-only, zero BTGW flash writes)...")
        prov_argv = [
            "--host", a.host,
            "--port", str(a.port),
            "--tar", str(tmp_tar),
            "--mode", "stream",
            "--driver", a.driver,
            "--swclk", str(a.swclk),
            "--swdio", str(a.swdio),
            "--freq-khz", str(a.freq_khz),
            "--chunk-bytes", str(a.chunk_bytes),
        ]
        if a.no_flasher_stub:
            prov_argv.append("--no-flasher-stub")

        return prov.main(prov_argv)


if __name__ == "__main__":
    raise SystemExit(main())
