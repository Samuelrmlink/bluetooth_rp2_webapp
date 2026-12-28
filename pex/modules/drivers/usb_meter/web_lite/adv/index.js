// On-demand USB Meters Advanced launcher.
export const MIN_SHELL_API = 1, UI_VERSION = '1.0.0', WIN_ID = 'usb_meter_adv', ADV_ENTRY = 'js/pexui/usb_meter/index.js';
const SID = 'um-adv-st', instances = new WeakMap();
let styleUsers = 0;
function acquireStyle() {
  if (++styleUsers > 1) return;
  const d = globalThis.document;
  if (!d || d.getElementById(SID)) return;
  const s = d.createElement('style');
  s.id = SID;
  s.textContent = '.uma{display:grid;place-items:center;height:100%;padding:12px;text-align:center;font-size:12px;background:var(--bg);color:var(--fg)}.uma .bx{max-width:250px;display:grid;gap:8px;padding:12px;border:1px solid var(--border);border-radius:8px;background:var(--bg2,transparent)}.uma .dm{font-size:11px;color:var(--dim)}.uma .er{color:#e06c75}.uma .ok{color:#4fd07f}.uma button{font:inherit;padding:5px 10px;border-radius:5px;border:1px solid #4fd07f;background:var(--bg);color:#4fd07f;font-weight:600;cursor:pointer}.uma button:disabled{opacity:.55}';
  d.head.appendChild(s);
}
const releaseStyle = () => { if (--styleUsers <= 0) { styleUsers = 0; globalThis.document?.getElementById(SID)?.remove(); } };

function layoutNeedsAdv(app) {
  const wins = (app?.wm || app?._layout)?.layout?.windows?.(), sfx = app?.peerName ? `@${app.peerName}` : '';
  return Array.isArray(wins) && wins.some((w) => {
    let p = typeof w?.pane === 'string' ? w.pane : '';
    if (sfx) { if (!p.endsWith(sfx)) return false; p = p.slice(0, -sfx.length); }
    else if (p.includes('@')) return false;
    return p === 'usb_meter' || p.startsWith('usb_meter.');
  });
}

function loadAdv(app, box, openAfter = false) {
  if (box.dead || instances.get(app) !== box) return Promise.resolve(null);
  const G = 'usb_meter.graph', open = () => openAfter && app?.show?.(app?.window?.(G) || app?.windows?.has?.(G) ? G : 'usb_meter');
  if (box.mod) { open(); return Promise.resolve(box.mod); }
  if (box.p) return openAfter ? box.p.then((m) => (m && !box.dead && open(), m)) : box.p;
  box.set?.(`Loading ${ADV_ENTRY}…`, '', 'Loading…', true);
  const fmtKb = (n) => (n < 1024 ? `${Math.round(n)} B` : `${(n / 1024).toFixed(1)} KB`);
  const onProgress = ({ label, got, total, via } = {}) => {
    if (box.dead || instances.get(app) !== box) return;
    const nm = label || ADV_ENTRY;
    const pct = total > 0 ? ` ${Math.min(100, Math.round((got / total) * 100))}%` : '';
    const sz = total > 0 ? ` (${fmtKb(got)} / ${fmtKb(total)}${via ? ` · ${via}` : ''})` : (got > 0 ? ` (${fmtKb(got)}${via ? ` · ${via}` : ''})` : '');
    box.set?.(`Loading ${nm}${sz}…`, '', `Loading${pct}…`, true);
  };
  return (box.p = (async () => {
    try {
      const mod = await (typeof app?.importBoardModule === 'function' ? app.importBoardModule(ADV_ENTRY, { onProgress }) : import(`/${ADV_ENTRY}`));
      if (box.dead || instances.get(app) !== box) return null;
      if (typeof mod?.register !== 'function') throw new Error('Missing register(app)');
      mod.register(app, box.saved);
      box.saved = null; box.mod = mod; box.p = null;
      box.set?.('Loaded.', 'ok', 'Open Advanced Suite', false); open();
      return mod;
    } catch (e) {
      box.p = null;
      if (!box.dead) box.set?.(`Failed: ${e?.message || e}`, 'er', 'Load Advanced uPlot / LOD Suite', false);
      return null;
    }
  })());
}

function createLauncher(el, app, box) {
  let dead = false;
  const set = (m, cls, t, dis) => {
    if (dead) return;
    const e = el.querySelector('[data-k=st]'), b = el.querySelector('[data-k=lb]');
    if (e) { e.textContent = m; e.className = `dm ${cls}`; }
    if (b) { b.textContent = t; b.disabled = dis; }
  };
  box.set = set;
  const load = () => (dead ? null : loadAdv(app, box, true));
  el.innerHTML = '<div class=uma><div class=bx><b>USB Meters (Advanced)</b><div class=dm>uPlot LOD graph, SD logs, SQLite &amp; DFU.</div><div class=dm data-k=st>Ready.</div><button data-act=load data-k=lb>Load Advanced uPlot / LOD Suite</button></div></div>';
  if (box.mod) set('Loaded.', 'ok', 'Open Advanced Suite', false);
  else if (box.p) set(`Loading ${ADV_ENTRY}…`, '', 'Loading…', true);
  el.addEventListener('click', (e) => { if ((e.target?.closest?.('button') || e.target)?.dataset?.act === 'load') load(); });
  return { onShow: () => !dead && loadAdv(app, box, true), load, dispose: () => { dead = true; if (box.set === set) box.set = null; } };
}

export function register(app, savedState) {
  if (!app) throw new Error('usb_meter_adv register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, mod: null, p: null, set: null, dead: false, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'USB Meters (Advanced)', short: 'USB Meters (Adv)', group: 'USB Meters' }, (el) => (box.win = createLauncher(el, app, box)));
  if (layoutNeedsAdv(app)) loadAdv(app, box, false);
  return box;
}
export function unregister(app) { const b = instances.get(app); if (!b) return; b.dead = true; instances.delete(app); try { b.win?.dispose?.(); b.mod?.unregister?.(app); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); } }
