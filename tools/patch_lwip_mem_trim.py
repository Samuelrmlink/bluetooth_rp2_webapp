#!/usr/bin/env python3
"""Fix upstream lwIP 2.2.1 false-positive assertion in mem_trim() (src/core/mem.c).

In lwIP 2.2.1 (shipped in Pico SDK 2.3.x), mem_trim()'s `else if` branch
(when mem2 = ptr_to_mem(mem->next) has used != 0, which includes ram_end)
contains a copy-pasted assertion from the `if (mem2->used == 0)` branch:

    ptr2 = (mem_size_t)(ptr + SIZEOF_STRUCT_MEM + newsize);
    LWIP_ASSERT("invalid next ptr", mem->next != MEM_SIZE_ALIGNED);

When mem_malloc() allocates a near-fit block at the tail of ram_heap (within
SIZEOF_STRUCT_MEM + MIN_SIZE_ALIGNED of ram_end), it leaves mem->next ==
MEM_SIZE_ALIGNED and ram_end->used == 1. Shrinking that block later via
pbuf_realloc() -> mem_trim() (e.g. mdns_send_outpacket or tcp_split_unsent_seg)
legitimately enters this `else if` branch and immediately panics — even though
nine lines below, mem_trim() explicitly handles mem2->next == MEM_SIZE_ALIGNED!

Compare with mem_malloc() in the same file:
    ptr2 = (mem_size_t)(ptr + SIZEOF_STRUCT_MEM + size);
    LWIP_ASSERT("invalid next ptr", ptr2 != MEM_SIZE_ALIGNED);

This script patches a build-local copy of mem.c so the SDK tree stays untouched.
"""
import pathlib
import sys

OLD = (
    "    ptr2 = (mem_size_t)(ptr + SIZEOF_STRUCT_MEM + newsize);\n"
    '    LWIP_ASSERT("invalid next ptr", mem->next != MEM_SIZE_ALIGNED);'
)
NEW = (
    "    ptr2 = (mem_size_t)(ptr + SIZEOF_STRUCT_MEM + newsize);\n"
    '    LWIP_ASSERT("invalid next ptr", ptr2 != MEM_SIZE_ALIGNED);'
)
# Also verify the valid assertion in the `if (mem2->used == 0)` branch stays intact.
KEEP = (
    "    mem_size_t next;\n"
    '    LWIP_ASSERT("invalid next ptr", mem->next != MEM_SIZE_ALIGNED);'
)


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path/to/mem.c>")
    path = pathlib.Path(sys.argv[1])
    text = path.read_text()
    if NEW in text:
        return  # already patched (or fixed upstream in a newer Pico SDK)
    count = text.count(OLD)
    if count != 1:
        raise SystemExit(
            f"{path}: expected 1 occurrence of buggy mem_trim assert, found {count}"
        )
    if KEEP not in text:
        raise SystemExit(
            f"{path}: expected mem2->used==0 assert anchor not found"
        )
    text = text.replace(OLD, NEW, 1)
    path.write_text(text)


if __name__ == "__main__":
    main()
