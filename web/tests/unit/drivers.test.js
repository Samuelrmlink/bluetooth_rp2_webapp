import { test } from 'node:test';
import assert from 'node:assert/strict';
import { parseAd } from '../../js/adparse.js';
import { factsFromAd, matchSet, driverMatches, matchingDrivers, driverStatus, driverLabel, loadDriverManifests, driverWatchPath } from '../../js/drivers.js';

const anker = {
  id: 'anker', title: 'Anker SOLIX / Prime', kind: 'pex', file: 'pex/anker.m33.pex',
  match: [{ all: [{ mfg_company: 'ffff' }, { uuid16: 'ff09' }] }],
};
const pinecil = {
  id: 'pinecil', title: 'Pinecil V2', kind: 'lua', file: 'lua/pinecil.lua',
  match: [
    { all: [{ name_contains: 'Pinecil' }] },
    { all: [{ uuid128: 'd85ef000-168e-4a71-aa55-33e27f9bc533' }] },
  ],
};
const uuidOnly = {
  id: 'ff09-only', title: 'FF09', kind: 'pex', file: 'pex/ff09.m33.pex',
  match: [{ all: [{ uuid16: 'ff09' }] }],
};

const charger = { name: 'ASHDJW61F45100348', company: 'ffff', uuid16: ['ff09'], uuid128: [] };
const c1000 = { name: 'Anker SOLIX C1000', company: 'ffff', uuid16: ['ff09'], uuid128: [] };
const iron = { name: 'Pinecil-ABC', company: '', uuid16: [], uuid128: ['d85ef000-168e-4a71-aa55-33e27f9bc533'] };

test('an AND set passes only when every rule passes', () => {
  assert.equal(matchSet(anker.match[0], charger), true);
  assert.equal(matchSet(anker.match[0], { ...charger, company: '0822' }), false);
  assert.equal(matchSet(anker.match[0], { ...charger, uuid16: [] }), false);
  assert.equal(matchSet({ all: [] }, charger), false);
  assert.equal(matchSet({ all: [{ unused: true }] }, charger), false);
});

test('the charger serial matches Anker without the word Anker, and two drivers can both match', () => {
  assert.equal(driverMatches(anker, charger), true);
  assert.equal(driverMatches(anker, { ...charger, name: 'nope' }), true);
  const both = matchingDrivers([anker, uuidOnly, pinecil], charger);
  assert.deepEqual(both.map((d) => d.id), ['anker', 'ff09-only']);
  assert.deepEqual(matchingDrivers([anker, pinecil], iron).map((d) => d.id), ['pinecil']);
  assert.deepEqual(matchingDrivers([anker, pinecil], c1000).map((d) => d.id), ['anker']);
});

test('a parsed advertisement feeds the same rules', () => {
  // flags, complete uuid16 ff09, manufacturer data ffff…, complete name
  const adv = '020106030309ff11ffffff01e8eeccb6897e00b105355958041209415348444a573631463435313030333438';
  const facts = factsFromAd(parseAd(adv, ''));
  assert.equal(facts.company, 'ffff');
  assert.deepEqual(facts.uuid16, ['ff09']);
  assert.equal(facts.name, 'ASHDJW61F45100348');
  assert.equal(driverMatches(anker, facts), true);
  assert.equal(driverMatches({ ...anker, match: [{ all: [{ name_contains: 'Anker' }] }] }, facts), false);
});

test('Start is offered when the file is present and the driver is not running', () => {
  const present = {
    installed: new Set(['anker']),
    pexFiles: new Set(['pex/anker.m33.pex']),
    luaFiles: new Set(['lua/pinecil.lua']),
    runningPex: new Set(),
    runningLua: new Set(),
    loadedPex: new Set(),
  };
  assert.deepEqual(driverStatus(anker, present), { running: false, present: true, startName: 'anker' });
  assert.equal(driverStatus(anker, { ...present, runningPex: new Set(['anker']) }).running, true);
  assert.equal(driverStatus(anker, { installed: new Set(), pexFiles: new Set(), loadedPex: new Set() }).present, false);
  assert.equal(driverStatus(pinecil, present).present, true);
  assert.equal(driverStatus(pinecil, { ...present, runningLua: new Set(['pinecil']) }).running, true);
  assert.match(driverLabel([anker], present), /^Anker SOLIX \/ Prime$/);
  assert.match(driverLabel([anker], { ...present, runningPex: new Set(['anker']) }), /running$/);
  assert.match(driverLabel([pinecil], { luaFiles: new Set() }), /not on device$/);
});

test('manifests are read from pex/ and lua/profiles, and one id is kept once', async () => {
  const files = {
    pex: [{ name: 'anker.driver.json' }, { name: 'anker.m33.pex' }, { name: 'sample.m33.pex' }],
    'lua/profiles': [{ name: 'anker', dir: true }, { name: 'pinecil', dir: true }, { name: 'pinecil.lua' }],
    lua: [{ name: 'pinecil.lua' }, { name: 'anker.lua' }],
  };
  const text = {
    'pex/anker.driver.json': JSON.stringify(anker),
    'lua/profiles/anker/driver.json': JSON.stringify({ ...anker, title: 'from profile' }),
    'lua/profiles/pinecil/driver.json': JSON.stringify(pinecil),
  };
  const fs = {
    list: async (dir) => (files[dir] ? { ok: true, files: files[dir] } : { ok: false, error: 'missing' }),
    readText: async (path) => (text[path] ? { ok: true, text: text[path] } : { ok: false }),
  };
  const r = await loadDriverManifests(fs);
  assert.deepEqual(r.manifests.map((m) => m.id), ['anker', 'pinecil']);
  assert.equal(r.manifests[0].title, 'Anker SOLIX / Prime');
  assert.ok(r.pexFiles.has('pex/anker.m33.pex') && r.pexFiles.has('pex/sample.m33.pex'));
  assert.ok(r.luaFiles.has('lua/pinecil.lua'));
});

test('a change under pex or lua/profiles reloads drivers, and other trees do not', () => {
  for (const p of [
    'pex',
    'pex/anker.driver.json',
    'pex/anker.m33.pex',
    '/pex/anker.driver.json',
    'sd/pex',
    'sd/pex/anker.driver.json',
    'lua/profiles',
    'lua/profiles/anker/driver.json',
    'lua/profiles/anker/main.lua',
    'sd/lua/profiles',
    'sd/lua/profiles/pinecil/driver.json',
  ]) {
    assert.equal(driverWatchPath(p), true, p);
  }
  for (const p of [
    '',
    'lua/pinecil.lua',
    'lua/anker.lua',
    'sd/lua/pinecil.lua',
    'cfg/nap.json',
    'pexfoo/x',
    'lua/profiles-old/x',
    'sd/pextra/x',
    'not/pex/anker.driver.json',
  ]) {
    assert.equal(driverWatchPath(p), false, p);
  }
  assert.equal(driverWatchPath(null), false);
  assert.equal(driverWatchPath(undefined), false);
});

test('a PEX driver is present when the board has its own arch file, whatever the manifest names', async () => {
  const { driverStatus, pexFileFor } = await import('../../js/drivers.js');
  const anker = { id: 'anker', kind: 'pex', file: 'pex/anker.m33.pex', match: [] };
  const empty = { installed: new Set(), loadedPex: new Set() };
  const c5 = new Set(['pex/anker.c5.pex', 'pex/sample.c5.pex']);
  assert.equal(driverStatus(anker, { ...empty, pexFiles: c5 }).present, true);
  assert.equal(driverStatus(anker, { ...empty, pexFiles: c5, arch: 'c5' }).present, true);
  assert.equal(driverStatus(anker, { ...empty, pexFiles: c5, arch: 'c6' }).present, false);
  assert.equal(driverStatus(anker, { ...empty, pexFiles: new Set(['sd/pex/anker.c6.pex']), arch: 'c6' }).present, true);
  assert.equal(pexFileFor('anker', new Set(['pex/ankerx.c5.pex', 'pex/sub/anker.c5.pex', 'lua/anker.c5.pex'])), false);
  assert.equal(pexFileFor('anker', new Set(['pex/anker.driver.json'])), false);
  assert.equal(driverStatus(anker, { ...empty, pexFiles: new Set(['pex/anker.m33.pex']), arch: 'c5' }).present, false);
});

test('loadDriverManifests with lua: false skips lua/profiles and lua/ completely', async () => {
  const listed = [];
  const fs = {
    list: async (dir) => {
      listed.push(dir);
      if (dir === 'pex') return { ok: true, files: [{ name: 'anker.driver.json' }, { name: 'anker.c5.pex' }] };
      return { ok: false, error: 'missing' };
    },
    readText: async (path) => (path === 'pex/anker.driver.json'
      ? { ok: true, text: JSON.stringify(anker) }
      : { ok: false }),
  };

  const r = await loadDriverManifests(fs, { sd: true, lua: false, pex: true });
  assert.deepEqual(listed, ['pex', 'sd/pex']);
  assert.ok(!listed.some((d) => d.includes('lua')), 'must never list lua/ or lua/profiles/ when lua: false');
  assert.deepEqual(r.manifests.map((m) => m.id), ['anker']);
  assert.ok(r.pexFiles.has('pex/anker.c5.pex'));
  assert.equal(r.luaFiles.size, 0);
});

test('ScannerWindow visibility gating: no background timer while hidden, uses peerFs and skips lua when board lacks script', async () => {
  // Minimal DOM shim for ScannerWindow construction in Node
  const origDoc = globalThis.document;
  const origWin = globalThis.window;
  const origLS = globalThis.localStorage;
  const makeEl = () => {
    const el = {
      className: '',
      innerHTML: '',
      textContent: '',
      title: '',
      value: '',
      checked: false,
      hidden: false,
      disabled: false,
      dataset: {},
      style: {},
      rows: [],
      cells: [],
      options: [],
      children: [],
      classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
      setAttribute() {},
      removeAttribute() {},
      hasAttribute() { return false; },
      addEventListener() {},
      removeEventListener() {},
      appendChild(c) { this.children.push(c); return c; },
      append(...c) { this.children.push(...c); },
      prepend(...c) { this.children.unshift(...c); },
      replaceChildren(...c) { this.children = [...c]; },
      insertBefore(c) { this.children.push(c); return c; },
      querySelector() { return makeEl(); },
      querySelectorAll() { return []; },
      closest() { return null; },
      getBoundingClientRect() { return { left: 0, top: 0, width: 400, height: 300, right: 400, bottom: 300 }; },
      focus() {},
      remove() {},
    };
    return el;
  };
  globalThis.document = {
    body: makeEl(),
    head: makeEl(),
    documentElement: makeEl(),
    createElement: () => makeEl(),
    createDocumentFragment: () => makeEl(),
    getElementById: () => makeEl(),
    querySelector: () => makeEl(),
    querySelectorAll: () => [],
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.window = {
    innerWidth: 1200,
    innerHeight: 800,
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.localStorage = { getItem: () => null, setItem() {} };

  try {
    const { ScannerWindow } = await import('../../js/windows/scanner.js');
    const listedDirs = [];
    const rpcCalls = [];
    const interests = new Map();
    const wsHandlers = new Map();
    const ws = {
      connected: true,
      call: async (op) => {
        rpcCalls.push(op);
        if (op === 'pex.list') return { modules: [] };
        if (op === 'pex.installed') return { modules: [] };
        if (op === 'scan.list') return { devices: [], scanning: false };
        return {};
      },
      on(topic, fn) {
        if (!wsHandlers.has(topic)) wsHandlers.set(topic, new Set());
        wsHandlers.get(topic).add(fn);
        return () => wsHandlers.get(topic)?.delete(fn);
      },
      setInterest(owner, topics) { interests.set(owner, topics); },
      clearInterest(owner) { interests.delete(owner); },
    };
    const peerFs = {
      list: async (dir) => {
        listedDirs.push(dir);
        return { ok: true, files: [] };
      },
      readText: async () => ({ ok: false }),
    };
    const ctx = {
      ws,
      owner: 'scanner@esp32c5',
      scope: '@esp32c5',
      bus: { on: (t, fn) => ws.on(t, fn) },
      app: {
        prefs: {},
        sysInfo: { modules: ['bt', 'pex', 'fs'] }, // no 'script' / Lua
        peerFs,
        devices: { subscribe: () => () => {}, list: () => [], devices: new Map() },
        registerDialog: (d) => d,
        setPref() {},
        log() {},
      },
    };

    const win = new ScannerWindow(makeEl(), ctx);
    // While hidden, constructor MUST NOT arm _expiryTimer or hit FS/RPC
    assert.equal(win._expiryTimer, 0, 'no constructor setInterval while hidden');
    assert.deepEqual(listedDirs, []);
    assert.deepEqual(rpcCalls, []);

    // onConnect while hidden does not poll drivers or scan.list
    await win.onConnect();
    assert.deepEqual(listedDirs, []);
    assert.deepEqual(rpcCalls, []);

    // onShow activates timer, sets interest, loads manifests via peerFs (skipping lua/)
    win.onShow();
    assert.ok(win._expiryTimer !== 0, 'expiry timer armed while visible');
    assert.ok(interests.has('scanner@esp32c5'));
    await new Promise((r) => setTimeout(r, 20));
    assert.deepEqual(listedDirs, ['pex'], 'peerFs listed pex only, never lua/');
    assert.ok(!rpcCalls.includes('script.list'), 'no script.list when board lacks Lua');

    // onHide stops timer and clears interest when not scanning
    win.onHide();
    assert.equal(win._expiryTimer, 0, 'timer cleared on hide when not scanning');
    assert.equal(interests.has('scanner@esp32c5'), false);

    win.dispose();
  } finally {
    if (origDoc === undefined) delete globalThis.document;
    else globalThis.document = origDoc;
    if (origWin === undefined) delete globalThis.window;
    else globalThis.window = origWin;
    if (origLS === undefined) delete globalThis.localStorage;
    else globalThis.localStorage = origLS;
  }
});
