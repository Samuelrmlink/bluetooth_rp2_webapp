/**
 * UF2 Binary Image Parser & Flash Erase/Write Segment Planner.
 *
 * Supports RP2040, RP2350 (ARM-S, RISC-V, ARM-NS), Absolute, and Data family
 * blocks — including multi-segment BTGW provision UF2s containing partition
 * tables, slot A app firmware, and CYW43 wireless blobs.
 */

export const UF2_BLOCK_SIZE = 512;
export const UF2_MAGIC_START0 = 0x0a324655; // "UF2\n"
export const UF2_MAGIC_START1 = 0x9e5d5157;
export const UF2_MAGIC_END = 0x0ab16f30;

export const UF2_FLAG_NOT_MAIN_FLASH = 0x00000001;
export const UF2_FLAG_FAMILY_ID_PRESENT = 0x00002000;

export const UF2_FAMILY = {
  RP2040: 0xe48bff56,
  ABSOLUTE: 0xe48bff57,
  DATA: 0xe48bff58,
  RP2350_ARM_S: 0xe48bff59,
  RP2350_RISCV: 0xe48bff5a,
  RP2350_ARM_NS: 0xe48bff5b,
};

export const FAMILY_NAMES = {
  [UF2_FAMILY.RP2040]: 'RP2040',
  [UF2_FAMILY.ABSOLUTE]: 'ABSOLUTE',
  [UF2_FAMILY.DATA]: 'DATA',
  [UF2_FAMILY.RP2350_ARM_S]: 'RP2350-ARM-S',
  [UF2_FAMILY.RP2350_RISCV]: 'RP2350-RISC-V',
  [UF2_FAMILY.RP2350_ARM_NS]: 'RP2350-ARM-NS',
};

export const FLASH_SECTOR_SIZE = 4096;
export const FLASH_PAGE_SIZE = 256;

const TARGET_FAMILIES = {
  rp2040: new Set([UF2_FAMILY.RP2040, UF2_FAMILY.ABSOLUTE, UF2_FAMILY.DATA]),
  rp2350: new Set([
    UF2_FAMILY.RP2350_ARM_S,
    UF2_FAMILY.RP2350_RISCV,
    UF2_FAMILY.RP2350_ARM_NS,
    UF2_FAMILY.ABSOLUTE,
    UF2_FAMILY.DATA,
  ]),
};

/**
 * Parse a UF2 buffer into coalesced, sorted flash segments.
 *
 * @param {Uint8Array|ArrayBuffer} input
 * @param {{ targetMcu?: 'rp2040'|'rp2350'|null }} [opts]
 * @returns {{
 *   blocks: number,
 *   acceptedBlocks: number,
 *   skippedBlocks: number,
 *   families: number[],
 *   segments: Array<{ addr: number, data: Uint8Array }>,
 *   totalBytes: number,
 *   minAddr: number,
 *   maxAddr: number,
 * }}
 */
export function parseUf2(input, { targetMcu = null } = {}) {
  const bytes = input instanceof Uint8Array ? input : new Uint8Array(input);
  if (bytes.length === 0 || (bytes.length % UF2_BLOCK_SIZE) !== 0) {
    throw new Error(`Invalid UF2 length (${bytes.length} bytes; must be a non-zero multiple of 512)`);
  }

  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const blockCount = bytes.length / UF2_BLOCK_SIZE;
  const allowed = targetMcu ? TARGET_FAMILIES[targetMcu] || null : null;

  const familiesSeen = new Set();
  const rawChunks = [];
  let skippedBlocks = 0;

  for (let i = 0; i < blockCount; i++) {
    const off = i * UF2_BLOCK_SIZE;
    const m0 = dv.getUint32(off + 0, true);
    const m1 = dv.getUint32(off + 4, true);
    const mend = dv.getUint32(off + 508, true);
    if (m0 !== UF2_MAGIC_START0 || m1 !== UF2_MAGIC_START1 || mend !== UF2_MAGIC_END) {
      throw new Error(`Invalid UF2 magic at block ${i} (offset ${off})`);
    }

    const flags = dv.getUint32(off + 8, true);
    if (flags & UF2_FLAG_NOT_MAIN_FLASH) {
      skippedBlocks++;
      continue;
    }

    const targetAddr = dv.getUint32(off + 12, true);
    const payloadSize = dv.getUint32(off + 16, true);
    if (payloadSize > 476) {
      throw new Error(`Invalid UF2 payloadSize ${payloadSize} at block ${i}`);
    }

    const hasFamily = (flags & UF2_FLAG_FAMILY_ID_PRESENT) !== 0;
    const familyId = hasFamily ? dv.getUint32(off + 28, true) : 0;
    if (hasFamily) familiesSeen.add(familyId);

    if (allowed && hasFamily && !allowed.has(familyId)) {
      skippedBlocks++;
      continue;
    }

    if (payloadSize === 0) continue;
    rawChunks.push({
      addr: targetAddr >>> 0,
      data: bytes.subarray(off + 32, off + 32 + payloadSize),
    });
  }

  if (rawChunks.length === 0) {
    throw new Error(
      targetMcu
        ? `No flashable UF2 blocks matched target ${targetMcu.toUpperCase()} (families found: ${[...familiesSeen].map((f) => '0x' + f.toString(16)).join(', ') || 'none'})`
        : 'UF2 contains no flashable data blocks',
    );
  }

  // Sort by ascending flash address; if duplicate addresses exist, later block wins.
  rawChunks.sort((a, b) => a.addr - b.addr);

  // Coalesce contiguous chunks into segments.
  const segments = [];
  let curStart = rawChunks[0].addr;
  let curEnd = rawChunks[0].addr + rawChunks[0].data.length;
  let curParts = [rawChunks[0]];

  const flushSeg = () => {
    const out = new Uint8Array(curEnd - curStart);
    out.fill(0xff);
    for (const p of curParts) {
      out.set(p.data, p.addr - curStart);
    }
    segments.push({ addr: curStart >>> 0, data: out });
  };

  for (let i = 1; i < rawChunks.length; i++) {
    const c = rawChunks[i];
    if (c.addr <= curEnd) {
      curParts.push(c);
      curEnd = Math.max(curEnd, c.addr + c.data.length);
    } else {
      flushSeg();
      curStart = c.addr;
      curEnd = c.addr + c.data.length;
      curParts = [c];
    }
  }
  flushSeg();

  const totalBytes = segments.reduce((acc, s) => acc + s.data.length, 0);
  const minAddr = segments[0].addr;
  const maxAddr = segments[segments.length - 1].addr + segments[segments.length - 1].data.length;

  return {
    blocks: blockCount,
    acceptedBlocks: rawChunks.length,
    skippedBlocks,
    families: [...familiesSeen],
    segments,
    totalBytes,
    minAddr,
    maxAddr,
  };
}

/**
 * Plan 4 KB-aligned erase ranges and 256 B-aligned write operations for PICOBOOT.
 * Adjacent segments that share an erase sector are merged into one erase range
 * so we never erase a sector after writing part of it.
 */
export function planFlashOps(segments, { sectorSize = FLASH_SECTOR_SIZE, pageSize = FLASH_PAGE_SIZE } = {}) {
  if (!Array.isArray(segments) || segments.length === 0) {
    throw new Error('No flash segments to plan');
  }

  // 1. Align each write segment to 256-byte page boundaries (0xFF padded).
  const writes = [];
  for (const seg of segments) {
    const startAligned = Math.floor(seg.addr / pageSize) * pageSize;
    const endAligned = Math.ceil((seg.addr + seg.data.length) / pageSize) * pageSize;
    const len = endAligned - startAligned;
    const padded = new Uint8Array(len);
    padded.fill(0xff);
    padded.set(seg.data, seg.addr - startAligned);

    if (writes.length > 0) {
      const prev = writes[writes.length - 1];
      const prevEnd = prev.addr + prev.data.length;
      if (startAligned <= prevEnd) {
        const mergedEnd = Math.max(prevEnd, endAligned);
        const merged = new Uint8Array(mergedEnd - prev.addr);
        merged.fill(0xff);
        merged.set(prev.data, 0);
        merged.set(seg.data, seg.addr - prev.addr);
        prev.data = merged;
        continue;
      }
    }
    writes.push({ addr: startAligned >>> 0, data: padded });
  }

  // 2. Compute merged 4 KB-aligned erase ranges covering all writes.
  const erases = [];
  for (const w of writes) {
    const eStart = Math.floor(w.addr / sectorSize) * sectorSize;
    const eEnd = Math.ceil((w.addr + w.data.length) / sectorSize) * sectorSize;
    if (erases.length > 0) {
      const prev = erases[erases.length - 1];
      if (eStart <= prev.addr + prev.size) {
        const mergedEnd = Math.max(prev.addr + prev.size, eEnd);
        prev.size = (mergedEnd - prev.addr) >>> 0;
        continue;
      }
    }
    erases.push({ addr: eStart >>> 0, size: (eEnd - eStart) >>> 0 });
  }

  const totalWriteBytes = writes.reduce((acc, w) => acc + w.data.length, 0);
  const totalEraseBytes = erases.reduce((acc, e) => acc + e.size, 0);

  return { erases, writes, totalWriteBytes, totalEraseBytes };
}

/**
 * Extract a contiguous flash address range `[baseAddr, baseAddr + size)` from a
 * UF2 image into a `Uint8Array(size)` (unwritten bytes default to erased `0xFF`).
 */
export function extractAddressRange(uf2Bytes, baseAddr, size, familyId = null) {
  const bytes = uf2Bytes instanceof Uint8Array ? uf2Bytes : new Uint8Array(uf2Bytes);
  if (bytes.length === 0 || (bytes.length % UF2_BLOCK_SIZE) !== 0) {
    throw new Error(`Invalid UF2 length (${bytes.length} bytes; must be a non-zero multiple of 512)`);
  }
  const base = baseAddr >>> 0;
  const end = base + size;
  const out = new Uint8Array(size);
  out.fill(0xff);

  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const blockCount = bytes.length / UF2_BLOCK_SIZE;
  let foundBlocks = 0;
  let detectedFamily = familyId ?? 0;

  for (let i = 0; i < blockCount; i++) {
    const off = i * UF2_BLOCK_SIZE;
    if (
      dv.getUint32(off + 0, true) !== UF2_MAGIC_START0 ||
      dv.getUint32(off + 4, true) !== UF2_MAGIC_START1 ||
      dv.getUint32(off + 508, true) !== UF2_MAGIC_END
    ) {
      throw new Error(`Invalid UF2 magic at block ${i}`);
    }
    const flags = dv.getUint32(off + 8, true);
    if (flags & UF2_FLAG_NOT_MAIN_FLASH) continue;

    const hasFamily = (flags & UF2_FLAG_FAMILY_ID_PRESENT) !== 0;
    const blkFam = hasFamily ? dv.getUint32(off + 28, true) : 0;
    if (familyId != null && hasFamily && blkFam !== (familyId >>> 0)) continue;

    const targetAddr = dv.getUint32(off + 12, true) >>> 0;
    const payloadSize = dv.getUint32(off + 16, true);
    if (payloadSize === 0 || payloadSize > 476) continue;

    const blkEnd = targetAddr + payloadSize;
    if (blkEnd <= base || targetAddr >= end) continue;

    const copyStart = Math.max(base, targetAddr);
    const copyEnd = Math.min(end, blkEnd);
    const srcOff = off + 32 + (copyStart - targetAddr);
    out.set(bytes.subarray(srcOff, srcOff + (copyEnd - copyStart)), copyStart - base);
    foundBlocks++;
    if (!detectedFamily && blkFam) detectedFamily = blkFam;
  }

  return { data: out, foundBlocks, familyId: detectedFamily };
}

/**
 * Replace the LittleFS address range `[lfsBaseAddr, lfsBaseAddr + lfsBytes.length)`
 * inside a UF2 image with sparse non-0xFF 256-byte UF2 blocks and cleanly
 * renumbered `blockNo` / `numBlocks` across the entire image.
 */
export function patchUf2WithLfs(uf2Bytes, lfsBaseAddr, lfsBytes, familyId = UF2_FAMILY.ABSOLUTE) {
  const bytes = uf2Bytes instanceof Uint8Array ? uf2Bytes : new Uint8Array(uf2Bytes);
  const lfs = lfsBytes instanceof Uint8Array ? lfsBytes : new Uint8Array(lfsBytes);
  if (bytes.length === 0 || (bytes.length % UF2_BLOCK_SIZE) !== 0) {
    throw new Error(`Invalid UF2 length (${bytes.length} bytes; must be a non-zero multiple of 512)`);
  }
  const base = lfsBaseAddr >>> 0;
  const end = base + lfs.length;
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const blockCount = bytes.length / UF2_BLOCK_SIZE;

  const keptBlocks = [];
  for (let i = 0; i < blockCount; i++) {
    const off = i * UF2_BLOCK_SIZE;
    if (
      dv.getUint32(off + 0, true) !== UF2_MAGIC_START0 ||
      dv.getUint32(off + 4, true) !== UF2_MAGIC_START1 ||
      dv.getUint32(off + 508, true) !== UF2_MAGIC_END
    ) {
      throw new Error(`Invalid UF2 magic at block ${i}`);
    }
    const targetAddr = dv.getUint32(off + 12, true) >>> 0;
    const payloadSize = dv.getUint32(off + 16, true);
    const blkEnd = targetAddr + payloadSize;
    // Drop blocks overlapping the LittleFS partition region
    if (blkEnd > base && targetAddr < end) continue;
    keptBlocks.push({ addr: targetAddr, raw: bytes.slice(off, off + UF2_BLOCK_SIZE) });
  }

  // Emit sparse 256-byte UF2 blocks for all non-0xFF pages in lfsBytes
  const lfsBlocks = [];
  const fam = familyId >>> 0;
  for (let off = 0; off < lfs.length; off += FLASH_PAGE_SIZE) {
    const slice = lfs.subarray(off, Math.min(lfs.length, off + FLASH_PAGE_SIZE));
    let allFF = true;
    for (let k = 0; k < slice.length; k++) {
      if (slice[k] !== 0xff) {
        allFF = false;
        break;
      }
    }
    if (allFF) continue;

    const blk = new Uint8Array(UF2_BLOCK_SIZE);
    const bdv = new DataView(blk.buffer);
    const addr = (base + off) >>> 0;
    bdv.setUint32(0, UF2_MAGIC_START0, true);
    bdv.setUint32(4, UF2_MAGIC_START1, true);
    bdv.setUint32(8, fam ? UF2_FLAG_FAMILY_ID_PRESENT : 0, true);
    bdv.setUint32(12, addr, true);
    bdv.setUint32(16, FLASH_PAGE_SIZE, true);
    bdv.setUint32(28, fam, true);
    blk.fill(0xff, 32, 32 + FLASH_PAGE_SIZE);
    blk.set(slice, 32);
    bdv.setUint32(508, UF2_MAGIC_END, true);
    lfsBlocks.push({ addr, raw: blk });
  }

  const all = [...keptBlocks, ...lfsBlocks];
  all.sort((a, b) => a.addr - b.addr);

  const total = all.length;
  const out = new Uint8Array(total * UF2_BLOCK_SIZE);
  const odv = new DataView(out.buffer);
  for (let i = 0; i < total; i++) {
    const off = i * UF2_BLOCK_SIZE;
    out.set(all[i].raw, off);
    odv.setUint32(off + 20, i, true);
    odv.setUint32(off + 24, total, true);
  }
  return out;
}

/**
 * Helper to synthesize a valid UF2 buffer from [{ addr, data, familyId? }] (useful for tests).
 */
export function buildUf2(segments, { defaultFamilyId = UF2_FAMILY.ABSOLUTE, blockPayloadSize = 256 } = {}) {
  const blocks = [];
  for (const seg of segments) {
    const data = seg.data instanceof Uint8Array ? seg.data : new Uint8Array(seg.data);
    const familyId = seg.familyId !== undefined ? seg.familyId : defaultFamilyId;
    for (let off = 0; off < data.length; off += blockPayloadSize) {
      const slice = data.subarray(off, Math.min(data.length, off + blockPayloadSize));
      blocks.push({ addr: (seg.addr + off) >>> 0, slice, familyId });
    }
  }
  const out = new Uint8Array(blocks.length * UF2_BLOCK_SIZE);
  const dv = new DataView(out.buffer);
  for (let i = 0; i < blocks.length; i++) {
    const b = blocks[i];
    const base = i * UF2_BLOCK_SIZE;
    dv.setUint32(base + 0, UF2_MAGIC_START0, true);
    dv.setUint32(base + 4, UF2_MAGIC_START1, true);
    dv.setUint32(base + 8, b.familyId ? UF2_FLAG_FAMILY_ID_PRESENT : 0, true);
    dv.setUint32(base + 12, b.addr >>> 0, true);
    dv.setUint32(base + 16, b.slice.length, true);
    dv.setUint32(base + 20, i, true);
    dv.setUint32(base + 24, blocks.length, true);
    dv.setUint32(base + 28, b.familyId >>> 0, true);
    out.set(b.slice, base + 32);
    dv.setUint32(base + 508, UF2_MAGIC_END, true);
  }
  return out;
}
