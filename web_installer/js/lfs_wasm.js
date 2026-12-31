/**
 * In-Browser LittleFS WebAssembly Wrapper for Factory Provisioning Config Injection.
 *
 * Loads `wasm/lfs.wasm` (compiled from tools/lfs_wasm_shim.c + src/fs/littlefs/lfs.c)
 * when available, mounts an existing LittleFS partition image backed by an in-memory
 * NOR-flash emulation buffer, injects `cfg/*.json` files, and returns the updated
 * LittleFS binary ready for UF2 or ESP32 merged-binary patching.
 */

export const DEFAULT_LFS_WASM_URL = './wasm/lfs.wasm';

const textEnc = new TextEncoder();

function toU8(data) {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return textEnc.encode(String(data ?? ''));
}

/**
 * Probe whether `wasm/lfs.wasm` is hosted and reachable in this deployment.
 * Returns `false` cleanly (never throws) when unavailable.
 */
export async function isLfsWasmAvailable({
  wasmUrl = DEFAULT_LFS_WASM_URL,
  wasmBytes = null,
  fetchImpl = null,
} = {}) {
  if (wasmBytes && toU8(wasmBytes).length >= 8) return true;
  if (typeof WebAssembly === 'undefined') return false;
  const doFetch = fetchImpl || globalThis.fetch?.bind(globalThis);
  if (!doFetch) return false;
  try {
    const resp = await doFetch(wasmUrl, { method: 'HEAD' });
    if (resp.ok) return true;
    // Some static servers reject HEAD; fall back to GET check
    if (resp.status === 405) {
      const g = await doFetch(wasmUrl);
      return !!g.ok;
    }
    return false;
  } catch {
    return false;
  }
}

/**
 * Instantiate the LittleFS WASM module bound to a mutable NOR-flash Uint8Array.
 *
 * @param {{
 *   image?: Uint8Array,
 *   blockSize?: number,
 *   wasmUrl?: string,
 *   wasmBytes?: Uint8Array|ArrayBuffer,
 *   fetchImpl?: Function,
 * }} opts
 */
export async function loadLfsWasm({
  image = null,
  blockSize = 4096,
  wasmUrl = DEFAULT_LFS_WASM_URL,
  wasmBytes = null,
  fetchImpl = null,
} = {}) {
  if (typeof WebAssembly === 'undefined') {
    const e = new Error('WebAssembly is not supported in this runtime');
    e.code = 'WASM_UNAVAILABLE';
    throw e;
  }

  let binary;
  if (wasmBytes) {
    binary = toU8(wasmBytes);
  } else {
    const doFetch = fetchImpl || globalThis.fetch?.bind(globalThis);
    if (!doFetch) {
      const e = new Error('fetch is unavailable to load lfs.wasm');
      e.code = 'WASM_UNAVAILABLE';
      throw e;
    }
    let resp;
    try {
      resp = await doFetch(wasmUrl);
    } catch (err) {
      const e = new Error(`Failed to fetch ${wasmUrl}: ${err?.message || err}`);
      e.code = 'WASM_UNAVAILABLE';
      throw e;
    }
    if (!resp.ok) {
      const e = new Error(`LittleFS WASM module not available at ${wasmUrl} (HTTP ${resp.status})`);
      e.code = 'WASM_UNAVAILABLE';
      throw e;
    }
    binary = new Uint8Array(await resp.arrayBuffer());
  }

  const state = {
    image: image ? new Uint8Array(image) : new Uint8Array(0),
    blockSize: Number(blockSize) || 4096,
    memory: null,
  };

  const imports = {
    env: {
      bd_read(block, off, bufPtr, size) {
        const base = block * state.blockSize + off;
        if (base < 0 || base + size > state.image.length) return -5; // LFS_ERR_IO
        const mem = new Uint8Array(state.memory.buffer);
        mem.set(state.image.subarray(base, base + size), bufPtr);
        return 0;
      },
      bd_prog(block, off, bufPtr, size) {
        const base = block * state.blockSize + off;
        if (base < 0 || base + size > state.image.length) return -5;
        const mem = new Uint8Array(state.memory.buffer);
        for (let i = 0; i < size; i++) {
          state.image[base + i] &= mem[bufPtr + i];
        }
        return 0;
      },
      bd_erase(block) {
        const base = block * state.blockSize;
        if (base < 0 || base + state.blockSize > state.image.length) return -5;
        state.image.fill(0xff, base, base + state.blockSize);
        return 0;
      },
    },
  };

  const { instance } = await WebAssembly.instantiate(binary, imports);
  state.memory = instance.exports.memory;

  return {
    exports: instance.exports,
    state,
    setImage(buf, blkSize = state.blockSize) {
      state.image = new Uint8Array(buf);
      state.blockSize = Number(blkSize) || 4096;
    },
    getImage() {
      return state.image;
    },
  };
}

/**
 * Inject `files` (`[{ path, bytes }]`) into a LittleFS partition image using
 * the LittleFS WASM shim, returning a new patched `Uint8Array`.
 */
export async function injectFilesIntoLfs(lfsBytes, files, geometry = {}) {
  const src = toU8(lfsBytes);
  const blockSize = Number(geometry.blockSize) || 4096;
  const readSize = Number(geometry.readSize) || 256;
  const progSize = Number(geometry.progSize) || 256;
  const blockCycles = Number(geometry.blockCycles) || 500;
  const formatIfNeeded = !!geometry.formatIfNeeded;

  if (src.length === 0 || (src.length % blockSize) !== 0) {
    throw new Error(`LittleFS image length (${src.length}) must be a positive multiple of blockSize (${blockSize})`);
  }
  const blockCount = src.length / blockSize;

  const wasm = geometry.wasmInstance
    ? geometry.wasmInstance
    : await loadLfsWasm({
        image: src,
        blockSize,
        wasmUrl: geometry.wasmUrl || DEFAULT_LFS_WASM_URL,
        wasmBytes: geometry.wasmBytes || null,
        fetchImpl: geometry.fetchImpl || null,
      });

  if (geometry.wasmInstance && typeof wasm.setImage === 'function') {
    wasm.setImage(src, blockSize);
  }

  const ex = wasm.exports;
  const mrc = ex.lfs_shim_mount(blockSize, blockCount, readSize, progSize, blockCycles, formatIfNeeded ? 1 : 0);
  if (mrc !== 0) {
    throw new Error(`LittleFS mount failed (lfs error ${mrc})`);
  }

  try {
    const xferPtr = ex.lfs_shim_buf();
    const xferCap = ex.lfs_shim_buf_size();
    const mem = new Uint8Array(ex.memory.buffer);

    for (const f of files || []) {
      const pathBytes = textEnc.encode(String(f.path || '').replace(/^\/+/, ''));
      const dataBytes = toU8(f.bytes ?? f.data ?? '');
      const pathSlot = pathBytes.length + 1;
      if (pathSlot + dataBytes.length > xferCap) {
        throw new Error(`File "${f.path}" (${dataBytes.length} B) exceeds WASM transfer buffer (${xferCap} B)`);
      }
      mem.set(pathBytes, xferPtr);
      mem[xferPtr + pathBytes.length] = 0;
      const dataPtr = xferPtr + pathSlot;
      mem.set(dataBytes, dataPtr);

      const wrc = ex.lfs_shim_write_file(xferPtr, dataPtr, dataBytes.length);
      if (wrc !== 0) {
        throw new Error(`LittleFS write failed for "${f.path}" (lfs error ${wrc})`);
      }
    }
  } finally {
    ex.lfs_shim_unmount();
  }

  return new Uint8Array(wasm.getImage());
}
