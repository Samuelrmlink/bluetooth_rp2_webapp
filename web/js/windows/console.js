// The Console window: what the device says, and a line to ask it things.
//
// Everything worth reading that is not a telemetry sample -- firmware log
// events, Bluetooth link/security events, Lua script errors/wakes, PEX runtime
// and per-module logs/lifecycle events, network state transitions, storage/SD
// jobs, and USB host notices -- plus a script.eval line for running Lua.
// Conforms to docs/PEX_UI_STANDARDS.md using the shared boot-loaded MenuBar.

const MAX_LINES = 1000;

import { restartText } from '../settings/system.js';
import { copyWithToast } from '../controls/cellmenu.js';
import { MenuBar } from '../controls/menubar.js';
import { toast } from '../toast.js';
import { luaShown } from '../settings/caps.js';

export const CONSOLE_CATEGORIES = [
  { id: 'info', label: 'System / App',  title: 'Gateway, OTA, launcher, and general log messages' },
  { id: 'bt',   label: 'Bluetooth',     title: 'BLE/Classic links, pairing, bonding, and bt_log lines' },
  { id: 'lua',  label: 'Lua',           title: 'Lua script logs, errors, wakes, VM restarts, and eval output' },
  { id: 'pex',  label: 'PEX',           title: 'PEX runtime, module lifecycle, and per-module logs' },
  { id: 'net',  label: 'Network',       title: 'Wi-Fi, Ethernet, WireGuard, uplink, and mDNS peer events' },
  { id: 'fs',   label: 'Storage / SD',  title: 'SD card state and background filesystem jobs' },
  { id: 'usb',  label: 'USB Host',      title: 'USB host attach, detach, and bus notices' },
];

const NET_SRCS = new Set(['net', 'wifi', 'eth', 'wg', 'wireguard', 'mdns', 'uplink', 'nap']);
const FS_SRCS = new Set(['fs', 'sd', 'lfs', 'storage']);
const USB_SRCS = new Set(['usb', 'usbh', 'usb_host']);

export function classifyLogSource(src) {
  const s = String(src || 'device').trim();
  const lc = s.toLowerCase();
  if (lc === 'bt' || lc.startsWith('bt:') || lc.startsWith('ble')) return { kind: 'bt', mod: '' };
  if (lc === 'lua' || lc.startsWith('lua:') || lc === 'script') return { kind: 'lua', mod: '' };
  if (lc === 'pex') return { kind: 'pex', mod: '' };
  if (lc.startsWith('pex:')) return { kind: 'pex', mod: s.slice(4).trim() };
  if (NET_SRCS.has(lc) || lc.startsWith('net:') || lc.startsWith('wifi:')) return { kind: 'net', mod: '' };
  if (FS_SRCS.has(lc) || lc.startsWith('sd:') || lc.startsWith('fs:')) return { kind: 'fs', mod: '' };
  if (USB_SRCS.has(lc) || lc.startsWith('usb:')) return { kind: 'usb', mod: '' };
  return { kind: 'info', mod: '' };
}

function summarizeNet(topic, d) {
  if (!d || typeof d !== 'object') return String(d ?? '');
  if (topic === 'wifi.state') {
    const parts = [d.state || (d.connected ? 'connected' : 'disconnected')];
    if (d.ssid) parts.push(`ssid=${d.ssid}`);
    if (d.ip) parts.push(`ip=${d.ip}`);
    if (d.reason) parts.push(`(${d.reason})`);
    return parts.join(' ');
  }
  if (topic === 'eth.state') {
    return [d.link ? 'link up' : 'link down', d.ip ? `ip=${d.ip}` : ''].filter(Boolean).join(' ');
  }
  if (topic === 'wg.state') {
    return [d.up ? 'up' : 'down', d.endpoint || '', d.ip ? `ip=${d.ip}` : ''].filter(Boolean).join(' ');
  }
  if (topic === 'uplink.state') {
    return d.active ? `active=${d.active}` : JSON.stringify(d);
  }
  if (topic === 'mdns.peer') {
    const name = d.name || d.host || '?';
    const act = d.gone || d.removed ? 'gone' : 'seen';
    return `${act} ${name}${d.ip ? ` (${d.ip})` : ''}`;
  }
  return JSON.stringify(d);
}

export class ConsoleWindow {
  constructor(el, ctx) {
    this.ws = ctx.ws;
    this.app = ctx.app;
    this._el = el;
    this._scope = ctx.scope || '';
    this.lines = [];
    this._dirty = false;
    this._caps = { bt: true, lua: true, pex: true, net: true, usb: true };

    const savedCats = this.app?.prefs?.consoleCats;
    this._catEnabled = {};
    for (const c of CONSOLE_CATEGORIES) {
      this._catEnabled[c.id] = savedCats && typeof savedCats === 'object' && c.id in savedCats
        ? !!savedCats[c.id]
        : true;
    }
    const savedMods = this.app?.prefs?.consolePexHidden;
    this._hiddenPexMods = new Set(Array.isArray(savedMods) ? savedMods : []);
    this._knownPexMods = new Set();

    el.innerHTML = `
      <div class="con-bar-host"></div>
      <div class="console-log" tabindex="0" role="log" aria-live="off"></div>
      <form class="console-eval" hidden>
        <select class="c-target" aria-label="Evaluate in"><option value="">global</option></select>
        <input class="c-chunk" type="text" spellcheck="false" autocomplete="off"
               enterkeyhint="send" placeholder="Lua expression or statement — Enter to run">
        <button type="submit" class="pane-btn c-send" title="Run it (Enter)">Send</button>
      </form>`;

    this._barHost = el.querySelector('.con-bar-host');
    this._log = el.querySelector('.console-log');
    this._target = el.querySelector('.c-target');
    this._chunk = el.querySelector('.c-chunk');
    this._countSlot = document.createElement('span');
    this._countSlot.className = 'dim';
    this._countSlot.style.cssText = 'font-size:11px;padding:0 6px;white-space:nowrap;';
    this._countSlot.textContent = '0 lines';

    this._stick = true;
    this._ownTop = -1;

    this._initMenuBar();

    el.querySelector('.console-eval').addEventListener('submit', (e) => { e.preventDefault(); this._eval(); });
    el.querySelector('.c-send').addEventListener('pointerdown', (e) => {
      if (document.activeElement === this._chunk) e.preventDefault();
    });
    this._log.addEventListener('scroll', () => {
      const l = this._log;
      if (Math.abs(l.scrollTop - this._ownTop) < 2) return;
      const next = l.scrollTop + l.clientHeight >= l.scrollHeight - 4;
      if (next !== this._stick) {
        this._stick = next;
        this.menuBar?.sync();
      }
    });
    if (typeof ResizeObserver !== 'undefined') {
      this._ro = new ResizeObserver(() => { if (this._stick) this._toBottom(); });
      this._ro.observe(this._log);
    }

    const bus = ctx.bus;
    const passive = { passive: true };
    this._interestKey = ctx.owner || 'console';
    this._busOffs = [];
    const on = (topic, fn) => {
      const off = bus.on(topic, fn, passive);
      if (typeof off === 'function') this._busOffs.push(off);
    };

    on('log', (d) => {
      const src = d?.src || 'device';
      const { kind, mod } = classifyLogSource(src);
      this.add(kind, src, d?.message ?? JSON.stringify(d), d?.level, mod);
    });
    on('bt.unhandled', (d) => {
      const name = d?.name || 'unhandled';
      const code = d?.code ? ` ${d.code}` : '';
      const hex = d?.hex ? ` ${d.hex}` : '';
      this.add('bt', 'bt', `${name}${code}${hex}`, 'warn');
    });
    for (const t of ['dev.connected', 'dev.disconnected', 'dev.connect_failed', 'security.required', 'security.failed', 'security.bonded', 'classic.state', 'gatt.failed']) {
      on(t, (d) => {
        const lvl = t.includes('failed') ? 'warn' : undefined;
        const msg = d?.addr ? `${d.addr}${d.reason ? ` (${d.reason})` : ''}${d.error ? `: ${d.error}` : ''}` : JSON.stringify(d);
        this.add('bt', t, msg, lvl);
      });
    }
    on('script.error', (d) => this.add('lua', d?.script || 'lua', d?.error || 'error', 'error'));
    on('script.wake', (d) => {
      if (d?.reason === 'timeout' && Number(d.waited_ms) < 1000) return;
      this.add('lua', d?.script || 'lua', `woke: ${d?.reason} after ${d?.waited_ms} ms`);
    });
    on('script.changed', (d) => {
      const name = d?.name || d?.script || 'script';
      this.add('lua', 'lua', `${name}: ${d?.reason || d?.state || 'changed'}`);
    });
    on('script.vm_restarted', (d) => this.add('lua', 'lua', restartText(d || {})));

    // PEX runtime & module lifecycle events
    on('pex.changed', (d) => {
      const mod = d?.name || '';
      if (mod) this._registerPexMod(mod);
      this.add('pex', mod ? `pex:${mod}` : 'pex', d?.reason || 'changed', undefined, mod);
    });
    on('pex.autostart_skipped', (d) => this.add('pex', 'pex', `autostart skipped: ${d?.reason || 'unknown'}`, 'warn'));
    on('pex.sd_done', (d) => {
      const mod = d?.name || '';
      if (mod) this._registerPexMod(mod);
      this.add('pex', mod ? `pex:${mod}` : 'pex', `sd install ${d?.ok === false ? 'failed' : 'done'}${d?.error ? `: ${d.error}` : ''}`, d?.ok === false ? 'error' : undefined, mod);
    });

    // Network state transitions
    for (const t of ['wifi.state', 'eth.state', 'wg.state', 'uplink.state', 'mdns.peer']) {
      on(t, (d) => this.add('net', t.split('.')[0], summarizeNet(t, d)));
    }

    // Storage / SD events
    on('sd.state', (d) => this.add('fs', 'sd', d?.mounted ? `mounted${d.size_mb ? ` (${d.size_mb} MB)` : ''}` : (d?.state || 'unmounted')));
    on('fs.job', (d) => {
      if (!d || (d.state !== 'done' && d.state !== 'error' && d.state !== 'failed')) return;
      this.add('fs', 'fs', `${d.op || 'job'} ${d.path || ''} ${d.state}${d.error ? `: ${d.error}` : ''}`.trim(), d.state === 'done' ? undefined : 'error');
    });

    // System lifecycle events
    on('sys.rebooting', () => this.add('info', 'sys', 'rebooting…', 'warn'));
    on('ota.progress', (d) => this.add('info', 'ota', `${d?.state || 'progress'}${d?.pct != null ? ` ${d.pct}%` : ''}`));
    on('launch.skipped', (d) => this.add('info', 'launch', `skipped ${d?.name || ''}: ${d?.reason || ''}`.trim(), 'warn'));
    on('launch.stopped', (d) => this.add('info', 'launch', `stopped ${d?.name || ''}`.trim()));
  }

  _buildMenus() {
    const pexMods = [...this._knownPexMods].sort();
    const viewItems = [
      { act: 'follow', label: 'Auto-scroll', check: true, keepOpen: true },
      '-',
      {
        sub: 'cats',
        label: 'Categories',
        items: [
          ...CONSOLE_CATEGORIES.map((c) => ({
            act: `cat:${c.id}`,
            label: c.label,
            title: c.title,
            check: true,
            keepOpen: true,
            noPin: true,
          })),
          '-',
          { act: 'cat-all', label: 'Show All Categories', keepOpen: true, noPin: true },
          { act: 'cat-none', label: 'Hide All Categories', keepOpen: true, noPin: true },
        ],
      },
    ];
    if (pexMods.length) {
      viewItems.push({
        sub: 'pexmods',
        label: 'PEX Modules',
        items: [
          ...pexMods.map((m) => ({
            act: `pexmod:${m}`,
            label: m,
            check: true,
            keepOpen: true,
            noPin: true,
          })),
          '-',
          { act: 'pexmod-all', label: 'Show All PEX Modules', keepOpen: true, noPin: true },
        ],
      });
    }
    viewItems.push('-', { act: 'custombar', label: 'Customize toolbar…' });

    return [
      {
        id: 'file',
        label: 'File',
        items: [
          { act: 'copy', label: 'Copy Shown Lines' },
          '-',
          { act: 'clear', label: 'Clear Log', danger: true },
        ],
      },
      {
        id: 'view',
        label: 'View',
        items: viewItems,
      },
    ];
  }

  _initMenuBar() {
    const id = this._scope ? `console${this._scope}` : 'console';
    const opts = {
      id,
      prefKey: this._scope ? null : 'consoleBar',
      menus: this._buildMenus(),
      slots: { count: this._countSlot },
      slotMeta: [{ id: 'slot:count', label: 'Line count', face: '0 lines' }],
      defaultLayout: { left: ['m:file', 'm:view'], center: [], right: ['slot:count'] },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._menuStates(),
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.replaceChildren(this.menuBar.el);
    this.menuBar.sync();
  }

  _menuStates() {
    const m = new Map();
    m.set('follow', { checked: !!this._stick });
    m.set('copy', { disabled: !this.lines.some((l) => this._shown(l)) });
    m.set('clear', { disabled: this.lines.length === 0 });
    for (const c of CONSOLE_CATEGORIES) {
      const supported = c.id === 'info' || c.id === 'fs' ? true : this._caps[c.id] !== false;
      m.set(`cat:${c.id}`, { checked: !!this._catEnabled[c.id], hidden: !supported });
    }
    for (const mod of this._knownPexMods) {
      m.set(`pexmod:${mod}`, {
        checked: !this._hiddenPexMods.has(mod),
        disabled: !this._catEnabled.pex,
      });
    }
    return m;
  }

  _persistFilters() {
    if (!this._scope && this.app?.setPref) {
      this.app.setPref('consoleCats', { ...this._catEnabled });
      this.app.setPref('consolePexHidden', [...this._hiddenPexMods]);
    }
  }

  _onMenuAction(act) {
    if (act === 'copy') { this.copyAll(); return; }
    if (act === 'clear') { this.lines = []; this._redraw(); this.menuBar?.sync(); return; }
    if (act === 'follow') {
      this._stick = !this._stick;
      if (this._stick) this._toBottom();
      this.menuBar?.sync();
      return;
    }
    if (act === 'cat-all' || act === 'cat-none') {
      const on = act === 'cat-all';
      for (const c of CONSOLE_CATEGORIES) this._catEnabled[c.id] = on;
      this._persistFilters();
      this._redraw();
      this.menuBar?.sync();
      return;
    }
    if (act.startsWith('cat:')) {
      const id = act.slice(4);
      if (id in this._catEnabled) {
        this._catEnabled[id] = !this._catEnabled[id];
        this._persistFilters();
        this._redraw();
        this.menuBar?.sync();
      }
      return;
    }
    if (act === 'pexmod-all') {
      this._hiddenPexMods.clear();
      this._persistFilters();
      this._redraw();
      this.menuBar?.sync();
      return;
    }
    if (act.startsWith('pexmod:')) {
      const mod = act.slice(7);
      if (this._hiddenPexMods.has(mod)) this._hiddenPexMods.delete(mod);
      else this._hiddenPexMods.add(mod);
      this._persistFilters();
      this._redraw();
      this.menuBar?.sync();
    }
  }

  _registerPexMod(mod) {
    const clean = String(mod || '').trim();
    if (!clean || this._knownPexMods.has(clean)) return;
    this._knownPexMods.add(clean);
    if (this.menuBar) {
      this.menuBar.menus = this._buildMenus();
      this.menuBar.sync();
    }
  }

  onConnect() {
    this.add('info', 'app', 'connected to the gateway');
    this._applyCaps(this.app?.sysInfo);
    if (this._caps.lua) this._refreshTargets();
    if (this._caps.pex) this._refreshPexModules();
  }

  _applyCaps(info) {
    const has = (names) => !info || (info.modules || []).some((m) => names.includes(m));
    this._caps = {
      lua: !info || luaShown(info),
      bt: has(['bt']),
      pex: has(['pex']),
      net: has(['wifi', 'eth', 'ethernet', 'wg', 'wireguard', 'mdns', 'net']),
      usb: has(['usb', 'usbh', 'pex']),
    };
    this._lua = this._caps.lua;
    this._el.querySelector('.console-eval').hidden = !this._caps.lua;
    this.menuBar?.sync();
  }

  onDisconnect() { this.add('info', 'app', 'connection lost', 'warn'); }

  add(kind, src, text, level, mod = '') {
    if (kind === 'pex' && mod) this._registerPexMod(mod);
    this.lines.push({ t: new Date(), kind, src, text: String(text), level, mod });
    if (this.lines.length > MAX_LINES) this.lines.splice(0, this.lines.length - MAX_LINES);
    this._dirty = true;
  }

  async _refreshTargets() {
    try {
      const r = await this.ws.call('script.list');
      const keep = this._target.value;
      this._target.length = 1;
      for (const s of r.scripts || []) {
        if (!s.running) continue;
        const o = document.createElement('option');
        o.value = o.textContent = s.name;
        this._target.appendChild(o);
      }
      this._target.value = keep;
    } catch { /* offline */ }
  }

  async _refreshPexModules() {
    try {
      const r = await this.ws.call('pex.list');
      for (const m of r?.modules || []) {
        if (m?.name) this._registerPexMod(m.name);
      }
    } catch { /* board may not have pex.list */ }
  }

  async _eval() {
    const chunk = this._chunk.value.trim();
    if (!chunk) return;
    this.add('lua', '>', chunk);
    try {
      const params = { chunk };
      if (this._target.value) params.script = this._target.value;
      const r = await this.ws.call('script.eval', params);
      this.add('lua', r.ok ? '=' : '!', r.value ?? '', r.ok ? undefined : 'error');
    } catch (e) {
      this.add('lua', '!', e.message, 'error');
    }
    this._chunk.select();
  }

  copyAll() {
    const shown = this.lines.filter((l) => this._shown(l));
    if (!shown.length) { toast('Nothing to copy'); return; }
    const text = shown.map((l) => `${l.t.toTimeString().slice(0, 8)} ${l.src} ${l.text}`).join('\n');
    copyWithToast(text, `Copied ${shown.length} line${shown.length === 1 ? '' : 's'}`);
  }

  onShow() {
    this.ws.setInterest?.(this._interestKey, ['log', 'script', 'pex', 'net', 'mdns', 'classic']);
    this._applyCaps(this.app?.sysInfo);
    if (this._caps.pex && this.ws?.connected) this._refreshPexModules();
    this._redraw();
  }

  onHide() {
    this.menuBar?.close();
    this.ws.clearInterest?.(this._interestKey);
  }

  dispose() {
    this.onHide();
    this._ro?.disconnect?.();
    this.menuBar?.destroy();
    for (const off of this._busOffs) off?.();
    this._busOffs = [];
  }

  render() {
    if (this._dirty) this._redraw();
  }

  _toBottom() {
    this._log.scrollTop = this._log.scrollHeight;
    this._ownTop = this._log.scrollTop;
  }

  _shown(l) {
    if (this._catEnabled[l.kind] === false) return false;
    if (l.kind === 'pex' && l.mod && this._hiddenPexMods.has(l.mod)) return false;
    return true;
  }

  _redraw() {
    this._dirty = false;
    const atBottom = this._stick !== false;
    const frag = document.createDocumentFragment();
    let shownCount = 0;
    for (const l of this.lines) {
      if (!this._shown(l)) continue;
      shownCount++;
      const row = document.createElement('div');
      row.className = `console-line${l.level ? ' lvl-' + l.level : ''}`;
      const t = document.createElement('span');
      t.className = 'dim';
      t.textContent = l.t.toTimeString().slice(0, 8) + ' ';
      const s = document.createElement('span');
      s.className = 'console-src';
      s.textContent = l.src + ' ';
      const m = document.createElement('span');
      m.textContent = l.text;
      row.append(t, s, m);
      frag.appendChild(row);
    }
    this._log.replaceChildren(frag);
    this._countSlot.textContent = shownCount === this.lines.length
      ? `${shownCount} line${shownCount === 1 ? '' : 's'}`
      : `${shownCount} / ${this.lines.length} lines`;
    this.menuBar?.sync();
    if (atBottom) this._toBottom();
  }
}
