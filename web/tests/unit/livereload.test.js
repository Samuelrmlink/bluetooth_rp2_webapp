import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('http://gw.local/');

const { startUiHost } = await import('../../js/uihost.js');
const { loadExtensions, reloadExtension } = await import('../../js/extensions.js');
const { Features } = await import('../../js/features.js');
const { DeviceHost } = await import('../../js/devices/host.js');
const { startLiveReload, reloadCssAndAssets } = await import('../../js/livereload.js');

test('uihost: reload preserves saveState/restoreState and matches folder name from path', async () => {
  const events = new Map();
  const removed = [];
  const calls = [];
  let version = 1;
  const app = {
    log() {},
    removeWindow: (id) => removed.push(id),
    window: () => null,
  };
  const host = startUiHost(app, {
    call: async () => ({
      ui: [{ id: 'my_pane', title: 'My Pane', entry: 'js/pexui/my_folder/index.js', module: 'demo' }],
    }),
    on: (topic, fn) => events.set(topic, fn),
    importModule: async (entry, rev) => {
      const v = version++;
      calls.push(['import', entry, rev || null, v]);
      return {
        saveState: () => ({ tab: 2, v }),
        register: (_a, saved) => calls.push(['register', v, saved || null]),
        restoreState: (_a, saved) => calls.push(['restore', v, saved]),
        unregister: () => calls.push(['unregister', v]),
      };
    },
  });

  await events.get('_open')();
  assert.deepEqual(calls, [
    ['import', 'js/pexui/my_folder/index.js', null, 1],
    ['register', 1, null],
  ]);

  const reloaded = await host.reload({ path: 'js/pexui/my_folder/helper.js', rev: 7 });
  assert.deepEqual(reloaded, ['my_pane']);
  assert.deepEqual(removed, ['my_pane']);
  assert.deepEqual(calls.slice(2), [
    ['unregister', 1],
    ['import', 'js/pexui/my_folder/index.js', 7, 2],
    ['register', 2, { tab: 2, v: 1 }],
    ['restore', 2, { tab: 2, v: 1 }],
  ]);
});

test('extensions: reloadExtension preserves state and loads newly uploaded extension', async () => {
  const windows = new Map();
  const removed = [];
  const trace = [];
  let ver = 1;
  const app = {
    windows,
    log() {},
    window: (id) => windows.get(id)?.win || null,
    addWindow(id, meta, create) {
      const win = create ? create({}) : {};
      windows.set(id, { def: { id, ...meta }, win });
      return win;
    },
    removeWindow(id) {
      removed.push(id);
      windows.delete(id);
    },
  };
  const importer = async (url) => {
    const v = ver++;
    trace.push(['import', url, v]);
    return {
      saveState: () => ({ scroll: 42 }),
      register: (a, saved) => {
        trace.push(['register', v, saved || null]);
        a.addWindow(`ext-${v > 2 ? 'new' : 'a'}`, {}, () => ({}));
      },
      restoreState: (_a, saved) => trace.push(['restore', v, saved]),
      unregister: () => trace.push(['unregister', v]),
    };
  };

  await loadExtensions(app, {
    absent: async () => false,
    listDir: async () => ({ ok: true, files: [{ name: 'alpha', dir: true }] }),
    importModule: importer,
  });

  const rel1 = await reloadExtension(app, 'alpha', { rev: 11, importModule: importer });
  assert.deepEqual(rel1, ['alpha']);
  assert.deepEqual(removed, ['ext-a']);
  assert.equal(trace.find((x) => x[0] === 'import' && x[2] === 2)[1], 'http://gw.local/js/ext/alpha/index.js?v=11');
  assert.deepEqual(trace.find((x) => x[0] === 'restore'), ['restore', 2, { scroll: 42 }]);

  // Brand-new extension uploaded live
  const rel2 = await reloadExtension(app, 'beta', { rev: 12, importModule: importer });
  assert.deepEqual(rel2, ['beta']);
  assert.ok(windows.has('ext-new'));
});

test('livereload: routes pexui, ext, feature, asset, core, and all without full page reload', async () => {
  const listeners = new Map();
  const toasts = [];
  const logs = [];
  const coreUpdates = [];
  const pexCalls = [];
  const extCalls = [];
  const featCalls = [];

  // Minimal DOM stub for CSS & image hot-swap
  const linkEl = {
    href: 'http://gw.local/css/app.css',
    dataset: {},
    getAttribute(k) { return k === 'href' ? this.href : null; },
  };
  const styleEl = {
    dataset: { pack: 'css/shell.css' },
    textContent: 'body { color: red; }',
  };
  const imgEl = {
    src: 'http://gw.local/img/logo.svg',
    dataset: {},
    getAttribute(k) { return k === 'src' ? this.src : null; },
  };
  const prevDoc = globalThis.document;
  globalThis.document = {
    baseURI: 'http://gw.local/',
    querySelectorAll(sel) {
      if (sel === 'link[rel="stylesheet"]') return [linkEl];
      if (sel === 'style[data-pack]') return [styleEl];
      if (sel === 'img') return [imgEl];
      return [];
    },
  };

  try {
    const app = {
      ws: { on: (t, fn) => listeners.set(t, fn) },
      log: (src, text) => logs.push([src, text]),
      pexUi: {
        reload: async (opts) => { pexCalls.push(opts); return [opts.id || 'demo']; },
      },
      features: {
        table: { files: { title: 'Editor' } },
        has: (id) => id === 'files',
        reload: async (id, _a, rev) => { featCalls.push([id, rev]); return true; },
      },
      notifyCoreUpdate: (ev) => coreUpdates.push(ev),
    };

    const lr = startLiveReload(app, {
      reloadExtensionFn: async (_a, name, opts) => { extCalls.push([name, opts.rev]); return [name || 'alpha']; },
      toastFn: (msg) => toasts.push(msg),
      fetchFn: async (url) => ({ ok: true, text: async () => `/* ${url} */` }),
      debounceMs: 0,
    });

    await lr.handle({ scope: 'pexui', id: 'mcu', path: 'js/pexui/mcu/index.js', rev: 2 });
    assert.deepEqual(pexCalls, [{ id: 'mcu', path: 'js/pexui/mcu/index.js', rev: 2 }]);
    assert.equal(lr.lastRev, 2);

    await lr.handle({ scope: 'ext', id: 'alpha', rev: 3 });
    assert.deepEqual(extCalls, [['alpha', 3]]);

    await lr.handle({ scope: 'feature', id: 'files', rev: 4 });
    assert.deepEqual(featCalls, [['files', 4]]);

    await lr.handle({ scope: 'asset', path: 'css/app.css', rev: 5 });
    assert.equal(linkEl.href, 'http://gw.local/css/app.css?v=5');

    await lr.handle({ scope: 'asset', path: 'css/shell.css', rev: 6 });
    assert.match(styleEl.textContent, /css\/shell\.css\?v=6/);

    await lr.handle({ scope: 'asset', path: 'img/logo.svg', rev: 7 });
    assert.equal(imgEl.src, 'http://gw.local/img/logo.svg?v=7');

    await lr.handle({ scope: 'core', path: 'pack.json.gz', rev: 8 });
    assert.equal(coreUpdates.length, 1);
    assert.equal(coreUpdates[0].path, 'pack.json.gz');
    assert.ok(toasts.some((t) => /Reload UI/.test(t)));

    // Debounce coalesces rapid bursts for same target
    const debounced = startLiveReload(app, {
      reloadExtensionFn: async () => [],
      toastFn: () => {},
      debounceMs: 30,
    });
    const prevPex = pexCalls.length;
    debounced.handle({ scope: 'pexui', id: 'burst', rev: 9 });
    debounced.handle({ scope: 'pexui', id: 'burst', rev: 10 });
    await debounced.handle({ scope: 'pexui', id: 'burst', rev: 11 });
    assert.equal(pexCalls.length, prevPex + 1, 'rapid burst coalesced into one reload');
    assert.equal(pexCalls.at(-1).rev, 11);
  } finally {
    globalThis.document = prevDoc;
  }
});

test('features + DeviceHost: reload refreshes feature pack and hot-remounts device plugin keeping telemetry', async () => {
  let packReloads = 0;
  let pluginVer = 1;
  const featureReloadedCalls = [];
  const mockPack = {
    reload: async (id) => { packReloads++; assert.equal(id, 'dev-anker'); },
    import: async () => {
      const v = pluginVer++;
      return {
        windows: {
          controls: class {
            constructor(el) { this.el = el; this.v = v; this.samples = []; }
            saveState() { return { mode: 'eco' }; }
            restoreState(s) { this.restored = s; }
            update(s) { this.samples.push(s); }
          },
        },
      };
    },
  };

  const features = new Features({
    table: { 'dev-anker': { title: 'Anker devices' } },
    shipped: ['dev-anker'],
    pack: mockPack,
  });

  const busListeners = new Map();
  const windows = new Map();
  const app = {
    features,
    bus: {
      owner() {
        const own = [];
        return {
          on(topic, fn) {
            if (!busListeners.has(topic)) busListeners.set(topic, new Set());
            busListeners.get(topic).add(fn);
            own.push([topic, fn]);
          },
          dispose() {
            for (const [t, fn] of own) busListeners.get(t)?.delete(fn);
          },
        };
      },
    },
    ws: {},
    log() {},
    addWindow(id, _meta, create) {
      const el = { replaceChildren() {} };
      const win = create(el);
      windows.set(id, win);
      return win;
    },
    removeWindow(id) { windows.delete(id); },
    async featureReloaded(id, rev) {
      featureReloadedCalls.push([id, rev]);
      if (id.startsWith('dev-')) await this.deviceHost.reloadPlugin(id.slice(4), rev);
    },
  };

  app.deviceHost = new DeviceHost(app);
  // Simulate Anker C1000 telemetry arriving
  for (const fn of busListeners.get('profile.*') || []) {
    fn({ addr: 'AA:BB:CC:DD:EE:FF', product_code: 'A1761', model_name: 'SOLIX C1000', soc: 88 }, 'profile.anker.telemetry');
  }
  const ctrlId = 'anker-pps.controls@AABBCCDDEEFF';
  const lw = windows.get(ctrlId);
  assert.ok(lw, 'C1000 controls window registered');
  await lw.onShow();
  assert.equal(lw.inst.v, 1);
  assert.equal(lw.inst.samples[0].soc, 88);

  // Live-reload dev-anker feature -> remounts window with v=2, restores state, keeps soc=88 telemetry!
  await features.reload('dev-anker', app, 42);
  assert.equal(packReloads, 1);
  assert.deepEqual(featureReloadedCalls, [['dev-anker', 42]]);
  assert.equal(lw.inst.v, 2);
  assert.deepEqual(lw.inst.restored, { mode: 'eco' });
  assert.equal(lw.inst.samples[0].soc, 88, 'cached telemetry sample replayed immediately');
});
