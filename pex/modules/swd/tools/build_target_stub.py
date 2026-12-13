#!/usr/bin/env python3
"""Compile target_lfs_stub_src.c + LittleFS into a standalone Thumb-1 header blob."""
import os
import struct
import subprocess
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../../.."))
SRC = os.path.join(ROOT, "pex/modules/swd/src/targets/target_lfs_stub_src.c")
LFS_C = os.path.join(ROOT, "src/fs/littlefs/lfs.c")
LFS_UTIL_C = os.path.join(ROOT, "src/fs/littlefs/lfs_util.c")
OUT_H = os.path.join(ROOT, "pex/modules/swd/src/targets/cm_lfs_stub_blob.h")

LD_SCRIPT = """ENTRY(stub_entry)
SECTIONS {
    . = 0x20002000;
    .text : ALIGN(4) {
        KEEP(*(.text.hdr))
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    }
    .data : ALIGN(4) {
        *(.data*)
        . = ALIGN(4);
    }
    .bss (NOLOAD) : ALIGN(4) {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    }
}
"""

def main() -> None:
    with tempfile.TemporaryDirectory() as td:
        ld_path = os.path.join(td, "stub.ld")
        elf_path = os.path.join(td, "stub.elf")
        bin_path = os.path.join(td, "stub.bin")
        open(ld_path, "w").write(LD_SCRIPT)

        objs = []
        for idx, cpath in enumerate((SRC, LFS_C, LFS_UTIL_C)):
            obj = os.path.join(td, f"o{idx}.o")
            subprocess.check_call([
                "arm-none-eabi-gcc", "-mcpu=cortex-m0plus", "-mthumb",
                "-Os", "-ffreestanding", "-fno-builtin", "-fno-common",
                "-DLFS_NO_MALLOC", "-DLFS_NO_ASSERT", "-DLFS_NO_DEBUG",
                "-DLFS_NO_WARN", "-DLFS_NO_ERROR", "-DLFS_NAME_MAX=64",
                "-I", os.path.join(ROOT, "src/fs/littlefs"),
                "-I", os.path.join(ROOT, "pex/modules/swd/src/targets"),
                "-c", cpath, "-o", obj,
            ])
            objs.append(obj)

        subprocess.check_call([
            "arm-none-eabi-gcc", "-mcpu=cortex-m0plus", "-mthumb",
            "-nostdlib", "-Wl,--gc-sections", "-T", ld_path,
            *objs, "-lgcc", "-o", elf_path,
        ])
        subprocess.check_call([
            "arm-none-eabi-objcopy", "-O", "binary", elf_path, bin_path,
        ])
        print(subprocess.check_output(["arm-none-eabi-size", elf_path], text=True).strip())

        blob = open(bin_path, "rb").read()
        while len(blob) % 4:
            blob += b"\x00"
        words = struct.unpack(f"<{len(blob)//4}I", blob)
        hdr = struct.unpack_from("<4I", blob, 0)
        print(f"blob={len(blob)} B ({len(words)} words) hdr magic=0x{hdr[0]:08x} entry=0x{hdr[1]:08x} bss=0x{hdr[2]:08x}..0x{hdr[3]:08x}")

        lines = [
            "#ifndef CM_LFS_STUB_BLOB_H",
            "#define CM_LFS_STUB_BLOB_H",
            "#include <stdint.h>",
            f"#define CM_LFS_STUB_ENTRY_ADDR 0x{hdr[1]:08x}u",
            f"#define CM_LFS_STUB_BSS_END    0x{hdr[3]:08x}u",
            f"static const uint32_t k_cm_lfs_stub[{len(words)}] = {{",
        ]
        for i in range(0, len(words), 8):
            lines.append("    " + ", ".join(f"0x{w:08x}u" for w in words[i:i+8]) + ",")
        lines += ["};", "#endif", ""]
        open(OUT_H, "w").write("\n".join(lines))
        print(f"wrote {OUT_H}")

if __name__ == "__main__":
    main()
