// Settings -> System: reboot the gateway, restart the Lua VM on its own, and
// see where the Lua arena's memory is (script.heap) -- with a download of the
// whole arena for offline analysis (tools/lua_heapdump.py).
import { makeSection, kvRows, button, setNote, PolledSection } from './common.js';
import { luaShown } from './caps.js';

const kb = (n) => (n == null ? '—' : `${(n / 1024).toFixed(1)} KB`);

function fmtBytes(n) {
  if (n == null || !Number.isFinite(n)) return '—';
  if (n >= 1024 * 1024) return `${(n / (1024 * 1024)).toFixed(2)} MB`;
  if (n >= 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${Math.round(n)} B`;
}

function pct(part, total) {
  if (!total || !Number.isFinite(part) || !Number.isFinite(total)) return '';
  return ` (${((part / total) * 100).toFixed(1)}%)`;
}

function fmtUptime(ms) {
  if (ms == null || !Number.isFinite(Number(ms))) return null;
  const sec = Math.max(0, Math.floor(Number(ms) / 1000));
  const d = Math.floor(sec / 86400);
  const h = Math.floor((sec % 86400) / 3600);
  const m = Math.floor((sec % 3600) / 60);
  const s = sec % 60;
  if (d > 0) return `${d} d ${h} h ${m} min`;
  if (h > 0) return `${h} h ${m} min`;
  if (m > 0) return `${m} min ${s} s`;
  return `${s} s`;
}

// Build & system identity rows from sys.info. Pure; tested.
export function buildInfoRows(info) {
  if (!info) return [];
  const b = info.build && typeof info.build === 'object' ? info.build : {};
  const buildNum = b.number || info.build_number || null;
  const arch = b.arch || info.arch || null;
  const cpu = b.cpu || null;
  const archText = arch && cpu ? `${arch} (${cpu})` : (arch || cpu || null);
  const git = b.git || null;
  const gitText = git ? (b.branch ? `${git} (${b.branch})` : git) : null;
  const toolchain = [b.compiler, b.sdk, b.type].filter(Boolean).join(' · ') || null;
  const rows = [
    ['Build number', buildNum],
    ['Version', info.version || (!buildNum ? info.firmware : null)],
    ['Architecture', archText],
    ['Board', info.board || null],
    ['PEX target', b.pex_arch || null],
    ['Git commit', gitText],
    ['Built', b.date || null],
    ['Toolchain', toolchain],
    ['Uptime', fmtUptime(info.uptime_ms)],
  ];
  return rows.filter(([, v]) => v != null && v !== '');
}

// LittleFS storage rows from fs.info or GET /api/fs ({total, free, block}). Pure; tested.
export function fsRows(info) {
  if (!info) return [];
  const total = Number(info.size ?? info.total);
  if (!Number.isFinite(total) || total <= 0) {
    return [['Status', info.mounted === false ? 'not mounted' : 'unavailable']];
  }
  const free = Number.isFinite(Number(info.free)) ? Number(info.free) : null;
  const used = Number.isFinite(Number(info.used))
    ? Number(info.used)
    : (free != null ? Math.max(0, total - free) : null);
  const block = Number(info.block_size ?? info.block) || 0;
  const blkCount = Number(info.blocks) || (block > 0 ? Math.round(total / block) : 0);
  const freeBlks = (free != null && block > 0) ? Math.floor(free / block) : null;
  const blkNote = block > 0 ? ` (${blkCount} × ${Math.round(block / 1024)} KB blocks)` : '';
  const rows = [
    ['Used', used != null ? `${fmtBytes(used)}${pct(used, total)}` : '—'],
    ['Free', free != null ? `${fmtBytes(free)}${pct(free, total)}` : '—'],
    ['Filesystem size', `${fmtBytes(total)}${blkNote}`],
  ];
  if (freeBlks != null && block > 0 && freeBlks <= 4) {
    rows.push(['Usable (est.)', `~${fmtBytes(Math.max(0, (freeBlks - 2) * block))} (LittleFS reserves 2 metadata blocks)`]);
  }
  return rows;
}

// External PSRAM rows from psram.info (shown only when present === true). Pure; tested.
export function psramRows(info) {
  if (!info || !info.present) return [];
  const total = Number(info.size) || 0;
  const used = Number(info.used) || 0;
  const free = Number.isFinite(Number(info.free)) ? Number(info.free) : Math.max(0, total - used);
  const largest = Number.isFinite(Number(info.largest_free)) ? Number(info.largest_free) : null;
  const cs = Number.isFinite(Number(info.cs_pin)) && Number(info.cs_pin) >= 0 ? ` (GP${info.cs_pin})` : '';
  const allocs = Number(info.alloc_count) || 0;
  const cacheN = Number(info.cache_count) || 0;
  const cacheB = Number(info.cache_bytes) || 0;
  const cacheStr = cacheN
    ? `${cacheN} ${cacheN === 1 ? 'entry' : 'entries'} (${fmtBytes(cacheB)})`
    : 'empty';
  return [
    ['Used', `${fmtBytes(used)}${pct(used, total)}`],
    ['Free', `${fmtBytes(free)}${pct(free, total)}${largest != null ? ` · largest block ${fmtBytes(largest)}` : ''}`],
    ['Total size', `${fmtBytes(total)}${cs}`],
    ['Allocations', allocs ? `${allocs} active` : 'none'],
    ['Image cache', cacheStr],
  ];
}

// Shown before sys.reboot. That reboot runs the Startup list. A hang, and a
// second reset before the first one has settled, still start nothing.
export const REBOOT_CONFIRM =
  'Reboot the gateway?\n\nEvery connection drops: WiFi, WireGuard, Bluetooth devices and this page. ' +
  'Scripts and PEX apps in Startup start again on this reboot. ' +
  'A watchdog reset that nobody asked for, or a second reset before the first one has settled, starts nothing.';

// The census as rows. Pure; tested.
export function heapRows(h) {
  if (!h?.arena) return [];
  const a = h.arena;
  const o = h.objects || {};
  const types = Object.entries(o).filter(([k, v]) => k !== 'total' && v?.bytes)
    .sort((x, y) => y[1].bytes - x[1].bytes)
    .map(([k, v]) => `${k.replace(/_/g, ' ')} ${kb(v.bytes)} (${v.n})`);
  const tables = (h.tables || []).slice(0, 5)
    .map((t) => `${t.name || 'table'} ${kb(t.bytes)}`);
  return [
    ['Used', `${kb(a.used)} of ${kb(a.bytes)} (peak ${kb(a.peak)})`],
    ['Largest free block', `${kb(a.largest_free)} of ${kb(a.free_bytes)} free, in ${a.free_blocks} pieces`],
    ['Failed allocations', a.alloc_fails ? `${a.alloc_fails} (last ${a.alloc_fail_last} B)` : 'none'],
    ['Objects', types.join(', ') || '—'],
    ['Largest tables', tables.join(', ') || '—'],
    ['Coroutines', (h.threads || []).length ? h.threads.map(kb).join(', ') : 'none'],
  ];
}

// The raw arena, fetched 1 KB at a time (an op reply is capped at ~4 KB).
export async function fetchArena(ws, onProgress = () => {}) {
  let size = Infinity, base = 0, header = 0;
  const parts = [];
  for (let off = 0; off < size; off += 1024) {
    const r = await ws.call('script.arena', { offset: off, len: 1024 });
    if (r.error) throw new Error(r.error);
    ({ size, base, header } = r);
    parts.push(r.hex);
    onProgress(Math.min(1, (off + 1024) / size));
  }
  return { base, header, size, hex: parts.join('') };
}

export class SystemSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-system', 5000);
    const d = makeSection(this.id, 'System', `
      <div class="row sys-actions"></div>
      <div class="dim sys-note"></div>
      <div class="sys-build">
        <div class="row"><strong>Build &amp; System</strong></div>
        <div class="kv-list sys-build-kv"></div>
      </div>
      <div class="sys-fs">
        <div class="row"><strong>LittleFS storage</strong></div>
        <div class="kv-list sys-fs-kv"></div>
      </div>
      <div class="sys-psram" hidden>
        <div class="row"><strong>PSRAM</strong></div>
        <div class="kv-list sys-psram-kv"></div>
      </div>
      <div class="sys-lua" hidden>
        <div class="row sys-lua-actions"></div>
        <div class="row"><strong>Lua memory</strong></div>
        <div class="kv-list sys-heap"></div>
        <div class="row sys-dump"></div>
      </div>`);
    this._buildBox = d.querySelector('.sys-build');
    this._build = d.querySelector('.sys-build-kv');
    this._fs = d.querySelector('.sys-fs-kv');
    this._psramBox = d.querySelector('.sys-psram');
    this._psram = d.querySelector('.sys-psram-kv');
    this._lua = d.querySelector('.sys-lua');
    this._heap = d.querySelector('.sys-heap');
    this._note = d.querySelector('.sys-note');
    this._hasLua = false;
    this._info = null;
    d.querySelector('.sys-actions').append(button('Reboot gateway', () => this.reboot()));
    d.querySelector('.sys-lua-actions').append(
      button('Restart Lua VM', () => this.restartVm()),
      button('Defragment Lua memory', () => this.restartVm(true)),
    );
    this._dumpBtn = button('Download heap dump', () => this.dump());
    d.querySelector('.sys-dump').append(this._dumpBtn);
  }

  // Reboot is every image. The Lua rows are only a board that runs scripts.
  onDevice(info) {
    this._info = info;
    const bRows = buildInfoRows(info);
    this._buildBox.hidden = bRows.length === 0;
    if (bRows.length) kvRows(this._build, bRows);
    this._hasLua = luaShown(info);
    this._lua.hidden = !this._hasLua;
    const p = info?.psram;
    this._psramBox.hidden = !p?.present;
    if (p?.present) kvRows(this._psram, psramRows(p));
    this.soon();
  }

  async reboot() {
    if (!window.confirm(REBOOT_CONFIRM)) return;
    try {
      await this.ws.call('sys.reboot');
      setNote(this._note, 'Rebooting… this page reconnects when it is back.');
    } catch (e) { setNote(this._note, e.message, true); }
  }

  // resume: Defragment -- rebuild the VM and start the running scripts again
  // (Lua never moves objects, so rebuilding is how the arena is packed).
  async restartVm(resume = false) {
    const q = resume
      ? 'Defragment Lua memory?\n\nThe Lua VM is rebuilt and the scripts that are running now start again -- device drivers reconnect, which takes a few seconds each.'
      : 'Restart the Lua VM?\n\nEvery script stops and the Lua arena starts empty. The network and the board keep running.';
    if (!window.confirm(q)) return;
    try {
      const r = await this.ws.call('script.vm_restart', { resume });
      setNote(this._note, restartText(r));
    } catch (e) { setNote(this._note, e.message, true); }
    this.soon();
  }

  async dump() {
    this._dumpBtn.disabled = true;
    try {
      const heap = await this.ws.call('script.heap');
      const arena = await fetchArena(this.ws, (f) => { this._dumpBtn.textContent = `Downloading… ${Math.round(f * 100)}%`; });
      const blob = new Blob([JSON.stringify({ taken: new Date().toISOString(), heap, arena })], { type: 'application/json' });
      const a = document.createElement('a');
      a.href = URL.createObjectURL(blob);
      a.download = `lua-heap-${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 5000);
      setNote(this._note, 'Saved. Compare two dumps with tools/lua_heapdump.py --diff.');
    } catch (e) {
      setNote(this._note, `Heap dump failed: ${e.message}`, true);
    } finally {
      this._dumpBtn.disabled = false;
      this._dumpBtn.textContent = 'Download heap dump';
    }
  }

  async _fetchFsInfo() {
    const r = await this.ws.call('fs.info').catch(() => null);
    if (r && (r.size != null || r.mounted === false)) return r;
    if (this._info?.fs && (this._info.fs.size != null || this._info.fs.mounted === false)) {
      return this._info.fs;
    }
    // Fallback for older firmware without fs.info: GET /api/fs includes {block, total, free}.
    try {
      const fs = await import('../fs.js');
      const lst = await fs.list('');
      if (lst && lst.total != null) return lst;
    } catch {}
    if (this._info?.fs?.kb) {
      return { size: this._info.fs.kb * 1024, block_size: 4096 };
    }
    return null;
  }

  async poll() {
    const [sysInfo, fsInfo, psramInfo, h] = await Promise.all([
      this.ws.call('sys.info').catch(() => this._info || null),
      this._fetchFsInfo(),
      this.ws.call('psram.info').catch(() => this._info?.psram || null),
      this._hasLua ? this.ws.call('script.heap').catch(() => null) : null,
    ]);
    if (sysInfo) {
      this._info = sysInfo;
      const bRows = buildInfoRows(sysInfo);
      this._buildBox.hidden = bRows.length === 0;
      if (bRows.length) kvRows(this._build, bRows);
    }
    if (fsInfo) kvRows(this._fs, fsRows(fsInfo));
    else kvRows(this._fs, [['LittleFS', 'unavailable']]);
    if (psramInfo?.present) {
      this._psramBox.hidden = false;
      kvRows(this._psram, psramRows(psramInfo));
    } else {
      this._psramBox.hidden = true;
    }
    if (this._hasLua) {
      if (h) kvRows(this._heap, heapRows(h));
      else kvRows(this._heap, [['Lua', 'this firmware has no heap census (1.90 or later)']]);
    }
  }
}

// What a VM restart did, in words (also used for the Console line). Pure; tested.
export function restartText(r) {
  const what = r.resumed ? `${r.stopped} script(s) stopped and started again` : `${r.stopped} script(s) stopped`;
  return `Lua VM rebuilt: ${what}; arena ${kb(r.before)} → ${kb(r.after)}, largest free block ${kb(r.largest_free_before)} → ${kb(r.largest_free)}.`;
}
