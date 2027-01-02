import { test } from 'node:test';
import assert from 'node:assert/strict';

// Lightweight HTML-parsing DOM harness for genuine DOM/CSS/event testing of
// LogDialog, ExportCsvDialog, PdExportDialog, NewProfileDialog, BlockGroups,
// Dialog z-index stacking, UsbMeterGraphWindow, and UsbMeterPdWindow.
function installTestDom() {
  const VOID_TAGS = new Set(['input', 'col', 'br', 'hr', 'img', 'line', 'path', 'rect', 'circle']);

  class MockClassList {
    constructor(el) { this._el = el; this._set = new Set(); }
    _syncFromClassName(str) {
      this._set = new Set(String(str || '').split(/\s+/).filter(Boolean));
    }
    _syncToClassName() {
      this._el._className = [...this._set].join(' ');
    }
    add(...a) { a.forEach((x) => x && this._set.add(x)); this._syncToClassName(); }
    remove(...a) { a.forEach((x) => this._set.delete(x)); this._syncToClassName(); }
    toggle(x, f) {
      const on = f === undefined ? !this._set.has(x) : !!f;
      if (on) this._set.add(x); else this._set.delete(x);
      this._syncToClassName();
      return on;
    }
    contains(x) { return this._set.has(x); }
  }

  function decodeEntities(s) {
    return String(s)
      .replace(/&amp;/g, '&')
      .replace(/&lt;/g, '<')
      .replace(/&gt;/g, '>')
      .replace(/&quot;/g, '"')
      .replace(/&times;/g, '×');
  }

  function parseHtmlInto(parent, html) {
    parent.children = [];
    const stack = [parent];
    const tokenRe = /<!--[\s\S]*?-->|<\/([a-zA-Z0-9_-]+)\s*>|<([a-zA-Z0-9_-]+)((?:\s+[^<>]*?)?)(\/?)\s*>|([^<]+)/g;
    let m;
    while ((m = tokenRe.exec(String(html))) !== null) {
      if (m[0].startsWith('<!--')) continue;
      if (m[1]) {
        const closeTag = m[1].toUpperCase();
        for (let i = stack.length - 1; i >= 1; i--) {
          if (stack[i].tagName === closeTag) {
            stack.length = i;
            break;
          }
        }
        continue;
      }
      if (m[2]) {
        const tag = m[2].toLowerCase();
        const attrStr = m[3] || '';
        const selfClose = m[4] === '/' || VOID_TAGS.has(tag);
        const el = new MockEl(tag);
        const attrRe = /([a-zA-Z0-9_:-]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'>]+)))?/g;
        let am;
        while ((am = attrRe.exec(attrStr)) !== null) {
          const k = am[1];
          const v = am[2] !== undefined ? decodeEntities(am[2]) : (am[3] !== undefined ? decodeEntities(am[3]) : (am[4] ?? ''));
          if (k === 'class') el.className = v;
          else if (k === 'id') el.id = v;
          else if (k === 'type') el.type = v;
          else if (k === 'name') el.name = v;
          else if (k === 'value') el.value = v;
          else if (k === 'title') el.title = v;
          else if (k === 'hidden') el.hidden = true;
          else if (k === 'disabled') el.disabled = true;
          else if (k === 'checked') el.checked = true;
          else if (k === 'selected') el.selected = true;
          else if (k === 'open') el.open = true;
          el.setAttribute(k, v);
        }
        stack[stack.length - 1].appendChild(el);
        if (!selfClose) stack.push(el);
        continue;
      }
      if (m[5]) {
        const txt = decodeEntities(m[5]);
        if (txt.trim() || stack[stack.length - 1].tagName === 'OPTION' || stack[stack.length - 1].tagName === 'SPAN') {
          const cur = stack[stack.length - 1];
          cur._text = (cur._text || '') + txt;
        }
      }
    }
    // Sync initial <select> value from selected option or first option
    const syncSelects = (node) => {
      if (node.tagName === 'SELECT') {
        const opts = node.options;
        const selOpt = opts.find((o) => o.selected) || opts[0];
        if (selOpt) node.value = selOpt.value;
      }
      for (const c of node.children) syncSelects(c);
    };
    syncSelects(parent);
  }

  function matchSimpleSelector(el, sel) {
    let rest = sel.trim();
    if (!rest) return false;
    // Tag prefix
    const tagM = rest.match(/^([a-zA-Z0-9_-]+)/);
    if (tagM) {
      if (el.tagName !== tagM[1].toUpperCase()) return false;
      rest = rest.slice(tagM[0].length);
    }
    while (rest.length) {
      if (rest.startsWith('.')) {
        const cm = rest.match(/^\.([a-zA-Z0-9_-]+)/);
        if (!cm) return false;
        if (!el.classList.contains(cm[1])) return false;
        rest = rest.slice(cm[0].length);
      } else if (rest.startsWith('#')) {
        const im = rest.match(/^#([a-zA-Z0-9_-]+)/);
        if (!im) return false;
        if (el.id !== im[1]) return false;
        rest = rest.slice(im[0].length);
      } else if (rest.startsWith('[')) {
        const am = rest.match(/^\[([a-zA-Z0-9_-]+)(?:="([^"]*)")?\]/);
        if (!am) return false;
        const attrName = am[1];
        const attrVal = am[2];
        const actual = el.getAttribute(attrName);
        if (attrVal === undefined) {
          if (actual === null) return false;
        } else {
          if (actual !== attrVal) return false;
        }
        rest = rest.slice(am[0].length);
      } else if (rest.startsWith(':not(')) {
        const nm = rest.match(/^:not\(([^)]+)\)/);
        if (!nm) return false;
        const inner = nm[1].trim();
        if (inner === ':disabled' && el.disabled) return false;
        rest = rest.slice(nm[0].length);
      } else if (rest.startsWith(':checked')) {
        if (!el.checked) return false;
        rest = rest.slice(':checked'.length);
      } else if (rest.startsWith(':disabled')) {
        if (!el.disabled) return false;
        rest = rest.slice(':disabled'.length);
      } else {
        return false;
      }
    }
    return true;
  }

  function matchesSelector(el, selector) {
    const parts = selector.split(',').map((s) => s.trim()).filter(Boolean);
    for (const part of parts) {
      const tokens = part.split(/\s+/).filter(Boolean);
      if (tokens.length === 1) {
        if (matchSimpleSelector(el, tokens[0])) return true;
      } else {
        // Descendant chain right-to-left
        if (!matchSimpleSelector(el, tokens[tokens.length - 1])) continue;
        let cur = el.parentNode;
        let ti = tokens.length - 2;
        while (cur && ti >= 0) {
          if (matchSimpleSelector(cur, tokens[ti])) ti--;
          cur = cur.parentNode;
        }
        if (ti < 0) return true;
      }
    }
    return false;
  }

  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.id = '';
      this._className = '';
      this.classList = new MockClassList(this);
      this.children = [];
      this.parentNode = null;
      this.style = { setProperty(k, v) { this[k] = v; } };
      this.dataset = {};
      this.attributes = {};
      this.hidden = false;
      this.disabled = false;
      this.checked = false;
      this.selected = false;
      this.open = false;
      this.draggable = false;
      this.type = '';
      this.name = '';
      this.value = '';
      this.title = '';
      this.download = '';
      this.href = '';
      this.clientWidth = 600;
      this.clientHeight = 260;
      this.scrollTop = 0;
      this.scrollHeight = 400;
      this.offsetParent = {};
      this._listeners = new Map();
      this._text = '';
      this._html = '';
    }
    get isConnected() {
      let n = this;
      while (n) {
        if (n === globalThis.document.body || n === globalThis.document.head) return true;
        n = n.parentNode;
      }
      return false;
    }
    get parentElement() { return this.parentNode; }
    get className() { return this._className; }
    set className(v) {
      this._className = String(v || '');
      this.classList._syncFromClassName(this._className);
    }
    get innerHTML() { return this._html; }
    set innerHTML(v) {
      this._html = String(v);
      this._text = '';
      parseHtmlInto(this, this._html);
    }
    get textContent() {
      if (this.children.length) {
        return (this._text || '') + this.children.map((c) => c.textContent).join('');
      }
      return this._text;
    }
    set textContent(v) {
      this._text = String(v ?? '');
      this.children = [];
    }
    get options() {
      return this.children.filter((c) => c.tagName === 'OPTION');
    }
    contains(node) {
      if (!node) return false;
      if (node === this) return true;
      return this.children.some((c) => c.contains?.(node));
    }
    appendChild(c) {
      if (!c || typeof c !== 'object') return c;
      if (c.tagName === 'FRAG') {
        for (const ch of [...c.children]) this.appendChild(ch);
        c.children = [];
        return c;
      }
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      if (this.tagName === 'SELECT' && c.tagName === 'OPTION' && this.value === '') {
        this.value = c.value;
      }
      return c;
    }
    insertBefore(c, ref) {
      if (!ref || ref.parentNode !== this) return this.appendChild(c);
      if (c.parentNode) c.parentNode.removeChild(c);
      const idx = this.children.indexOf(ref);
      c.parentNode = this;
      this.children.splice(idx, 0, c);
      return c;
    }
    prepend(c) {
      if (!c || typeof c !== 'object') return c;
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.unshift(c);
      return c;
    }
    append(...nodes) { for (const n of nodes) this.appendChild(n); }
    removeChild(c) {
      const i = this.children.indexOf(c);
      if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; }
      return c;
    }
    remove() { this.parentNode?.removeChild(this); }
    replaceChildren(...nodes) {
      for (const c of this.children) c.parentNode = null;
      this.children = [];
      this._text = '';
      this.append(...nodes);
      if (this.tagName === 'SELECT') {
        const opts = this.options;
        if (!opts.some((o) => o.value === this.value) && opts.length) {
          this.value = opts[0].value;
        }
      }
    }
    setAttribute(k, v) {
      const s = String(v ?? '');
      this.attributes[k] = s;
      if (k.startsWith('data-')) {
        const camel = k.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
        this.dataset[camel] = s;
      }
    }
    getAttribute(k) {
      if (k === 'open' && this.open) return '';
      if (k === 'disabled' && this.disabled) return '';
      if (k === 'hidden' && this.hidden) return '';
      if (k === 'name' && this.name) return this.name;
      if (k === 'type' && this.type) return this.type;
      if (k.startsWith('data-')) {
        const camel = k.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
        if (camel in this.dataset) return String(this.dataset[camel]);
      }
      return k in this.attributes ? this.attributes[k] : null;
    }
    hasAttribute(k) { return this.getAttribute(k) !== null; }
    removeAttribute(k) {
      delete this.attributes[k];
      if (k.startsWith('data-')) {
        const camel = k.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
        delete this.dataset[camel];
      }
    }
    focus() { globalThis.document.activeElement = this; }
    blur() { if (globalThis.document.activeElement === this) globalThis.document.activeElement = globalThis.document.body; }
    scrollIntoView() {}
    getClientRects() { return this.hidden ? [] : [{ width: 100, height: 24 }]; }
    getBoundingClientRect() { return { left: 0, top: 0, width: this.clientWidth, height: this.clientHeight, right: this.clientWidth, bottom: this.clientHeight }; }
    getContext() {
      return {
        save() {}, restore() {}, scale() {}, clearRect() {}, fillRect() {}, strokeRect() {},
        beginPath() {}, moveTo() {}, lineTo() {}, closePath() {}, stroke() {}, fill() {}, clip() {},
        rect() {}, setLineDash() {}, fillText() {}, measureText: (s) => ({ width: String(s).length * 7 }),
      };
    }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    click() {
      if (this.disabled) return;
      if (this.tagName === 'A' && this.download) {
        globalThis.__capturedDownloads.push({ filename: this.download, href: this.href });
      }
      if (this.tagName === 'INPUT' && this.type === 'checkbox') {
        this.checked = !this.checked;
        this.dispatchEvent('change');
        return;
      }
      if (this.tagName === 'INPUT' && this.type === 'radio') {
        if (this.name) {
          let root = this;
          while (root.parentNode) root = root.parentNode;
          for (const r of root.querySelectorAll(`input[name="${this.name}"]`)) {
            r.checked = (r === this);
          }
        } else {
          this.checked = true;
        }
        this.dispatchEvent('change');
        return;
      }
      this.dispatchEvent('click');
    }
    dispatchEvent(evName, payload = {}) {
      const ev = {
        type: evName,
        target: payload.target || this,
        currentTarget: this,
        bubbles: true,
        stopped: false,
        defaultPrevented: false,
        preventDefault() { this.defaultPrevented = true; },
        stopPropagation() { this.stopped = true; },
        stopImmediatePropagation() { this.stopped = true; },
        ...payload,
      };
      let node = this;
      while (node) {
        ev.currentTarget = node;
        for (const fn of [...(node._listeners.get(evName) || [])]) {
          fn(ev);
        }
        if (ev.stopped || evName === 'focus' || evName === 'blur') break;
        node = node.parentNode;
      }
      return ev;
    }
    closest(sel) {
      let cur = this;
      while (cur) {
        if (matchesSelector(cur, sel)) return cur;
        cur = cur.parentNode;
      }
      return null;
    }
    _walk(pred, out = []) {
      for (const c of this.children) {
        if (pred(c)) out.push(c);
        c._walk(pred, out);
      }
      return out;
    }
    querySelectorAll(sel) {
      return this._walk((c) => matchesSelector(c, sel));
    }
    querySelector(sel) {
      return this.querySelectorAll(sel)[0] || null;
    }
  }

  const ls = new Map();
  globalThis.localStorage = {
    getItem: (k) => (ls.has(k) ? ls.get(k) : null),
    setItem: (k, v) => ls.set(k, String(v)),
    removeItem: (k) => ls.delete(k),
    clear: () => ls.clear(),
  };

  const blobsByUrl = new Map();
  let urlSeq = 0;
  globalThis.__capturedDownloads = [];
  globalThis.__blobsByUrl = blobsByUrl;
  globalThis.URL = {
    createObjectURL: (blob) => {
      const u = `blob:test/${++urlSeq}`;
      blobsByUrl.set(u, blob);
      return u;
    },
    revokeObjectURL: () => {},
  };

  const body = new MockEl('body');
  const head = new MockEl('head');
  globalThis.document = {
    createElement: (tag) => new MockEl(tag),
    createElementNS: (_ns, tag) => new MockEl(tag),
    createDocumentFragment: () => new MockEl('frag'),
    createTextNode: (t) => ({ textContent: String(t) }),
    getElementById: (id) => body.querySelector(`#${id}`) || head.querySelector(`#${id}`),
    querySelector: (s) => body.querySelector(s),
    querySelectorAll: (s) => body.querySelectorAll(s),
    addEventListener() {},
    removeEventListener() {},
    head,
    body,
    activeElement: body,
  };
  globalThis.window = globalThis;
  globalThis.window.addEventListener = () => {};
  globalThis.window.removeEventListener = () => {};
  globalThis.window.innerWidth = 1024;
  globalThis.window.innerHeight = 768;
  globalThis.window.matchMedia = () => ({ matches: false, addEventListener() {}, removeEventListener() {} });
  globalThis.requestAnimationFrame = (fn) => setTimeout(fn, 0);
  globalThis.cancelAnimationFrame = (id) => clearTimeout(id);
  globalThis.ResizeObserver = class { observe() {} disconnect() {} };
}

installTestDom();

const { UsbMeterStore, WIN_IDS } = await import('../src/state.js');
const { defaultChannels, encodeSampleBatch, normalizeMeter } = await import('../src/protocol.js');
const { SampleRing, PdRing, UsbRing } = await import('../src/ring.js');
const { LogDialog, fmtHMSDuration, fmtBytes } = await import('../src/modals/log-dialog.js');
const { ExportCsvDialog } = await import('../src/modals/export-csv-dialog.js');
const { PdExportDialog } = await import('../src/modals/pd-export-dialog.js');
const { UsbMeterGraphWindow } = await import('../src/windows/graph-win.js');
const { UsbMeterPdWindow } = await import('../src/windows/pd-win.js');
const { GRAPH_EXPORT_PROFILES_PATH, PD_EXPORT_STORAGE_KEY } = await import('../src/export-profiles.js');
const { graphDeps } = await import('../src/graph-deps.js');

function resetGlobals() {
  localStorage.clear();
  globalThis.__capturedDownloads.length = 0;
  globalThis.__blobsByUrl.clear();
  document.body.replaceChildren();
}

function makeFakeApp(ws, { confirmResult = true, lfsFiles = new Map() } = {}) {
  const dialogs = [];
  const shown = [];
  const confirmCalls = [];
  const app = {
    ws,
    dialogs,
    registerDialog(dlg) {
      dialogs.push(dlg);
      return dlg;
    },
    addWindow() {},
    removeWindow() {},
    show(id) { shown.push(id); },
    popover: null,
    peerFs: {
      async read(path) {
        if (lfsFiles.has(path)) return { ok: true, text: lfsFiles.get(path) };
        return { ok: false, status: 404 };
      },
      async write(path, data) {
        lfsFiles.set(path, typeof data === 'string' ? data : new TextDecoder().decode(data));
        return { ok: true };
      },
      async remove(path) {
        lfsFiles.delete(path);
        return { ok: true };
      },
    },
    ui: {
      async confirm(opts) {
        confirmCalls.push(opts);
        return typeof confirmResult === 'function' ? confirmResult(opts) : confirmResult;
      },
    },
  };
  return { app, shown, confirmCalls, lfsFiles };
}

test('1 & 2. Manage Logs: 3 collapsible sections, pulsating rec dot, SD/QFP SVG icons (no storage text), hh:mm:ss, sizes, Open/Export/Delete + confirm', async () => {
  resetGlobals();
  const deleteCalls = [];
  let confirmNext = false;

  const sessions = [
    {
      session_id: 'live_rec_1',
      serial: '022862',
      model: 'KM003C',
      source: 'sd',
      active: true,
      mlog_bytes: 5_242_880,
      dur_us: 15_934_000_000, // 04:25:34
      t_start_us: 1_000_000,
      t_end_us: 15_935_000_000,
      has_pd: true,
    },
    {
      session_id: 'cap_buf_2',
      serial: 'D81640',
      model: 'KM001',
      source: 'ram',
      active: false,
      mlog_bytes: 421_888, // 412.0 KB
      dur_us: 135_000_000, // 00:02:15
      t_start_us: 2_000_000,
      t_end_us: 137_000_000,
      has_pd: false,
    },
    {
      session_id: 'unknown_dur_3',
      serial: '022862',
      model: 'KM003C',
      source: 'sd',
      active: false,
      mlog_bytes: 512,
      dur_us: 0,
      t_start_us: 0,
      t_end_us: 0,
      has_pd: false,
    },
  ];

  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', free_bytes: 1e9, total_bytes: 4e9, sessions: 3 } };
      if (op === 'usb_meter.log_sessions') return { sessions, scanning: false };
      if (op === 'usb_meter.log_delete') { deleteCalls.push(params); return { ok: true }; }
      return { ok: true };
    },
  };

  const { app, confirmCalls } = makeFakeApp(ws, { confirmResult: () => confirmNext });
  const store = new UsbMeterStore(app, { graphDeps });
  store.sdLogs = { sessions, meter_recordings: [], scanning: false };

  const dlg = new LogDialog(store);
  dlg.open();

  // Verify 3 collapsible <details class="sect"> sections & zero inline Export section
  const sects = dlg._body.querySelectorAll('details.sect');
  assert.equal(sects.length, 3, 'Manage Logs has exactly 3 collapsible <details class="sect"> sections');
  assert.deepEqual(
    sects.map((s) => s.dataset.sect),
    ['auto', 'sessions', 'cache'],
  );
  assert.deepEqual(
    sects.map((s) => s.querySelector('summary').textContent.trim()),
    ['Automatic Logging', 'Stored Sessions', 'Cache Management'],
  );
  assert.equal(sects[1].open, true, 'Stored Sessions is open by default');
  assert.equal(dlg._q('exp-session'), null, 'Old inline Export section removed from LogDialog');
  assert.ok(dlg._q('dev-apply').classList.contains('btn-primary'), 'Apply button uses prominent btn-primary style');

  // Verify responsive table rows
  const table = dlg._q('sessions').querySelector('table.um-sess-table');
  assert.ok(table, 'Stored Sessions renders <table class="um-sess-table">');
  const rows = table.querySelectorAll('tr.um-sess-row');
  assert.equal(rows.length, 3);

  // Row 0: active SD recording
  assert.ok(rows[0].querySelector('.um-rec-dot'), 'Active session has pulsating .um-rec-dot in col 1');
  assert.ok(rows[0].querySelector('svg.um-store-sd[data-storage="sd"]'), 'SD row shows SD card SVG icon');
  assert.equal(rows[0].querySelector('svg.um-store-flash'), null);
  assert.equal(rows[0].querySelector('.um-sess-id-wrap').children.length, 2, 'Session col has only SVG icon + session ID (no storage text)');
  assert.equal(rows[0].querySelector('.um-sess-name').textContent, 'live_rec_1');
  assert.equal(rows[0].querySelector('.um-sess-dur').textContent, '04:25:34');
  assert.equal(rows[0].querySelector('.um-sess-size').textContent, '5.0 MB');
  assert.equal(rows[0].querySelector('[data-del]').disabled, true, 'Active recording Delete button is disabled');

  // Row 1: non-active RAM/internal flash session
  assert.equal(rows[1].querySelector('.um-rec-dot'), null, 'Inactive session has NO .um-rec-dot');
  assert.ok(rows[1].querySelector('svg.um-store-flash[data-storage="flash"]'), 'Internal/RAM row shows SPI QFP chip SVG icon');
  assert.equal(rows[1].querySelector('svg.um-store-sd'), null);
  assert.equal(rows[1].querySelector('.um-sess-id-wrap').children.length, 2, 'Session col has only SVG icon + session ID (no storage text)');
  assert.equal(rows[1].querySelector('.um-sess-name').textContent, 'cap_buf_2');
  assert.equal(rows[1].querySelector('.um-sess-dur').textContent, '00:02:15');
  assert.equal(rows[1].querySelector('.um-sess-size').textContent, '412.0 KB');
  assert.equal(rows[1].querySelector('[data-del]').disabled, false);

  // Row 2: unknown duration -> --:--:-- and B size
  assert.equal(rows[2].querySelector('.um-sess-dur').textContent, '--:--:--');
  assert.equal(rows[2].querySelector('.um-sess-size').textContent, '512 B');

  // Helper exports check
  assert.equal(fmtHMSDuration(15_934_000_000), '04:25:34');
  assert.equal(fmtHMSDuration(0), '--:--:--');
  assert.equal(fmtBytes(512), '512 B');

  // Delete confirmation: Cancel does NOT delete; Confirm DOES delete
  const delBtn1 = rows[1].querySelector('[data-del]');
  confirmNext = false;
  delBtn1.click();
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(confirmCalls.length, 1, 'Delete triggered askConfirm');
  assert.equal(deleteCalls.length, 0, 'Cancelling confirm does NOT call logDelete');

  confirmNext = true;
  delBtn1.click();
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(confirmCalls.length, 2);
  assert.equal(deleteCalls.length, 1, 'Confirming delete calls logDelete');
  assert.equal(deleteCalls[0].session_id, 'cap_buf_2');
  assert.equal(deleteCalls[0].source, 'ram');

  dlg.dispose();
  store.dispose();
});

test('3. Clicking Export on an unopened SD row stacks ExportCsvDialog, disables Visible Data, has no Session dropdown, and exports that exact SD entry', async () => {
  resetGlobals();
  const queryCalls = [];
  const chs = defaultChannels({ cc: true, dpdm: true });
  const sdSamples = [
    { tUs: 10_000_000, seq: 1, values: new Int32Array([5_000_000, 1_000_000, 600_000, 600_000, 1_500_000, 0]) },
    { tUs: 11_000_000, seq: 2, values: new Int32Array([9_000_000, 2_000_000, 600_000, 600_000, 1_500_000, 0]) },
  ];
  const encodedSd = encodeSampleBatch(sdSamples, 6);

  const sessions = [
    {
      session_id: 'b3664_3',
      serial: '022862',
      model: 'KM003C',
      source: 'sd',
      active: false,
      mlog_bytes: 20480,
      dur_us: 1_000_000,
      t_start_us: 10_000_000,
      t_end_us: 11_000_000,
      has_pd: false,
    },
  ];

  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: 1 } };
      if (op === 'usb_meter.log_sessions') return { sessions, scanning: false };
      if (op === 'usb_meter.log_query') {
        queryCalls.push(params);
        return { fmt: 1, n_ch: 6, n: 2, done: true, b64: encodedSd };
      }
      return { ok: true };
    },
  };

  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, {
    graphDeps,
    loadLogDialog: async () => ({ LogDialog, ExportCsvDialog, PdExportDialog }),
  });
  store.sdLogs = { sessions, meter_recordings: [], scanning: false };

  const logDlg = await store.openLogDialog();
  await new Promise((r) => setTimeout(r, 15));

  // Click Export button on unopened SD row 0
  const expBtn = logDlg._q('sessions').querySelector('[data-export="0"]');
  assert.ok(expBtn, 'SD row has Export icon button');
  expBtn.click();
  await new Promise((r) => setTimeout(r, 25));

  const expDlg = store._exportDialog;
  assert.ok(expDlg && expDlg.isOpen, 'ExportCsvDialog opened over Manage Logs');
  assert.ok(
    Number(expDlg._dlg._overlay.style.zIndex) > Number(logDlg._dlg._overlay.style.zIndex),
    'ExportCsvDialog stacks cleanly ABOVE Manage Logs via z-index',
  );
  assert.equal(expDlg._body.querySelector('[data-el="exp-session"]'), null, 'NO redundant Session dropdown');
  assert.ok(expDlg._q('target-info').textContent.includes('b3664_3'), 'Target header shows exact SD session');
  assert.equal(expDlg._q('range-visible').disabled, true, 'Visible Data is disabled for unopened SD session');
  assert.equal(expDlg._q('range-all').checked, true, 'All Data is checked by default');
  assert.ok(expDlg._q('range-visible-lbl').classList.contains('is-disabled'));

  // Run export and verify exact RPC parameters + CSV content
  await expDlg._runExport();
  assert.equal(queryCalls.length, 1);
  assert.equal(queryCalls[0].serial, '022862');
  assert.equal(queryCalls[0].session_id, 'b3664_3');
  assert.equal(queryCalls[0].source, 'sd');
  assert.equal(globalThis.__capturedDownloads.length, 1);
  assert.equal(globalThis.__capturedDownloads[0].filename, '022862-b3664_3.csv');

  const blob = globalThis.__blobsByUrl.get(globalThis.__capturedDownloads[0].href);
  const text = await blob.text();
  const lines = text.trim().split('\n');
  assert.equal(lines.length, 3, 'Header + 2 data rows exported from SD entry');
  assert.ok(lines[0].startsWith('t_s,vbus_v,ibus_a,'), `Expected default header, got: ${lines[0]}`);
  assert.ok(lines[1].includes('5.000000,1.000000'));
  assert.ok(lines[2].includes('9.000000,2.000000'));

  store.dispose();
});

test('4 & 5. File -> Export CSV… from UsbMeterGraphWindow enables Visible Data, and live recording export handles All Data, Visible Data, CSV/TSV/JSON, timestamps & reordered channels', async () => {
  resetGlobals();
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'none' } };
      if (op === 'usb_meter.log_sessions') return { sessions: [], scanning: false };
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, {
    graphDeps,
    loadLogDialog: async () => ({ LogDialog, ExportCsvDialog, PdExportDialog }),
  });

  // Add a live KM003C meter with RAM samples (no SD needed!)
  const channels = defaultChannels({ cc: true, dpdm: true });
  const ring = new SampleRing(channels, 64);
  ring.pushSample(1_000_000, 1, [5_000_000, 500_000, 0, 0, 1_200_000, 0], 100_000_000, 0);
  ring.pushSample(2_000_000, 2, [12_000_000, 1_500_000, 0, 0, 1_200_000, 0], 200_000_000, 0);
  ring.pushSample(3_000_000, 3, [20_000_000, 3_000_000, 0, 0, 1_200_000, 0], 300_000_000, 0);
  const meterSession = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    name: 'KM003C',
    desc: normalizeMeter({ dev_id: 1, model: 'KM003C', serial: 'LIVE01', caps: { cc: true, dpdm: true, pd: true }, channels, streaming: true }),
    ring,
    pdRing: new PdRing(32),
    usbRing: new UsbRing(8),
    ringHoles: [],
    hist: null,
    captureT0Us: 1_000_000,
    lastLiveUs: 3_000_000,
  };
  store.meters.set(1, meterSession);
  store.selectedSourceId = 'meter:1';
  store.setViewWindow(1_500_000, 2_500_000, 600);

  // Build UsbMeterGraphWindow and verify File menu has renamed "Export CSV…"
  const hostEl = document.createElement('div');
  const graphWin = new UsbMeterGraphWindow(hostEl, store);
  const fileMenu = graphWin.menuBar.menus.find((m) => m.id === 'file');
  const exportItem = fileMenu.items.find((it) => it.act === 'open-export');
  assert.equal(exportItem.label, 'Export CSV…', 'File menu item renamed to Export CSV…');

  // Invoke File -> Export CSV…
  await graphWin._onMenuAction('open-export');
  await new Promise((r) => setTimeout(r, 25));

  const expDlg = store._exportDialog;
  assert.ok(expDlg && expDlg.isOpen, 'File -> Export CSV… opens dedicated ExportCsvDialog');
  assert.equal(expDlg._q('range-visible').disabled, false, 'Visible Data is ENABLED for currently open graph');
  assert.ok(expDlg._q('target-info').textContent.includes('Live · KM003C LIVE01'));

  // Reorder channels: move IBUS before VBUS, move dp/dm/cc1/cc2/energy to unused
  expDlg._groups.moveItem('ibus', 'export', 0);
  for (const id of ['dp', 'dm', 'cc1', 'cc2', 'energy']) {
    expDlg._groups.moveItem(id, 'unused');
  }

  // Test 1: All Data + TSV + rel_hms timestamp
  expDlg._q('exp-format').value = 'tsv';
  expDlg._q('exp-format').dispatchEvent('change');
  assert.equal(expDlg._q('exp-go').textContent, 'Export TSV', 'Primary button updates to Export TSV');
  expDlg._q('exp-ts').value = 'rel_hms';
  expDlg._q('exp-ts').dispatchEvent('change');

  await expDlg._runExport();
  const dl1 = globalThis.__capturedDownloads[0];
  assert.equal(dl1.filename, 'LIVE01.tsv');
  const tsvText = await globalThis.__blobsByUrl.get(dl1.href).text();
  const tsvLines = tsvText.trim().split('\n');
  assert.equal(tsvLines.length, 4, 'All Data exports header + all 3 live samples');
  assert.equal(tsvLines[0], 't_elapsed\tibus_a\tvbus_v', 'Custom channel order & rel_hms header honored');
  assert.equal(tsvLines[1], '00:00:00.000\t0.500000\t5.000000');
  assert.equal(tsvLines[3], '00:00:02.000\t3.000000\t20.000000');

  // Test 2: Visible Data + JSON + rel_ms timestamp
  expDlg._q('range-visible').click();
  assert.equal(expDlg._q('range-visible').checked, true);
  expDlg._q('exp-format').value = 'json';
  expDlg._q('exp-format').dispatchEvent('change');
  assert.equal(expDlg._q('exp-go').textContent, 'Export JSON');
  expDlg._q('exp-ts').value = 'rel_ms';
  expDlg._q('exp-ts').dispatchEvent('change');

  await expDlg._runExport();
  const dl2 = globalThis.__capturedDownloads[1];
  assert.equal(dl2.filename, 'LIVE01.json');
  const jsonRows = JSON.parse(await globalThis.__blobsByUrl.get(dl2.href).text());
  assert.equal(jsonRows.length, 1, 'Visible Data exports ONLY sample inside viewWindow [1.5s..2.5s]');
  assert.deepEqual(jsonRows[0], { t_ms: '1000.000', ibus_a: 1.5, vbus_v: 12 });

  graphWin.dispose();
  store.dispose();
});

test('6. Unavailable channels on KM001 (no CC1/CC2) are greyed out (disabled) in Unused without erasing profile definition', async () => {
  resetGlobals();
  const ws = { connected: true, on() { return () => {}; }, async call() { return {}; } };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });

  const km001Chs = defaultChannels({ cc: false, dpdm: true });
  const km001 = {
    id: 'meter:2',
    kind: 'meter',
    devId: 2,
    desc: normalizeMeter({ dev_id: 2, model: 'KM001', serial: 'KM1-99', caps: { cc: false, dpdm: true, pd: false }, channels: km001Chs }),
    ring: new SampleRing(km001Chs, 16),
    pdRing: new PdRing(8),
    usbRing: new UsbRing(8),
  };

  const expDlg = new ExportCsvDialog(store);
  expDlg.open(km001, { isCurrentGraph: true });

  const items = expDlg._groups.getItems();
  const cc1 = items.find((i) => i.id === 'cc1');
  const cc2 = items.find((i) => i.id === 'cc2');
  const vbus = items.find((i) => i.id === 'vbus');
  assert.equal(cc1.disabled, true, 'CC1 is disabled on KM001');
  assert.equal(cc1.group, 'unused', 'Disabled CC1 sits in Unused');
  assert.equal(cc2.disabled, true, 'CC2 is disabled on KM001');
  assert.equal(cc2.group, 'unused');
  assert.equal(vbus.disabled, undefined, 'VBUS remains enabled');
  assert.equal(vbus.group, 'export');

  // Verify DOM reflects .is-disabled and NO 'PEX' text anywhere
  const cards = expDlg._q('ch-groups-host').querySelectorAll('.bg-card');
  assert.equal(cards.length, 7);
  for (const c of cards) {
    assert.ok(!c.textContent.includes('PEX'), 'No PEX label on channel cards');
  }
  const cc1Card = cards.find((c) => c.dataset.bgId === 'cc1');
  assert.ok(cc1Card.classList.contains('is-disabled'));
  assert.equal(cc1Card.getAttribute('aria-disabled'), 'true');

  // Moving enabled items preserves cc1/cc2 inside saved profile's exportChannels!
  expDlg._groups.moveItem('ibus', 'export', 0);
  const activeProf = expDlg._profiles.profiles[expDlg._profiles.active];
  assert.ok(activeProf.exportChannels.includes('cc1'), 'Profile keeps cc1 for when switching back to KM003C');
  assert.ok(activeProf.exportChannels.includes('cc2'), 'Profile keeps cc2 for when switching back to KM003C');

  expDlg.dispose();
  store.dispose();
});

test('7. Header profile selector + "+" New Profile modal clones or starts from scratch, saves to LFS2, closes, and selects new profile', async () => {
  resetGlobals();
  const ws = { connected: true, on() { return () => {}; }, async call() { return {}; } };
  const { app, lfsFiles } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });

  const expDlg = new ExportCsvDialog(store);
  expDlg.open(null, { isCurrentGraph: false });
  await new Promise((r) => setTimeout(r, 15));

  // Verify .dlg-header-ctrl placed right before .modal-close in .modal-header
  const header = expDlg._dlg._overlay.querySelector('.modal-header');
  const closeIdx = header.children.findIndex((c) => c.classList.contains('modal-close'));
  const ctrlIdx = header.children.findIndex((c) => c.classList.contains('dlg-header-ctrl'));
  assert.ok(ctrlIdx >= 0 && ctrlIdx === closeIdx - 1, '.dlg-header-ctrl sits immediately before .modal-close');

  // Customize Default profile first (TSV + utc_iso)
  expDlg._q('exp-format').value = 'tsv';
  expDlg._q('exp-format').dispatchEvent('change');
  expDlg._q('exp-ts').value = 'utc_iso';
  expDlg._q('exp-ts').dispatchEvent('change');

  // Click '+' -> opens NewProfileDialog stacked above ExportCsvDialog
  expDlg._q('profile-add').click();
  assert.equal(expDlg._newProfDlg.isOpen, true);
  assert.ok(
    Number(expDlg._newProfDlg._dlg._overlay.style.zIndex) > Number(expDlg._dlg._overlay.style.zIndex),
    'New Profile modal stacks above Export CSV modal',
  );

  // Blank name rejected with error message
  expDlg._newProfDlg._q('prof-name').value = '   ';
  await expDlg._newProfDlg._submit();
  assert.equal(expDlg._newProfDlg.isOpen, true, 'Modal stays open on blank name');
  assert.equal(expDlg._newProfDlg._q('prof-err').hidden, false);

  // Clone from Default -> inherits TSV + utc_iso
  expDlg._newProfDlg._q('prof-name').value = 'Lab Clone';
  expDlg._newProfDlg._q('prof-source').value = 'Default';
  await expDlg._newProfDlg._submit();

  assert.equal(expDlg._newProfDlg.isOpen, false, 'New Profile modal closes after Create');
  assert.equal(expDlg._q('profile-pick').value, 'Lab Clone', 'Header dropdown switches to new profile');
  assert.equal(expDlg._q('exp-format').value, 'tsv', 'Cloned profile inherits format');
  assert.equal(expDlg._q('exp-ts').value, 'utc_iso', 'Cloned profile inherits timestamp format');

  // Verify saved to board LFS2 at cfg/usb_meter_export_profiles.json
  assert.ok(lfsFiles.has(GRAPH_EXPORT_PROFILES_PATH), 'Profiles saved to LFS2');
  const saved1 = JSON.parse(lfsFiles.get(GRAPH_EXPORT_PROFILES_PATH));
  assert.equal(saved1.active, 'Lab Clone');
  assert.equal(saved1.profiles['Lab Clone'].format, 'tsv');
  assert.equal(saved1.profiles['Lab Clone'].tsFormat, 'utc_iso');

  // Create second profile from scratch -> resets to default CSV + rel_s
  expDlg._q('profile-add').click();
  const sourceOpts = expDlg._newProfDlg._q('prof-source').options.map((o) => o.textContent);
  assert.ok(sourceOpts.includes('Start from scratch'));
  assert.ok(sourceOpts.includes('Clone from: Default'));
  assert.ok(sourceOpts.includes('Clone from: Lab Clone'));

  expDlg._newProfDlg._q('prof-name').value = 'Fresh Profile';
  expDlg._newProfDlg._q('prof-source').value = '';
  await expDlg._newProfDlg._submit();

  assert.equal(expDlg._q('profile-pick').value, 'Fresh Profile');
  assert.equal(expDlg._q('exp-format').value, 'csv');
  assert.equal(expDlg._q('exp-ts').value, 'rel_s');

  const saved2 = JSON.parse(lfsFiles.get(GRAPH_EXPORT_PROFILES_PATH));
  assert.equal(saved2.active, 'Fresh Profile');
  assert.equal(saved2.profiles['Fresh Profile'].format, 'csv');

  expDlg.dispose();
  store.dispose();
});

test('8. PdExportDialog stacks over ExportCsvDialog in config mode ("Close", no download, feeds interleave) and exports in export mode ("Export", downloads) from UsbMeterPdWindow', async () => {
  resetGlobals();
  const ws = { connected: true, on() { return () => {}; }, async call() { return {}; } };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, {
    graphDeps,
    loadLogDialog: async () => ({ LogDialog, ExportCsvDialog, PdExportDialog }),
  });

  // Live meter with 2 ADC samples and 1 PD message right between them
  const channels = defaultChannels({ cc: true, dpdm: true });
  const ring = new SampleRing(channels, 16);
  ring.pushSample(1_000_000, 1, [5_000_000, 1_000_000, 0, 0, 0, 0], 0, 0);
  ring.pushSample(3_000_000, 2, [9_000_000, 2_000_000, 0, 0, 0, 0], 0, 0);
  const pdRing = new PdRing(16);
  pdRing.push({ tUs: 2_000_000, kind: 'msg', sop: 0, dataLen: 2, dataHex: '6100' }); // GoodCRC

  const meterSession = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    desc: normalizeMeter({ dev_id: 1, model: 'KM003C', serial: 'PDTEST', caps: { cc: true, dpdm: true, pd: true }, channels, streaming: true }),
    ring,
    pdRing,
    usbRing: new UsbRing(8),
    captureT0Us: 1_000_000,
    lastLiveUs: 3_000_000,
  };
  store.meters.set(1, meterSession);
  store.selectedSourceId = 'meter:1';

  // Part A: Open ExportCsvDialog -> click 'USB PD Export Settings…' -> opens PdExportDialog in mode='config'
  const expDlg = await store.openExportDialog(meterSession, { isCurrentGraph: true });
  expDlg._q('exp-pd-cfg').click();
  await new Promise((r) => setTimeout(r, 25));

  const pdDlg = store._pdExportDialog;
  assert.ok(pdDlg && pdDlg.isOpen, 'PdExportDialog opened from ExportCsvDialog');
  assert.ok(
    Number(pdDlg._dlg._overlay.style.zIndex) > Number(expDlg._dlg._overlay.style.zIndex),
    'PdExportDialog stacks ABOVE ExportCsvDialog',
  );
  assert.equal(pdDlg._q('pd-scope-row').hidden, true, 'Scope hidden in config mode');
  assert.equal(pdDlg._q('pd-primary').textContent, 'Close', 'Primary button says Close in config mode');
  assert.ok(pdDlg._q('pd-primary').classList.contains('btn-primary'));

  // Reorder PD fields in config mode: keep ONLY ['message', 'data'] in Export
  for (const it of pdDlg._groups.getItems()) {
    if (it.group === 'export' && it.id !== 'message' && it.id !== 'data') {
      pdDlg._groups.moveItem(it.id, 'unused');
    }
  }
  pdDlg._groups.moveItem('data', 'export', 1);

  // Verify persisted immediately to browser localStorage
  const storedPd = JSON.parse(localStorage.getItem(PD_EXPORT_STORAGE_KEY));
  assert.deepEqual(storedPd.profiles[storedPd.active].exportFields, ['message', 'data']);

  // Click Close -> closes modal WITHOUT downloading anything!
  pdDlg._q('pd-primary').click();
  assert.equal(pdDlg.isOpen, false, 'Close button closes PdExportDialog');
  assert.equal(globalThis.__capturedDownloads.length, 0, 'Config mode Close does NOT download any file');

  // Now enable PD interleaving in ExportCsvDialog and export -> verify exact PD columns ['Message', 'Data'] interleaved!
  expDlg._q('exp-pd-interleave').checked = true;
  expDlg._q('exp-pd-interleave').dispatchEvent('change');
  await expDlg._runExport();

  assert.equal(globalThis.__capturedDownloads.length, 1);
  const interCsv = await globalThis.__blobsByUrl.get(globalThis.__capturedDownloads[0].href).text();
  const interLines = interCsv.trim().split('\n');
  assert.equal(interLines.length, 4, 'Header + ADC(1s) + PD(2s) + ADC(3s)');
  assert.ok(interLines[0].endsWith(',Message,Data'), `Interleaved header uses exact configured PD fields, got: ${interLines[0]}`);
  assert.ok(interLines[1].startsWith('ADC,0.000000,'));
  assert.ok(interLines[2].startsWith('PD,1.000000,') && interLines[2].endsWith(',GoodCRC,6100'), `PD row interleaved chronologically: ${interLines[2]}`);
  assert.ok(interLines[3].startsWith('ADC,2.000000,'));

  // Part B: Open PdExportDialog from UsbMeterPdWindow -> mode='export', button says 'Export', downloads file!
  globalThis.__capturedDownloads.length = 0;
  const pdHost = document.createElement('div');
  const pdWin = new UsbMeterPdWindow(pdHost, store);
  pdWin.onShow();
  pdWin.render();

  await pdWin._onMenuAction('export');
  await new Promise((r) => setTimeout(r, 25));

  assert.equal(pdDlg.isOpen, true);
  assert.equal(pdDlg._q('pd-scope-row').hidden, false, 'Scope visible in export mode');
  assert.equal(pdDlg._q('pd-primary').textContent, 'Export', 'Primary button says Export in export mode');

  // Click Export -> downloads pd-events.csv with our ['message', 'data'] fields and closes modal!
  pdDlg._q('pd-primary').click();
  assert.equal(pdDlg.isOpen, false, 'Export closes PdExportDialog after download');
  assert.equal(globalThis.__capturedDownloads.length, 1, 'Export downloads PD file');
  assert.equal(globalThis.__capturedDownloads[0].filename, 'pd-events.csv');

  const pdCsvText = await globalThis.__blobsByUrl.get(globalThis.__capturedDownloads[0].href).text();
  const pdCsvLines = pdCsvText.trim().split('\n');
  assert.equal(pdCsvLines[0], 'Message,Data');
  assert.equal(pdCsvLines[1], 'GoodCRC,6100');

  pdWin.dispose();
  store.dispose();
});

test('9. Stored Sessions table sorts by Name, Length, and Size (asc -> desc -> default) while keeping row actions pinned to original entries', async () => {
  resetGlobals();
  const sessions = [
    { session_id: 'b_mid', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 2_000_000, dur_us: 300_000_000 },
    { session_id: 'c_small', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 100_000, dur_us: 0 },
    { session_id: 'a_big', serial: '022862', model: 'KM003C', source: 'sd', active: true, mlog_bytes: 9_000_000, dur_us: 60_000_000 },
  ];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: 3 } };
      if (op === 'usb_meter.log_sessions') return { sessions, scanning: false };
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });
  store.sdLogs = { sessions, meter_recordings: [], scanning: false };
  const openedTargets = [];
  store.openExportDialog = (target, opts) => { openedTargets.push({ target, opts }); };

  const dlg = new LogDialog(store);
  dlg.open();

  const rowNames = () => dlg._q('sessions').querySelectorAll('tr.um-sess-row .um-sess-name').map((n) => n.textContent);
  const clickSort = (key) => {
    const btn = dlg._q('sessions').querySelector(`[data-sort="${key}"]`);
    assert.ok(btn, `Sort header button data-sort="${key}" exists`);
    btn.click();
  };

  assert.deepEqual(rowNames(), ['b_mid', 'c_small', 'a_big'], 'Default preserves incoming order');

  // Name: asc -> desc -> default
  clickSort('name');
  assert.deepEqual(rowNames(), ['a_big', 'b_mid', 'c_small'], 'Name asc');
  assert.equal(dlg._q('sessions').querySelector('th.um-sess-th-id').getAttribute('aria-sort'), 'ascending');
  clickSort('name');
  assert.deepEqual(rowNames(), ['c_small', 'b_mid', 'a_big'], 'Name desc');
  assert.equal(dlg._q('sessions').querySelector('th.um-sess-th-id').getAttribute('aria-sort'), 'descending');
  clickSort('name');
  assert.deepEqual(rowNames(), ['b_mid', 'c_small', 'a_big'], 'Name cycles back to default');

  // Length: asc -> desc (unknown duration stays at bottom)
  clickSort('duration');
  assert.deepEqual(rowNames(), ['a_big', 'b_mid', 'c_small'], 'Length asc (60s, 300s, unknown)');
  clickSort('duration');
  assert.deepEqual(rowNames(), ['b_mid', 'a_big', 'c_small'], 'Length desc (300s, 60s, unknown)');

  // Size: asc -> desc
  clickSort('size');
  assert.deepEqual(rowNames(), ['c_small', 'b_mid', 'a_big'], 'Size asc');
  clickSort('size');
  assert.deepEqual(rowNames(), ['a_big', 'b_mid', 'c_small'], 'Size desc');

  // Clicking Export on visual row 0 ('a_big', origIdx 2) exports 'a_big' (NOT 'b_mid'!)
  const firstExportBtn = dlg._q('sessions').querySelectorAll('[data-export]')[0];
  firstExportBtn.click();
  assert.equal(openedTargets.length, 1);
  assert.equal(openedTargets[0].target.sdRow.session_id, 'a_big', 'Sorted row Export targets exact underlying session');

  dlg.dispose();
  store.dispose();
});

test('10. Exporting reports live progress to Operations dialog (app.ui.startJob) and supports Abort cancellation', async () => {
  resetGlobals();
  const jobEvents = [];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: 1 } };
      if (op === 'usb_meter.log_sessions') return { sessions: [], scanning: false };
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  let lastJobCtl = null;
  app.ui.startJob = (title, opts = {}) => {
    const rec = { title, updates: [], state: 'run', doneLine: '', error: '', onAbort: opts.onAbort };
    jobEvents.push(rec);
    const handle = {
      set(line, progress) { rec.updates.push({ line, progress }); },
      done(line) { rec.state = 'done'; rec.doneLine = line; },
      fail(err) { rec.state = 'error'; rec.error = err; },
      aborted() { rec.state = 'aborted'; },
      request() { rec.state = 'aborting'; rec.onAbort?.(); },
    };
    lastJobCtl = { rec, handle };
    return handle;
  };

  const store = new UsbMeterStore(app, { graphDeps });
  const chs = defaultChannels({ cc: true, dpdm: true });
  let queryCalls = 0;
  let abortOnPage2 = false;
  store._callLogQueryPage = async (params) => {
    queryCalls++;
    const pageIdx = Number(params.cursor || 0);
    if (abortOnPage2 && pageIdx >= 200) {
      lastJobCtl.handle.request();
      await new Promise((r) => setTimeout(r, 5));
    }
    const samples = [
      { tUs: 1_000_000 + pageIdx * 1000, seq: pageIdx, values: [5_000_000, 1_000_000, 0, 0, 0, 0], energyNwh: 1000 },
      { tUs: 1_000_500 + pageIdx * 1000, seq: pageIdx + 1, values: [5_010_000, 1_010_000, 0, 0, 0, 0], energyNwh: 2000 },
    ];
    const encoded = encodeSampleBatch(samples, 6);
    const nextCursor = pageIdx + 200;
    return { fmt: 1, n_ch: 6, n: samples.length, b64: encoded, total: 400, cursor_next: nextCursor < 400 ? nextCursor : 0, done: nextCursor >= 400 };
  };

  const sdRow = { session_id: 'long_sd_1', serial: '022862', model: 'KM003C', source: 'sd', t_start_us: 1_000_000, t_end_us: 2_000_000, mlog_bytes: 50_000 };
  const expDlg = new ExportCsvDialog(store);
  expDlg.open({ kind: 'sd-entry', sdRow }, { isCurrentGraph: false });
  await expDlg._runExport();

  assert.equal(jobEvents.length, 1, 'ExportCsvDialog started an Operations job');
  assert.ok(jobEvents[0].title.includes('022862-long_sd_1.csv'));
  assert.ok(jobEvents[0].updates.length >= 2, `Reported multi-page progress updates, got ${jobEvents[0].updates.length}`);
  assert.equal(jobEvents[0].state, 'done');
  assert.ok(jobEvents[0].doneLine.includes('4 rows'));
  assert.equal(globalThis.__capturedDownloads.length, 1);

  // Now verify Abort from Operations cancels an in-flight export without downloading
  globalThis.__capturedDownloads.length = 0;
  abortOnPage2 = true;
  await expDlg._runExport();
  assert.equal(jobEvents.length, 2);
  assert.equal(jobEvents[1].state, 'aborted', 'Operations Abort settled job as aborted');
  assert.equal(globalThis.__capturedDownloads.length, 0, 'Aborted export does not download a file');

  // Verify PdExportDialog in export mode also reports to Operations
  const pdDlg = new PdExportDialog(store);
  pdDlg.open({
    mode: 'export',
    getRows: () => ({ rows: [{ id: 1, cells: { t: '0.000', message: 'GoodCRC', data: '6100' } }], leftOut: 0 }),
  });
  pdDlg._q('pd-primary').click();
  assert.equal(jobEvents.length, 3, 'PdExportDialog started an Operations job');
  assert.equal(jobEvents[2].state, 'done');
  assert.ok(jobEvents[2].doneLine.includes('1 rows'));

  pdDlg.dispose();
  expDlg.dispose();
  store.dispose();
});

test('11. Stored Sessions Wh column sorts asc/desc (unknown last) and supports quick inline rename', async () => {
  resetGlobals();
  const sessions = [
    { session_id: 'run_mid', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 200_000, dur_us: 120_000_000, energy_nwh: 500_000_000, has_energy: true },
    { session_id: 'run_none', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 100_000, dur_us: 60_000_000, energy_nwh: 0, has_energy: false },
    { session_id: 'run_hi', serial: '022862', model: 'KM003C', source: 'sd', active: true, mlog_bytes: 500_000, dur_us: 300_000_000, energy_nwh: 2_450_000_000, has_energy: true },
  ];
  const renameCalls = [];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: sessions.length } };
      if (op === 'usb_meter.log_sessions') return { sessions, scanning: false };
      if (op === 'usb_meter.log_rename') {
        renameCalls.push(params);
        const clean = String(params.new_name).trim().replace(/[^0-9A-Za-z_-]/g, '_');
        const hit = sessions.find((s) => s.serial === params.serial && s.session_id === params.session_id);
        if (hit) hit.session_id = clean;
        return { ok: true, serial: params.serial, old_session_id: params.session_id, session_id: clean };
      }
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });
  store.sdLogs = { sessions, meter_recordings: [], scanning: false };

  const dlg = new LogDialog(store);
  dlg.open();

  const rowNames = () => dlg._q('sessions').querySelectorAll('tr.um-sess-row .um-sess-name').map((n) => n.textContent);
  const whCells = () => dlg._q('sessions').querySelectorAll('tr.um-sess-row .um-sess-wh').map((n) => n.textContent);

  assert.deepEqual(whCells(), ['0.50Wh', '--', '2.45Wh'], 'Wh column renders formatted Wh and -- when unknown');

  // Sort by Wh ascending -> descending -> default
  const whSortBtn = dlg._q('sessions').querySelector('[data-sort="energy"]');
  assert.ok(whSortBtn, 'Wh sort header button exists');
  whSortBtn.click();
  assert.deepEqual(rowNames(), ['run_mid', 'run_hi', 'run_none'], 'Wh asc keeps unknown at bottom');
  assert.equal(dlg._q('sessions').querySelector('th.um-sess-th-wh').getAttribute('aria-sort'), 'ascending');
  dlg._q('sessions').querySelector('[data-sort="energy"]').click();
  assert.deepEqual(rowNames(), ['run_hi', 'run_mid', 'run_none'], 'Wh desc keeps unknown at bottom');
  assert.equal(dlg._q('sessions').querySelector('th.um-sess-th-wh').getAttribute('aria-sort'), 'descending');
  dlg._q('sessions').querySelector('[data-sort="energy"]').click();
  assert.deepEqual(rowNames(), ['run_mid', 'run_none', 'run_hi'], 'Wh sort cycles back to default');

  // Active row disables rename button
  const activeRenBtn = dlg._q('sessions').querySelector('[data-rename="2"]');
  assert.equal(activeRenBtn.disabled, true, 'Active session cannot be renamed');

  // Click Rename on inactive row 0 ('run_mid') -> inline input appears; Cancel closes cleanly
  dlg._q('sessions').querySelector('[data-rename="0"]').click();
  let inp = dlg._q('sessions').querySelector('.um-sess-rename-in');
  assert.ok(inp, 'Inline rename input rendered');
  assert.equal(inp.value, 'run_mid');
  dlg._q('sessions').querySelector('[data-rename-cancel]').click();
  assert.equal(dlg._q('sessions').querySelector('.um-sess-rename-in'), null, 'Cancel closes inline rename');

  // Re-open inline rename and commit via ✓ button
  dlg._q('sessions').querySelector('[data-rename="0"]').click();
  inp = dlg._q('sessions').querySelector('.um-sess-rename-in');
  inp.value = 'laptop charge 1';
  dlg._q('sessions').querySelector('[data-rename-ok]').click();
  await new Promise((r) => setTimeout(r, 10));

  assert.equal(renameCalls.length, 1);
  assert.equal(renameCalls[0].session_id, 'run_mid');
  assert.equal(renameCalls[0].new_name, 'laptop charge 1');
  assert.deepEqual(rowNames(), ['laptop_charge_1', 'run_none', 'run_hi'], 'Table reflects renamed session');

  dlg.dispose();
  store.dispose();
});

test('12. Restarting/starting recording resets graph ring, HistStore, captureT0Us, and Wh (including 0 nWh sample batches)', async () => {
  resetGlobals();
  let recState = 'recording';
  let sessionId = 's100_1';
  let energyNwh = 1_500_000_000;
  let chargeNah = 300_000_000;
  const ctrlCalls = [];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params) {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: '022862',
            sps: 10,
            streaming: true,
            rec_state: recState,
            log_session_id: sessionId,
            log_t_start_us: sessionId === 's100_1' ? 10_000_000 : 0,
            log_t_end_us: sessionId === 's100_1' ? 50_000_000 : 0,
            energy_nwh: energyNwh,
            charge_nah: chargeNah,
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [], scanning: false };
      if (op === 'usb_meter.log_control') {
        ctrlCalls.push(params.action);
        if (params.action === 'restart') {
          recState = 'recording';
          sessionId = 's200_2';
          energyNwh = 0;
          chargeNah = 0;
          return { ok: true, rec_state: recState, session_id: sessionId, new_session: true, energy_nwh: 0, charge_nah: 0 };
        }
        return { ok: true, rec_state: recState, session_id: sessionId };
      }
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });
  await store.refreshAll();
  const sess = store.meters.get(1);
  const origHist = sess.hist;
  let resetEvents = 0;
  store.subscribe((reason) => { if (reason === 'session-reset') resetEvents++; });

  // Populate live ring + Wh before restart
  store._onSamples({
    dev_id: 1,
    serial: '022862',
    fmt: 1,
    n_ch: 6,
    n: 2,
    energy_nwh: 1_500_000_000,
    charge_nah: 300_000_000,
    b64: encodeSampleBatch([
      { tUs: 10_000_000, seq: 1, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
      { tUs: 10_100_000, seq: 2, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
    ], 6),
  });
  assert.equal(sess.ring.n, 2);
  assert.equal(sess.desc.energyNwh, 1_500_000_000);

  // Trigger Restart Recording
  await store.logControl(1, 'restart');
  assert.deepEqual(ctrlCalls, ['restart']);
  assert.equal(sess.logSessionId, 's200_2');
  assert.equal(sess.ring.n, 0, 'Live SampleRing cleared on restart');
  assert.equal(sess.captureT0Us, 0, 'captureT0Us reset on restart');
  assert.equal(sess.desc.energyNwh, 0, 'Wh reset to 0 on restart');
  assert.equal(sess.desc.chargeNah, 0, 'Ah reset to 0 on restart');
  assert.notEqual(sess.hist, origHist, 'Old HistStore disposed and replaced with fresh session HistStore');
  assert.ok(resetEvents >= 1, 'session-reset event emitted for GraphWindow');

  // Regression: incoming sample batch with energy_nwh = 0 MUST NOT revert to old non-zero Wh!
  sess.desc.energyNwh = 999_999;
  store._onSamples({
    dev_id: 1,
    serial: '022862',
    fmt: 1,
    n_ch: 6,
    n: 1,
    energy_nwh: 0,
    charge_nah: 0,
    b64: encodeSampleBatch([{ tUs: 60_000_000, seq: 10, values: [5_000_000, 0, 0, 0, 0, 0] }], 6),
  });
  assert.equal(sess.desc.energyNwh, 0, '_onSamples accepts 0 nWh instead of falling back to stale Wh');

  store.dispose();
});

test('13. refreshSdLogs paginates truncated usb_meter.log_sessions, logRename re-keys opened SD session, and logControl falls back on older firmware', async () => {
  resetGlobals();
  const pageCalls = [];
  const allRows = [
    { session_id: 'live_1', serial: '022862', model: 'KM003C', source: 'sd', active: true, mlog_bytes: 50_000, t_start_us: 1e6, t_end_us: 61e6, energy_nwh: 120_000_000, has_energy: true },
    { session_id: 'old_a', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 200_000, t_start_us: 1e6, t_end_us: 301e6, energy_nwh: 850_000_000, has_energy: true },
    { session_id: 'old_b', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 300_000, t_start_us: 1e6, t_end_us: 601e6, energy_nwh: 1_900_000_000, has_energy: true },
  ];
  let legacyBusyOnce = true;
  let curSid = 'live_1';
  const ctrlActs = [];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params = {}) {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', sessions: allRows.length },
          meters: [{ dev_id: 1, model: 'KM003C', serial: '022862', sps: 10, streaming: true, rec_state: 'recording', log_session_id: curSid, energy_nwh: curSid === 'live_1' ? 120_000_000 : 0 }],
        };
      }
      if (op === 'usb_meter.log_sessions') {
        const off = Number(params.offset || 0);
        pageCalls.push(off);
        const slice = allRows.slice(off, off + 2);
        const more = off + slice.length < allRows.length;
        return {
          sessions: slice,
          scanning: false,
          total: allRows.length,
          offset: off,
          truncated: more,
          ...(more ? { next_offset: off + slice.length } : {}),
        };
      }
      if (op === 'usb_meter.log_rename') {
        const clean = String(params.new_name).trim().replace(/[^0-9A-Za-z_-]/g, '_');
        return { ok: true, serial: params.serial, old_session_id: params.session_id, session_id: clean };
      }
      if (op === 'usb_meter.log_control') {
        ctrlActs.push(params.action);
        if (params.action === 'restart') return { error: 'bad_action', message: 'expected start/pause/resume/stop' };
        if (params.action === 'stop') return { ok: true, rec_state: 'stopped', session_id: curSid };
        if (params.action === 'start') {
          if (legacyBusyOnce) {
            legacyBusyOnce = false;
            return { error: 'busy', message: 'flushing previous session' };
          }
          curSid = 'live_2';
          return { ok: true, rec_state: 'recording', session_id: curSid };
        }
      }
      return { ok: true };
    },
  };
  const { app } = makeFakeApp(ws);
  const store = new UsbMeterStore(app, { graphDeps });
  await store.refreshAll();
  await store.refreshSdLogs(false);

  assert.ok(pageCalls.includes(0) && pageCalls.includes(2), 'refreshSdLogs paginated across offset 0 and 2');
  assert.deepEqual(store.sdLogs.sessions.map((s) => s.session_id), ['live_1', 'old_a', 'old_b']);

  // Open SD session 'old_a' then rename it -> offlineSessions & selectedSourceId re-key cleanly
  await store.openSdSession(store.sdLogs.sessions[1]);
  assert.equal(store.selectedSourceId, 'sd:022862/old_a');
  await store.logRename('022862', 'old_a', 'usb c desk');
  assert.equal(store.selectedSourceId, 'sd:022862/usb_c_desk');
  assert.ok(store.offlineSessions.has('sd:022862/usb_c_desk'));
  assert.equal(store.offlineSessions.has('sd:022862/old_a'), false);

  // Older firmware fallback for restart: bad_action -> stop -> retry start across busy
  await store.logControl(1, 'restart');
  assert.deepEqual(ctrlActs, ['restart', 'stop', 'start', 'start']);
  assert.equal(store.meters.get(1).logSessionId, 'live_2');
  assert.equal(store.meters.get(1).desc.energyNwh, 0);

  store.dispose();
});
