#!/usr/bin/env python3
"""Pack a Pico W provision UF2: bootloader, slot 0, its trailer, the shared
CYW43439 blob, and the factory boot record.

Slot 1 is not in the UF2. It is the SMP upload (image || 64-byte signature)
when a signing key is available. A slot UF2 from the SDK is linked at the
slot address and does not replace the bootloader at the start of flash.

The map numbers come from src/ota/rp2040_map.h. The CRC is the nibble table
in src/ota/crc32.c.
"""
import hashlib
import pathlib
import re
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAP = ROOT / "src/ota/rp2040_map.h"
BLOB_H = pathlib.Path.home() / ".pico-sdk/sdk/2.3.0/lib/cyw43-driver/firmware/wb43439A0_7_95_49_00_combined.h"

UF2_MAGIC0 = 0x0A324655
UF2_MAGIC1 = 0x9E5D5157
UF2_FLAG_FAMILY = 0x00002000
UF2_MAGIC_END = 0x0AB16F30
UF2_FAMILY_RP2040 = 0xE48BFF56

_CRC_T = (
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
    0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
)


def crc32_update(crc, data):
    crc = (~crc) & 0xFFFFFFFF
    for b in data:
        crc ^= b
        crc = _CRC_T[crc & 15] ^ (crc >> 4)
        crc = _CRC_T[crc & 15] ^ (crc >> 4)
        crc &= 0xFFFFFFFF
    return (~crc) & 0xFFFFFFFF


def load_map():
    text = MAP.read_text()
    out = {}
    for name, hexv in re.findall(r"#define (RP2040_[A-Z0-9_]+) +\(?(0x[0-9A-Fa-f]+)u?", text):
        out[name] = int(hexv, 16)
    for name, dec in re.findall(r"#define (RP2040_[A-Z0-9_]+) +([0-9]+)u(?:\s|/|$)", text):
        out.setdefault(name, int(dec))
    for name, n in re.findall(r"#define (RP2040_(?:FS|PEX|BT)_BYTES) +\(([0-9]+)u \* 1024u\)", text):
        out[name] = int(n) * 1024
    need = ("RP2040_XIP_BASE", "RP2040_BOOT_CODE_BYTES", "RP2040_BOOT_STATE0",
            "RP2040_SLOT0_OFF", "RP2040_SLOT1_OFF", "RP2040_SLOT_BYTES",
            "RP2040_CYW43_OFF", "RP2040_CYW43_BLOB_LEN", "RP2040_FS_OFF",
            "RP2040_VER_MAGIC", "RP2040_TRAILER_MAGIC", "RP2040_TR_PRESENT",
            "RP2040_BOOT_MAGIC", "RP2040_PENDING_NONE", "RP2040_FS_BYTES",
            "RP2040_PEX_BYTES", "RP2040_BT_BYTES")
    missing = [n for n in need if n not in out]
    if missing:
        raise SystemExit("rp2040_map.h missing " + ", ".join(missing))
    out["RP2040_IMAGE_MAX"] = out["RP2040_SLOT_BYTES"] - 4096
    out["RP2040_TRAILER_SKIP"] = out["RP2040_IMAGE_MAX"]
    return out


def load_blob(path):
    text = path.read_text(errors="replace")
    start = text.find("{")
    end = text.rfind("};")
    if start < 0 or end < 0:
        raise SystemExit(f"no C array in {path}")
    nums = re.findall(r"0x([0-9A-Fa-f]{2})", text[start:end])
    return bytes(int(n, 16) for n in nums)


def find_version(image, magic):
    want = struct.pack("<I", magic)
    inv = struct.pack("<I", (~magic) & 0xFFFFFFFF)
    found = []
    for i in range(0, len(image) - 12, 4):
        if image[i:i + 4] == want and image[i + 4:i + 8] == inv:
            major, minor = struct.unpack_from("<HH", image, i + 8)
            found.append((major, minor))
    if len(found) != 1:
        raise SystemExit(f"version mark BRV2 count is {len(found)}, want 1")
    return found[0]


def format_version(major, minor):
    if major >= 256:
        return f"{major >> 8}.{major & 0xFF}.{minor}"
    return f"{major}.{minor}.0"


def seal_trailer(m, major, minor, image, digest):
    body = struct.pack("<IHHII", m["RP2040_TRAILER_MAGIC"], major, minor, len(image),
                       m["RP2040_TR_PRESENT"])
    body += digest + bytes(64)
    crc = crc32_update(0, body)
    raw = body + struct.pack("<I", crc)
    if len(raw) != 116:
        raise SystemExit(f"trailer is {len(raw)} bytes, want 116")
    return raw


def seal_state(m):
    body = struct.pack("<IIIII", m["RP2040_BOOT_MAGIC"], 1, 0, m["RP2040_PENDING_NONE"], 0)
    crc = crc32_update(0, body)
    raw = body + struct.pack("<I", crc)
    # The rest of the page is erased flash. The ROM UF2 writer erases the sector.
    return raw + b"\xff" * (256 - len(raw))


def vectors_ok(image, slot_off, xip):
    if len(image) < 0x108:
        return False
    sp, reset = struct.unpack_from("<II", image, 0x100)
    if sp < 0x20000000 or sp > 0x20042000 or (sp & 3):
        return False
    addr = reset & ~1
    base = xip + slot_off
    if (reset & 1) == 0:
        return False
    return base + 0x100 <= addr < base + len(image)


def uf2_pages(chunks):
    pages = []
    for addr, data in chunks:
        if addr & 255:
            raise SystemExit(f"UF2 address 0x{addr:08x} is not 256-byte aligned")
        for i in range(0, len(data), 256):
            piece = data[i:i + 256]
            if len(piece) < 256:
                piece = piece + b"\xff" * (256 - len(piece))
            pages.append((addr + i, piece))
    # Overlap: each page owns [addr, addr+256).
    spans = sorted(pages)
    for (a, _), (b, _) in zip(spans, spans[1:]):
        if a + 256 > b:
            raise SystemExit(f"UF2 pages overlap at 0x{a:08x} and 0x{b:08x}")
    blocks = []
    n = len(pages)
    for i, (addr, piece) in enumerate(pages):
        hdr = struct.pack("<IIIIIIII", UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY,
                          addr, 256, i, n, UF2_FAMILY_RP2040)
        block = hdr + piece + b"\x00" * (476 - 256) + struct.pack("<I", UF2_MAGIC_END)
        if len(block) != 512:
            raise SystemExit("UF2 block is not 512 bytes")
        blocks.append(block)
    return b"".join(blocks)


def self_check():
    got = crc32_update(0, b"123456789")
    if got != 0xCBF43926:
        raise SystemExit(f"crc self-check {got:08x}, want cbf43926")
    m = load_map()
    image_max = m["RP2040_IMAGE_MAX"]
    if image_max != m["RP2040_SLOT_BYTES"] - 4096:
        raise SystemExit("image max")
    end = (m["RP2040_FS_OFF"] + m["RP2040_FS_BYTES"] + m["RP2040_PEX_BYTES"] + m["RP2040_BT_BYTES"])
    if end != 0x200000:
        raise SystemExit(f"map ends at 0x{end:x}")
    tr = seal_trailer(m, 1, 2, b"\x00" * 0x200, bytes(32))
    if len(tr) != 116 or crc32_update(0, tr[:-4]) != struct.unpack_from("<I", tr, 112)[0]:
        raise SystemExit("trailer seal")
    print("rp2040_pack: self-check ok")


def main(argv):
    if argv[:1] == ["--self-check"]:
        self_check()
        return 0
    args = argv
    def take(flag):
        if flag not in args:
            raise SystemExit(f"missing {flag}")
        i = args.index(flag)
        return pathlib.Path(args[i + 1])
    boot_p = take("--boot")
    slot0_p = take("--slot0")
    out_p = take("--out")
    slot1_p = pathlib.Path(args[args.index("--slot1") + 1]) if "--slot1" in args else None
    blob_p = pathlib.Path(args[args.index("--blob") + 1]) if "--blob" in args else BLOB_H

    m = load_map()
    xip = m["RP2040_XIP_BASE"]
    boot = boot_p.read_bytes()
    slot0 = slot0_p.read_bytes()
    if not boot:
        raise SystemExit("bootloader bin is empty")
    if len(boot) > m["RP2040_BOOT_CODE_BYTES"]:
        raise SystemExit(f"bootloader is {len(boot)} bytes, cap is {m['RP2040_BOOT_CODE_BYTES']}")
    if len(slot0) > m["RP2040_IMAGE_MAX"]:
        raise SystemExit(f"slot0 is {len(slot0)} bytes, cap is {m['RP2040_IMAGE_MAX']}")
    if not vectors_ok(slot0, m["RP2040_SLOT0_OFF"], xip):
        raise SystemExit("slot0 reset vector is not inside slot 0")
    major, minor = find_version(slot0, m["RP2040_VER_MAGIC"])
    digest = hashlib.sha256(slot0).digest()
    trailer = seal_trailer(m, major, minor, slot0, digest)
    trailer_page = trailer + b"\xff" * (256 - len(trailer))
    blob = load_blob(blob_p)
    if len(blob) != m["RP2040_CYW43_BLOB_LEN"]:
        raise SystemExit(f"cyw43 blob is {len(blob)} bytes, map says {m['RP2040_CYW43_BLOB_LEN']}")
    state = seal_state(m)

    chunks = [
        (xip + 0, boot),
        (xip + m["RP2040_BOOT_STATE0"], state),
        (xip + m["RP2040_SLOT0_OFF"], slot0),
        (xip + m["RP2040_SLOT0_OFF"] + m["RP2040_TRAILER_SKIP"], trailer_page),
        (xip + m["RP2040_CYW43_OFF"], blob),
    ]
    # The padded last page of boot or slot0 must not cross into the next region.
    def end_of(data, base, limit):
        last = base + ((len(data) + 255) & ~255)
        if last > limit:
            raise SystemExit(f"padded image at 0x{base:08x} crosses 0x{limit:08x}")
    end_of(boot, xip, xip + m["RP2040_BOOT_CODE_BYTES"])
    end_of(slot0, xip + m["RP2040_SLOT0_OFF"], xip + m["RP2040_SLOT0_OFF"] + m["RP2040_IMAGE_MAX"])
    uf2 = uf2_pages(chunks)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(uf2)
    print(f"provision {out_p}: {len(uf2)} bytes, slot0 v{format_version(major, minor)} "
          f"image {len(slot0)} boot {len(boot)} blob {len(blob)}")
    print(f"  boot     0x{xip:08x}  {len(boot)} bytes")
    print(f"  state    0x{xip + m['RP2040_BOOT_STATE0']:08x}  active=0 pending=none")
    print(f"  slot0    0x{xip + m['RP2040_SLOT0_OFF']:08x}  {len(slot0)} bytes")
    print(f"  trailer  0x{xip + m['RP2040_SLOT0_OFF'] + m['RP2040_TRAILER_SKIP']:08x}")
    print(f"  cyw43    0x{xip + m['RP2040_CYW43_OFF']:08x}  {len(blob)} bytes")

    if slot1_p is not None:
        slot1 = slot1_p.read_bytes()
        if len(slot1) > m["RP2040_IMAGE_MAX"]:
            raise SystemExit(f"slot1 is {len(slot1)} bytes, cap is {m['RP2040_IMAGE_MAX']}")
        if not vectors_ok(slot1, m["RP2040_SLOT1_OFF"], xip):
            raise SystemExit("slot1 reset vector is not inside slot 1")
        if slot1 == slot0:
            raise SystemExit("slot0 and slot1 binaries are identical")
        smaj, smin = find_version(slot1, m["RP2040_VER_MAGIC"])
        smp = slot1_p.with_name("btgw-slot1.smp.bin")
        try:
            sys.path.insert(0, str(ROOT / "tools"))
            import ota_sign
            _digest, sig = ota_sign.sign(slot1_p)
            smp.write_bytes(slot1 + sig)
            print(f"smp      {smp}: {len(slot1)} image + 64 signature, v{format_version(smaj, smin)}")
        except Exception as exc:
            print(f"slot1 v{format_version(smaj, smin)} is {len(slot1)} bytes; SMP file not signed ({exc})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
