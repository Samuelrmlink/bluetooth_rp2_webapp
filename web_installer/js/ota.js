/**
 * BTGW-OTA v1 (`.ota.tar` / `.ota.mcuboot.bin`) Package Inspector, Composer,
 * Mode-C Multi-Stage Splitter, and Transport-Agnostic Live OTA Runner.
 *
 * Implements docs/OTA_PACKAGE_SPEC.md Sections 2, 4, 5, 6, 7, 8, and 10.
 */

import { encodeTar, parseTar, isUstarTar } from './tar.js';
import { hexOf } from './cbor.js';
import {
  isMcubootEnvelope,
  wrapMcubootEnvelope,
  unwrapMcubootEnvelope,
  RpcSmpAdapter,
  SmpClient,
} from './smp.js';

export const OTA_SCHEMA = 'btgw.ota.v1';
export const OTA_MAX_MANIFEST_BYTES = 8192;
export const OTA_MANIFEST_SIG_BYTES = 64;
export const OTA_MAX_STEPS = 32;
export const OTA_MAX_PKG_ID_LEN = 48;
export const LFS_BLOCK_SIZE = 4096;

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

const PKG_ID_RE = /^[A-Za-z0-9._-]{1,48}$/;

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

function toU8(data) {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return textEnc.encode(String(data ?? ''));
}

export async function sha256Hex(bytes) {
  const u8 = toU8(bytes);
  const digest = await crypto.subtle.digest('SHA-256', u8);
  return hexOf(new Uint8Array(digest));
}

/**
 * Canonical BTGW-OTA v1 member ordering rank (Spec Section 2.1):
 *   0: manifest.json
 *   1: manifest.sig
 *   2: cfg/*
 *   3: assets/*
 *   4: pex/*
 *   5: coproc/*
 *   6: fw/*
 */
export function memberRank(path) {
  const p = String(path || '');
  if (p === 'manifest.json') return 0;
  if (p === 'manifest.sig') return 1;
  if (p.startsWith('cfg/')) return 2;
  if (p.startsWith('assets/')) return 3;
  if (p.startsWith('pex/')) return 4;
  if (p.startsWith('coproc/')) return 5;
  if (p.startsWith('fw/')) return 6;
  return -1;
}

function lfsAllocBytes(size) {
  const n = Number(size) || 0;
  if (n <= 0) return LFS_BLOCK_SIZE;
  return Math.ceil(n / LFS_BLOCK_SIZE) * LFS_BLOCK_SIZE;
}

/**
 * Compute Mode-B LittleFS free-space headroom required to stage & apply `steps`
 * (matches tools/ota_pack.py compute_min_lfs_free_bytes).
 */
export function computeMinLfsFreeBytes(steps) {
  let staged = 0;
  let peakTmp = 0;
  let touchesLfs = false;
  const list = Array.isArray(steps) ? steps : [];
  for (const st of list) {
    const op = st?.op;
    const sz = Number(st?.size || 0);
    if (op === 'cfg_put') {
      touchesLfs = true;
      staged += 2 * lfsAllocBytes(sz);
    } else if (op === 'file_put') {
      touchesLfs = true;
      staged += lfsAllocBytes(sz);
      peakTmp = Math.max(peakTmp, lfsAllocBytes(sz));
    } else if (op === 'file_delta') {
      touchesLfs = true;
      staged += lfsAllocBytes(sz);
      const targetSz = Number(st?.target_size ?? sz);
      peakTmp = Math.max(peakTmp, lfsAllocBytes(targetSz));
    } else if (op === 'pex_install' || op === 'coproc_flash') {
      touchesLfs = true;
      staged += lfsAllocBytes(sz);
    } else if (op === 'file_delete' || op === 'pex_uninstall') {
      touchesLfs = true;
    }
  }
  if (!touchesLfs) {
    return list.some((s) => s?.op === 'fw_flash') ? LFS_BLOCK_SIZE : 0;
  }
  return staged + peakTmp + 2 * LFS_BLOCK_SIZE;
}

export function computeMinSdFreeBytes(tarSize) {
  return Math.ceil(tarSize / LFS_BLOCK_SIZE) * LFS_BLOCK_SIZE + 65536;
}

function sanitizeStepId(prefix, rel, used) {
  let base = `${prefix}-${rel}`.replace(/[^A-Za-z0-9._-]+/g, '-').replace(/^-+|-+$/g, '').slice(0, 40);
  if (!base) base = prefix;
  let cand = base;
  let n = 2;
  while (used.has(cand)) {
    const suffix = `-${n++}`;
    cand = base.slice(0, 44 - suffix.length) + suffix;
  }
  used.add(cand);
  return cand;
}

export function makePkgId(board = 'btgw', version = '0.0.0', dateStr = null) {
  const d = dateStr || new Date().toISOString().slice(0, 10).replace(/-/g, '');
  const b = String(board || 'btgw').replace(/[^A-Za-z0-9._-]+/g, '-').replace(/^-+|-+$/g, '') || 'btgw';
  const v = String(version || '0.0.0').replace(/[^A-Za-z0-9._-]+/g, '-').replace(/^-+|-+$/g, '') || '0.0.0';
  return `${d}-${b}-${v}`.slice(0, OTA_MAX_PKG_ID_LEN);
}

// ---- Package Inspector ----

/**
 * Inspect & verify a raw `.ota.tar` or MCUboot-wrapped `.ota.mcuboot.bin` package.
 *
 * Returns:
 *   { ok, format, mcuboot, manifest, signature, signed, members, shaOk, errors, tarBytes }
 */
export async function inspectOtaPackage(bytes) {
  const u8 = toU8(bytes);
  const errors = [];
  let format = 'unknown';
  let mcuboot = null;
  let tarBytes = null;

  if (isMcubootEnvelope(u8)) {
    format = 'mcuboot';
    try {
      const unwrapped = await unwrapMcubootEnvelope(u8);
      mcuboot = {
        version: unwrapped.version,
        versionTuple: unwrapped.versionTuple,
        sha256: unwrapped.sha256,
        sha256Hex: unwrapped.sha256Hex,
        envelopeSize: unwrapped.envelopeSize,
        payloadSize: unwrapped.payload.length,
      };
      tarBytes = unwrapped.payload;
      if (!isUstarTar(tarBytes)) {
        errors.push('MCUboot envelope payload is not a valid POSIX ustar .ota.tar archive');
        return { ok: false, format, mcuboot, manifest: null, signature: null, signed: false, members: [], shaOk: false, errors, tarBytes: null };
      }
    } catch (e) {
      errors.push(`MCUboot envelope error: ${e?.message || e}`);
      return { ok: false, format, mcuboot: null, manifest: null, signature: null, signed: false, members: [], shaOk: false, errors, tarBytes: null };
    }
  } else if (isUstarTar(u8)) {
    format = 'tar';
    tarBytes = u8;
  } else {
    errors.push('File is neither a POSIX ustar .ota.tar nor a valid .ota.mcuboot.bin envelope');
    return { ok: false, format, mcuboot: null, manifest: null, signature: null, signed: false, members: [], shaOk: false, errors, tarBytes: null };
  }

  let parsed;
  try {
    parsed = parseTar(tarBytes, { maxFileBytes: 16 * 1024 * 1024 });
  } catch (e) {
    errors.push(`TAR parse error: ${e?.message || e}`);
    return { ok: false, format, mcuboot, manifest: null, signature: null, signed: false, members: [], shaOk: false, errors, tarBytes };
  }

  if (!parsed.files.length) {
    errors.push('Archive contains no files');
    return { ok: false, format, mcuboot, manifest: null, signature: null, signed: false, members: [], shaOk: false, errors, tarBytes };
  }

  // Compute SHA-256 of every member & verify canonical ordering
  const members = [];
  const byPath = new Map();
  let lastRank = -1;

  for (let i = 0; i < parsed.files.length; i++) {
    const f = parsed.files[i];
    const sha256 = await sha256Hex(f.data);
    const entry = { path: f.path, size: f.data.length, sha256, data: f.data };
    members.push(entry);

    if (byPath.has(f.path)) {
      errors.push(`Duplicate tar member: ${f.path}`);
    } else {
      byPath.set(f.path, entry);
    }

    const r = memberRank(f.path);
    if (r < 0) {
      errors.push(`Member outside canonical BTGW-OTA namespaces: ${f.path}`);
    } else {
      if (r < lastRank) {
        errors.push(`Non-canonical tar member order: "${f.path}" (rank ${r}) follows rank ${lastRank}`);
      }
      if (f.path === 'manifest.sig' && i !== 1) {
        errors.push(`manifest.sig must be member index 1, got index ${i}`);
      }
      lastRank = r;
    }
  }

  // Validate manifest.json
  let manifest = null;
  if (parsed.files[0].path !== 'manifest.json') {
    errors.push(`First tar member must be "manifest.json", got "${parsed.files[0].path}"`);
  }
  const mfEntry = byPath.get('manifest.json');
  if (mfEntry) {
    if (mfEntry.size > OTA_MAX_MANIFEST_BYTES) {
      errors.push(`manifest.json (${mfEntry.size} B) exceeds ${OTA_MAX_MANIFEST_BYTES}-byte limit`);
    }
    try {
      const obj = JSON.parse(textDec.decode(mfEntry.data));
      if (!obj || typeof obj !== 'object' || Array.isArray(obj)) {
        errors.push('manifest.json root must be a JSON object');
      } else {
        manifest = obj;
      }
    } catch (e) {
      errors.push(`Invalid JSON in manifest.json: ${e?.message || e}`);
    }
  }

  // Signature check (presence & length)
  const sigEntry = byPath.get('manifest.sig') || null;
  const signature = sigEntry ? sigEntry.data : null;
  if (sigEntry && sigEntry.size !== OTA_MANIFEST_SIG_BYTES) {
    errors.push(`manifest.sig must be ${OTA_MANIFEST_SIG_BYTES} bytes, got ${sigEntry.size}`);
  }

  // Validate manifest fields & per-member SHA-256
  let shaOk = true;
  if (manifest) {
    const schemaOk = manifest.schema === OTA_SCHEMA || manifest.schema === 1;
    if (!schemaOk) {
      errors.push(`Unsupported manifest schema: ${JSON.stringify(manifest.schema)} (expected "${OTA_SCHEMA}")`);
    }
    if (typeof manifest.pkg_id !== 'string' || !PKG_ID_RE.test(manifest.pkg_id)) {
      errors.push(`Invalid manifest pkg_id: ${JSON.stringify(manifest.pkg_id)}`);
    }
    if (typeof manifest.version !== 'string' || !manifest.version.trim()) {
      errors.push('Manifest missing non-empty version');
    }
    if (!Array.isArray(manifest.steps)) {
      errors.push('Manifest "steps" must be an array');
    } else {
      if (manifest.steps.length > OTA_MAX_STEPS) {
        errors.push(`Manifest has ${manifest.steps.length} steps (max ${OTA_MAX_STEPS})`);
      }
      const referenced = new Set();
      for (const st of manifest.steps) {
        if (!st || typeof st !== 'object') {
          errors.push('Invalid step entry in manifest');
          continue;
        }
        if (st.file) {
          referenced.add(st.file);
          const m = byPath.get(st.file);
          if (!m) {
            shaOk = false;
            errors.push(`Step "${st.id || st.op}": missing tar member "${st.file}"`);
            continue;
          }
          if (typeof st.size === 'number' && m.size !== st.size) {
            shaOk = false;
            errors.push(`Step "${st.id || st.file}": size mismatch (manifest=${st.size}, tar=${m.size})`);
          }
          if (typeof st.sha256 === 'string' && st.sha256.trim()) {
            if (m.sha256.toLowerCase() !== st.sha256.trim().toLowerCase()) {
              shaOk = false;
              errors.push(`Step "${st.id || st.file}": SHA-256 mismatch for "${st.file}"`);
            }
          }
        }
      }
      for (const m of members) {
        if (m.path === 'manifest.json' || m.path === 'manifest.sig') continue;
        if (!referenced.has(m.path)) {
          errors.push(`Unreferenced orphan tar member: "${m.path}"`);
        }
      }
    }
  } else {
    shaOk = false;
  }

  return {
    ok: errors.length === 0 && shaOk,
    format,
    mcuboot,
    manifest,
    signature,
    signed: !!signature && signature.length === OTA_MANIFEST_SIG_BYTES,
    members,
    shaOk,
    errors,
    tarBytes,
  };
}

// ---- Package Composer ----

function normalizeArcPath(prefix, rawPath) {
  const clean = String(rawPath || '').replace(/^\/+/, '');
  if (!clean) throw new Error(`Empty member path for ${prefix}`);
  return clean.startsWith(`${prefix}/`) ? clean : `${prefix}/${clean}`;
}

async function assembleCanonicalTar(manifest, payloads, { signature = null, mtime = 0 } = {}) {
  const steps = Array.isArray(manifest.steps) ? manifest.steps : [];
  if (steps.length > OTA_MAX_STEPS) {
    throw new Error(`Package has ${steps.length} steps, exceeding OTA_MAX_STEPS (${OTA_MAX_STEPS})`);
  }

  // Canonical payload ordering
  const orderedPaths = [];
  const seen = new Set();
  for (const st of steps) {
    if (st.file && !seen.has(st.file)) {
      if (!payloads.has(st.file)) {
        throw new Error(`Missing payload bytes for step "${st.id}": "${st.file}"`);
      }
      seen.add(st.file);
      orderedPaths.push(st.file);
    }
  }
  orderedPaths.sort((a, b) => memberRank(a) - memberRank(b));

  manifest.staging = {
    prefer: manifest.staging?.prefer || 'sd',
    allow_streaming: manifest.staging?.allow_streaming !== false,
    min_lfs_free_bytes: computeMinLfsFreeBytes(steps),
    min_sd_free_bytes: 0,
  };

  // 2-pass size convergence for staging.min_sd_free_bytes
  let tarBytes = new Uint8Array(0);
  let prevSd = -1;
  for (let pass = 0; pass < 4; pass++) {
    if (prevSd < 0) {
      let est = 4096;
      for (const p of orderedPaths) {
        const len = payloads.get(p).length;
        est += 512 + Math.ceil(len / 512) * 512;
      }
      manifest.staging.min_sd_free_bytes = computeMinSdFreeBytes(est);
    } else {
      manifest.staging.min_sd_free_bytes = computeMinSdFreeBytes(tarBytes.length);
    }

    let manifestJson = JSON.stringify(manifest, null, 2) + '\n';
    let manifestBytes = textEnc.encode(manifestJson);
    if (manifestBytes.length > OTA_MAX_MANIFEST_BYTES) {
      manifestJson = JSON.stringify(manifest) + '\n';
      manifestBytes = textEnc.encode(manifestJson);
    }
    if (manifestBytes.length > OTA_MAX_MANIFEST_BYTES) {
      throw new Error(`manifest.json is ${manifestBytes.length} bytes, exceeding ${OTA_MAX_MANIFEST_BYTES}-byte limit`);
    }

    const entries = [{ name: 'manifest.json', data: manifestBytes }];
    if (signature) {
      const sigU8 = toU8(signature);
      if (sigU8.length !== OTA_MANIFEST_SIG_BYTES) {
        throw new Error(`manifest.sig must be ${OTA_MANIFEST_SIG_BYTES} bytes`);
      }
      entries.push({ name: 'manifest.sig', data: sigU8 });
    }
    for (const p of orderedPaths) {
      entries.push({ name: p, data: payloads.get(p) });
    }
    tarBytes = encodeTar(entries, mtime);
    const curSd = computeMinSdFreeBytes(tarBytes.length);
    if (curSd === manifest.staging.min_sd_free_bytes) break;
    prevSd = curSd;
  }

  return {
    tarBytes,
    manifest,
    pkgId: manifest.pkg_id,
    minLfsFreeBytes: manifest.staging.min_lfs_free_bytes,
    minSdFreeBytes: manifest.staging.min_sd_free_bytes,
    unsigned: !signature,
  };
}

/**
 * Assemble a canonical-ordered POSIX ustar `.ota.tar` with `manifest.json`
 * (including per-member SHA-256, `min_lfs_free_bytes`, steps, and `tbyb` policy).
 */
export async function composeOtaTar({
  target = {},
  version = '0.0.0',
  pkgId = null,
  cfgFiles = [],
  assets = [],
  deletes = [],
  pex = [],
  pexUninstalls = [],
  coproc = null,
  fw = null,
  tbyb = null,
  staging = null,
  stageChain = null,
  signature = null,
  allowUnsigned = false,
  mtime = 0,
} = {}) {
  const steps = [];
  const payloads = new Map();
  const usedIds = new Set();

  const cleanTarget = {};
  if (target?.board) cleanTarget.board = String(target.board);
  if (target?.arch) cleanTarget.arch = String(target.arch);
  if (target?.pex_arch || target?.pexArch) cleanTarget.pex_arch = String(target.pex_arch || target.pexArch);
  if (target?.min_fw_version) cleanTarget.min_fw_version = String(target.min_fw_version);
  if (target?.base_fw_sha256) cleanTarget.base_fw_sha256 = String(target.base_fw_sha256);

  // 1. Config files -> cfg/*
  for (const c of cfgFiles || []) {
    const data = toU8(c.bytes ?? c.data ?? '');
    const arc = normalizeArcPath('cfg', c.path);
    const dst = arc;
    const sha = await sha256Hex(data);
    payloads.set(arc, data);
    steps.push({
      id: c.id || sanitizeStepId('cfg', arc.slice(4), usedIds),
      phase: c.phase || 'pre_reboot',
      op: 'cfg_put',
      file: arc,
      dst,
      encoding: c.encoding || 'raw',
      size: data.length,
      sha256: sha,
      backup: c.backup !== false,
      ...(c.optional ? { optional: true } : {}),
    });
  }

  // 2. Assets -> assets/*
  for (const a of assets || []) {
    const data = toU8(a.bytes ?? a.data ?? '');
    const rawDst = String(a.dst || a.path || '').replace(/^\/+/, '');
    const dst = rawDst.startsWith('assets/') ? rawDst.slice(7) : rawDst;
    const arc = normalizeArcPath('assets', a.file || a.path || dst);
    const sha = await sha256Hex(data);
    const isDelta = a.encoding === 'btgd' || a.op === 'file_delta';
    payloads.set(arc, data);
    const step = {
      id: a.id || sanitizeStepId(isDelta ? 'delta' : 'asset', dst, usedIds),
      phase: a.phase || 'post_confirm',
      op: isDelta ? 'file_delta' : 'file_put',
      file: arc,
      dst,
      encoding: isDelta ? 'btgd' : 'raw',
      size: data.length,
      sha256: sha,
    };
    if (isDelta) {
      if (a.base_sha256) step.base_sha256 = a.base_sha256;
      if (a.target_sha256) step.target_sha256 = a.target_sha256;
      if (a.target_size != null) step.target_size = Number(a.target_size);
    }
    steps.push(step);
  }

  // 3. File deletes
  for (const delDst of deletes || []) {
    const dst = String(delDst || '').replace(/^\/+/, '');
    if (!dst) continue;
    steps.push({
      id: sanitizeStepId('del', dst, usedIds),
      phase: 'post_confirm',
      op: 'file_delete',
      dst,
      optional: true,
    });
  }

  // 4. PEX modules -> pex/*
  for (const p of pex || []) {
    const data = toU8(p.bytes ?? p.data ?? '');
    const fileName = p.file || p.path || `${p.name || 'mod'}.${cleanTarget.pex_arch || 'm33'}.pex`;
    const arc = normalizeArcPath('pex', fileName);
    const sha = await sha256Hex(data);
    const enc = p.encoding || (arc.endsWith('.btgd') ? 'btgd' : 'raw');
    payloads.set(arc, data);
    const step = {
      id: p.id || sanitizeStepId('pex', p.name || arc.slice(4), usedIds),
      phase: 'post_confirm',
      op: 'pex_install',
      file: arc,
      name: p.name || arc.slice(4).split('.')[0],
      encoding: enc,
      size: data.length,
      sha256: sha,
      ...(p.start_after !== undefined ? { start_after: !!p.start_after } : {}),
      ...(p.autostart !== undefined ? { autostart: !!p.autostart } : {}),
    };
    if (enc === 'btgd') {
      if (p.base_sha256) step.base_sha256 = p.base_sha256;
      if (p.target_sha256) step.target_sha256 = p.target_sha256;
      if (p.target_size != null) step.target_size = Number(p.target_size);
    }
    steps.push(step);
  }

  for (const modName of pexUninstalls || []) {
    if (!modName) continue;
    steps.push({
      id: sanitizeStepId('pex-rm', modName, usedIds),
      phase: 'post_confirm',
      op: 'pex_uninstall',
      name: String(modName),
    });
  }

  // 5. Co-processor image -> coproc/*
  if (coproc && (coproc.bytes || coproc.data)) {
    const data = toU8(coproc.bytes ?? coproc.data);
    const arc = normalizeArcPath('coproc', coproc.file || coproc.path || `coproc-${version}.bin`);
    const sha = await sha256Hex(data);
    payloads.set(arc, data);
    steps.push({
      id: coproc.id || sanitizeStepId('coproc', arc.slice(7), usedIds),
      phase: coproc.phase || 'pre_confirm',
      op: 'coproc_flash',
      target: coproc.target || 'esp32c6',
      file: arc,
      encoding: coproc.encoding || (arc.endsWith('.z') ? 'zlib' : 'raw'),
      size: data.length,
      sha256: sha,
      ...(coproc.uncomp_size != null ? { uncomp_size: Number(coproc.uncomp_size) } : {}),
    });
  }

  // 6. Host firmware -> fw/*
  if (fw && (fw.bytes || fw.data)) {
    const data = toU8(fw.bytes ?? fw.data);
    const enc = fw.encoding || 'raw';
    const arc = normalizeArcPath('fw', fw.file || fw.path || `btgw-${version}.${enc === 'btgd' ? 'btgd' : 'bin'}`);
    const sha = await sha256Hex(data);
    payloads.set(arc, data);
    const step = {
      id: fw.id || 'fw-host',
      phase: 'flash_slot',
      op: 'fw_flash',
      file: arc,
      encoding: enc,
      size: data.length,
      sha256: sha,
      arm: fw.arm !== false,
      reboot: fw.reboot !== false,
    };
    if (enc === 'btgd') {
      if (fw.base_sha256) {
        step.base_sha256 = fw.base_sha256;
        cleanTarget.base_fw_sha256 = fw.base_sha256;
      }
      if (fw.target_sha256) step.target_sha256 = fw.target_sha256;
      if (fw.target_size != null) step.target_size = Number(fw.target_size);
    }
    steps.push(step);
  }

  const finalPkgId = pkgId || makePkgId(cleanTarget.board || 'btgw', version);
  const manifest = {
    schema: OTA_SCHEMA,
    pkg_id: finalPkgId,
    version: String(version || '0.0.0'),
    created_utc: new Date().toISOString().replace(/\.\d{3}Z$/, 'Z'),
    target: cleanTarget,
    staging: {
      prefer: staging?.prefer || 'sd',
      allow_streaming: staging?.allow_streaming !== false,
      min_lfs_free_bytes: 0,
      min_sd_free_bytes: 0,
    },
    stage_chain: {
      index: stageChain?.index ?? 1,
      total: stageChain?.total ?? 1,
      requires_pkg_id: stageChain?.requires_pkg_id ?? '',
    },
  };
  if (tbyb) manifest.tbyb = tbyb;
  manifest.steps = steps;

  const built = await assembleCanonicalTar(manifest, payloads, { signature, mtime });
  return { ...built, allowUnsigned: !!allowUnsigned };
}

// ---- Mode C Multi-Stage Splitter ----

/**
 * Mode C helper: if `min_lfs_free_bytes` exceeds `maxLfsFreeBytes` (or step
 * count exceeds OTA_MAX_STEPS), splits the package into N chained sub-packages
 * linked via `stage_chain: { index, total, requires_pkg_id }`.
 *
 * Accepts either a `composeOtaTar` spec object OR an already-built `.ota.tar`
 * (`Uint8Array` or `{ tarBytes }`).
 */
export async function splitStagesIfNeeded(pkgSpecOrTar, maxLfsFreeBytes) {
  const budget = Number(maxLfsFreeBytes);
  if (!(budget > 0)) {
    throw new Error('maxLfsFreeBytes must be a positive number');
  }

  let tarBytes;
  if (pkgSpecOrTar instanceof Uint8Array || pkgSpecOrTar instanceof ArrayBuffer) {
    tarBytes = toU8(pkgSpecOrTar);
  } else if (pkgSpecOrTar?.tarBytes instanceof Uint8Array) {
    tarBytes = pkgSpecOrTar.tarBytes;
  } else {
    const built = await composeOtaTar(pkgSpecOrTar);
    tarBytes = built.tarBytes;
  }

  const inspected = await inspectOtaPackage(tarBytes);
  if (!inspected.ok || !inspected.manifest) {
    throw new Error(`Cannot split invalid OTA package: ${inspected.errors.join('; ')}`);
  }

  const manifest = inspected.manifest;
  const steps = manifest.steps || [];
  const memberMap = new Map(inspected.members.map((m) => [m.path, m.data]));

  const totalNeed = computeMinLfsFreeBytes(steps);
  if (totalNeed <= budget && steps.length <= OTA_MAX_STEPS) {
    return [{
      stageIndex: 1,
      stageTotal: 1,
      pkgId: manifest.pkg_id,
      tarBytes: inspected.tarBytes,
      manifest,
      minLfsFreeBytes: totalNeed,
    }];
  }

  const stage1Steps = [];
  const restSteps = [];
  for (const st of steps) {
    if (st.op === 'file_delete' || st.op === 'cfg_put' || st.op === 'fw_flash') {
      stage1Steps.push({ ...st });
    } else {
      restSteps.push({ ...st });
    }
  }

  const s1Need = computeMinLfsFreeBytes(stage1Steps);
  if (s1Need > budget) {
    throw new Error(`Stage 1 (deletes + cfg + fw) requires ${s1Need} B LittleFS free, exceeding budget ${budget} B`);
  }

  const batches = [];
  if (stage1Steps.length > 0) batches.push(stage1Steps);

  let curBatch = [];
  for (const st of restSteps) {
    const singleNeed = computeMinLfsFreeBytes([st]);
    if (singleNeed > budget) {
      throw new Error(`Step "${st.id}" (${st.op}) alone requires ${singleNeed} B LittleFS free, exceeding budget ${budget} B`);
    }
    const trial = [...curBatch, st];
    if (trial.length <= OTA_MAX_STEPS && computeMinLfsFreeBytes(trial) <= budget) {
      curBatch = trial;
    } else {
      if (curBatch.length) batches.push(curBatch);
      curBatch = [st];
    }
  }
  if (curBatch.length) batches.push(curBatch);
  if (!batches.length) batches.push([]);

  const total = batches.length;
  const basePkgId = manifest.pkg_id;
  const stages = [];
  let prevId = '';

  for (let i = 0; i < total; i++) {
    const idx = i + 1;
    const bsteps = batches[i];
    const suffix = `-s${idx}of${total}`;
    const stagePkgId = basePkgId.slice(0, OTA_MAX_PKG_ID_LEN - suffix.length) + suffix;
    const hasFw = bsteps.some((s) => s.op === 'fw_flash');
    const stTarget = { ...(manifest.target || {}) };
    if (!hasFw) delete stTarget.base_fw_sha256;

    const stManifest = {
      schema: OTA_SCHEMA,
      pkg_id: stagePkgId,
      version: manifest.version,
      created_utc: manifest.created_utc || new Date().toISOString().replace(/\.\d{3}Z$/, 'Z'),
      target: stTarget,
      staging: {
        prefer: manifest.staging?.prefer || 'sd',
        allow_streaming: true,
        min_lfs_free_bytes: 0,
        min_sd_free_bytes: 0,
      },
      stage_chain: {
        index: idx,
        total,
        requires_pkg_id: prevId,
      },
    };
    if (idx === 1 && manifest.tbyb) stManifest.tbyb = { ...manifest.tbyb };
    stManifest.steps = bsteps;

    const stPayloads = new Map();
    for (const st of bsteps) {
      if (st.file) stPayloads.set(st.file, memberMap.get(st.file));
    }

    const assembled = await assembleCanonicalTar(stManifest, stPayloads);
    stages.push({
      stageIndex: idx,
      stageTotal: total,
      pkgId: stagePkgId,
      tarBytes: assembled.tarBytes,
      manifest: assembled.manifest,
      minLfsFreeBytes: assembled.minLfsFreeBytes,
    });
    prevId = stagePkgId;
  }

  return stages;
}

// ---- Phase Normalization ----

export const OTA_UI_PHASES = [
  'verifying',
  'staging',
  'flashing',
  'rebooting',
  'trial_boot',
  'applying',
  'done',
];

/**
 * Map any firmware canonical phase enum (Spec Section 8.2) to the high-level
 * Live OTA UI phase bucket.
 */
export function normalizeOtaPhase(phase) {
  const p = String(phase || '').toLowerCase();
  if (p === 'verifying') return 'verifying';
  if (p === 'receiving' || p === 'uploading' || p === 'staging' || p === 'staging_cfg' || p === 'staging_files') {
    return 'staging';
  }
  if (p === 'flashing' || p === 'flashing_fw' || p === 'arming' || p === 'armed') {
    return 'flashing';
  }
  if (p === 'rebooting') return 'rebooting';
  if (p === 'trial_boot' || p === 'applying_cfg' || p === 'flashing_coproc' || p === 'probing_tbyb' || p === 'awaiting_confirm' || p === 'confirming') {
    return 'trial_boot';
  }
  if (p === 'applying' || p === 'applying_deltas' || p === 'installing_pex' || p === 'post_confirm') {
    return 'applying';
  }
  if (p === 'complete' || p === 'done') return 'done';
  if (p === 'reverting' || p === 'rolling_back_coproc' || p === 'reverted') return 'reverted';
  if (p === 'error' || p === 'failed') return 'failed';
  return 'staging';
}

// ---- Transport-Agnostic Live OTA Runner ----

export class OtaRunner {
  constructor({
    transport,
    onProgress = null,
    onState = null,
    onDone = null,
    onLog = null,
    reconnectPollMs = 1500,
    reconnectTimeoutMs = 180000,
  } = {}) {
    this.transport = transport;
    this.onProgress = onProgress;
    this.onState = onState;
    this.onDone = onDone;
    this.onLog = onLog;
    this.reconnectPollMs = reconnectPollMs;
    this.reconnectTimeoutMs = reconnectTimeoutMs;

    this.pkgId = null;
    this.phase = 'idle';
    this._stopped = false;
    this._unsubEvent = null;
    this._doneResolve = null;
    this._doneResult = null;
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  _emitProgress(ev) {
    const rawPhase = ev.phase || this.phase;
    const uiPhase = normalizeOtaPhase(rawPhase);
    this.phase = rawPhase;
    const norm = {
      ev: 'ota.progress',
      pkgId: ev.pkg_id || ev.pkgId || this.pkgId || '',
      phase: rawPhase,
      uiPhase,
      step: ev.step ?? ev.index ?? 0,
      stepCount: ev.step_count ?? ev.total ?? 0,
      index: ev.index ?? ev.step ?? 0,
      total: ev.total ?? ev.step_count ?? 0,
      stepId: ev.step_id || ev.stepId || '',
      stepOp: ev.step_op || ev.stepOp || '',
      file: ev.file || ev.dst || ev.step_id || '',
      dst: ev.dst || ev.file || '',
      bytesDone: ev.bytes_done ?? ev.doneBytes ?? 0,
      bytesTotal: ev.bytes_total ?? ev.totalBytes ?? 0,
      pct: ev.pct ?? 0,
      bps: ev.bps ?? 0,
      etaS: ev.etaS ?? 0,
      detail: ev.detail || '',
      raw: ev,
    };
    if (this.onProgress) this.onProgress(norm);
  }

  _emitState(ev) {
    const rawPhase = ev.phase || this.phase;
    const uiPhase = normalizeOtaPhase(rawPhase);
    this.phase = rawPhase;
    const norm = {
      ev: 'ota.state',
      pkgId: ev.pkg_id || ev.pkgId || this.pkgId || '',
      phase: rawPhase,
      uiPhase,
      tbybMode: ev.tbyb_mode || ev.tbybMode || null,
      tbybRemainingS: ev.tbyb_remaining_s ?? ev.tbybRemainingS ?? null,
      gates: Array.isArray(ev.gates) ? ev.gates : [],
      error: ev.error || '',
      raw: ev,
    };
    if (this.onState) this.onState(norm);
  }

  _finish(doneObj) {
    if (this._doneResult) return;
    const rawPhase = doneObj.phase || (doneObj.ok ? 'complete' : 'error');
    const uiPhase = normalizeOtaPhase(rawPhase);
    this.phase = rawPhase;
    const norm = {
      ev: 'ota.done',
      ok: !!doneObj.ok,
      pkgId: doneObj.pkg_id || doneObj.pkgId || this.pkgId || '',
      phase: rawPhase,
      uiPhase,
      version: doneObj.version || '',
      stepsDone: doneObj.steps_done ?? doneObj.stepsDone ?? 0,
      elapsedMs: doneObj.elapsed_ms ?? doneObj.elapsedMs ?? 0,
      error: doneObj.error || '',
      raw: doneObj,
    };
    this._doneResult = norm;
    if (this.onDone) this.onDone(norm);
    if (this._doneResolve) {
      const r = this._doneResolve;
      this._doneResolve = null;
      r(norm);
    }
  }

  _handlePipeEvent(msg) {
    if (!msg || typeof msg !== 'object') return;
    if (msg.ev === 'ota.progress') {
      this._emitProgress(msg);
    } else if (msg.ev === 'ota.state') {
      this._emitState(msg);
      const ui = normalizeOtaPhase(msg.phase);
      if (ui === 'done') {
        this._finish({ ok: true, pkg_id: msg.pkg_id, phase: msg.phase });
      } else if (ui === 'reverted' || ui === 'failed') {
        this._finish({ ok: false, pkg_id: msg.pkg_id, phase: msg.phase, error: msg.error || msg.phase });
      }
    } else if (msg.ev === 'ota.done') {
      this._finish(msg);
    }
  }

  async _subscribeEvents() {
    if (!this.transport) return;
    if (typeof this.transport.onEvent === 'function' && !this._unsubEvent) {
      this._unsubEvent = this.transport.onEvent((msg) => this._handlePipeEvent(msg));
    }
    if (typeof this.transport.subscribe === 'function') {
      await this.transport.subscribe(['ota.progress', 'ota.state', 'ota.done']).catch((e) => {
        this._log('sys', `Event subscribe note: ${e?.message || e}`);
      });
    }
  }

  /**
   * Execute an OTA update with a `.ota.tar` or `.ota.mcuboot.bin` buffer.
   */
  async run(pkgBytes, {
    mode = 'auto',        // 'auto' | 'http' | 'sd-put' | 'smp'
    stage = 'auto',       // 'auto' | 'sd' | 'stream'
    arm = true,
    reboot = true,
    allowUnsigned = false,
    sdFilename = null,
    waitForCompletion = true,
    signal = null,
  } = {}) {
    if (!this.transport) throw new Error('OtaRunner requires a connected transport');
    this._stopped = false;
    this._doneResult = null;

    const inspected = await inspectOtaPackage(pkgBytes);
    if (!inspected.ok) {
      throw new Error(`Invalid OTA package: ${inspected.errors.join('; ')}`);
    }
    this.pkgId = inspected.manifest.pkg_id;
    const version = inspected.manifest.version || '0.0.0';

    await this._subscribeEvents();

    const uploadProgress = (p) => {
      this._emitProgress({
        pkg_id: this.pkgId,
        phase: p.phase || 'staging',
        bytes_done: p.doneBytes ?? 0,
        bytes_total: p.totalBytes ?? 0,
        pct: p.pct ?? 0,
        bps: p.bps ?? 0,
        etaS: p.etaS ?? 0,
        detail: p.detail || '',
      });
    };

    const useHttp = this.transport.kind === 'http' && mode !== 'smp';
    let uploadResp = null;

    if (useHttp && mode === 'sd-put') {
      const fname = sdFilename || `${this.pkgId}.ota.tar`;
      const relPath = `ota/${fname}`;
      this._log('info', `Staging ${fname} (${inspected.tarBytes.length} B) to sd:/${relPath}...`);
      await this.transport.putSdFile(relPath, inspected.tarBytes, uploadProgress);
      this._log('info', `Starting ota.apply on sd:/${relPath}...`);
      uploadResp = await this.transport.call('ota.apply', {
        path: `sd:/${relPath}`,
        arm,
        reboot,
      });
    } else if (useHttp) {
      const q = {
        stage,
        arm: arm ? 1 : 0,
        reboot: reboot ? 1 : 0,
        ...(allowUnsigned ? { allow_unsigned: 1 } : {}),
      };
      this._log('info', `Uploading ${this.pkgId} (${inspected.tarBytes.length} B) via POST /api/ota...`);
      uploadResp = await this.transport.postOtaRaw(inspected.tarBytes, q, uploadProgress);
      if (uploadResp?.phase) {
        this._emitState({ pkg_id: uploadResp.pkg_id || this.pkgId, phase: uploadResp.phase });
      }
      if (uploadResp?.phase === 'complete') {
        this._finish({ ok: true, pkg_id: uploadResp.pkg_id || this.pkgId, phase: 'complete', version });
      }
    } else {
      // SMP / Pipe fallback (Serial, BLE NUS, or explicit WS smp.call)
      const mcubootBytes = inspected.format === 'mcuboot'
        ? toU8(pkgBytes)
        : await wrapMcubootEnvelope(inspected.tarBytes, version);
      const unwrapped = await unwrapMcubootEnvelope(mcubootBytes);

      const adapter = new RpcSmpAdapter(this.transport);
      const smp = new SmpClient(adapter);
      await smp.probeMtu();

      this._log('info', `Uploading ${this.pkgId} (${mcubootBytes.length} B MCUboot envelope) via MCUmgr SMP...`);
      await smp.otaUpload(mcubootBytes, (done, total, elapsedS) => {
        const bps = elapsedS > 0 ? done / elapsedS : 0;
        uploadProgress({
          phase: 'flashing',
          doneBytes: done,
          totalBytes: total,
          pct: total > 0 ? (done / total) * 100 : 100,
          bps,
          etaS: bps > 0 && total > done ? (total - done) / bps : 0,
          detail: `MCUmgr img.upload (${Math.round(done / 1024)}/${Math.round(total / 1024)} KB)`,
        });
      }, signal);

      if (arm) {
        this._emitState({ pkg_id: this.pkgId, phase: 'arming' });
        await smp.otaArm(unwrapped.sha256).catch((e) => {
          this._log('sys', `otaArm note: ${e?.message || e}`);
        });
      }
      if (reboot) {
        this._emitState({ pkg_id: this.pkgId, phase: 'rebooting' });
        await smp.osReset().catch((e) => {
          this._log('sys', `osReset sent (${e?.message || e})`);
        });
      }
      uploadResp = { ok: true, pkg_id: this.pkgId, mode: 'smp', phase: reboot ? 'rebooting' : 'armed' };
    }

    if (!waitForCompletion) {
      return { ok: true, pkgId: this.pkgId, upload: uploadResp, done: this._doneResult };
    }
    if (this._doneResult) {
      return { ok: this._doneResult.ok, pkgId: this.pkgId, upload: uploadResp, done: this._doneResult };
    }

    const done = await this._monitorUntilDone(signal);
    return { ok: done.ok, pkgId: this.pkgId, upload: uploadResp, done };
  }

  async _monitorUntilDone(signal = null) {
    const deadline = Date.now() + this.reconnectTimeoutMs;
    const eventPromise = new Promise((resolve) => {
      if (this._doneResult) {
        resolve(this._doneResult);
        return;
      }
      this._doneResolve = resolve;
    });

    while (!this._stopped && !this._doneResult && Date.now() < deadline) {
      if (signal?.aborted) {
        this._finish({ ok: false, phase: 'error', error: 'OTA cancelled by user' });
        break;
      }

      // Reconnect WS if dropped across reboot
      if (this.transport.kind === 'http' && !this.transport.connected && typeof this.transport.reconnect === 'function') {
        try {
          await this.transport.reconnect({ timeoutMs: 3000 });
          await this._subscribeEvents();
        } catch {
          // Device still rebooting
        }
      }

      // Poll ota.status to catch up across reboots
      try {
        const st = await this.status();
        const pkg = st?.pkg && typeof st.pkg === 'object' ? st.pkg : st;
        const ph = pkg?.phase || st?.phase || '';
        if (ph) {
          this._emitState({
            pkg_id: pkg?.pkg_id || this.pkgId,
            phase: ph,
            tbyb_mode: pkg?.tbyb_mode,
            tbyb_remaining_s: pkg?.tbyb_remaining_s ?? st?.tbyb_revert_in_s,
            gates: pkg?.gates || st?.gates || [],
            error: pkg?.error || st?.error || '',
          });
          const ui = normalizeOtaPhase(ph);
          if (ui === 'done') {
            this._finish({ ok: true, pkg_id: pkg?.pkg_id || this.pkgId, phase: ph, version: st?.version || '' });
            break;
          }
          if (ui === 'reverted' || ui === 'failed') {
            this._finish({ ok: false, pkg_id: pkg?.pkg_id || this.pkgId, phase: ph, error: pkg?.error || st?.error || ph });
            break;
          }
        }
      } catch {
        // Expected while board is rebooting
      }

      if (this._doneResult) break;
      await Promise.race([eventPromise, sleep(this.reconnectPollMs)]);
    }

    if (!this._doneResult) {
      this._finish({ ok: false, phase: 'error', error: 'Timed out waiting for OTA completion' });
    }
    return this._doneResult;
  }

  async status() {
    if (!this.transport) throw new Error('No transport');
    if (typeof this.transport.call === 'function') {
      return this.transport.call('ota.status', {}, { timeoutMs: 5000, retries: 1 });
    }
    return this.transport.wsCall('ota.status', {}, 5000);
  }

  async confirm({ force = false, pkgId = null } = {}) {
    if (!this.transport) throw new Error('No transport');
    const params = {};
    if (force) params.force = true;
    if (pkgId || this.pkgId) params.pkg_id = pkgId || this.pkgId;
    this._log('info', 'Sending ota.confirm...');
    if (typeof this.transport.call === 'function') {
      return this.transport.call('ota.confirm', params, { timeoutMs: 8000 });
    }
    return this.transport.wsCall('ota.confirm', params, 8000);
  }

  async abort() {
    if (!this.transport) throw new Error('No transport');
    this._log('warn', 'Sending ota.abort...');
    const res = typeof this.transport.call === 'function'
      ? await this.transport.call('ota.abort', {}, { timeoutMs: 8000 })
      : await this.transport.wsCall('ota.abort', {}, 8000);
    this._finish({ ok: false, phase: 'reverted', error: 'Aborted by user' });
    return res;
  }

  async rollback({ reboot = true } = {}) {
    if (!this.transport) throw new Error('No transport');
    this._log('warn', 'Sending ota.rollback...');
    const res = typeof this.transport.call === 'function'
      ? await this.transport.call('ota.rollback', { reboot }, { timeoutMs: 8000 })
      : await this.transport.wsCall('ota.rollback', { reboot }, 8000);
    this._finish({ ok: false, phase: 'reverted', error: 'Rolled back by user' });
    return res;
  }

  stop() {
    this._stopped = true;
    if (this._unsubEvent) {
      this._unsubEvent();
      this._unsubEvent = null;
    }
  }
}
