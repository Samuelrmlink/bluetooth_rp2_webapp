// On-demand USB Meters Suite launcher + lazy proxies for every suite window so
// Readout, Meter Graph, USB-PD, Trigger, DFU Flasher, and Hub appear right away.
export const MIN_SHELL_API = 1, UI_VERSION = '1.2.0', WIN_ID = 'usb_meter_adv', ADV_ENTRY = 'js/pexui/usb_meter/index.js';
const SID = 'um-adv-st', instances = new WeakMap();
let styleUsers = 0;
const SUITE = [
  ['usb_meter', 'USB Meters', 'USB Meters'],
  ['usb_meter.readout', 'Meter Readout', 'Readout'],
  ['usb_meter.graph', 'USB Meter Graph', 'Meter Graph'],
  ['usb_meter.pd', 'USB-PD Analyzer', 'USB-PD'],
  ['usb_meter.trigger', 'Protocol Trigger', 'Trigger'],
  ['usb_meter.flasher', 'KM003C DFU Flasher', 'DFU Flasher'],
];
const FWD = ['onResize', 'onConnect', 'onDisconnect', 'onPrefs', 'render', 'context', 'action', 'saveState', 'restoreState', 'openChannelPicker'];
const CSS = '.uma{display:grid;place-items:center;height:100%;padding:12px;text-align:center;font-size:12px;background:var(--bg);color:var(--fg)}.uma .bx{max-width:270px;display:grid;gap:8px;padding:12px;border:1px solid var(--border);border-radius:8px;background:var(--bg2,transparent)}.uma .dm{font-size:11px;color:var(--dim)}.uma .er{color:#e06c75}.uma .ok{color:#4fd07f}.uma .row{display:flex;flex-wrap:wrap;gap:6px;justify-content:center}.uma button{font:inherit;padding:5px 10px;border-radius:5px;border:1px solid #4fd07f;background:var(--bg);color:#4fd07f;font-weight:600;cursor:pointer}.uma button.sec{border-color:var(--border);color:var(--fg);font-weight:500}.uma button:disabled{opacity:.55}';

const hasWin = (a, id) => !!(a?.window?.(id) || a?.windows?.has?.(id));
const paint = (el, m, c, t, d) => {
  const e = el.querySelector('[data-k=st]'), b = el.querySelector('[data-k=lb]');
  if (e) { e.textContent = m; e.className = `dm ${c}`; }
  if (b) { b.textContent = t; b.disabled = d; }
};
const setStatus = (box, m, c, t, d) => {
  box.st = [m, c, t, d]; box.set?.(m, c, t, d);
  for (const p of box.proxies.values()) p.set(m, c, t, d);
};
const needsAdv = (app) => {
  const wins = (app?.wm || app?._layout)?.layout?.windows?.(), sfx = app?.peerName ? `@${app.peerName}` : '';
  return Array.isArray(wins) && wins.some((w) => {
    let p = typeof w?.pane === 'string' ? w.pane : '';
    if (sfx) { if (!p.endsWith(sfx)) return false; p = p.slice(0, -sfx.length); }
    else if (p.includes('@')) return false;
    return p === 'usb_meter' || p.startsWith('usb_meter.');
  });
};

const proxyApp = (app, box) => new Proxy(app, {
  get(t, k, r) {
    if (k === 'addWindow') return (id, meta, fn) => {
      box.hydrated.add(id);
      const p = box.proxies.get(id);
      return p && !p.dead ? p.hydrate(fn) : t.addWindow?.(id, meta, fn);
    };
    if (k === 'removeWindow') return (id) => {
      const p = box.proxies.get(id);
      if (p) { p.unhydrate(); if (box.dead) t.removeWindow?.(id); return; }
      return t.removeWindow?.(id);
    };
    const v = Reflect.get(t, k, r);
    return typeof v === 'function' ? v.bind(t) : v;
  },
});

function loadAdv(app, box, openAfter = false, pref = '') {
  if (box.dead || instances.get(app) !== box) return Promise.resolve(null);
  const open = () => {
    if (!openAfter) return;
    const ord = pref ? [pref, 'usb_meter', 'usb_meter.readout', 'usb_meter.graph'] : ['usb_meter', 'usb_meter.readout', 'usb_meter.graph'];
    app?.show?.(ord.find((id) => box.hydrated.has(id)) || ord.find((id) => hasWin(app, id)) || pref || 'usb_meter');
  };
  if (box.mod) { open(); return Promise.resolve(box.mod); }
  if (box.p) return openAfter ? box.p.then((m) => (m && !box.dead && open(), m)) : box.p;
  setStatus(box, `Loading ${ADV_ENTRY}…`, '', 'Loading…', true);
  const kb = (n) => (n < 1024 ? `${Math.round(n)} B` : `${(n / 1024).toFixed(1)} KB`);
  const onProgress = ({ label, got, total, via } = {}) => {
    if (box.dead || instances.get(app) !== box) return;
    const pct = total > 0 ? ` ${Math.min(100, Math.round((got / total) * 100))}%` : '';
    const sz = total > 0 ? ` (${kb(got)} / ${kb(total)}${via ? ` · ${via}` : ''})` : (got > 0 ? ` (${kb(got)}${via ? ` · ${via}` : ''})` : '');
    setStatus(box, `Loading ${label || ADV_ENTRY}${sz}…`, '', `Loading${pct}…`, true);
  };
  return (box.p = (async () => {
    try {
      const mod = await (typeof app?.importBoardModule === 'function' ? app.importBoardModule(ADV_ENTRY, { onProgress }) : import(`/${ADV_ENTRY}`));
      if (box.dead || instances.get(app) !== box) return null;
      if (typeof mod?.register !== 'function') throw new Error('Missing register(app)');
      box.proxyApp = proxyApp(app, box);
      const before = new Map(app?.windows?.entries?.() || []);
      mod.register(box.proxyApp, box.saved);
      for (const [k, v] of app?.windows?.entries?.() || []) if (before.get(k) !== v) box.hydrated.add(k);
      box.saved = null; box.mod = mod; box.p = null;
      setStatus(box, 'Loaded.', 'ok', 'Open USB Meters Hub', false); open();
      return mod;
    } catch (e) {
      box.p = null;
      if (!box.dead) setStatus(box, `Failed: ${e?.message || e}`, 'er', 'Load USB Meters Suite', false);
      return null;
    }
  })());
}

function makeSuiteProxy(el, app, box, [id, title, short]) {
  let real = null, vis = false, keys = null;
  const p = {
    dead: false,
    set: (m, c, t, d) => { if (!real && !p.dead) paint(el, m, c, t, d); },
    hydrate(fn) {
      if (p.dead) return null;
      el.innerHTML = ''; real = fn(el);
      if (keys) real?.attachKeys?.(keys);
      if (vis) { real?.onShow?.(); real?.render?.(); }
      return real;
    },
    unhydrate() { if (!real) return; if (vis) try { real.onHide?.(); } catch {} try { real.dispose?.(); } catch {} real = null; },
    attachKeys(k) { keys = k; real?.attachKeys?.(k); },
    onShow() { vis = true; if (real) { real.onShow?.(); real.render?.(); } else loadAdv(app, box, false, id); },
    onHide() { vis = false; real?.onHide?.(); },
    dispose() { p.dead = true; p.unhydrate(); },
  };
  for (const k of FWD) p[k] = (...a) => real?.[k]?.(...a);
  el.innerHTML = `<div class=uma><div class=bx><b>${title}</b><div class=dm data-k=st>Loads on demand.</div><button data-act=load data-k=lb>Load ${short}</button></div></div>`;
  if (box.st) p.set(...box.st);
  el.addEventListener('click', (e) => { if (!real && (e.target?.closest?.('button') || e.target)?.dataset?.act === 'load') loadAdv(app, box, false, id); });
  return p;
}

function makeLauncher(el, app, box) {
  let dead = false;
  box.set = (m, c, t, d) => { if (!dead) paint(el, m, c, t, d); };
  const load = (t = '') => (dead ? null : loadAdv(app, box, true, t));
  el.innerHTML = '<div class=uma><div class=bx><b>USB Meters (Advanced)</b><div class=dm>Readout, USB-PD &amp; DFU load fast; Meter Graph loads on demand.</div><div class=dm data-k=st>Ready.</div><button data-act=load data-k=lb>Load USB Meters Suite</button><div class=row><button class=sec data-act=readout>Readout</button><button class=sec data-act=pd>USB-PD</button><button class=sec data-act=graph>Meter Graph</button></div></div></div>';
  if (box.st) box.set(...box.st);
  el.addEventListener('click', (e) => { const a = (e.target?.closest?.('button') || e.target)?.dataset?.act; if (a) load(a === 'load' ? '' : `usb_meter.${a}`); });
  const offH = app?.ui?.registerHints?.(WIN_ID, [
    { keys: 'H/J/K/L', label: 'buttons' },
    { keys: 'Space / Enter', label: 'load suite' },
    { keys: 'Alt+HJKL', label: 'focus window' },
  ]) || null;
  return { onShow: () => !dead && loadAdv(app, box, true), load, dispose: () => { dead = true; box.set = null; offH?.(); } };
}

export function register(app, savedState) {
  if (!app) throw new Error('usb_meter_adv register(app): app is required');
  if (instances.has(app)) unregister(app);
  if (++styleUsers === 1 && globalThis.document && !globalThis.document.getElementById(SID)) {
    const s = globalThis.document.createElement('style'); s.id = SID; s.textContent = CSS; globalThis.document.head.appendChild(s);
  }
  const box = { win: null, mod: null, p: null, set: null, dead: false, saved: savedState ?? null, proxies: new Map(), hydrated: new Set(), proxyApp: null, st: null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'USB Meters (Advanced)', short: 'USB Meters (Adv)', group: 'USB Meters' }, (el) => (box.win = makeLauncher(el, app, box)));
  for (const s of SUITE) if (!hasWin(app, s[0])) app.addWindow?.(s[0], { title: s[1], short: s[2], group: 'USB Meters' }, (el) => { const pr = makeSuiteProxy(el, app, box, s); box.proxies.set(s[0], pr); return pr; });
  if (needsAdv(app)) loadAdv(app, box, false);
  return box;
}

export function unregister(app) {
  const b = instances.get(app);
  if (!b) return;
  b.dead = true; instances.delete(app);
  try { b.win?.dispose?.(); b.mod?.unregister?.(b.proxyApp || app); }
  finally {
    for (const id of b.proxies.keys()) app?.removeWindow?.(id);
    b.proxies.clear(); app?.removeWindow?.(WIN_ID);
    if (--styleUsers <= 0) { styleUsers = 0; globalThis.document?.getElementById(SID)?.remove(); }
  }
}
