#!/usr/bin/env bash
# Build web_installer/wasm/lfs.wasm from tools/lfs_wasm_shim.c + src/fs/littlefs/lfs.c.
# Requires clang (with wasm32 target support) and wasm-ld (lld).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
OUT_DIR="${REPO_ROOT}/web_installer/wasm"
OUT_WASM="${OUT_DIR}/lfs.wasm"

if ! command -v clang >/dev/null 2>&1 || ! command -v wasm-ld >/dev/null 2>&1; then
  echo "build_lfs_wasm.sh: clang and wasm-ld are required to build web_installer/wasm/lfs.wasm." >&2
  echo "Install LLVM/clang + lld (e.g., apt install clang lld), then re-run this script." >&2
  exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

CFLAGS=(
  --target=wasm32
  -nostdlib
  -Os
  -fno-builtin
  -Wall -Wextra -Werror
  -I"${REPO_ROOT}/src/fs/littlefs"
  -DLFS_NO_MALLOC=1
  -DLFS_NO_ASSERT=1
  -DLFS_NO_DEBUG=1
  -DLFS_NO_WARN=1
  -DLFS_NO_ERROR=1
  -DLFS_NAME_MAX=64
)

clang "${CFLAGS[@]}" -c "${REPO_ROOT}/tools/lfs_wasm_shim.c" -o "${TMP_DIR}/lfs_wasm_shim.o"
clang "${CFLAGS[@]}" -c "${REPO_ROOT}/src/fs/littlefs/lfs.c" -o "${TMP_DIR}/lfs.o"
clang "${CFLAGS[@]}" -c "${REPO_ROOT}/src/fs/littlefs/lfs_util.c" -o "${TMP_DIR}/lfs_util.o"

mkdir -p "${OUT_DIR}"
wasm-ld \
  --no-entry \
  --export-dynamic \
  --allow-undefined \
  --strip-all \
  --initial-memory=262144 \
  --max-memory=262144 \
  -o "${OUT_WASM}" \
  "${TMP_DIR}/lfs_wasm_shim.o" \
  "${TMP_DIR}/lfs.o" \
  "${TMP_DIR}/lfs_util.o"

echo "Built ${OUT_WASM} ($(wc -c < "${OUT_WASM}") bytes)"
