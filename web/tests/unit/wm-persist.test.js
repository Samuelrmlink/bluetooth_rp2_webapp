import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Layout, isDevicePane, isValidPaneId } from '../../js/tiles.js';
import {
  readLayoutStore,
  writeLayoutStore,
  layoutPaneIds,
  paneTitleFallback,
  panePartsFallback,
} from '../../js/prefs.js';

// Minimal DOM harness so LayoutManager can be exercised end-to-end in Node
// across simulated page reloads (including floating rects, tiles, pickers,
// and async addPane / removePane lifecycles).
function makeFakeDom() {
  const byId = new Map();

  class FakeClassList {
    constructor(el) { this._el = el; }
    _set() { return new Set(String(this._el.className || '').split(/\s+/).filter(Boolean)); }
    add(...cls) { const s = this._set(); cls.forEach((c) => s.add(c)); this._el.className = [...s].join(' '); }
    remove(...cls) { const s = this._set(); cls.forEach((c) => s.delete(c)); this._el.className = [...s].join(' '); }
    contains(c) { return this._set().has(c); }
    toggle(c, force) {
      const has = this.contains(c);
      const next = force === undefined ? !has : !!force;
      if (next) this.add(c); else this.remove(c);
      return next;
    }
    [Symbol.iterator]() { return this._set()[Symbol.iterator](); }
  }

  class FakeEl {
    constructor(tag) {
      this.tagName = String(tag).toUpperCase();
      this.children = [];
      this.parentElement = null;
      this.dataset = {};
      this.style = {};
      this.attributes = new Map();
      this.className = '';
      this.classList = new FakeClassList(this);
      this.hidden = false;
      this.disabled = false;
      this.value = '';
      this.textContent = '';
      this.tabIndex = 0;
      this.title = '';
      this.label = '';
      this._id = '';
      this._listeners = new Map();
      this._rect = { left: 0, top: 0, width: 1200, height: 800, right: 1200, bottom: 800 };
    }
    get id() { return this._id; }
    set id(v) {
      if (this._id && byId.get(this._id) === this) byId.delete(this._id);
      this._id = String(v || '');
      if (this._id) byId.set(this._id, this);
    }
    get firstElementChild() { return this.children[0] || null; }
    appendChild(child) {
      if (child.parentElement) child.parentElement.removeChild(child);
      child.parentElement = this;
      this.children.push(child);
      return child;
    }
    append(...nodes) { for (const n of nodes) this.appendChild(n); }
    removeChild(child) {
      const i = this.children.indexOf(child);
      if (i >= 0) {
        this.children.splice(i, 1);
        child.parentElement = null;
      }
      return child;
    }
    remove() { this.parentElement?.removeChild(this); }
    insertBefore(node, ref) {
      if (node.parentElement) node.parentElement.removeChild(node);
      node.parentElement = this;
      if (!ref) { this.children.push(node); return node; }
      const i = this.children.indexOf(ref);
      if (i < 0) this.children.push(node);
      else this.children.splice(i, 0, node);
      return node;
    }
    replaceChildren(...nodes) {
      for (const c of [...this.children]) c.parentElement = null;
      this.children = [];
      for (const n of nodes) this.appendChild(n);
    }
    setAttribute(k, v) { this.attributes.set(k, String(v)); }
    setAttributeNS(_ns, k, v) { this.attributes.set(k, String(v)); }
    removeAttribute(k) { this.attributes.delete(k); }
    hasAttribute(k) { return this.attributes.has(k); }
    getAttribute(k) { return this.attributes.get(k) ?? null; }
    addEventListener(type, fn, opts) {
      if (!this._listeners.has(type)) this._listeners.set(type, new Set());
      this._listeners.get(type).add(fn);
      opts?.signal?.addEventListener?.('abort', () => this._listeners.get(type)?.delete(fn));
    }
    removeEventListener(type, fn) { this._listeners.get(type)?.delete(fn); }
    dispatchEvent(ev) {
      if (!ev.target) ev.target = this;
      for (const fn of [...(this._listeners.get(ev.type) || [])]) fn(ev);
    }
    setPointerCapture(id) { this._captured = id; }
    releasePointerCapture(id) { if (this._captured === id) this._captured = null; }
    getBoundingClientRect() { return { ...this._rect }; }
    getClientRects() { return this.hidden ? [] : [this._rect]; }
    focus() {}
    scrollIntoView() {}
    closest(sel) {
      const parts = String(sel).split(',').map((s) => s.trim()).filter(Boolean);
      const matches = (el, s) => {
        if (s.startsWith('#')) return el.id === s.slice(1);
        if (s.startsWith('.')) return el.classList.contains(s.slice(1));
        return el.tagName.toLowerCase() === s.toLowerCase();
      };
      let cur = this;
      while (cur) {
        if (parts.some((s) => matches(cur, s))) return cur;
        cur = cur.parentElement;
      }
      return null;
    }
    querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
    querySelectorAll(sel) {
      const out = [];
      const matchSimple = (el, s) => {
        if (s.startsWith('.')) {
          const m = /^\.([A-Za-z0-9_-]+)(?:\[([A-Za-z0-9_-]+)\])?$/.exec(s);
          if (!m) return false;
          return el.classList.contains(m[1]) && (!m[2] || el.hasAttribute(m[2]));
        }
        return el.tagName.toLowerCase() === s.toLowerCase();
      };
      if (sel.startsWith(':scope > ')) {
        const parts = sel.slice(':scope > '.length).split(' > ');
        let level = [this];
        for (const p of parts) {
          const next = [];
          for (const parent of level) {
            for (const c of parent.children) if (matchSimple(c, p)) next.push(c);
          }
          level = next;
        }
        return level;
      }
      const walk = (n) => {
        for (const c of n.children) {
          if (matchSimple(c, sel)) out.push(c);
          walk(c);
        }
      };
      walk(this);
      return out;
    }
  }

  const workspace = new FakeEl('main'); workspace.id = 'workspace';
  const tiles = new FakeEl('div'); tiles.id = 'tiles';
  const floatLayer = new FakeEl('div'); floatLayer.id = 'floating-layer';
  const tabbar = new FakeEl('div'); tabbar.id = 'tabbar';
  const park = new FakeEl('div'); park.id = 'pane-park';
  workspace.append(tiles, floatLayer, tabbar);

  const document = {
    activeElement: null,
    body: new FakeEl('body'),
    getElementById: (id) => byId.get(id) || null,
    createElement: (tag) => new FakeEl(tag),
    createElementNS: (_ns, tag) => new FakeEl(tag),
  };
  document.body.append(workspace, park);

  const winListeners = new Map();
  const windowObj = {
    innerWidth: 1200,
    innerHeight: 800,
    visualViewport: { width: 1200, height: 800, addEventListener() {}, removeEventListener() {} },
    addEventListener(type, fn, opts) {
      if (!winListeners.has(type)) winListeners.set(type, new Set());
      winListeners.get(type).add(fn);
      opts?.signal?.addEventListener?.('abort', () => winListeners.get(type)?.delete(fn));
    },
    removeEventListener(type, fn) { winListeners.get(type)?.delete(fn); },
    dispatchEvent(ev) {
      for (const fn of [...(winListeners.get(ev.type) || [])]) fn(ev);
    },
  };

  return { document, window: windowObj, workspace, tiles, floatLayer, tabbar, park, FakeEl };
}

function makeMemoryStorage() {
  const map = new Map();
  return {
    getItem: (k) => (map.has(k) ? map.get(k) : null),
    setItem: (k, v) => { map.set(String(k), String(v)); },
    removeItem: (k) => { map.delete(k); },
    clear: () => { map.clear(); },
    _raw: map,
  };
}

function withEnv(fn) {
  const origDoc = globalThis.document;
  const origWin = globalThis.window;
  const origLS = globalThis.localStorage;
  const dom = makeFakeDom();
  const ls = makeMemoryStorage();
  globalThis.document = dom.document;
  globalThis.window = dom.window;
  globalThis.localStorage = ls;
  const restore = () => {
    if (origDoc === undefined) delete globalThis.document; else globalThis.document = origDoc;
    if (origWin === undefined) delete globalThis.window; else globalThis.window = origWin;
    if (origLS === undefined) delete globalThis.localStorage; else globalThis.localStorage = origLS;
  };
  try {
    const res = fn({ dom, ls });
    if (res && typeof res.then === 'function') return res.finally(restore);
    restore();
    return res;
  } catch (e) {
    restore();
    throw e;
  }
}

const CORE_KNOWN = ['editor', 'scanner', 'gatt', 'gatt-events', 'console', 'hardware'];
const defaultLayoutSpec = () => ({
  mode: 'auto',
  layout: () => Layout.fromJSON({ tree: ['row', 0.6, 'editor', ['col', 0.55, 'scanner', 'console']], floating: [] }, CORE_KNOWN),
});

test('isDevicePane and isValidPaneId recognize PEX, extension, peer, and multi-scope device ids while rejecting garbage', () => {
  // Device & peer-scoped ids (1 or 2 @ scopes, including underscores/colons)
  for (const id of [
    'graphs@81645',
    'editor@pico2',
    'usb_meter@pico2',
    'usb_meter.graph@pico2',
    'usb_meter:readout@pico2',
    'swd_rtt@pico2',
    'anker-pps.controls@E8EECCB6897E',
    'anker-pps.controls@E8EECCB6897E@pico2',
    'ws2812.controls@profile.ws2812.telemetry@pico2',
  ]) {
    assert.equal(isDevicePane(id), true, `isDevicePane(${id})`);
    assert.equal(isValidPaneId(id), true, `isValidPaneId(${id})`);
  }

  // Local deferred PEX / extension ids (no @)
  for (const id of [
    'usb_meter',
    'usb_meter.readout',
    'usb_meter.graph',
    'usb_meter.pd',
    'usb_meter.trigger',
    'usb_meter.flasher',
    'usb_meter:graph',
    'usb_meter:readout',
    'swd_rtt',
    'ext-hello',
    'restomod',
  ]) {
    assert.equal(isDevicePane(id), false, `not device-scoped: ${id}`);
    assert.equal(isValidPaneId(id), true, `isValidPaneId(${id})`);
  }

  // Invalid / hostile ids rejected by both
  for (const bad of ['', ' ', 'graphs@', '@pico2', 'a@@b', 'a@b@c@d', 'has space', '<script>', 'x\ny', null, 42]) {
    assert.equal(isDevicePane(bad), false, `isDevicePane rejects ${JSON.stringify(bad)}`);
    assert.equal(isValidPaneId(bad), false, `isValidPaneId rejects ${JSON.stringify(bad)}`);
  }
});

test('core windows: open, split, resize, float, move, z-order, and active persist and restore across reload', async () => {
  const { LayoutManager } = await import('../../js/layout.js');
  withEnv(({ dom }) => {
    const makeCorePanes = () => CORE_KNOWN.map((id) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });

    // Session 1: customize splits, ratios, floating window geometry, z-order, active
    const lm1 = new LayoutManager({
      panes: makeCorePanes(),
      ...readLayoutStore(defaultLayoutSpec(), CORE_KNOWN),
      onChange: () => {},
    });
    lm1.onCommit(() => writeLayoutStore(lm1.state));
    lm1.apply();

    // Adjust root split ratio and float 'console', move & resize it, float 'gatt' too
    const rootId = lm1.layout.root.id;
    lm1.layout.setRatio(rootId, 0.42);
    const consoleLeaf = lm1.layout.ownerOf('console').id;
    const fConsole = lm1.toggleFloat(consoleLeaf);
    lm1.layout.setFloatRect(fConsole, { x: 0.12, y: 0.18, w: 0.38, h: 0.44 });
    const gattLeaf = lm1.split('col', lm1.layout.ownerOf('scanner').id);
    lm1.setPane(gattLeaf, 'gatt');
    const fGatt = lm1.toggleFloat(gattLeaf);
    lm1.layout.setFloatRect(fGatt, { x: 0.45, y: 0.25, w: 0.35, h: 0.4 });
    // Raise console float above gatt float and commit
    lm1.focus(fConsole);
    const savedBeforeReload = lm1.state;

    // Session 2: simulated fresh reload with brand-new DOM
    const dom2 = makeFakeDom();
    globalThis.document = dom2.document;
    globalThis.window = dom2.window;
    const panes2 = CORE_KNOWN.map((id) => {
      const el = dom2.document.createElement('section');
      dom2.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });
    const stored = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    const lm2 = new LayoutManager({
      panes: panes2,
      layout: stored.layout,
      mode: stored.mode,
      active: stored.active,
      onChange: () => {},
    });
    lm2.apply();

    assert.deepEqual(lm2.state, savedBeforeReload);
    assert.deepEqual(lm2.layout.floating.map((f) => f.pane), ['gatt', 'console'], 'z-order preserved');
    assert.equal(lm2.layout.find(lm2.activeId).pane, 'console', 'active floating window preserved');
    assert.equal(lm2.layout.root.ratio, 0.42, 'split ratio preserved');
    // Verify floating DOM geometry matches saved fractions (1200x800 workspace)
    const consoleTile = lm2._els.get(lm2.layout.ownerOf('console').id);
    assert.equal(consoleTile.style.left, '144.0px');
    assert.equal(consoleTile.style.top, '144.0px');
    assert.equal(consoleTile.style.width, '456.0px');
    assert.equal(consoleTile.style.height, '352.0px');
    assert.equal(consoleTile.style.zIndex, '11');
  });
});

test('async PEX / extension / peer-device windows survive reload even when core saves before PEX registers', async () => {
  const { LayoutManager } = await import('../../js/layout.js');
  withEnv(({ dom, ls }) => {
    // Session 1: user has tiled usb_meter, usb_meter.graph, swd_rtt, peer usb_meter.pd@pico2,
    // peer device anker-pps.controls@E8EECCB6897E@pico2, and floating usb_meter.readout + ext-hello.
    const initialSaved = {
      mode: 'auto',
      tree: [
        'row', 0.35,
        ['col', 0.6, 'editor', 'swd_rtt'],
        ['col', 0.5, 'usb_meter', ['row', 0.5, 'usb_meter.graph', 'anker-pps.controls@E8EECCB6897E@pico2']],
      ],
      floating: [
        { p: 'usb_meter.readout', x: 0.14, y: 0.16, w: 0.42, h: 0.46 },
        { p: 'ext-hello', x: 0.52, y: 0.22, w: 0.3, h: 0.35 },
        { p: 'usb_meter:pd@pico2', x: 0.2, y: 0.5, w: 0.36, h: 0.32 },
      ],
      active: 5, // floating usb_meter.readout (5 leaves: 0..4, first float = 5)
      meta: {
        swd_rtt: { title: 'RTT Viewer', short: 'RTT', group: 'Debug' },
        usb_meter: { title: 'USB Meters', short: 'USB Meters', group: 'USB Meters' },
        'usb_meter.graph': { title: 'USB Meter Graph', short: 'Meter Graph', group: 'USB Meters' },
        'usb_meter.readout': { title: 'Meter Readout', short: 'Readout', group: 'USB Meters' },
        'ext-hello': { title: 'Hello Ext', short: 'Hello Ext', group: 'Extensions' },
        'usb_meter:pd@pico2': { title: 'USB-PD [pico2]', short: 'USB-PD [pico2]', group: 'USB Meters [pico2]' },
      },
    };
    writeLayoutStore(initialSaved);

    // Session 2: RELOAD! Only CORE_KNOWN exist at boot.
    const stored = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    const paneMeta = new Map(Object.entries(stored.meta));
    const corePanes = CORE_KNOWN.map((id) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });
    const shownEvents = [];
    const visible = new Set();
    const paneMap = new Map(corePanes.map((p) => [p.id, p]));

    const lm = new LayoutManager({
      panes: corePanes,
      layout: stored.layout,
      mode: stored.mode,
      active: stored.active,
      paneTitle: (id) => paneTitleFallback(id, paneMeta),
      paneParts: (id) => panePartsFallback(id, paneMeta),
      onChange: () => {
        for (const [id, p] of paneMap) {
          const onScreen = !p.el.closest('#pane-park');
          if (onScreen && !visible.has(id)) {
            visible.add(id);
            shownEvents.push(id);
          } else if (!onScreen) {
            visible.delete(id);
          }
        }
      },
    });
    const staticIds = new Set(CORE_KNOWN);
    lm.onCommit(() => {
      const st = lm.state;
      const meta = {};
      for (const id of layoutPaneIds(st)) {
        if (staticIds.has(id)) continue;
        const p = paneMap.get(id);
        if (p) meta[id] = { title: p.title, short: p.short || p.title, group: p.group || '' };
        else if (paneMeta.has(id)) meta[id] = paneMeta.get(id);
      }
      writeLayoutStore({ ...st, meta });
    });
    lm.apply();

    // Immediately after boot (BEFORE any PEX / ext / peer has registered):
    // 1. Every deferred pane still holds its exact tile / float slot!
    assert.deepEqual(lm.layout.toJSON().tree, initialSaved.tree);
    assert.deepEqual(lm.layout.toJSON().floating, initialSaved.floating);
    assert.equal(lm.layout.find(lm.activeId).pane, 'usb_meter.readout');

    // 2. Placeholders show remembered human titles instead of broken fallback text
    const graphTileEl = lm._els.get(lm.layout.ownerOf('usb_meter.graph').id);
    assert.match(graphTileEl.querySelector(':scope > .tile-body').firstElementChild.textContent, /USB Meter Graph/);

    // 3. Core interacts and commits BEFORE PEX registers (e.g. clicking 'editor' and resizing)
    const editorLeafId = lm.layout.ownerOf('editor').id;
    lm.focus(editorLeafId);
    lm.layout.setRatio(lm.layout.root.id, 0.4);
    lm._commit();

    // Verify localStorage STILL contains every pending PEX, extension, and peer window + metadata!
    const persistedMidBoot = JSON.parse(ls.getItem('btgw.layout'));
    assert.deepEqual(persistedMidBoot.floating, initialSaved.floating);
    assert.equal(persistedMidBoot.tree[1], 0.4);
    assert.equal(persistedMidBoot.meta['usb_meter.readout'].title, 'Meter Readout');
    assert.equal(persistedMidBoot.meta['usb_meter.graph'].group, 'USB Meters');

    // 4. Async registration arrives later (PEX usb_meter + subwindows, swd_rtt, ext-hello, peer device)
    const registerAsync = (id, title, short, group) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      const pane = { id, title, short, group, el };
      paneMap.set(id, pane);
      lm.addPane(pane);
      return pane;
    };

    const hub = registerAsync('usb_meter', 'USB Meters', 'USB Meters', 'USB Meters');
    const readout = registerAsync('usb_meter.readout', 'Meter Readout', 'Readout', 'USB Meters');
    const graph = registerAsync('usb_meter.graph', 'USB Meter Graph', 'Meter Graph', 'USB Meters');
    const rtt = registerAsync('swd_rtt', 'RTT Viewer', 'RTT', 'Debug');
    const ext = registerAsync('ext-hello', 'Hello Ext', 'Hello Ext', 'Extensions');
    const peerPd = registerAsync('usb_meter:pd@pico2', 'USB-PD [pico2]', 'USB-PD [pico2]', 'USB Meters [pico2]');
    const peerDev = registerAsync('anker-pps.controls@E8EECCB6897E@pico2', 'Anker · Controls [pico2]', 'Anker [pico2]', 'Anker [pico2]');

    // Every single deferred window is now mounted directly into its saved tile/float (not parked)!
    for (const p of [hub, readout, graph, rtt, ext, peerPd, peerDev]) {
      assert.equal(p.el.closest('#pane-park'), null, `${p.id} must be mounted out of #pane-park`);
      assert.ok(shownEvents.includes(p.id), `${p.id} received onShow`);
    }

    // Floating geometry remained untouched at exact saved coordinates & sizes
    const readoutFloat = lm.layout.ownerOf('usb_meter.readout');
    assert.equal(readoutFloat.kind, 'float');
    assert.deepEqual(
      { x: readoutFloat.x, y: readoutFloat.y, w: readoutFloat.w, h: readoutFloat.h },
      { x: 0.14, y: 0.16, w: 0.42, h: 0.46 },
    );
    const readoutTileEl = lm._els.get(readoutFloat.id);
    assert.equal(readoutTileEl.querySelector(':scope > .tile-body').firstElementChild, readout.el);
    assert.equal(readoutTileEl.style.left, '168.0px');
    assert.equal(readoutTileEl.style.top, '128.0px');
    assert.equal(readoutTileEl.style.width, '504.0px');
    assert.equal(readoutTileEl.style.height, '368.0px');
  });
});

test('explicitly closed PEX window stays closed across reload while newly registered panes stay parked', async () => {
  const { LayoutManager } = await import('../../js/layout.js');
  withEnv(({ dom }) => {
    const makeCorePanes = () => CORE_KNOWN.map((id) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });

    // Session 1: usb_meter and usb_meter.graph open; user explicitly closes usb_meter.graph
    writeLayoutStore({
      mode: 'auto',
      tree: ['row', 0.5, 'editor', 'usb_meter'],
      floating: [{ p: 'usb_meter.graph', x: 0.2, y: 0.2, w: 0.4, h: 0.4 }],
      active: 0,
    });
    const lm1 = new LayoutManager({
      panes: makeCorePanes(),
      ...readLayoutStore(defaultLayoutSpec(), CORE_KNOWN),
      onChange: () => {},
    });
    lm1.onCommit(() => writeLayoutStore(lm1.state));
    lm1.apply();

    // User closes the floating usb_meter.graph window
    const graphWinId = lm1.layout.ownerOf('usb_meter.graph').id;
    lm1.close(graphWinId);
    assert.equal(lm1.layout.ownerOf('usb_meter.graph'), null);

    // Session 2: reload, then usb_meter registers both usb_meter (open) and usb_meter.graph (closed)
    const dom2 = makeFakeDom();
    globalThis.document = dom2.document;
    globalThis.window = dom2.window;
    const core2 = CORE_KNOWN.map((id) => {
      const el = dom2.document.createElement('section');
      dom2.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });
    const lm2 = new LayoutManager({
      panes: core2,
      ...readLayoutStore(defaultLayoutSpec(), CORE_KNOWN),
      onChange: () => {},
    });
    lm2.apply();

    const hubEl = dom2.document.createElement('section');
    const graphEl = dom2.document.createElement('section');
    const pdEl = dom2.document.createElement('section');
    dom2.park.append(hubEl, graphEl, pdEl);

    lm2.addPane({ id: 'usb_meter', title: 'USB Meters', group: 'USB Meters', el: hubEl });
    lm2.addPane({ id: 'usb_meter.graph', title: 'USB Meter Graph', group: 'USB Meters', el: graphEl });
    lm2.addPane({ id: 'usb_meter.pd', title: 'USB-PD', group: 'USB Meters', el: pdEl });

    // usb_meter restored into its tile; explicitly closed usb_meter.graph and never-opened usb_meter.pd stay parked
    assert.equal(hubEl.closest('#pane-park'), null, 'usb_meter restored open');
    assert.equal(graphEl.closest('#pane-park'), dom2.park, 'closed usb_meter.graph stays closed');
    assert.equal(pdEl.closest('#pane-park'), dom2.park, 'never-opened usb_meter.pd stays closed');
    assert.equal(lm2.hasPane('usb_meter.graph'), true, 'still available in pane picker');
    assert.equal(lm2.layout.floating.length, 0);
  });
});

test('socket disconnect / unload teardown (removePane) does not wipe persisted PEX windows', async () => {
  const { LayoutManager } = await import('../../js/layout.js');
  withEnv(({ dom, ls }) => {
    writeLayoutStore({
      mode: 'auto',
      tree: ['row', 0.55, 'editor', 'usb_meter.graph'],
      floating: [{ p: 'usb_meter.readout', x: 0.1, y: 0.1, w: 0.4, h: 0.4 }],
      active: 1,
    });
    const core = CORE_KNOWN.map((id) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });
    let commits = 0;
    const lm = new LayoutManager({
      panes: core,
      ...readLayoutStore(defaultLayoutSpec(), CORE_KNOWN),
      onChange: () => {},
    });
    lm.onCommit(() => { commits++; writeLayoutStore(lm.state); });
    lm.apply();

    const graphEl = dom.document.createElement('section');
    const readoutEl = dom.document.createElement('section');
    dom.park.append(graphEl, readoutEl);
    lm.addPane({ id: 'usb_meter.graph', title: 'USB Meter Graph', group: 'USB Meters', el: graphEl });
    lm.addPane({ id: 'usb_meter.readout', title: 'Meter Readout', group: 'USB Meters', el: readoutEl });
    assert.equal(commits, 0, 'addPane must not clobber storage');

    const snapshotBeforeDisconnect = ls.getItem('btgw.layout');

    // Simulate WS _close -> uihost.clearAll() -> removeWindow -> removePane
    lm.removePane('usb_meter.graph');
    lm.removePane('usb_meter.readout');

    assert.equal(commits, 0, 'removePane during disconnect/unload must not commit');
    assert.equal(ls.getItem('btgw.layout'), snapshotBeforeDisconnect);
    assert.equal(lm.layout.ownerOf('usb_meter.graph').kind, 'leaf', 'tile keeps pane id');
    assert.equal(lm.layout.ownerOf('usb_meter.readout').kind, 'float', 'float keeps pane id');

    // Reconnect: new elements mount straight back into their exact tile and float
    const graphEl2 = dom.document.createElement('section');
    const readoutEl2 = dom.document.createElement('section');
    dom.park.append(graphEl2, readoutEl2);
    lm.addPane({ id: 'usb_meter.graph', title: 'USB Meter Graph', group: 'USB Meters', el: graphEl2 });
    lm.addPane({ id: 'usb_meter.readout', title: 'Meter Readout', group: 'USB Meters', el: readoutEl2 });
    assert.equal(graphEl2.closest('#pane-park'), null);
    assert.equal(readoutEl2.closest('#pane-park'), null);
  });
});

test('legacy v1 layout without meta restores PEX panes and formats clean fallback titles', () => {
  withEnv(({ ls }) => {
    ls.setItem('btgw.layout', JSON.stringify({
      v: 1,
      mode: 'tabs',
      tree: ['row', 0.5, 'usb_meter.graph', 'swd_rtt'],
      floating: [{ p: 'usb_meter.readout', x: 0.25, y: 0.25, w: 0.45, h: 0.45 }],
      active: 0,
    }));
    const restored = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    assert.equal(restored.mode, 'tabs');
    assert.equal(restored.active, 0);
    assert.deepEqual(restored.layout.toJSON().tree, ['row', 0.5, 'usb_meter.graph', 'swd_rtt']);
    assert.deepEqual(restored.layout.toJSON().floating, [{ p: 'usb_meter.readout', x: 0.25, y: 0.25, w: 0.45, h: 0.45 }]);
    assert.deepEqual(restored.meta, {});

    // Clean fallback titles when meta is absent
    assert.equal(paneTitleFallback('usb_meter.graph'), 'Usb Meter · Graph');
    assert.equal(paneTitleFallback('swd_rtt'), 'Swd Rtt');
    assert.equal(paneTitleFallback('editor@pico2'), 'Editor [pico2] (offline)');
    assert.match(paneTitleFallback('anker-pps.controls@E8EECCB6897E@pico2'), /Controls · device E8EECCB6897E \[pico2\]/);
    // Remembered meta takes precedence
    const meta = new Map([['usb_meter.graph', { title: 'USB Meter Graph', short: 'Meter Graph', group: 'USB Meters' }]]);
    assert.equal(paneTitleFallback('usb_meter.graph', meta), 'USB Meter Graph');
    assert.deepEqual(panePartsFallback('usb_meter.graph', meta), { short: 'Meter Graph', group: 'USB Meters' });
  });
});

test('corrupt or malformed btgw.layout falls back safely to defaults', () => {
  withEnv(({ ls }) => {
    // Non-string/array/null tree falls back to default layout
    ls.setItem('btgw.layout', JSON.stringify({ v: 1, tree: { bad: true }, floating: [] }));
    const r1 = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    assert.deepEqual(r1.layout.toJSON().tree, ['row', 0.6, 'editor', ['col', 0.55, 'scanner', 'console']]);

    // Invalid JSON falls back to default layout
    ls.setItem('btgw.layout', '{broken json');
    const r2 = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    assert.deepEqual(r2.layout.toJSON().tree, ['row', 0.6, 'editor', ['col', 0.55, 'scanner', 'console']]);

    // Malformed pane ids inside a valid tree degrade to placeholders / dropped floats
    ls.setItem('btgw.layout', JSON.stringify({
      v: 1,
      tree: ['row', 0.5, 'usb_meter', 'bad@'],
      floating: [{ p: '<script>', x: 0.1, y: 0.1, w: 0.3, h: 0.3 }, { p: 'swd_rtt', x: 0.2, y: 0.2, w: 0.4, h: 0.4 }],
    }));
    const r3 = readLayoutStore(defaultLayoutSpec(), CORE_KNOWN);
    assert.deepEqual(r3.layout.toJSON().tree, ['row', 0.5, 'usb_meter', null]);
    assert.deepEqual(r3.layout.toJSON().floating.map((f) => f.p), ['swd_rtt']);
  });
});

test('makeDraggable: sets touch-action:none and moves floating Settings modal across full screen via touch pointer events', async () => {
  const { makeDraggable } = await import('../../js/draggable.js');
  withEnv(({ dom }) => {
    const panel = dom.document.createElement('div');
    panel.className = 'modal';
    panel._rect = { left: 700, top: 60, width: 460, height: 500, right: 1160, bottom: 560 };
    const header = dom.document.createElement('div');
    header.className = 'modal-header';
    const title = dom.document.createElement('span');
    title.textContent = 'Settings';
    const closeBtn = dom.document.createElement('button');
    closeBtn.className = 'modal-close';
    const sel = dom.document.createElement('select');
    header.append(title, sel, closeBtn);
    panel.appendChild(header);
    dom.document.body.appendChild(panel);

    makeDraggable(panel, header);
    assert.equal(header.style.touchAction, 'none', 'header must set touch-action:none for Chromium Android');

    // Tapping close button or <select> does NOT start a drag or preventDefault
    let prevented = false;
    header.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 1,
      button: 0,
      clientX: 1140,
      clientY: 75,
      target: closeBtn,
      preventDefault() { prevented = true; },
    });
    assert.equal(prevented, false, 'close button tap must not be swallowed');
    assert.ok(!panel.style.position, 'panel stays unpinned');

    header.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 2,
      button: 0,
      clientX: 900,
      clientY: 75,
      target: sel,
      preventDefault() { prevented = true; },
    });
    assert.equal(prevented, false, '<select> tap must not be swallowed');

    // Dragging header empty area with touch moves smoothly >300px without stopping at 50px
    header.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 7,
      button: 0,
      clientX: 850,
      clientY: 75,
      target: header,
      preventDefault() { prevented = true; },
    });
    assert.equal(prevented, true);
    assert.equal(header._captured, 7);
    assert.equal(panel.style.position, 'fixed');
    assert.equal(panel.style.left, '700px');
    assert.equal(panel.style.top, '60px');

    // Move 400px left and 220px down across multiple pointermove frames
    for (const [x, y] of [[800, 110], [650, 190], [450, 295]]) {
      dom.window.dispatchEvent({
        type: 'pointermove',
        isPrimary: true,
        pointerType: 'touch',
        pointerId: 7,
        clientX: x,
        clientY: y,
        preventDefault() {},
      });
    }
    assert.equal(panel.style.left, '300px', 'moved full 400px left');
    assert.equal(panel.style.top, '280px', 'moved full 220px down');

    dom.window.dispatchEvent({ type: 'pointerup', pointerId: 7 });
    assert.equal(header._captured, null, 'pointer capture released on pointerup');

    // Moves after pointerup are ignored
    dom.window.dispatchEvent({
      type: 'pointermove',
      pointerId: 7,
      clientX: 100,
      clientY: 100,
      preventDefault() {},
    });
    assert.equal(panel.style.left, '300px');
  });
});

test('makeSheet: sets touch-action:none on handles and drags bottom sheet via touch pointer events', async () => {
  const { makeSheet } = await import('../../js/sheet.js');
  withEnv(({ dom }) => {
    const panel = dom.document.createElement('div');
    panel._rect = { left: 0, top: 60, width: 390, height: 700, right: 390, bottom: 760 };
    const grab = dom.document.createElement('div');
    const header = dom.document.createElement('div');
    panel.append(grab, header);
    dom.document.body.appendChild(panel);

    makeSheet(panel, { handles: [grab, header], enabled: () => true });
    assert.equal(grab.style.touchAction, 'none');
    assert.equal(header.style.touchAction, 'none');

    header.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 3,
      button: 0,
      clientX: 150,
      clientY: 90,
      timeStamp: 100,
      target: header,
      preventDefault() {},
    });
    dom.window.dispatchEvent({
      type: 'pointermove',
      pointerId: 3,
      clientX: 150,
      clientY: 290,
      timeStamp: 250,
      preventDefault() {},
    });
    assert.equal(panel.style.transform, 'translateY(200px)');
    dom.window.dispatchEvent({ type: 'pointerup', pointerId: 3 });
  });
});

test('LayoutManager floating tile: touch drag on header moves smoothly across workspace and persists', async () => {
  const { LayoutManager } = await import('../../js/layout.js');
  withEnv(({ dom, ls }) => {
    writeLayoutStore({
      mode: 'auto',
      tree: 'editor',
      floating: [{ p: 'console', x: 0.2, y: 0.2, w: 0.4, h: 0.4 }],
      active: 1,
    });
    const panes = CORE_KNOWN.map((id) => {
      const el = dom.document.createElement('section');
      dom.park.appendChild(el);
      return { id, title: id, group: 'Tools', short: id, el };
    });
    const lm = new LayoutManager({
      panes,
      ...readLayoutStore(defaultLayoutSpec(), CORE_KNOWN),
      onChange: () => {},
    });
    lm.onCommit(() => writeLayoutStore(lm.state));
    lm.apply();

    const floatWin = lm.layout.floating[0];
    const tileEl = lm._els.get(floatWin.id);
    const head = tileEl.querySelector(':scope > .tile-head');
    const closeBtn = head.querySelector(':scope > .tile-close');
    assert.equal(head.style.touchAction, 'none');

    // Tap on close button does NOT start drag
    let prevented = false;
    head.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 10,
      button: 0,
      clientX: 500,
      clientY: 170,
      target: closeBtn,
      preventDefault() { prevented = true; },
    });
    assert.equal(prevented, false);

    // Touch drag on header moves floating tile +360px right (+0.3) and +160px down (+0.2)
    head.dispatchEvent({
      type: 'pointerdown',
      isPrimary: true,
      pointerType: 'touch',
      pointerId: 11,
      button: 0,
      clientX: 400,
      clientY: 170,
      target: head,
      preventDefault() { prevented = true; },
    });
    assert.equal(prevented, true);
    dom.window.dispatchEvent({
      type: 'pointermove',
      pointerId: 11,
      clientX: 760,
      clientY: 330,
      preventDefault() {},
    });
    dom.window.dispatchEvent({ type: 'pointerup', pointerId: 11 });

    assert.ok(Math.abs(floatWin.x - 0.5) < 1e-6, `expected x≈0.5, got ${floatWin.x}`);
    assert.ok(Math.abs(floatWin.y - 0.4) < 1e-6, `expected y≈0.4, got ${floatWin.y}`);
    const saved = JSON.parse(ls.getItem('btgw.layout'));
    assert.equal(saved.floating[0].x, 0.5);
    assert.equal(saved.floating[0].y, 0.4);
  });
});
