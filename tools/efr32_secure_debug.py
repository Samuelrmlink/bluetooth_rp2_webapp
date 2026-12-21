#!/usr/bin/env python3
"""EFR32 Series 2 Secure Debug Unlock & DCI CLI (AN1190 / AN1303).

Communicates with a BTGW board over USB CDC-NCM (192.168.8.1) or Wi-Fi/LAN,
reads the target EFR32's Security Engine status, serial, and 16-byte challenge
via DCI (AP #1), signs the 156-byte Access Certificate + 64-byte Challenge
Response locally on the host using OpenSSL (private keys NEVER leave the PC),
and sends `swd.dci open_debug` to non-destructively unlock AHB-AP debug access.

Usage examples:
  # Inspect Security Engine status, lock state, challenge, and keys:
  python3 tools/efr32_secure_debug.py --host 192.168.8.1 status

  # Non-destructively unlock debug using the ECDSA P-256 command private key:
  python3 tools/efr32_secure_debug.py --host 192.168.8.1 unlock \\
      --command-key /path/to/command_key.pem

  # Unlock using a pre-signed Simplicity Commander access_certificate.bin:
  python3 tools/efr32_secure_debug.py --host 192.168.8.1 unlock \\
      --cert access_certificate.bin --cert-key cert_key.pem

  # Generate a 156-byte signed Access Certificate offline:
  python3 tools/efr32_secure_debug.py gencert \\
      --serial 0000000000000000540f57fffec9d9ae \\
      --command-key /path/to/command_key.pem --out access_certificate.bin

  # Rotate (invalidate) the chip's active challenge nonce:
  python3 tools/efr32_secure_debug.py --host 192.168.8.1 roll
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wsapi  # noqa: E402

ACCESS_CERT_MAGIC = 0xE5ECCE01
CMD_OPEN_DEBUG = 0xFD010001
DEFAULT_UNLOCK_BITS = 0x0000003E  # DAP + NS/S invasive & non-invasive

SE_STATUS_NAMES = {
    0x0000: "OK",
    0x0001: "INVALID_COMMAND",
    0x0002: "AUTHORIZATION_ERROR",
    0x0003: "INVALID_SIGNATURE",
    0x0004: "BUS_ERROR",
    0x0005: "INTERNAL_ERROR",
    0x0006: "CRYPTO_ERROR",
    0x0007: "INVALID_PARAMETER",
    0x0009: "SECUREBOOT_ERROR",
    0x000A: "SELFTEST_ERROR",
    0x000B: "NOT_INITIALIZED",
    0x00FF: "ABORT",
}


# ---- ECDSA P-256 helpers using system `openssl` (stdlib only) ---------------
def _der_sig_to_raw64(der: bytes) -> bytes:
    """Convert ASN.1 DER ECDSA signature SEQUENCE { INT r, INT s } -> 64B r||s."""
    if len(der) < 8 or der[0] != 0x30:
        raise ValueError("invalid DER ECDSA signature")
    i = 2 if der[1] < 0x80 else 2 + (der[1] & 0x7F)
    out = bytearray()
    for _ in range(2):
        if der[i] != 0x02:
            raise ValueError("expected ASN.1 INTEGER in ECDSA signature")
        n = der[i + 1]
        v = der[i + 2 : i + 2 + n].lstrip(b"\x00")
        i += 2 + n
        if len(v) > 32:
            raise ValueError(f"ECDSA coordinate too long ({len(v)} B)")
        out.extend(v.rjust(32, b"\x00"))
    return bytes(out)


def extract_p256_pubkey_raw64(pem_path: Path, is_public: bool = False) -> bytes:
    """Extract raw 64-byte uncompressed P-256 X||Y public key from a PEM key file."""
    cmd = ["openssl", "pkey", "-in", str(pem_path), "-pubout", "-outform", "DER"]
    if is_public:
        cmd.insert(2, "-pubin")
    der = subprocess.check_output(cmd, stderr=subprocess.PIPE)
    # SubjectPublicKeyInfo for secp256r1 ends with BIT STRING: 03 42 00 04 <64B X||Y>
    marker = b"\x03\x42\x00\x04"
    idx = der.rfind(marker)
    if idx < 0 or idx + 4 + 64 != len(der):
        raise ValueError(f"{pem_path}: not an uncompressed NIST P-256 (prime256v1) key")
    return der[idx + 4 : idx + 68]


def sign_p256_sha256_raw64(privkey_pem: Path, message: bytes) -> bytes:
    """Compute ECDSA-P256-SHA256 over `message`, returning raw 64-byte r||s."""
    digest = hashlib.sha256(message).digest()
    with tempfile.NamedTemporaryFile(suffix=".sha256", delete=False) as tf:
        tf.write(digest)
        tpath = tf.name
    try:
        der = subprocess.check_output(
            [
                "openssl", "pkeyutl", "-sign",
                "-inkey", str(privkey_pem),
                "-in", tpath,
                "-pkeyopt", "digest:sha256",
            ],
            stderr=subprocess.PIPE,
        )
    finally:
        os.unlink(tpath)
    return _der_sig_to_raw64(der)


def build_access_certificate(
    serial16: bytes,
    cert_pubkey64: bytes,
    command_privkey_pem: Path,
    authorizations: int = DEFAULT_UNLOCK_BITS,
    tamper_authorizations: int = 0,
) -> bytes:
    """Build and sign a 156-byte Silicon Labs Series 2 Access Certificate (AN1190)."""
    if len(serial16) != 16:
        raise ValueError(f"serial must be 16 bytes, got {len(serial16)}")
    if len(cert_pubkey64) != 64:
        raise ValueError(f"cert_pubkey must be 64 bytes, got {len(cert_pubkey64)}")
    body = (
        struct.pack("<III", ACCESS_CERT_MAGIC, authorizations & 0xFFFFFFFF, tamper_authorizations & 0xFFFFFFFF)
        + serial16
        + cert_pubkey64
    )
    assert len(body) == 92
    sig = sign_p256_sha256_raw64(command_privkey_pem, body)
    cert = body + sig
    assert len(cert) == 156
    return cert


def build_challenge_signature(
    challenge16: bytes,
    cert_privkey_pem: Path,
    unlock_bits: int = DEFAULT_UNLOCK_BITS,
    cmd_word: int = CMD_OPEN_DEBUG,
) -> bytes:
    """Sign the 24-byte Secure Debug challenge payload (command || unlock_bits || challenge)."""
    if len(challenge16) != 16:
        raise ValueError(f"challenge must be 16 bytes, got {len(challenge16)}")
    msg = struct.pack("<II", cmd_word & 0xFFFFFFFF, unlock_bits & 0xFFFFFFFF) + challenge16
    assert len(msg) == 24
    return sign_p256_sha256_raw64(cert_privkey_pem, msg)


# ---- BTGW WebSocket helpers -------------------------------------------------
class BtgwClient:
    def __init__(self, host: str, timeout: float = 15.0):
        self.ws = wsapi.WS(host, timeout=timeout)
        self.seq = 0

    def close(self) -> None:
        self.ws.close()

    def call(self, op: str, params: dict | None = None, timeout: float = 15.0) -> dict:
        self.seq += 1
        rid = self.seq
        self.ws.send({"id": rid, "op": op, "params": params or {}})
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw = self.ws.recv(timeout=max(0.2, deadline - time.monotonic()))
            if raw is None:
                continue
            j = json.loads(raw)
            if j.get("id") == rid:
                return j
        raise TimeoutError(f"timeout waiting for {op}")

    def connect_swd(self, target: str, driver: str, swclk: int | None, swdio: int | None,
                    swdio_in: int | None, nreset: int | None, freq_khz: int) -> dict:
        backend = f"swd_{target}" if not target.startswith("swd_") else target
        p: dict = {"action": "connect", "driver": driver, "freq_khz": freq_khz}
        if swclk is not None:
            p["swclk"] = swclk
        if swdio is not None:
            p["swdio"] = swdio
        if swdio_in is not None:
            p["swdio_in"] = swdio_in
        if nreset is not None:
            p["nreset"] = nreset
        # Ensure mcu_commander or the target swd module is running
        r = self.call("mcu.target", {**p, "backend": backend})
        if not r.get("ok") and r.get("error", {}).get("code") == "unknown_op":
            # Fallback to direct swd.ctl if mcu_commander isn't running
            self.call("pex.load", {"name": backend})
            self.call("pex.start", {"name": backend})
            r = self.call("swd.ctl", p)
        if not r.get("ok"):
            raise RuntimeError(f"SWD connect failed: {r}")
        return r["result"]

    def read_devinfo(self) -> dict[str, str]:
        addrs = [0x0FE08000, 0x0FE08004, 0x0FE08008, 0x0FE0800C, 0x0FE08040, 0x0FE08044, 0x0FE08048, 0x0FE0804C, 0xE000ED00]
        regs: dict[int, int] = {}
        for a in addrs:
            r = self.call("swd.mem", {"action": "read32", "addr": a})
            if r.get("ok"):
                regs[a] = int(r["result"]["val"])
        if not regs:
            return {}
        info = regs.get(0x0FE08000, 0)
        part = regs.get(0x0FE08004, 0)
        msize = regs.get(0x0FE0800C, 0)
        eui48l, eui48h = regs.get(0x0FE08040, 0), regs.get(0x0FE08044, 0)
        eui64l, eui64h = regs.get(0x0FE08048, 0), regs.get(0x0FE0804C, 0)
        b48 = [
            (eui48h >> 8) & 0xFF, eui48h & 0xFF,
            (eui48l >> 24) & 0xFF, (eui48l >> 16) & 0xFF,
            (eui48l >> 8) & 0xFF, eui48l & 0xFF,
        ]
        out = {
            "INFO": f"0x{info:08x} (prod_rev={(info >> 16) & 0xFF})",
            "PART": f"0x{part:08x} (family_num={(part >> 18) & 0x3F}, device_num={part & 0xFFFF})",
            "MSIZE": f"0x{msize:08x} (flash={msize & 0xFFFF} KiB, sram={(msize >> 16) & 0xFFFF} KiB)",
            "EUI64": f"{eui64h:08x}{eui64l:08x}",
            "EUI48": ":".join(f"{b:02X}" for b in b48),
        }
        if 0xE000ED00 in regs:
            out["CPUID"] = f"0x{regs[0xE000ED00]:08x}"
        return out


def cmd_gencert(a: argparse.Namespace) -> int:
    serial = bytes.fromhex(a.serial.replace(":", "").replace(" ", ""))
    if len(serial) == 8:
        serial = b"\x00" * 8 + serial
    if len(serial) != 16:
        sys.exit(f"error: --serial must be 16 bytes (32 hex chars) or 8-byte EUI-64, got {len(serial)} B")

    cmd_key = Path(a.command_key)
    if a.cert_pubkey:
        cert_pub = extract_p256_pubkey_raw64(Path(a.cert_pubkey), is_public=True)
    elif a.cert_key:
        cert_pub = extract_p256_pubkey_raw64(Path(a.cert_key), is_public=False)
    else:
        cert_pub = extract_p256_pubkey_raw64(cmd_key, is_public=False)

    unlock_bits = int(a.unlock_bits, 0)
    tamper_bits = int(a.tamper_bits, 0)
    cert = build_access_certificate(serial, cert_pub, cmd_key, unlock_bits, tamper_bits)
    out = Path(a.out)
    out.write_bytes(cert)
    print(f"Wrote signed Access Certificate ({len(cert)} B) -> {out}")
    print(f"  serial:         {serial.hex()}")
    print(f"  authorizations: 0x{unlock_bits:08x}")
    print(f"  cert_pubkey:    {cert_pub.hex()[:32]}...{cert_pub.hex()[-16:]}")
    return 0


def cmd_status(a: argparse.Namespace) -> int:
    c = BtgwClient(a.host)
    try:
        conn = c.connect_swd(a.target, a.driver, a.swclk, a.swdio, a.swdio_in, a.nreset, a.freq_khz)
        print(f"Target: {conn.get('target')}  DPIDR=0x{conn.get('dpidr', 0):08x}  locked={conn.get('locked')}")
        for label, params in (
            ("se_status",        {"action": "se_status"}),
            ("se_serial",        {"action": "se_serial"}),
            ("get_challenge",    {"action": "get_challenge"}),
            ("read_otp_config",  {"action": "read_otp_config"}),
            ("pubkey(sign)",     {"action": "read_pubkey", "slot": "sign"}),
            ("pubkey(command)",  {"action": "read_pubkey", "slot": "command"}),
        ):
            r = c.call("swd.dci", params)
            print(f"  {label:16s}: {json.dumps(r.get('result') if r.get('ok') else r.get('error'))}")
        if not conn.get("locked"):
            print("DEVINFO:")
            for k, v in c.read_devinfo().items():
                print(f"  {k:8s}: {v}")
        if not a.keep_connected:
            c.call("swd.ctl", {"action": "disconnect"})
        return 0
    finally:
        c.close()


def cmd_roll(a: argparse.Namespace) -> int:
    c = BtgwClient(a.host)
    try:
        c.connect_swd(a.target, a.driver, a.swclk, a.swdio, a.freq_khz)
        r = c.call("swd.dci", {"action": "roll_challenge"})
        if not r.get("ok"):
            print(f"roll_challenge failed: {r.get('error')}", file=sys.stderr)
            return 1
        print(f"Rolled challenge: {r['result']['challenge_hex']}")
        if not a.keep_connected:
            c.call("swd.ctl", {"action": "disconnect"})
        return 0
    finally:
        c.close()


def cmd_unlock(a: argparse.Namespace) -> int:
    unlock_bits = int(a.unlock_bits, 0) | (1 << 1)
    tamper_bits = int(a.tamper_bits, 0)

    if not a.command_key and not (a.cert and a.cert_key):
        sys.exit("error: supply --command-key <cmd_privkey.pem> (or --cert <access_cert.bin> --cert-key <cert_privkey.pem>)")

    c = BtgwClient(a.host)
    try:
        conn = c.connect_swd(a.target, a.driver, a.swclk, a.swdio, a.swdio_in, a.nreset, a.freq_khz)
        print(f"Connected: {conn.get('target')}  DPIDR=0x{conn.get('dpidr', 0):08x}  locked={conn.get('locked')}")

        st_r = c.call("swd.dci", {"action": "se_status"})
        if not st_r.get("ok"):
            raise RuntimeError(f"se_status failed: {st_r}")
        st = st_r["result"]
        print(
            f"SE FW {st.get('se_fw')}  secure_debug_enabled={st.get('secure_debug_enabled')}  "
            f"debug_lock_active={st.get('debug_lock_active')}"
        )
        if st.get("secure_debug_enabled") is False:
            raise RuntimeError("Target does not have Secure Debug enabled in SE status")

        ser_r = c.call("swd.dci", {"action": "se_serial"})
        chal_r = c.call("swd.dci", {"action": "get_challenge"})
        pub_r = c.call("swd.dci", {"action": "read_pubkey", "slot": "command"})
        for name, res in (("se_serial", ser_r), ("get_challenge", chal_r), ("read_pubkey(command)", pub_r)):
            if not res.get("ok"):
                raise RuntimeError(f"DCI {name} failed: {res}")

        serial16 = bytes.fromhex(ser_r["result"]["serial_hex"])
        challenge16 = bytes.fromhex(chal_r["result"]["challenge_hex"])
        otp_cmd_pub64 = bytes.fromhex(pub_r["result"]["hex"])
        print(f"  serial:    {serial16.hex()}")
        print(f"  challenge: {challenge16.hex()}")

        if a.cert:
            cert = Path(a.cert).read_bytes()
            if len(cert) != 156:
                raise ValueError(f"{a.cert}: expected 156-byte Access Certificate, got {len(cert)} B")
            cert_priv = Path(a.cert_key)
        else:
            cmd_priv = Path(a.command_key)
            derived_cmd_pub64 = extract_p256_pubkey_raw64(cmd_priv, is_public=False)
            if derived_cmd_pub64 != otp_cmd_pub64:
                raise RuntimeError(
                    "Command private key DOES NOT match chip's OTP command public key!\n"
                    f"  chip OTP: {otp_cmd_pub64.hex()}\n"
                    f"  PEM file: {derived_cmd_pub64.hex()}"
                )
            print("  Verified --command-key matches chip OTP command pubkey!")
            cert_priv = Path(a.cert_key) if a.cert_key else cmd_priv
            cert_pub64 = extract_p256_pubkey_raw64(cert_priv, is_public=False)
            cert = build_access_certificate(serial16, cert_pub64, cmd_priv, unlock_bits, tamper_bits)
            if a.save_cert:
                Path(a.save_cert).write_bytes(cert)
                print(f"  Saved 156-byte Access Certificate -> {a.save_cert}")

        sig = build_challenge_signature(challenge16, cert_priv, unlock_bits)
        token = cert + sig
        assert len(token) == 220

        print(f"Sending DCI OPEN_DEBUG (unlock_bits=0x{unlock_bits:08x}, token={len(token)} B)...")
        od = c.call("swd.dci", {"action": "open_debug", "unlock_bits": unlock_bits, "token_hex": token.hex()})
        if not od.get("ok"):
            print(f"OPEN_DEBUG failed: {json.dumps(od.get('error'))}", file=sys.stderr)
            return 1

        res = od["result"]
        print(f"OPEN_DEBUG succeeded: {json.dumps(res)}")
        if res.get("unlocked"):
            print("\nUnlocked DEVINFO:")
            for k, v in c.read_devinfo().items():
                print(f"  {k:8s}: {v}")

        if a.roll_after:
            rr = c.call("swd.dci", {"action": "roll_challenge"})
            if rr.get("ok"):
                print(f"Rolled challenge after unlock: {rr['result']['challenge_hex']}")

        if a.boot_capture:
            bp: dict = {"action": "boot_capture", "poll_ms": a.poll_ms, "record": bool(a.record), "vol": a.vol}
            if a.rtt_addr:
                bp["addr"] = a.rtt_addr
            br = c.call("swd.rtt", bp)
            if not br.get("ok"):
                print(f"boot_capture failed: {json.dumps(br.get('error'))}", file=sys.stderr)
                return 1
            print(f"Boot RTT capture armed: {json.dumps(br['result'])}")
            a.keep_connected = True

        if not a.keep_connected:
            c.call("swd.ctl", {"action": "disconnect"})
        return 0
    finally:
        c.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="EFR32 Series 2 Secure Debug Unlock & DCI CLI (AN1190 / AN1303)")
    ap.add_argument("--host", default=os.environ.get("BTGW_HOST", "192.168.8.1"), help="BTGW IP/host (default 192.168.8.1 CDC-NCM)")
    ap.add_argument("--target", default="efr32mg21", choices=["efr32mg21", "efr32mg24"])
    ap.add_argument("--driver", default="auto", choices=["auto", "spi", "pio", "gpio"])
    ap.add_argument("--swclk", type=int, default=None)
    ap.add_argument("--swdio", type=int, default=None)
    ap.add_argument("--swdio-in", type=int, default=None)
    ap.add_argument("--nreset", type=int, default=None)
    ap.add_argument("--freq-khz", type=int, default=2000)
    ap.add_argument("--keep-connected", action="store_true", help="Leave SWD link connected after command finishes")

    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status", help="Read SE status, serial, challenge, OTP config, and pubkeys")
    sub.add_parser("roll", help="Roll (rotate) the chip's active 16-byte challenge nonce")

    p_un = sub.add_parser("unlock", help="Non-destructively open AHB-AP debug via DCI OPEN_DEBUG")
    p_un.add_argument("--command-key", help="ECDSA P-256 command private key PEM (signs Access Cert, and challenge if no --cert-key)")
    p_un.add_argument("--cert", help="Optional pre-signed 156-byte Access Certificate (.bin)")
    p_un.add_argument("--cert-key", help="Optional delegated certificate private key PEM (defaults to --command-key)")
    p_un.add_argument("--unlock-bits", default=f"0x{DEFAULT_UNLOCK_BITS:08x}", help="Debug unlock mask (default 0x0000003e)")
    p_un.add_argument("--tamper-bits", default="0x00000000", help="Tamper auth mask (default 0x00000000)")
    p_un.add_argument("--save-cert", help="Optionally save the generated 156-byte Access Certificate to a file")
    p_un.add_argument("--boot-capture", action="store_true", help="Reset-halt, arm RTT capture, and resume from boot (implies --keep-connected)")
    p_un.add_argument("--record", action="store_true", help="Start headless backend RTT logging on SD/LFS before boot")
    p_un.add_argument("--vol", default="auto", choices=["auto", "sd", "lfs"], help="Backend log storage volume")
    p_un.add_argument("--poll-ms", type=int, default=5, help="RTT poll interval in ms for --boot-capture")
    p_un.add_argument("--rtt-addr", default=None, help="Optional known _SEGGER_RTT address (e.g. 0x20001234)")
    p_un.add_argument("--roll-after", action="store_true", help="Roll challenge immediately after unlocking to prevent replay")

    p_gc = sub.add_parser("gencert", help="Generate a signed 156-byte Access Certificate offline")
    p_gc.add_argument("--serial", required=True, help="16-byte SE serial hex (or 8-byte EUI-64)")
    p_gc.add_argument("--command-key", required=True, help="ECDSA P-256 command private key PEM")
    p_gc.add_argument("--cert-pubkey", help="Optional delegated certificate public key PEM")
    p_gc.add_argument("--cert-key", help="Optional delegated certificate private key PEM (pubkey extracted)")
    p_gc.add_argument("--unlock-bits", default=f"0x{DEFAULT_UNLOCK_BITS:08x}")
    p_gc.add_argument("--tamper-bits", default="0x00000000")
    p_gc.add_argument("--out", required=True, help="Output path for 156-byte access_certificate.bin")

    a = ap.parse_args()
    if a.cmd == "gencert":
        return cmd_gencert(a)
    if a.cmd == "status":
        return cmd_status(a)
    if a.cmd == "roll":
        return cmd_roll(a)
    if a.cmd == "unlock":
        return cmd_unlock(a)
    return 2


if __name__ == "__main__":
    sys.exit(main())
