#!/bin/bash
# Two static Pico W images (slot 0 and slot 1) plus the provision UF2.
# Does not copy anything to a board.
set -euo pipefail
cd "$(dirname "$0")/.."
export PICO_SDK_PATH="${PICO_SDK_PATH:-$HOME/.pico-sdk/sdk/2.3.0}"
export PICO_TOOLCHAIN_PATH="${PICO_TOOLCHAIN_PATH:-$HOME/.pico-sdk/toolchain/15_2_Rel1}"
unset PICO_PLATFORM
unset PICO_BOARD
if [[ -d build-picow/_deps ]]; then
    export PICOTOOL_FETCH_FROM_GIT_PATH="${PICOTOOL_FETCH_FROM_GIT_PATH:-$PWD/build-picow/_deps}"
fi
for n in 0 1; do
    cmake -S . -B "build-picow-slot${n}" -G Ninja \
        -DAPP_DEFCONFIG=configs/picow_defconfig \
        -DBTGW_RP2040_SLOT="${n}" \
        "$@"
    ninja -C "build-picow-slot${n}"
done
python3 tools/rp2040_pack.py \
    --boot build-picow-slot0/btgw_boot.bin \
    --slot0 build-picow-slot0/btgw.bin \
    --slot1 build-picow-slot1/btgw.bin \
    --out build-picow-slot0/btgw-provision.uf2
if ! cmp -s build-picow-slot0/btgw_boot.bin build-picow-slot1/btgw_boot.bin; then
    echo "bootloader binaries differ between the two slot builds" >&2
    exit 1
fi
SIZE="${PICO_TOOLCHAIN_PATH}/bin/arm-none-eabi-size"
if [[ -x "$SIZE" ]]; then
    "$SIZE" build-picow-slot0/btgw.elf build-picow-slot0/btgw_boot.elf build-picow-slot1/btgw.elf
fi
echo "provision UF2: build-picow-slot0/btgw-provision.uf2"
echo "slot1 SMP file (when the signing key exists): build-picow-slot1/btgw-slot1.smp.bin"
