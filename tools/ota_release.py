#!/usr/bin/env python3
"""Make an OTA release file: build/btgw.bin || 64-byte signature, or an MCUboot-wrapped
full image for unmodified nRF Connect / Device Manager (--mcuboot).

Usage:
  ota_release.py [image.bin] [--out btgw-<ver>.smp.bin]
  ota_release.py [image.bin] --mcuboot [--out btgw-<ver>.mcuboot.bin]

Use --mcuboot to create a standalone full image (no base image needed) that
unmodified nRF Connect / Device Manager can upload over BLE directly. Both
modes also save the canonical signed image in ~/.cache/btgw/releases/ so
future updates from this version can be delta-patched with tools/ota_delta.py.

Then, with `pipx install smpmgr` (any address: 192.168.8.1 over USB-NCM, the
LAN address, or 10.255.255.23 through WireGuard):

  smpmgr --ip <addr> --mtu 1200 image upload --format any <release>
  smpmgr --ip <addr> image state-read              # note the new slot's hash
  smpmgr --ip <addr> image state-write --hash <hash>   # arm the test boot
  smpmgr --ip <addr> os reset                      # flash-update boot
  ... the new image buys itself after a healthy start; check with
  smpmgr --ip <addr> image state-read              # confirmed: true

or in one go: smpmgr --ip <addr> --mtu 1200 upgrade <release>

Over a lossy link (WireGuard): tools/smp_upload.py --ip <addr> <release> instead
of `smpmgr image upload` -- smpmgr sends each UDP request once and gives up on
the first lost packet; smp_upload.py sends it again (1.234 over the tunnel:
1888 requests, 6 resent, 275 s), then the same state-write / reset / confirm.
"""
import pathlib, re, subprocess, sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ota_sign  # noqa: E402
import ota_delta  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent


def version_of(build_dir):
    vtxt = build_dir / "btgw_version.txt"
    if vtxt.exists():
        s = vtxt.read_text().strip()
        if s:
            return s
    cache = build_dir / "CMakeCache.txt"
    if cache.exists():
        txt = cache.read_text()
        for pat in (r"BTGW_VERSION_STR[^=]*=([^\s]+)", r"PROJECT_VER[^=]*=([^\s]+)"):
            m = re.search(pat, txt)
            if m and m.group(1):
                return m.group(1)
        m = re.search(r"BTGW_VERSION_MINOR[^=]*=(\d+)", txt)
        if m:
            return f"1.{m.group(1)}"
    return "unknown"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    image = pathlib.Path(args[0]) if args else ROOT / "build/btgw.bin"
    out = pathlib.Path(sys.argv[sys.argv.index("--out") + 1]) if "--out" in sys.argv else None
    mcuboot = "--mcuboot" in sys.argv
    data = image.read_bytes()
    digest, sig = ota_sign.sign(image)
    ver = ota_delta.extract_firmware_version(data) or version_of(image.parent)
    signed = data + sig
    if out is None:
        suffix = ".mcuboot.bin" if mcuboot else ".smp.bin"
        out = image.parent / f"btgw-{ver}{suffix}"
    if mcuboot:
        wrapped, tlv_sha = ota_delta.wrap_mcuboot(signed, ver)
        out.write_bytes(wrapped)
        print(f"{out}: {len(wrapped)} bytes (MCUboot v{ver}); tlv sha256 {tlv_sha.hex()}")
    else:
        out.write_bytes(signed)
        print(f"{out}: {len(data)} image bytes + 64 signature bytes; image sha256 {digest.hex()}")
    try:
        ota_delta.cache_release(signed, version=ver, label=out.name)
    except Exception as e:
        print(f"warning: could not cache release: {e}", file=sys.stderr)


if __name__ == "__main__":
    main()
