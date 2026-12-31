import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

import * as swdMod from '../../../pex/modules/swd/web/index.js';
import * as mcuMod from '../../../pex/modules/mcu_commander/web/index.js';
import * as bleMod from '../../../pex/modules/mcumgr_ble/web/index.js';

const here = dirname(fileURLToPath(import.meta.url));
const SWD_PATH = resolve(here, '../../../pex/modules/swd/web/index.js');
const MCU_PATH = resolve(here, '../../../pex/modules/mcu_commander/web/index.js');
const BLE_PATH = resolve(here, '../../../pex/modules/mcumgr_ble/web/index.js');

/* ---- Minimal self-contained DOM mock with focus, selectors, and bubbling -- */

function createMiniDom() {
  const styles = new Map();
  let activeElement = null;

  class MiniEvent {
    constructor(type, init = {}) {
      this.type = type;
      this.bubbles = init.bubbles ?? true;
      this.cancelable = init.cancelable ?? true;
      this.defaultPrevented = false;
      this._stopped = false;
      this.target = null;
      this.currentTarget = null;
      Object.assign(this, init);
    }
    preventDefault() { this.defaultPrevented = true; }
    stopPropagation() { this._stopped = true; }
  }

  function matchSimple(el, sel) {
    sel = sel.trim();
    if (!sel) return false;
    // Handle :not(...)
    const notMatches = [];
    sel = sel.replace(/:not\(([^)]+)\)/g, (_, inner) => {
      notMatches.push(inner.trim());
      return '';
    });
    for (const nm of notMatches) {
      if (nm === ':disabled' && el.disabled) return false;
      if (nm === '[hidden]' && el.hidden) return false;
    }
    // Tag
    const tagM = sel.match(/^[a-zA-Z0-9_-]+/);
    if (tagM && el.tagName !== tagM[0].toUpperCase()) return false;
    // Classes
    for (const m of sel.matchAll(/\.([a-zA-Z0-9_-]+)/g)) {
      if (!el.classList.contains(m[1])) return false;
    }
    // Attributes [attr] or [attr="val"]
    for (const m of sel.matchAll(/\[([a-zA-Z0-9_-]+)(?:="([^"]*)")?\]/g)) {
      const attr = m[1];
      const want = m[2];
      if (attr === 'hidden') {
        if (!el.hidden) return false;
        continue;
      }
      const val = el.getAttribute(attr);
      if (val == null) return false;
      if (want !== undefined && val !== want) return false;
    }
    return true;
  }

  function matchesSelector(el, selector) {
    for (const group of selector.split(',')) {
      const parts = group.trim().split(/\s+/).filter(Boolean);
      if (!parts.length) continue;
      if (!matchSimple(el, parts[parts.length - 1])) continue;
      let cur = el.parentElement;
      let ok = true;
      for (let i = parts.length - 2; i >= 0; i--) {
        while (cur && !matchSimple(cur, parts[i])) cur = cur.parentElement;
        if (!cur) { ok = false; break; }
        cur = cur.parentElement;
      }
      if (ok) return true;
    }
    return false;
  }

  function parseHtmlInto(parent, html) {
    const tokens = [];
    const re = /<!--[\s\S]*?-->|<\/([a-zA-Z0-9-]+)\s*>|<([a-zA-Z0-9-]+)([^>]*?)(\/?)>|([^<]+)/g;
    let m;
    while ((m = re.exec(html))) {
      if (m[1]) tokens.push({ kind: 'close', tag: m[1].toLowerCase() });
      else if (m[2]) tokens.push({ kind: 'open', tag: m[2].toLowerCase(), attrs: m[3], self: !!m[4] });
      else if (m[5]) tokens.push({ kind: 'text', text: m[5] });
    }
    const voidTags = new Set(['input', 'br', 'hr', 'img', 'meta', 'link']);
    const stack = [parent];
    for (const tk of tokens) {
      const top = stack[stack.length - 1];
      if (tk.kind === 'text') {
        const t = tk.text;
        if (t) top.appendChild(doc.createTextNode(t));
      } else if (tk.kind === 'close') {
        for (let i = stack.length - 1; i >= 1; i--) {
          if (stack[i].tagName.toLowerCase() === tk.tag) {
            stack.length = i;
            break;
          }
        }
      } else {
        const el = doc.createElement(tk.tag);
        const attrRe = /([a-zA-Z0-9_:-]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'=<>`]+)))?/g;
        let am;
        while ((am = attrRe.exec(tk.attrs))) {
          const name = am[1];
          const val = am[2] ?? am[3] ?? am[4] ?? '';
          if (name === 'class') el.className = val;
          else if (name === 'hidden') el.hidden = true;
          else if (name === 'disabled') el.disabled = true;
          else if (name === 'checked') el.checked = true;
          else if (name === 'selected') el.selected = true;
          else if (name === 'value') el.value = val;
          else if (name === 'type') el.type = val;
          else if (name === 'placeholder') el.placeholder = val;
          else if (name === 'tabindex') el.tabIndex = Number(val);
          else el.setAttribute(name, val);
        }
        top.appendChild(el);
        if (!tk.self && !voidTags.has(tk.tag)) stack.push(el);
      }
    }
  }

  class MiniNode {
    constructor(nodeType, tagName = '') {
      this.nodeType = nodeType;
      this.tagName = tagName.toUpperCase();
      this.parentElement = null;
      this.parentNode = null;
      this.childNodes = [];
      this._attrs = new Map();
      this._listeners = new Map();
      this.style = {};
      this.hidden = false;
      this.disabled = false;
      this.checked = false;
      this.selected = false;
      this.type = this.tagName === 'INPUT' ? 'text' : '';
      this.value = '';
      this.placeholder = '';
      this.scrollTop = 0;
      this.scrollHeight = 400;
      this.clientHeight = 200;
      this._text = '';
      this._classes = new Set();
      this._selectedIndex = 0;
      this.dataset = new Proxy({}, {
        get: (_, prop) => {
          const attr = 'data-' + String(prop).replace(/[A-Z]/g, (c) => '-' + c.toLowerCase());
          return this._attrs.has(attr) ? this._attrs.get(attr) : undefined;
        },
        set: (_, prop, val) => {
          const attr = 'data-' + String(prop).replace(/[A-Z]/g, (c) => '-' + c.toLowerCase());
          this._attrs.set(attr, String(val));
          return true;
        },
      });
      this.classList = {
        add: (...cs) => cs.forEach((c) => c && this._classes.add(c)),
        remove: (...cs) => cs.forEach((c) => this._classes.delete(c)),
        contains: (c) => this._classes.has(c),
        toggle: (c, force) => {
          const on = force === undefined ? !this._classes.has(c) : !!force;
          if (on) this._classes.add(c); else this._classes.delete(c);
          return on;
        },
      };
    }

    get isConnected() {
      let cur = this;
      while (cur) {
        if (cur === doc.body || cur === doc.head) return true;
        cur = cur.parentNode;
      }
      return false;
    }

    [Symbol.for('nodejs.util.inspect.custom')]() {
      const cls = this.className ? '.' + this.className.split(/\s+/).join('.') : '';
      return `<${this.tagName.toLowerCase() || '#node'}${cls}>`;
    }

    get className() { return [...this._classes].join(' '); }
    set className(v) {
      this._classes.clear();
      for (const c of String(v || '').split(/\s+/).filter(Boolean)) this._classes.add(c);
    }

    get id() { return this._attrs.get('id') || ''; }
    set id(v) { this._attrs.set('id', String(v)); }

    get tabIndex() { return this._attrs.has('tabindex') ? Number(this._attrs.get('tabindex')) : -1; }
    set tabIndex(v) { this._attrs.set('tabindex', String(v)); }

    get children() { return this.childNodes.filter((n) => n.nodeType === 1); }

    get options() {
      return this.childNodes.filter((n) => n.tagName === 'OPTION');
    }

    get value() {
      if (this.tagName === 'SELECT') {
        if (this._val !== undefined) return this._val;
        const sel = this.options.find((o) => o.selected) || this.options[0];
        return sel ? sel.value : '';
      }
      return this._val ?? '';
    }
    set value(v) {
      this._val = String(v ?? '');
    }

    get textContent() {
      if (this.nodeType === 3) return this._text;
      return this.childNodes.map((c) => c.textContent).join('');
    }
    set textContent(v) {
      if (this.nodeType === 3) { this._text = String(v ?? ''); return; }
      for (const c of this.childNodes) { c.parentElement = null; c.parentNode = null; }
      this.childNodes = [];
      if (v !== '' && v != null) this.appendChild(doc.createTextNode(String(v)));
    }

    set innerHTML(html) {
      for (const c of this.childNodes) { c.parentElement = null; c.parentNode = null; }
      this.childNodes = [];
      if (html) parseHtmlInto(this, String(html));
    }
    get innerHTML() { return this.textContent; }

    setAttribute(k, v) {
      const kl = String(k).toLowerCase();
      if (kl === 'class') { this.className = v; return; }
      this._attrs.set(kl, String(v));
    }
    getAttribute(k) {
      const kl = String(k).toLowerCase();
      if (kl === 'class') return this.className;
      return this._attrs.has(kl) ? this._attrs.get(kl) : null;
    }
    hasAttribute(k) { return this.getAttribute(k) !== null; }
    removeAttribute(k) { this._attrs.delete(String(k).toLowerCase()); }

    appendChild(child) {
      if (child.nodeType === 11) {
        const kids = [...child.childNodes];
        for (const k of kids) this.appendChild(k);
        return child;
      }
      if (child.parentNode) {
        const ix = child.parentNode.childNodes.indexOf(child);
        if (ix >= 0) child.parentNode.childNodes.splice(ix, 1);
      }
      child.parentNode = this;
      child.parentElement = this.nodeType === 1 ? this : null;
      this.childNodes.push(child);
      if (this.tagName === 'HEAD' && child.tagName === 'STYLE' && child.id) {
        styles.set(child.id, child);
      }
      return child;
    }
    append(...nodes) {
      for (const n of nodes) this.appendChild(typeof n === 'string' ? doc.createTextNode(n) : n);
    }
    replaceChildren(...nodes) {
      for (const c of this.childNodes) {
        if (activeElement && (c === activeElement || c.contains?.(activeElement))) {
          activeElement = doc.body;
        }
        c.parentElement = null;
        c.parentNode = null;
      }
      this.childNodes = [];
      this.append(...nodes);
    }
    remove() {
      if (this.id) styles.delete(this.id);
      if (!this.parentNode) return;
      const ix = this.parentNode.childNodes.indexOf(this);
      if (ix >= 0) this.parentNode.childNodes.splice(ix, 1);
      this.parentNode = null;
      this.parentElement = null;
    }

    contains(other) {
      for (let cur = other; cur; cur = cur.parentNode) {
        if (cur === this) return true;
      }
      return false;
    }

    matches(sel) { return this.nodeType === 1 && matchesSelector(this, sel); }
    closest(sel) {
      for (let cur = this; cur && cur.nodeType === 1; cur = cur.parentElement) {
        if (matchesSelector(cur, sel)) return cur;
      }
      return null;
    }

    querySelectorAll(sel) {
      const out = [];
      const walk = (n) => {
        for (const c of n.childNodes) {
          if (c.nodeType === 1) {
            if (matchesSelector(c, sel)) out.push(c);
            walk(c);
          }
        }
      };
      walk(this);
      return out;
    }
    querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }

    addEventListener(type, fn) {
      if (!this._listeners.has(type)) this._listeners.set(type, []);
      this._listeners.get(type).push(fn);
    }
    dispatchEvent(ev) {
      ev.target = ev.target || this;
      let cur = this;
      while (cur) {
        ev.currentTarget = cur;
        for (const fn of [...(cur._listeners.get(ev.type) || [])]) fn(ev);
        if (ev._stopped || !ev.bubbles) break;
        cur = cur.parentElement;
      }
      return !ev.defaultPrevented;
    }

    click() {
      if (this.disabled) return;
      this.dispatchEvent(new MiniEvent('click', { bubbles: true }));
    }
    focus() {
      if (this.disabled || this.hidden) return;
      const prev = activeElement;
      activeElement = this;
      if (prev !== this) {
        this.dispatchEvent(new MiniEvent('focusin', { bubbles: true }));
      }
    }
    blur() {
      if (activeElement === this) activeElement = doc.body;
    }
    select() { this._selectedAll = true; }
  }

  const doc = {
    head: new MiniNode(1, 'head'),
    body: new MiniNode(1, 'body'),
    get activeElement() { return activeElement; },
    set activeElement(v) { activeElement = v; },
    createElement(tag) { return new MiniNode(1, tag); },
    createTextNode(text) {
      const n = new MiniNode(3, '');
      n._text = String(text ?? '');
      return n;
    },
    createDocumentFragment() { return new MiniNode(11, ''); },
    getElementById(id) { return styles.get(id) || null; },
  };
  activeElement = doc.body;

  function fireKey(target, key, opts = {}) {
    const ev = new MiniEvent('keydown', { key, code: opts.code || '', altKey: !!opts.altKey, ctrlKey: !!opts.ctrlKey, metaKey: !!opts.metaKey, shiftKey: !!opts.shiftKey, bubbles: true });
    target.dispatchEvent(ev);
    return ev;
  }

  return { doc, styles, fireKey, MiniEvent };
}

function makeFakeBus() {
  const subs = new Map();
  return {
    on(topic, fn) {
      if (!subs.has(topic)) subs.set(topic, new Set());
      subs.get(topic).add(fn);
      return () => subs.get(topic)?.delete(fn);
    },
    emit(topic, data) {
      for (const fn of subs.get(topic) || []) fn(data);
    },
    dispose() { subs.clear(); },
  };
}

function makeFakeUi(confirmResult = true) {
  const hints = new Map();
  const confirms = [];
  let refreshCount = 0;
  return {
    hints,
    confirms,
    get refreshCount() { return refreshCount; },
    registerHints(id, h, opts) {
      hints.set(id, { h, opts });
      return () => { hints.delete(id); };
    },
    unregisterHints(id) { hints.delete(id); },
    refreshHints() { refreshCount++; },
    async confirm(opts) {
      confirms.push(opts);
      // Simulate dialog stealing focus while open
      if (globalThis.document) globalThis.document.activeElement = globalThis.document.body;
      return typeof confirmResult === 'function' ? confirmResult(opts) : confirmResult;
    },
  };
}

/* ---- Tests ---------------------------------------------------------------- */

test('all three MCU/SWD/MCUmgr PEX UIs have zero external imports and body[data-kbd] focus styles', async () => {
  const sources = await Promise.all([
    readFile(SWD_PATH, 'utf8'),
    readFile(MCU_PATH, 'utf8'),
    readFile(BLE_PATH, 'utf8'),
  ]);
  const importRe = /^\s*import\s+.+\s+from\s+['"]/m;
  const dynImportRe = /\bimport\s*\(/;
  for (const [name, src] of [['swd', sources[0]], ['mcu_commander', sources[1]], ['mcumgr_ble', sources[2]]]) {
    assert.equal(importRe.test(src), false, `${name} must have zero static imports`);
    assert.equal(dynImportRe.test(src), false, `${name} must have zero dynamic imports`);
    assert.match(src, /body\[data-kbd\][\s\S]*:focus-visible/, `${name} must style :focus-visible under body[data-kbd]`);
    assert.match(src, /registerHints/, `${name} must register contextual keyboard hints`);
  }
});

test('swd_rtt: hints lifecycle, shortcuts, drawers, confirm dialogs, and focus preservation across live re-renders', async () => {
  const prevDoc = globalThis.document;
  const { doc, fireKey } = createMiniDom();
  globalThis.document = doc;
  let fakeApp = null;
  try {
    const ui = makeFakeUi(true);
    const wsCalls = [];
    const bus = makeFakeBus();
    fakeApp = {
      ws: {
        connected: true,
        on: (t, fn) => bus.on(t, fn),
        async call(op, params) {
          wsCalls.push({ op, params });
          if (op === 'fs.list' && params.path === 'sd/rtt_logs') {
            return { entries: [{ name: 'boot_01.log', size: 1024 }, { name: 'boot_02.log', size: 2048 }] };
          }
          if (op === 'fs.list') return { entries: [] };
          if (op === 'fs.read') return { data: Buffer.from('saved line\n').toString('base64'), eof: true };
          return {};
        },
      },
      ui,
      addWindow(id, meta, factory) { this._winFactory = factory; },
      removeWindow() {},
    };

    swdMod.register(fakeApp);
    const host = doc.createElement('div');
    doc.body.appendChild(host);
    const win = fakeApp._winFactory(host);

    // Hint registration under exact WIN_ID 'swd_rtt'
    assert.ok(ui.hints.has('swd_rtt'), 'swd_rtt registered contextual hints');
    const baseHints = ui.hints.get('swd_rtt').h();
    assert.ok(baseHints.some((h) => h.keys === 'i' && /input/i.test(h.label)));
    assert.ok(baseHints.some((h) => h.keys === '/' && /filter/i.test(h.label)));

    // Shortcut 'i' focuses RTT command input, updates dynamic hints, Escape returns to terminal
    win._term.focus();
    fireKey(win._term, 'i');
    assert.equal(doc.activeElement, win._cmd);
    const cmdHints = ui.hints.get('swd_rtt').h();
    assert.ok(cmdHints.some((h) => h.keys === 'Esc' && /leave input/i.test(h.label)));

    // Typing 'c' or '/' inside command input must NOT trigger window shortcuts
    win._lines.push({ ch: 0, ts: '00:00:00.000', segs: [{ text: 'hello' }], plain: 'hello', kind: 'rtt' });
    fireKey(win._cmd, 'c');
    assert.equal(win._lines.length, 1, 'typing c in command input must not clear log');
    fireKey(win._cmd, '/');
    assert.equal(doc.activeElement, win._cmd, 'typing / in command input must not jump to filter');

    // Escape leaves RTT input and returns focus to terminal
    fireKey(win._cmd, 'Escape');
    assert.equal(doc.activeElement, win._term);

    // Shortcut '/' focuses filter, Escape returns to terminal
    fireKey(win._term, '/');
    assert.equal(doc.activeElement, win._filter);
    fireKey(win._filter, 'Escape');
    assert.equal(doc.activeElement, win._term);

    // Shortcut 'p' toggles pause, 'G' resumes latest, 'c' clears log
    fireKey(win._term, 'p');
    assert.equal(win._paused, true);
    fireKey(win._term, 'G', { code: 'KeyG', shiftKey: true });
    assert.equal(win._paused, false);
    fireKey(win._term, 'c');
    assert.equal(win._lines.length, 0);

    // Alt+i must NOT be captured by 'i' shortcut
    fireKey(win._term, 'i', { altKey: true });
    assert.equal(doc.activeElement, win._term);

    // Focus preservation across live RTT streaming (_renderChannelControls)
    win._applyRttStatus({ active: true, attached: true, cb_addr: 0x20001000, up: 2, down: 1 });
    const chips = win._chansEl.querySelectorAll('.rtt-ch');
    assert.equal(chips.length, 2);
    assert.equal(chips[1].getAttribute('aria-pressed'), 'true');
    chips[1].focus();
    assert.equal(doc.activeElement, chips[1]);
    // Simulate incoming RTT chunk -> _fullRedraw() -> _renderChannelControls()
    win._onUp({ ch: 1, hex: '48690a' });
    assert.equal(doc.activeElement, chips[1], 'channel chip keeps focus during RTT streaming');
    // ArrowLeft moves between channel chips
    fireKey(chips[1], 'ArrowLeft');
    assert.equal(doc.activeElement, chips[0]);

    // Focus handoff when active button becomes disabled
    win._applyCaps({ connected: true, target: 'rp2350', drivers: ['spi', 'gpio'] });
    win._btnDisc.focus();
    assert.equal(doc.activeElement, win._btnDisc);
    win._applyCaps({ connected: false, target: 'rp2350', drivers: ['spi', 'gpio'] });
    assert.equal(win._btnDisc.disabled, true);
    assert.equal(doc.activeElement, win._btnConn, 'focus hands off from disabled Disconnect to Connect');

    // Open Saved Logs drawer, navigate rows with arrows, preserve focus on refresh, confirm on Delete, Escape closes drawer
    win._btnLogs.click();
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(win._logsBox.hidden, false);
    assert.equal(win._btnLogs.getAttribute('aria-expanded'), 'true');
    const logRows = win._logListEl.querySelectorAll('.rtt-log-item');
    assert.equal(logRows.length, 2);
    assert.equal(logRows[0].tabIndex, 0);
    assert.equal(logRows[0].getAttribute('role'), 'option');
    logRows[0].focus();
    fireKey(logRows[0], 'ArrowDown');
    assert.equal(doc.activeElement, logRows[1]);
    assert.equal(logRows[1].getAttribute('aria-selected'), 'true');
    const secondPath = logRows[1].dataset.logPath;

    // Refresh preserves focus on the same saved log path
    await win.refreshSavedLogs();
    assert.equal(doc.activeElement.dataset.logPath, secondPath, 'saved log refresh preserves row focus');

    // Space opens saved log -> banner shows -> Escape closes drawer first, second Escape returns to live
    fireKey(doc.activeElement, ' ');
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(win._viewingFile, secondPath);
    fireKey(doc.activeElement, 'Escape');
    assert.equal(win._logsBox.hidden, true);
    assert.equal(doc.activeElement, win._btnLogs, 'Escape closes drawer and restores toggle button focus');
    fireKey(win._btnLogs, 'Escape');
    assert.equal(win._viewingFile, null, 'second Escape returns to live view');
    assert.equal(doc.activeElement, win._term);

    // eraseEfr32Device uses app.ui.confirm and restores focus
    win._setDrawerOpen(win._unlockBox, win._btnUnlock, true);
    win._ruErase.focus();
    await win.eraseEfr32Device();
    assert.ok(ui.confirms.some((c) => /erase/i.test(c.title)), 'erase uses app.ui.confirm');
    assert.equal(doc.activeElement, win._ruErase, 'focus restored after erase confirm');

    // Clean disposal removes hints
    swdMod.unregister(fakeApp);
    assert.equal(ui.hints.has('swd_rtt'), false, 'swd_rtt hints disposed on unregister');
  } finally {
    if (fakeApp) swdMod.unregister(fakeApp);
    globalThis.document = prevDoc;
  }
});

test('mcu_commander: tablist ArrowLeft/Right switching, Flasher confirm & file focus, RTT shortcuts, Memory bitfield focus preservation', async () => {
  const prevDoc = globalThis.document;
  const prevFetch = globalThis.fetch;
  const { doc, fireKey } = createMiniDom();
  globalThis.document = doc;
  globalThis.fetch = async (url) => ({
    ok: true,
    async json() {
      if (String(url).includes('/api/sd/')) {
        return { files: [{ name: 'app.bin', size: 4096 }, { name: 'bundle.tar', size: 8192 }] };
      }
      return { files: [] };
    },
  });
  try {
    const ui = makeFakeUi(true);
    const tabs = new Map();
    const opened = [];
    const wsCalls = [];
    const fakeApp = {
      ui,
      registerEditorTab(path, spec) { tabs.set(path, spec); },
      unregisterEditorTab(path) { tabs.delete(path); },
      registerPexMenuItems() {},
      unregisterPexMenuItems() {},
      openEditorTab(path) { opened.push(path); },
    };
    const fakeWs = {
      connected: true,
      async call(op, params) {
        wsCalls.push({ op, params });
        if (op === 'mcu.backends') {
          return {
            active: 'swd_rp2350',
            backends: [{ module: 'swd_rp2350', family: 'rp2350', state: 'running', caps: ['swd', 'flash_bin', 'rtt', 'mem', 'gpio'] }],
            media: { lfs_ok: true, lfs_free: 65536, sd_state: 'mounted' },
          };
        }
        if (op === 'mcu.mem' && params.action === 'read32') return { val: 0x00000005, hex: '0x00000005' };
        return { ok: true };
      },
    };

    mcuMod.register(fakeApp);

    // 1. Flasher tab
    const flashEl = doc.createElement('div');
    doc.body.appendChild(flashEl);
    const flashTab = tabs.get('pex://mcu-flasher').create(flashEl, { app: fakeApp, ws: fakeWs, bus: makeFakeBus(), path: 'pex://mcu-flasher' });
    assert.equal(flashTab.context(), 'pex://mcu-flasher');
    assert.ok(ui.hints.has('pex://mcu-flasher'));
    assert.equal(ui.hints.get('pex://mcu-flasher').opts.inherit, 'editor');

    // Tablist ArrowRight switches from Flasher -> RTT
    const tabBtns = flashEl.querySelectorAll('.mcu-tab');
    assert.equal(tabBtns.length, 4);
    assert.equal(tabBtns[0].getAttribute('role'), 'tab');
    assert.equal(tabBtns[0].getAttribute('aria-selected'), 'true');
    tabBtns[0].focus();
    fireKey(tabBtns[0], 'ArrowRight');
    assert.equal(opened[0], 'pex://mcu-rtt', 'ArrowRight on tablist opens next MCU Commander tab');

    // Scan files, navigate with arrows, preserve focus on rescan, confirm before flashing
    await flashTab.scanFiles();
    const fileBtns = flashEl.querySelectorAll('.mcu-file');
    assert.equal(fileBtns.length, 2);
    assert.equal(fileBtns[0].getAttribute('role'), 'option');
    fileBtns[0].focus();
    fireKey(fileBtns[0], 'ArrowDown');
    assert.equal(doc.activeElement, fileBtns[1]);
    fileBtns[1].click();
    assert.equal(flashTab._path.value, 'sd:/bundle.tar');
    await flashTab.scanFiles();
    assert.equal(doc.activeElement.dataset.path, 'sd:/bundle.tar', 'file list focus preserved on rescan');

    flashTab._btnGo.focus();
    await flashTab.startFlash();
    assert.ok(ui.confirms.some((c) => /flash/i.test(c.title)), 'Flash Target prompts via app.ui.confirm');
    assert.equal(doc.activeElement, flashTab._btnGo, 'focus restored to Flash Target button after confirm');
    assert.ok(wsCalls.some((c) => c.op === 'mcu.flash' && c.params.action === 'start'));

    // 2. RTT tab (onShow consumes pending tab focus from Flasher -> RTT switch)
    const rttEl = doc.createElement('div');
    doc.body.appendChild(rttEl);
    const rttTab = tabs.get('pex://mcu-rtt').create(rttEl, { app: fakeApp, ws: fakeWs, bus: makeFakeBus(), path: 'pex://mcu-rtt' });
    rttTab.onShow();
    assert.equal(doc.activeElement.dataset.mcuTab, 'rtt', 'onShow focuses active tab button after keyboard tab switch');
    fireKey(rttTab._out, 'i');
    assert.equal(doc.activeElement, rttTab._cmd, 'i focuses MCU RTT input');
    fireKey(rttTab._cmd, 'Escape');
    assert.equal(doc.activeElement, rttTab._out, 'Escape leaves RTT input to log pane');

    // 3. Memory tab: toggling bitfield preserves exact button & keyboard focus
    const memEl = doc.createElement('div');
    doc.body.appendChild(memEl);
    const memTab = tabs.get('pex://mcu-memory').create(memEl, { app: fakeApp, ws: fakeWs, bus: makeFakeBus(), path: 'pex://mcu-memory' });
    const bits = memEl.querySelectorAll('.mcu-bit');
    assert.equal(bits.length, 32);
    const bit0 = bits[31];
    assert.equal(bit0.dataset.bit, '0');
    bit0.focus();
    bit0.click();
    assert.equal(doc.activeElement, bit0, 'toggling bit 0 keeps focus on bit 0 button');
    assert.equal(bit0.getAttribute('aria-pressed'), 'true');
    assert.equal(memTab._val.value, '0x00000001');
    fireKey(bit0, 'ArrowLeft');
    assert.equal(doc.activeElement, bits[30], 'ArrowLeft moves across 32-bit bitfield');

    // 4. Peripherals tab
    const ioEl = doc.createElement('div');
    doc.body.appendChild(ioEl);
    const ioTab = tabs.get('pex://mcu-io').create(ioEl, { app: fakeApp, ws: fakeWs, bus: makeFakeBus(), path: 'pex://mcu-io' });
    assert.ok(ui.hints.has('pex://mcu-io'));

    // Cleanup disposes all 4 hints
    flashTab.dispose();
    rttTab.dispose();
    memTab.dispose();
    ioTab.dispose();
    mcuMod.unregister(fakeApp);
    for (const p of ['pex://mcu-flasher', 'pex://mcu-rtt', 'pex://mcu-memory', 'pex://mcu-io']) {
      assert.equal(ui.hints.has(p), false, `hint ${p} cleaned up`);
    }
  } finally {
    globalThis.document = prevDoc;
    globalThis.fetch = prevFetch;
  }
});

test('mcumgr_ble: focusable local file button, slot row focus preservation across re-renders, confirms, shortcuts & hints', async () => {
  const prevDoc = globalThis.document;
  const prevFetch = globalThis.fetch;
  const { doc, fireKey } = createMiniDom();
  globalThis.document = doc;
  globalThis.fetch = async () => ({
    ok: true,
    async json() { return { files: [{ name: 'zephyr.signed.bin', size: 32768 }] }; },
  });
  try {
    const ui = makeFakeUi(true);
    const tabs = new Map();
    const wsCalls = [];
    const fakeApp = {
      ui,
      registerEditorTab(path, spec) { tabs.set(path, spec); },
      unregisterEditorTab(path) { tabs.delete(path); },
      registerPexMenuItems() {},
      unregisterPexMenuItems() {},
    };
    const fakeWs = {
      connected: true,
      async call(op, params) {
        wsCalls.push({ op, params });
        return { ok: true };
      },
    };
    const bus = makeFakeBus();

    bleMod.register(fakeApp);
    const host = doc.createElement('div');
    doc.body.appendChild(host);
    const tab = tabs.get('pex://mcumgr-ble').create(host, { app: fakeApp, ws: fakeWs, bus, path: 'pex://mcumgr-ble' });

    assert.equal(tab.context(), 'pex://mcumgr-ble');
    assert.ok(ui.hints.has('pex://mcumgr-ble'));
    assert.equal(ui.hints.get('pex://mcumgr-ble').opts.inherit, 'editor');

    // Local .bin picker is a real keyboard-focusable button
    const localBtn = host.querySelector('.b-local-btn');
    assert.equal(localBtn.tagName, 'BUTTON');

    // Render MCUboot image slots -> rows are focusable, arrow navigable, focus preserved across SMP updates
    const sampleSlots = [
      { image: 0, slot: 0, version: '1.0.0', hash: 'aaaa111122223333', active: true, confirmed: true, bootable: true },
      { image: 0, slot: 1, version: '1.1.0', hash: 'bbbb444455556666', active: false, confirmed: false, pending: false, bootable: true },
    ];
    bus.emit('mcumgr.rsp', { op: 'list', images: sampleSlots });
    const slotRows = host.querySelectorAll('.mble-slot');
    assert.equal(slotRows.length, 2);
    assert.equal(slotRows[0].tabIndex, 0);
    assert.equal(slotRows[0].getAttribute('role'), 'option');
    slotRows[0].focus();
    fireKey(slotRows[0], 'ArrowDown');
    assert.equal(doc.activeElement, slotRows[1]);
    assert.equal(slotRows[1].getAttribute('aria-selected'), 'true');

    // Focus Confirm button inside slot 1, emit another SMP list refresh -> focus stays on slot 1's Confirm button!
    const confBtn = slotRows[1].querySelector('[data-act="confirm"]');
    assert.ok(confBtn);
    confBtn.focus();
    bus.emit('mcumgr.rsp', { op: 'list', images: sampleSlots });
    assert.equal(doc.activeElement.dataset.act, 'confirm');
    assert.equal(doc.activeElement.closest('.mble-slot').dataset.slotKey, '0:1', 'slot button focus preserved across SMP re-render');

    // Confirming slot uses app.ui.confirm and restores focus
    await tab.confirmSlot(sampleSlots[1]);
    assert.ok(ui.confirms.some((c) => /confirm/i.test(c.title)));
    assert.ok(wsCalls.some((c) => c.op === 'mcumgr.cmd' && c.params.op === 'confirm'));

    // OS Reset uses app.ui.confirm and restores focus
    const rstBtn = host.querySelector('.b-reset');
    rstBtn.focus();
    await tab.resetTarget();
    assert.ok(ui.confirms.some((c) => /reset/i.test(c.title)));
    assert.equal(doc.activeElement, rstBtn);
    assert.ok(wsCalls.some((c) => c.op === 'mcumgr.cmd' && c.params.op === 'reset'));

    // Shortcuts: '/' focuses target input, Escape leaves to log, 'r' lists slots, 'c' clears log
    tab._log.focus();
    fireKey(tab._log, '/');
    assert.equal(doc.activeElement, tab._target);
    fireKey(tab._target, 'Escape');
    assert.equal(doc.activeElement, tab._log);
    wsCalls.length = 0;
    fireKey(tab._log, 'r');
    assert.ok(wsCalls.some((c) => c.op === 'mcumgr.cmd' && c.params.op === 'list'));
    fireKey(tab._log, 'c');
    assert.equal(tab._log.textContent, '');

    // Progress bar aria-valuenow updates on mcumgr.progress
    bus.emit('mcumgr.progress', { pct: 64 });
    assert.equal(host.querySelector('.mble-prog').getAttribute('aria-valuenow'), '64');

    // File list focus preservation on rescan
    await tab.scanFiles();
    const fileBtn = host.querySelector('.b-files .mble-item');
    fileBtn.focus();
    await tab.scanFiles();
    assert.equal(doc.activeElement.dataset.path, 'sd:/zephyr.signed.bin');

    // Dispose & unregister cleans up hints
    tab.dispose();
    bleMod.unregister(fakeApp);
    assert.equal(ui.hints.has('pex://mcumgr-ble'), false);
  } finally {
    globalThis.document = prevDoc;
    globalThis.fetch = prevFetch;
  }
});
