import { test } from 'node:test';
import assert from 'node:assert/strict';

function installMockDom() {
  class MockClassList {
    constructor() { this._set = new Set(); }
    add(...a) { a.forEach((x) => x && this._set.add(x)); }
    remove(...a) { a.forEach((x) => this._set.delete(x)); }
    toggle(x, f) { (f === undefined ? !this._set.has(x) : f) ? this._set.add(x) : this._set.delete(x); }
    contains(x) { return this._set.has(x); }
  }
  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.className = '';
      this.children = [];
      this.parentNode = null;
      this.style = {};
      this.dataset = {};
      this.attributes = {};
      this.classList = new MockClassList();
      this.hidden = false;
      this.disabled = false;
      this.value = '';
      this.checked = false;
      this.clientWidth = 600;
      this.clientHeight = 240;
      this.offsetParent = {};
      this._listeners = new Map();
      this._text = '';
      this._html = '';
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('um-g-bar-host')) {
        const barHost = new MockEl('div'); barHost.classList.add('um-g-bar-host');
        const lim = new MockEl('div'); lim.classList.add('um-g-limits'); lim.hidden = true;
        const insp = new MockEl('div'); insp.classList.add('tsg-inspect-bar'); insp.hidden = true;
        const liveBtn = new MockEl('button'); liveBtn.classList.add('um-live-corner');
        const plotArea = new MockEl('div'); plotArea.classList.add('um-plot-area');
        this.append(barHost, lim, insp, liveBtn, plotArea);
      } else if (this._html.includes('data-el="sessions"')) {
        const els = [
          'dev-status', 'rec-start', 'rec-pause', 'rec-stop', 'rec-msg',
          'dev-enabled', 'dev-default-sps', 'dev-maxmb', 'dev-minfree', 'dev-apply', 'dev-msg',
          'sess-refresh', 'sessions', 'cli-pd', 'cli-disk', 'cli-ram', 'cli-diskmb', 'cli-usage', 'cli-clear',
          'exp-session', 'exp-pd', 'exp-go', 'exp-cancel', 'exp-msg',
        ];
        for (const name of els) {
          const tag = name.includes('start') || name.includes('pause') || name.includes('stop') || name.includes('apply') || name.includes('refresh') || name.includes('clear') || name.includes('go') || name.includes('cancel')
            ? 'button'
            : (name.includes('session') && name !== 'sessions' ? 'select' : (name.includes('enabled') || name.includes('pd') || name.includes('disk') || name.includes('ram') || name.includes('maxmb') || name.includes('minfree') ? 'input' : 'div'));
          const c = new MockEl(tag);
          c.dataset.el = name;
          c.attributes['data-el'] = name;
          if (name === 'dev-default-sps') c.options = [];
          this.append(c);
        }
      } else if (this._html.includes('um-log-sess-row') || this._html.includes('um-sess-row')) {
        const re = /data-(open|export|del)="(\d+)"/g;
        let m;
        while ((m = re.exec(this._html)) !== null) {
          const b = new MockEl('button');
          b.dataset[m[1]] = m[2];
          b.attributes[`data-${m[1]}`] = m[2];
          this.append(b);
        }
      } else if (this._html.includes('dlg-title')) {
        const modal = new MockEl('div'); modal.classList.add('modal');
        const grab = new MockEl('div'); grab.classList.add('sheet-grab');
        const header = new MockEl('div'); header.classList.add('modal-header');
        const title = new MockEl('span'); title.classList.add('dlg-title');
        const close = new MockEl('button'); close.classList.add('modal-close');
        header.append(title, close);
        const body = new MockEl('div'); body.classList.add('modal-body');
        modal.append(grab, header, body);
        this.append(modal);
      } else if (this._html.includes('ed-bar-park')) {
        for (const z of ['left', 'center', 'right']) {
          const ze = new MockEl('div'); ze.classList.add('ed-zone'); ze.dataset.zone = z;
          this.append(ze);
        }
        const park = new MockEl('div'); park.classList.add('ed-bar-park'); park.hidden = true;
        this.append(park);
      }
    }
    get innerHTML() { return this._html; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    get parentElement() { return this.parentNode; }
    contains(n) { return n === this || this.children.some((c) => c.contains?.(n)); }
    appendChild(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.push(c); } return c; }
    append(...nodes) { nodes.forEach((n) => this.appendChild(n)); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } }
    remove() { this.parentNode?.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; this.append(...nodes); }
    setAttribute(k, v) { this.attributes[k] = String(v); if (k.startsWith('data-')) this.dataset[k.slice(5)] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    hasAttribute(k) { return k in this.attributes; }
    removeAttribute(k) { delete this.attributes[k]; }
    focus() {}
    scrollIntoView() {}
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
    dispatch(ev, payload = {}) {
      for (const fn of this._listeners.get(ev) || []) fn({ target: this, preventDefault() {}, stopPropagation() {}, ...payload });
    }
    closest(sel) {
      if (sel === '[data-open]' && 'open' in this.dataset) return this;
      if (sel === '[data-export]' && 'export' in this.dataset) return this;
      if (sel === '[data-del]' && 'del' in this.dataset) return this;
      return this.parentNode?.closest?.(sel) || null;
    }
    _walk(pred, out = []) {
      for (const c of this.children) {
        if (pred(c)) out.push(c);
        c._walk?.(pred, out);
      }
      return out;
    }
    querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
    querySelectorAll(sel) {
      const mData = sel.match(/^\[data-([a-z-]+)="([^"]+)"\]$/);
      if (mData) return this._walk((c) => c.attributes[`data-${mData[1]}`] === mData[2] || c.dataset[mData[1]] === mData[2]);
      const mHasData = sel.match(/^\[data-([a-z-]+)\]$/);
      if (mHasData) return this._walk((c) => `data-${mHasData[1]}` in c.attributes || mHasData[1] in c.dataset);
      if (sel.startsWith('.')) {
        const cls = sel.slice(1).split('[')[0];
        const mZone = sel.match(/\[data-zone="([^"]+)"\]/);
        return this._walk((c) => (c.classList.contains(cls) || c.className.split(/\s+/).includes(cls)) && (!mZone || c.dataset.zone === mZone[1]));
      }
      return [];
    }
  }
  const body = new MockEl('body');
  globalThis.document = {
    body,
    documentElement: { clientWidth: 1024, clientHeight: 768 },
    activeElement: null,
    createElement: (tag) => new MockEl(tag),
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.window = {
    devicePixelRatio: 1,
    scrollX: 0,
    scrollY: 0,
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
    addEventListener() {},
    removeEventListener() {},
  };
  return { MockEl };
}

test('SD session with unknown bounds (t_start_us=0, t_end_us=0) probes true range, fits graph, and renders points', async () => {
  const { MockEl } = installMockDom();
  const { UsbMeterStore, WIN_IDS } = await import('../src/state.js');
  const { UsbMeterGraphWindow } = await import('../src/windows/graph-win.js');
  const { graphDeps } = await import('../src/graph-deps.js');
  const { encodeRollupBatch } = await import('../src/protocol.js');

  const logQueries = [];
  const fileStartUs = 5_223_281;
  const bucketUs = 60_000_000;
  const totalBuckets = 165; // 9,900s = 165 minutes

  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op, params = {}) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: 12 } };
      if (op === 'usb_meter.log_sessions') {
        return {
          sessions: [
            {
              session_id: 'b5068_1',
              serial: '022862',
              model: 'KM003C',
              source: 'sd',
              active: false,
              has_pd: true,
              mlog_bytes: 3_542_364,
              rollup_bytes: 500_400,
              tiers_mask: 29,
              samples: 0,
              t_start_us: 0,
              t_end_us: 0,
            },
          ],
          meter_recordings: [],
          scanning: false,
        };
      }
      if (op === 'usb_meter.log_query') {
        logQueries.push({ ...params });
        // Page 0 desc probe (t=0..0) returns tail buckets 146..164 with file_t_start_us & total=165
        if (params.t_start_us === 0 && params.t_end_us === 0) {
          const recs = [];
          for (let i = 146; i < totalBuckets; i++) {
            recs.push({ idx: i, count: 600, mean: [5_000_000, 1_500_000], min: [4_950_000, 1_400_000], max: [5_050_000, 1_600_000] });
          }
          const payload = encodeRollupBatch({
            tier: 't1m',
            bucketUs,
            t0Us: 0,
            chMask: 0x03,
            records: recs,
            serial: '022862',
            sessionId: 'b5068_1',
            tStartUs: 146 * bucketUs,
            tEndUs: (totalBuckets - 1) * bucketUs,
            total: totalBuckets,
            cursorNext: 19,
            done: false,
          });
          payload.file_t_start_us = fileStartUs;
          payload.order = 'desc';
          return payload;
        }
        // Subsequent full-range request fills remaining buckets 0..145
        const recs = [];
        for (let i = 0; i < 146; i += 2) {
          recs.push({ idx: i, count: 600, mean: [5_100_000, 1_200_000], min: [5_000_000, 1_100_000], max: [5_200_000, 1_300_000] });
        }
        const payload = encodeRollupBatch({
          tier: 't1m',
          bucketUs,
          t0Us: 0,
          chMask: 0x03,
          records: recs,
          serial: '022862',
          sessionId: 'b5068_1',
          tStartUs: 0,
          tEndUs: 145 * bucketUs,
          total: totalBuckets,
          done: true,
        });
        payload.file_t_start_us = fileStartUs;
        payload.order = 'desc';
        return payload;
      }
      return {};
    },
  };

  const submenuLog = new Map();
  const app = {
    ws,
    ui: {
      createMenuBar(opts) {
        return {
          el: new MockEl('div'),
          opts,
          setSubmenuItems(menuId, subId, items) { submenuLog.set(`${menuId}:${subId}`, items); },
          sync() {},
          openMenu(id) { opts.onOpenMenu?.(id); },
          close() {},
          destroy() {},
        };
      },
    },
    addWindow() {},
    removeWindow() {},
    show() {},
  };

  const store = new UsbMeterStore(app, {}, { graphDeps });
  await store.refreshSdLogs(false);
  assert.equal(store.wantGraphWindow(), true, 'Graph window available when SD captures exist even with 0 live meters');

  const root = new MockEl('div');
  const win = new UsbMeterGraphWindow(root, store);
  win.onShow();

  // Open File menu -> Open from SD Card submenu lists b5068_1
  win._onOpenMenu('file');
  const sdItems = submenuLog.get('file:sd-open') || [];
  assert.ok(sdItems.some((it) => it.act === 'sdopen:022862/b5068_1'), 'File -> Open from SD Card lists b5068_1');

  // Trigger selecting the SD session from File menu
  await win._onMenuAction('sdopen:022862/b5068_1');
  await new Promise((r) => setTimeout(r, 120));
  win.render();

  const cur = store.getSource();
  assert.equal(cur?.kind, 'sd');
  assert.equal(cur.meta.t_start_us, fileStartUs, 'Discovered true file_t_start_us');
  assert.equal(cur.meta.t_end_us, totalBuckets * bucketUs, 'Discovered full recording t_end_us from total * bucket_us');
  assert.ok(win.chart.xMax - win.chart.xMin > 9000, `Chart fitted full recording span, got ${win.chart.xMax - win.chart.xMin}s`);
  assert.ok(win.chart._ds.getBounds().endUs >= totalBuckets * bucketUs, 'DataSource getBounds returns full SD bounds');
  assert.ok(win.chart._lastSeries?.xs?.length > 10, `Rendered SD points, got ${win.chart._lastSeries?.xs?.length}`);
  assert.ok(logQueries.some((q) => q.t_start_us === 0 && q.t_end_us === 0), 'Issued (0,0) probe for unknown-bounds SD session');
  assert.ok(logQueries.every((q) => !(q.t_start_us === 0 && q.t_end_us === 1_000_000)), 'Never issued bogus [0, 1s] query');

  // Close current capture works cleanly
  await win._onMenuAction('close-capture');
  assert.equal(store.offlineSessions.size, 0);

  win.dispose();
  store.dispose();
});

test('LogDialog renders Open button for SD sessions, opens in Graph, and refreshSdLogs auto-polls scanning & merges SD fallback', async () => {
  installMockDom();
  const { UsbMeterStore, WIN_IDS } = await import('../src/state.js');
  const { LogDialog } = await import('../src/modals/log-dialog.js');
  const { graphDeps } = await import('../src/graph-deps.js');

  let logSessionCalls = 0;
  const shownWindows = [];
  const ws = {
    connected: true,
    on() { return () => {}; },
    async call(op) {
      if (op === 'usb_meter.status') return { meters: [], sd: { state: 'ok', sessions: 20 } };
      if (op === 'usb_meter.log_sessions') {
        logSessionCalls++;
        if (logSessionCalls === 1) {
          return {
            sessions: [{ session_id: 'b2444_1', serial: 'D81640', model: 'KM001', source: 'sd', active: true, mlog_bytes: 1024, tiers_mask: 29, samples: 10, t_start_us: 1000, t_end_us: 2000 }],
            meter_recordings: [],
            scanning: true,
          };
        }
        return {
          sessions: [
            { session_id: 'b2444_1', serial: 'D81640', model: 'KM001', source: 'sd', active: true, mlog_bytes: 1024, tiers_mask: 29, samples: 10, t_start_us: 1000, t_end_us: 2000 },
            { session_id: 'b3664_3', serial: '022862', model: 'KM003C', source: 'sd', active: false, mlog_bytes: 5_000_000, tiers_mask: 29, samples: 150000, t_start_us: 3_000_000, t_end_us: 15_000_000_000 },
          ],
          meter_recordings: [],
          scanning: false,
          truncated: true,
        };
      }
      if (op === 'usb_meter.log_query') return { fmt: 1, n: 0, done: true, b64: '' };
      return {};
    },
  };

  const app = {
    ws,
    peerFs: {
      async list(path) {
        if (path === 'sd/meter_logs') return { ok: true, files: [{ name: '022862', dir: true }] };
        if (path === 'sd/meter_logs/022862') {
          return {
            ok: true,
            files: [
              { name: 'b3664_3.mlog', size: 5_000_000 },
              { name: 'older_capture.mlog', size: 2_500_000 },
              { name: 'older_capture.m10s', size: 200_000 },
              { name: 'older_capture.mpd', size: 4096 },
            ],
          };
        }
        return { ok: false, files: [] };
      },
    },
    addWindow() {},
    removeWindow() {},
    show(id) { shownWindows.push(id); },
  };

  const store = new UsbMeterStore(app, {}, { graphDeps });
  await store.refreshSdLogs(true);
  assert.equal(store.sdLogs.scanning, true);
  // Wait for auto-poll after 600ms
  await new Promise((r) => setTimeout(r, 720));
  assert.equal(store.sdLogs.scanning, false);
  assert.equal(store.sdLogs.sessions.length, 3, 'Merged truncated RPC list + sd/meter_logs fallback');
  const older = store.sdLogs.sessions.find((s) => s.session_id === 'older_capture');
  assert.ok(older, 'Found fallback SD session older_capture');
  assert.equal(older.has_pd, true);
  assert.equal(older.tiers_mask, 1 | 8, 'Inferred raw + t10s tiers from sidecar files');

  const dlg = new LogDialog(store);
  dlg.open(null, { focus: 'sessions' });
  const sessionsEl = dlg._q('sessions');
  const openBtns = sessionsEl.querySelectorAll('[data-open]');
  assert.equal(openBtns.length, 3, 'Every SD session row in LogDialog has an Open button');

  // Click Open on b3664_3 (index 1)
  sessionsEl.dispatch('click', { target: openBtns[1] });
  await new Promise((r) => setTimeout(r, 30));
  assert.equal(store.getSource()?.id, 'sd:022862/b3664_3');
  assert.ok(shownWindows.includes(WIN_IDS.GRAPH), 'Clicking Open in LogDialog shows Meter Graph window');

  store.dispose();
});
