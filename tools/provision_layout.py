#!/usr/bin/env python3
"""Flash addresses for a one-time provision, taken from partitions.json.

The RP2350 flash window starts at 0x10000000. The partition table occupies
the unpartitioned bytes before Main A. The application is written at Main
A's start. The CYW43 blob is written at the partition whose family is
cyw43-firmware: the ROM and cyw43_arch_init() find it by that partition,
not by a fixed offset.

A literal 0x101C0000 is inside Main B once the slots are 1024 KB. Writing
the blob there leaves the real Wi-Fi partition empty, and the radio never
comes up.

Prints shell assignments on stdout. Diagnostics go to stderr.
"""
import json
import os
import sys

XIP_BASE = 0x10000000
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _size(v):
    s = str(v).strip()
    if s[-1:] in "Kk":
        return int(s[:-1], 0) * 1024
    return int(s, 0)


def addresses(path=None):
    """Return pt, pt_bytes, app, blob as XIP addresses (pt_bytes is a length)."""
    path = path or os.path.join(ROOT, "partitions.json")
    parts = json.load(open(path))["partitions"]
    mains = [p for p in parts if p.get("name") == "Main A"]
    blobs = [p for p in parts if "cyw43-firmware" in p.get("families", [])]
    if len(mains) != 1:
        raise ValueError("partitions.json needs exactly one Main A")
    if len(blobs) != 1:
        raise ValueError("partitions.json needs exactly one cyw43-firmware partition")
    main, blob = mains[0], blobs[0]
    if "start" not in main or "start" not in blob:
        raise ValueError("Main A and the cyw43-firmware partition need a start")
    a_off, a_size = _size(main["start"]), _size(main["size"])
    b = next((p for p in parts if p.get("name") == "Main B"), None)
    b_size = _size(b["size"]) if b and "size" in b else 0
    w_off = _size(blob["start"])
    if a_off < 4096 or a_off % 4096 or w_off % 4096:
        raise ValueError("Main A and the Wi-Fi partition must be sector aligned")
    slot_end = a_off + a_size + b_size
    if w_off < slot_end:
        raise ValueError(
            f"cyw43-firmware at {w_off:#x} sits inside a firmware slot "
            f"(slots cover {a_off:#x}..{slot_end:#x})")
    return {
        "pt": XIP_BASE,
        "pt_bytes": a_off,
        "app": XIP_BASE + a_off,
        "blob": XIP_BASE + w_off,
    }


def main():
    try:
        a = addresses()
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as e:
        print(f"provision_layout: {e}", file=sys.stderr)
        return 1
    print(f"PROV_PT=0x{a['pt']:x}")
    print(f"PROV_PT_BYTES=0x{a['pt_bytes']:x}")
    print(f"PROV_APP=0x{a['app']:x}")
    print(f"PROV_BLOB=0x{a['blob']:x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
