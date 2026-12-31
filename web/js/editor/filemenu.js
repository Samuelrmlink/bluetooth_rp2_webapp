// What a file or folder's menu offers in the editor sidebar. Pure: the
// window turns each { id } into the action (editor.js _fileAct).
//
//   file     Open (if it is not the open one), Download, Store compressed /
//            uncompressed, Restore .bak (when there is one), Copy to…,
//            Rename / move…, Delete…; a script (lua/x.lua or staged/x.lua)
//            also Start, Stop, Commit to lua/, Revert to the next tier; a
//            PEX app's own file (pex/<name>.<arch>.pex on LittleFS, or
//            sd/pex/<name>.<arch>.pex on the card) also Start, Stop,
//            Install, Uninstall (only when that name is in the PEX
//            partition), Mark verified, Restore verified, and PEX
//            partition…. Install of the sd/pex/ file calls pex.install on
//            its sd: path; Start falls back to pex.load of that sd: path
//            when the name is neither installed nor on LittleFS. A .pex
//            elsewhere, including sd/pex/good/ and a build directory on the
//            SD card, offers Install (only on the card, from that sd: path),
//            Mark verified, Restore verified, and PEX partition…. Start
//            calls pex.start. Stop calls pex.stop and then pex.unload, not Lua.
//   folder   New file here…, Upload here…, Upload archive here…, Download
//            as .tar, Calculate size, Refresh, Copy to…, Rename / move…,
//            and Delete… once it is known to be empty. The card's own
//            top folder has none of copy, rename, or delete.
//
// The path itself is added by the menu as the last item, and copies.
import { isGz, plainName, canCompress, imageKind } from '../gz.js';

// Files the editor opens directly when selected in the file tree (known text /
// source / config / doc formats and previewable images, plain or gzipped).
// Unknown extensions and binary artifacts open the file context menu instead
// (same as pressing 'm'), where Open is still offered explicitly.
const KNOWN_TEXT_EXT = /\.(lua|js|mjs|cjs|ts|mts|jsx|tsx|json|jsonc|jsonl|html?|css|scss|xml|svg|md|markdown|txt|rst|csv|tsv|yaml|yml|toml|ini|cfg|conf|env|properties|c|h|cc|cpp|cxx|hpp|hh|s|asm|py|sh|bash|zsh|fish|cmake|mk|ld|map|log|diff|patch|kconfig|defconfig|webmanifest|pem|crt|pub|sql|glsl|wgsl)$/i;
const KNOWN_BASENAMES = /^(pexfile|makefile|gnumakefile|cmakelists\.txt|kconfig|readme|license|copying|changelog|version|dockerfile|vagrantfile|\.config|\.gitignore|\.gitattributes|\.editorconfig|\.env)$/i;

export function isKnownFile(path) {
  const plain = plainName(path);
  if (!plain) return false;
  if (imageKind(plain)) return true;
  if (KNOWN_TEXT_EXT.test(plain)) return true;
  const base = plain.split('/').pop() || '';
  return KNOWN_BASENAMES.test(base);
}

const onSd = (p) => /^sd(\/|$)/.test(p || '');

export function fileMenuItems(node, { isOpen = false, script = null, pex = null, empty = false, hasBak = false, card = false, installed = false, builds = null, picked = 0, inPicked = false, selected = false } = {}) {
  const pick = { id: 'select', label: selected ? 'Deselect' : 'Select' };
  // Several rows, and the cursor is one of them: the set is what the menu
  // acts on. Select stays so a finger can take a row back out.
  if (picked > 1 && inPicked) {
    return [
      pick,
      { id: 'tar-set', label: 'Download as archive' },
      { id: 'delete', label: 'Delete…', danger: true },
    ];
  }
  if (node.dir) {
    // card: the SD card's own top-level folder (the editor knows it from fs.js)
    const out = [
      { id: 'new', label: 'New file here…' },
      { id: 'mkdir', label: 'New folder here…' },
      { id: 'upload', label: 'Upload here…' },
      { id: 'upload-ws', label: 'Upload here over WebSocket…' },
      { id: 'untar', label: 'Upload archive here… (.tar)' },
      // the device streams tar from flash only
      ...(onSd(node.path) ? [] : [{ id: 'tar', label: 'Download as .tar' }]),
      // keep: it answers in the menu (the info line), so the menu stays open
      { id: 'size', label: 'Calculate size', keep: true },
      { id: 'refresh', label: 'Refresh' },
      ...(card ? [{ id: 'sd-settings', label: 'SD card settings…' }] : [
        { id: 'copy', label: 'Copy to…' },
        { id: 'rename', label: 'Rename / move…' },
      ]),
    ];
    if (card) { out.push(pick); return out; }   // the card itself: no rename, no delete (format it in Settings)
    // an empty folder goes in one step; any other with everything in it,
    // after saying how much that is (and, for the gateway's own folders,
    // asking for the name to be typed)
    out.push(pick);
    out.push(empty ? { id: 'delete', label: 'Delete folder…', danger: true }
      : { id: 'delete', label: 'Delete folder and everything in it…', danger: true });
    return out;
  }
  const out = [];
  // A Pexfile lists Build, Build and run, and Build all before Open.
  for (const it of builds || []) out.push(it);
  if (!isOpen) out.push({ id: 'open', label: 'Open' });
  if (script) {
    out.push({ id: 'start', label: `Start ${script}` });
    out.push({ id: 'stop', label: `Stop ${script}` });
    out.push({ id: 'commit', label: 'Commit to lua/' });
    out.push({ id: 'revert', label: 'Revert to the next tier' });
  } else if (pex) {
    out.push({ id: 'pex-start', label: `Start ${pex}` });
    out.push({ id: 'pex-stop', label: `Stop ${pex}` });
    out.push({ id: 'pex-install', label: `Install ${pex}` });
    // Uninstall only this name, and only when the partition already has it.
    // A running copy answers busy; the item stays so that answer is visible.
    if (installed) out.push({ id: 'pex-uninstall', label: `Uninstall ${pex}` });
    out.push({ id: 'pex-mark', label: `Mark ${pex} verified` });
    out.push({ id: 'pex-restore', label: `Restore verified ${pex}` });
    out.push({ id: 'pex-partition', label: 'PEX partition…' });
  } else if (/\.pex$/i.test(node.path || node.name || '') && !isGz(node.path || '')) {
    const base = (node.name || node.path || '').split('/').pop().replace(/\.pex$/i, '');
    // pex/ and sd/pex/<name>.<arch>.pex are the branch above. A module in an SD build
    // directory is installed from that path; firmware reads it into the pool.
    if (onSd(node.path)) out.push({ id: 'pex-install', label: `Install ${base}` });
    out.push({ id: 'pex-mark', label: `Mark ${base} verified` });
    out.push({ id: 'pex-restore', label: `Restore verified ${base}` });
    out.push({ id: 'pex-partition', label: 'PEX partition…' });
  }
  out.push({ id: 'download', label: 'Download' });
  out.push({ id: 'download-ws', label: 'Download over WebSocket' });
  if (canCompress(node.path)) out.push({ id: 'compress', label: 'Store compressed (.gz)' });
  else if (isGz(node.path) && imageKind(node.path) !== 'bitmap') out.push({ id: 'decompress', label: 'Store uncompressed' });
  if (hasBak) out.push({ id: 'restore-bak', label: 'Restore .bak (the version before the last save)' });
  out.push({ id: 'copy', label: 'Copy to…' });
  out.push({ id: 'rename', label: 'Rename / move…' });
  out.push(pick);
  out.push({ id: 'delete', label: 'Delete…', danger: true });
  return out;
}

// Sizes as people read them: 812 B, 4.0 KB, 1.21 MB.
export function bytes(n) {
  if (n == null) return '—';
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

// A file's line in its menu: its size, and what it takes on flash. LittleFS
// stores a small file inline in its folder's metadata (no blocks of its own:
// alloc 0); a larger one takes whole 4 KB blocks.
export function fileInfo(node) {
  if (node.size == null) return '';
  if (isGz(node.path || node.name || '')) return `compressed (gzip) · ${fileInfo({ ...node, path: '', name: '' })}`;
  if (node.alloc == null) return bytes(node.size);
  if (node.alloc === 0) return `${bytes(node.size)} · stored inline in its folder (no blocks of its own)`;
  return `${bytes(node.size)} · ${bytes(node.alloc)} on flash`;
}

// A folder's line: what is directly in it.
export function dirInfo(children) {
  if (!children) return 'counting…';
  const f = children.filter((c) => !c.dir).length;
  const d = children.length - f;
  if (!children.length) return 'empty';
  const part = (n, one) => `${n} ${one}${n === 1 ? '' : 's'}`;
  return [f ? part(f, 'file') : '', d ? part(d, 'folder') : ''].filter(Boolean).join(', ');
}

// Every file under a folder, on request only (one listing per folder).
// list(path) -> { ok, files: [{name, dir, size, alloc}], block }.
// alloc counts each folder's own metadata too: a LittleFS directory is a
// pair of blocks, where inline files also live.
export async function folderSize(list, path, onProgress = () => {}, { signal = null, block = 0 } = {}) {
  const sd = onSd(path);
  const t = {
    files: 0, dirs: 0, bytes: 0, alloc: 0, block: block || 0,
    allocEstimated: false, skipped: 0, rootFailed: false, errors: [],
  };
  const visited = new Set();
  const walk = async (p, isRoot = false) => {
    if (signal?.aborted) return;
    if (visited.has(p)) return;
    visited.add(p);
    let r;
    try {
      r = await list(p);
    } catch (e) {
      r = { ok: false, error: e?.message || String(e) };
    }
    if (signal?.aborted) return;
    if (!r || !r.ok) {
      const err = {
        path: p,
        error: r?.error || 'could not list',
        status: r?.status || 0,
        code: r?.code || '',
        length: String(p || '').length,
      };
      t.errors.push(err);
      if (isRoot) {
        t.rootFailed = true;
        onProgress({ ...t, errors: t.errors.slice() });
        return;
      }
      t.skipped++;
      onProgress({ ...t, errors: t.errors.slice() });
      return;
    }
    const blk = r.block || t.block || 4096;
    if (sd && !r.block && !t.block) t.allocEstimated = true;
    t.block = blk;
    t.dirs++;
    // LittleFS directories take a pair of blocks; FAT/exFAT directories take 1 cluster.
    t.alloc += sd ? blk : 2 * blk;
    const subdirs = [];
    for (const f of (r.files || [])) {
      const child = p ? `${p}/${f.name}` : f.name;
      if (f.dir) { subdirs.push(child); continue; }
      t.files++;
      const sz = f.size || 0;
      t.bytes += sz;
      if (f.alloc != null) {
        t.alloc += f.alloc;
      } else if (sz > 0) {
        t.alloc += Math.ceil(sz / blk) * blk;
      }
    }
    onProgress({ ...t, errors: t.errors.slice() });
    for (const child of subdirs) {
      if (signal?.aborted) return;
      await walk(child, false);
    }
  };
  await walk(path, true);
  t.dirs = Math.max(0, t.dirs - 1); // the folder itself is not one of its subfolders
  return t;
}

export function formatSizeErrors(errors = []) {
  return errors.map((e) => {
    const meta = [];
    if (e.status) meta.push(`HTTP ${e.status}`);
    if (e.code) meta.push(e.code);
    if (e.length != null) meta.push(`${e.length} chars`);
    return `${e.path || '(root)'}: ${e.error || 'could not list'}${meta.length ? ` (${meta.join(', ')})` : ''}`;
  });
}

export function sizeProgressInfo(t, path = '') {
  const files = `${t.files} file${t.files === 1 ? '' : 's'}`;
  const skip = t.skipped ? ` · ${t.skipped} error${t.skipped === 1 ? '' : 's'}` : '';
  const est = t.allocEstimated ? '~' : '';
  if (onSd(path)) {
    return `counting… ${bytes(t.bytes)} (${est}${bytes(t.alloc)} allocated) in ${files}${skip}`;
  }
  return `counting… ${bytes(t.bytes)} (${bytes(t.alloc)} on flash) in ${files}${skip}`;
}

export function sizeInfo(t, path = '') {
  if (t.rootFailed) {
    return `Could not count: ${t.errors?.[0]?.error || 'could not list'}`;
  }
  const skip = t.skipped
    ? ` · skipped ${t.skipped} folder${t.skipped === 1 ? '' : 's'}${t.errors?.[0]?.error ? ` (${t.errors[0].error})` : ''}`
    : '';
  if (onSd(path)) {
    const sub = t.dirs ? ` and ${t.dirs} subfolder${t.dirs === 1 ? '' : 's'}` : '';
    const est = t.allocEstimated ? '~' : '';
    const alloc = t.alloc > 0 ? ` · ${est}${bytes(t.alloc)} allocated` : '';
    return `${bytes(t.bytes)} in ${t.files} file${t.files === 1 ? '' : 's'}${sub}${alloc} on the SD card${skip}`;
  }
  const sub = t.dirs ? ` and ${t.dirs} subfolder${t.dirs === 1 ? '' : 's'}` : '';
  return `${bytes(t.bytes)} in ${t.files} file${t.files === 1 ? '' : 's'}${sub} · ${bytes(t.alloc)} on flash, `
    + `counting each folder's ${bytes(2 * (t.block || 4096))} of metadata${skip}`;
}
