// On-demand launcher for USB Meters Advanced uPlot / LOD suite.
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

function createLauncher(el, app, box) {
  let dead = false;
  const open = () => app?.show?.(app?.windows?.has?.('usb_meter.graph') ? 'usb_meter.graph' : 'usb_meter');
  const set = (m, cls, t, dis) => {
    const e = el.querySelector('[data-k=st]'), b = el.querySelector('[data-k=lb]');
    if (e) { e.textContent = m; e.className = `dm ${cls}`; }
    if (b) { b.textContent = t; b.disabled = dis; }
  };
  const load = async () => {
    if (dead) return null;
    if (box.mod) { open(); return box.mod; }
    if (box.p) return box.p;
    set(`Loading ${ADV_ENTRY}…`, '', 'Loading…', true);
    return (box.p = (async () => {
      try {
        const mod = await (typeof app?.importBoardModule === 'function' ? app.importBoardModule(ADV_ENTRY) : import(`/${ADV_ENTRY}`));
        if (dead || instances.get(app) !== box) return null;
        if (typeof mod?.register !== 'function') throw new Error('Missing register(app)');
        mod.register(app, box.saved);
        box.saved = null; box.mod = mod; box.p = null;
        set('Loaded.', 'ok', 'Open Advanced Suite', false); open();
        return mod;
      } catch (e) { box.p = null; if (!dead) set(`Failed: ${e?.message || e}`, 'er', 'Load Advanced uPlot / LOD Suite', false); return null; }
    })());
  };
  el.innerHTML = '<div class=uma><div class=bx><b>USB Meters (Advanced)</b><div class=dm>uPlot LOD graph, SD logs, SQLite &amp; DFU.</div><div class=dm data-k=st>Ready.</div><button data-act=load data-k=lb>Load Advanced uPlot / LOD Suite</button></div></div>';
  el.addEventListener('click', (e) => { if ((e.target?.closest?.('button') || e.target)?.dataset?.act === 'load') load(); });
  return { onShow: () => { if (!dead) box.mod ? open() : load(); }, load, dispose: () => { dead = true; } };
}

export function register(app, savedState) {
  if (!app) throw new Error('usb_meter_adv register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, mod: null, p: null, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'USB Meters (Advanced)', short: 'USB Meters (Adv)', group: 'USB Meters' }, (el) => (box.win = createLauncher(el, app, box)));
  return box;
}
export function unregister(app) { const b = instances.get(app); if (!b) return; instances.delete(app); try { b.win?.dispose?.(); b.mod?.unregister?.(app); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); } }
