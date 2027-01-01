// The Bluetooth gateway's web app: one page, every UI a window.
//
// The window manager (tiles/layout/keys/nav/dropdown/popover and the Settings
// and Help shells) is the km003c web app's, copied in and cut at its seams;
// this file is the glue, following the four patterns that app established:
//
//   1. panes are registered as {id, title, group, short, el} and never
//      destroyed -- their elements move between tiles and #pane-park;
//   2. getContext()/getNavRoots() tell the key layer which bindings apply and
//      where plain hjkl navigation roams;
//   3. Settings exists before its sections, which render into it;
//   4. one rAF loop draws only what is visible: windows in a tile, and
//      Settings sections that are open.
//
// A window is a small class: constructor(el, ctx), and optionally render(),
// onShow(), onHide(), dispose(). ctx carries the WS client, a bus scope the
// window's subscriptions go through, and the app for cross-window requests
// ("open this file in the editor"). Built-in windows are listed in
// windows/index.js; device windows come and go with devices (devices/host.js).

import { WsApi } from './wsapi.js';
import { SessionFreshness } from './freshness.js';
import { assetProgress, formatAssetProgress, fmtAssetKb } from './asset_progress.js';
import { boardAssetUrl, clearBoardModuleCache, importBoardModule } from './board_import.js';
import { Bus } from './bus.js';
import { Layout } from './tiles.js';
import { LayoutManager } from './layout.js';
import { Keys } from './keys.js';
import { controlsIn } from './nav.js';
import { Popover } from './popover.js';
import { createUiKit } from './controls/ui.js';
import { SettingsModal } from './modals/settings.js';
import { HelpModal } from './modals/help.js';
import {
  readLayoutStore,
  writeLayoutStore,
  layoutPaneIds,
  paneTitleFallback,
  panePartsFallback,
  readPrefs,
  writePrefs,
} from './prefs.js';
import { CORE_WINDOWS, WINDOW_ORDER, DEFAULT_TREE } from './windows/index.js';
import { loadExtensions, unloadExtensions } from './extensions.js';
import { startUiHost, SHELL_API } from './uihost.js';
import { queryAllWindows, startWindowBackend, wireMissingTileProgress } from './winquery.js';
import { startLiveReload } from './livereload.js';
import { createRegistry, loadFolderLaunchers, loadHostLaunchers, normalizeLauncher } from './launchers.js';
import { CORE_SECTIONS, placeSection } from './settings/index.js';
import { restoreTabName, showTabName, boardName } from './tabtitle.js';
import { Features, needsMet } from './features.js';
import { LazyWindow } from './lazywin.js';
import {
  list, readText, setSd, absentAtRoot, setFsBackend,
  createWsFsBackend, createSmpFsBackend, createHttpFsFallback,
  fsSupportsSd, setTargetHost, isWsFs,
} from './fs.js';

export { SHELL_API };
globalThis.btgwShellApi = SHELL_API;
if (globalThis.btgwPack && globalThis.btgwPack.shellApi == null) {
  globalThis.btgwPack.shellApi = SHELL_API;
}

// A frame opened for one other board. The outer window already has the title
// and the connection line, so this page is only the editor.
if (new URLSearchParams(location.search).get('embed') === '1') {
  document.documentElement.classList.add('is-embed');
}

const NUDGE_PX = 24;
const RESIZE_PX = 32;

const RECENT_HOSTS_KEY = 'btgw.recentHosts';

function isHostedPage() {
  const q = new URLSearchParams(location.search);
  if (q.get('connect') === '1' || q.get('transport') === 'ble' || q.get('transport') === 'serial') return true;
  return !!document.querySelector('meta[name="btgw-hosted"]');
}

function buildTargetWsUrl(hostSpec, hosted) {
  const clean = String(hostSpec || '').trim().replace(/^https?:\/\//i, '').replace(/\/.*$/, '');
  if (!clean) return { url: '', viaProxy: false, host: '' };
  const isHttps = location.protocol === 'https:';
  // On HTTPS hosted pages, browsers block ws:// mixed content; route through host/server.py's
  // same-origin /ws/target/<host> proxy.
  if (hosted && isHttps) {
    return {
      url: `wss://${location.host}/ws/target/${encodeURIComponent(clean)}`,
      viaProxy: true,
      host: clean,
    };
  }
  const proto = isHttps ? 'wss:' : 'ws:';
  return { url: `${proto}//${clean}/ws`, viaProxy: false, host: clean };
}

// Same ?host=/?port= overrides as fs.js, for a page served from a dev
// machine while the device is elsewhere.
function initialWsTarget() {
  const q = new URLSearchParams(location.search);
  const hosted = isHostedPage();
  if (q.get('ws')) return { url: q.get('ws'), viaProxy: false, host: null };
  if (q.get('transport') === 'ble' || q.get('transport') === 'serial') return { url: '', viaProxy: false, host: null };
  if (q.get('host')) {
    const h = q.get('host');
    const p = q.get('port');
    const spec = p && !h.includes(':') ? `${h}:${p}` : h;
    return buildTargetWsUrl(spec, hosted);
  }
  if (hosted && !q.get('peer')) {
    return { url: '', viaProxy: false, host: null };
  }
  const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
  const host = location.hostname;
  const port = location.port;
  return { url: `${proto}//${host}${port ? ':' + port : ''}/ws`, viaProxy: false, host: null };
}

// An editor frame for another board. The socket is still /ws; the name is
// sent as `node` on every call. Empty on the page that served itself.
function pagePeer() {
  return new URLSearchParams(location.search).get('peer') || '';
}

function pageEmbed() {
  return new URLSearchParams(location.search).get('embed') === '1';
}

// Wrap a parent page's peer NodeView so an embedded peer editor iframe can
// share the outer page's BLE/Serial/hosted WebSocket link without closing or
// leaking listeners on the parent's session when the iframe unloads.
function wrapBridgedWs(targetWs) {
  const offs = new Set();
  const localOpen = new Set();
  const interests = new Set();
  return {
    get connected() { return targetWs.connected; },
    get transport() { return targetWs.transport; },
    get link() { return targetWs.link; },
    get ble() { return targetWs.ble; },
    get serial() { return targetWs.serial; },
    get url() { return targetWs.url; },
    get _node() { return targetWs._node; },
    connect() { targetWs.connect?.(); },
    park() {},
    unpark() { targetWs.unpark?.(); },
    close() { this.dispose(); },
    scope(n) { return targetWs.scope ? targetWs.scope(n) : this; },
    call(op, params, node, timeoutMs) { return targetWs.call(op, params, node, timeoutMs); },
    on(topic, fn, opts) {
      const off = targetWs.on(topic, fn, opts);
      const wrapOff = () => {
        offs.delete(wrapOff);
        if (topic === '_open') localOpen.delete(fn);
        off?.();
      };
      offs.add(wrapOff);
      if (topic === '_open') localOpen.add(fn);
      return wrapOff;
    },
    off(topic, fn) {
      if (topic === '_open') localOpen.delete(fn);
      targetWs.off(topic, fn);
    },
    setInterest(owner, topics) {
      const key = `embed:${owner}`;
      interests.add(key);
      targetWs.setInterest?.(key, topics);
    },
    clearInterest(owner) {
      const key = `embed:${owner}`;
      interests.delete(key);
      targetWs.clearInterest?.(key);
    },
    setSubCap(mask, opts) { targetWs.setSubCap?.(mask, opts); },
    syncSub(opts) { return targetWs.syncSub?.(opts); },
    triggerLocalOpen() {
      for (const fn of [...localOpen]) {
        try { fn({}); } catch (e) { console.error('listener for _open', e); }
      }
    },
    dispose() {
      for (const key of [...interests]) targetWs.clearInterest?.(key);
      interests.clear();
      for (const off of [...offs]) off();
      offs.clear();
      localOpen.clear();
    },
  };
}

function waitOpen(ws, ms = 8000) {
  if (ws.connected) return Promise.resolve();
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { off(); reject(new Error('timed out')); }, ms);
    const off = ws.on('_open', () => { clearTimeout(timer); off(); resolve(); });
  });
}

// A default arrangement with only the windows this build has: a missing
// window's tile is dropped and its sibling takes the space.
function pruneTree(node, known) {
  if (Array.isArray(node)) {
    const [dir, ratio, a, b] = node;
    const pa = pruneTree(a, known);
    const pb = pruneTree(b, known);
    if (pa == null) return pb;
    if (pb == null) return pa;
    return [dir, ratio, pa, pb];
  }
  return known.includes(node) ? node : null;
}

class App {
  constructor(features = new Features()) {
    this.features = features;
    this.prefs = readPrefs();
    this.hostedMode = isHostedPage();
    this.bleLink = null;
    this.serialLink = null;
    this._bleWsSmp = null;
    this._bleWsFs = null;
    this._wsFs = null;
    this._wsSmpCache = new WeakMap();
    this.assetProgress = assetProgress;
    this.boardAssetUrl = (path, opts = {}) => boardAssetUrl(path, {
      app: this,
      fallbackFs: this._bleWsFs || null,
      ...opts,
    });
    this.importBoardModule = (entry, opts = {}) => importBoardModule(entry, {
      app: this,
      hostedMode: this.hostedMode,
      fallbackFs: this._bleWsFs || null,
      ...opts,
    });
    this._peerBridge = null;
    const peer = pagePeer();
    const embed = pageEmbed();
    this._isEmbed = embed;
    this._embedVisible = true;
    this._dormant = false;
    this._unloading = false;
    window.addEventListener('pagehide', () => { this._unloading = true; });
    window.addEventListener('pageshow', () => { this._unloading = false; });
    if (peer && embed && window.parent && window.parent !== window && typeof window.parent.__btgwPeerBridge === 'function') {
      try {
        const bridge = window.parent.__btgwPeerBridge(peer);
        if (bridge?.ws) {
          this._peerBridge = bridge;
        }
      } catch {
        this._peerBridge = null;
      }
    }
    let initTarget = null;
    if (this._peerBridge) {
      this._peerBridge.acquire?.();
      if (this._peerBridge.peerFs) setFsBackend(this._peerBridge.peerFs);
      this.ws = wrapBridgedWs(this._peerBridge.ws);
      window.addEventListener('unload', () => {
        this.ws.dispose?.();
        this._peerBridge?.release?.();
      }, { once: true });
    } else {
      initTarget = initialWsTarget();
      if (initTarget.host) {
        setTargetHost(initTarget.host, { viaProxy: initTarget.viaProxy });
      }
      this.ws = new WsApi(initTarget.url, peer);
    }
    this._syncFsBackend();
    this.bus = new Bus(this.ws);
    // The device mirror, the GATT log and the pairing prompt are the ble
    // feature's (ble/feature.js); device windows are the devices feature's.
    this._fitViewport();
    this.windows = new Map();       // pane id -> window instance
    this._visible = new Set();      // pane ids currently in a tile or float

    this.popover = new Popover();
    this.ui = createUiKit(this);
    this._buildWindows();
    this.settingsModal = new SettingsModal(this);
    // Every Settings-shaped dialog (js/modals/dialog.js). Windows are built
    // first and may already have registered theirs.
    this.dialogs = [this.settingsModal, ...(this.dialogs || [])];
    this.sections = CORE_SECTIONS.map((S) => new S(this, this.settingsModal));
    this.settingsModal.applyCapabilities(null);
    this.helpModal = new HelpModal();

    this._initLayout();
    this._initKeys();
    // After the layout exists: devices register windows into it as they
    // appear, and a saved arrangement may already have a place for them.
    this._settingsPeer = '';
    this._settingsSock = null;
    this._deviceInfo = null;
    window.addEventListener('message', (ev) => {
      if (ev.origin !== location.origin) return;
      if (ev.data?.type === 'btgw-open' && typeof ev.data.path === 'string') {
        this.openFile?.(ev.data.path);
        return;
      }
      if (ev.data?.type === 'btgw:visibility' && typeof ev.data.visible === 'boolean') {
        this._setEmbedVisible(ev.data.visible);
      }
    });
    // Other boards join the window list under their own Tools heading
    // (the peers feature, windows/peers-feature.js).
    this._settingsHold = '';
    // Windows from other projects, uploaded to js/ext/ on the gateway
    // (extensions.js). On hosted/BLE/Serial or WS-FS pages, defer until _open
    // so list('js/ext') never fails with disconnected before WS opens.
    this._extLoadedForConn = false;
    const deferExtToOpen = isWsFs() || this.hostedMode || this.ws.transport === 'ble' || this.ws.transport === 'serial';
    if (!embed && !this._peerBridge && initTarget?.url && !deferExtToOpen) {
      this._extLoadedForConn = true;
      this.extensions = loadExtensions(this);
    } else {
      this.extensions = Promise.resolve([]);
    }
    // PEX panes (js/pexui/), loaded when a module registers and removed when
    // it stops. Not part of the js/ext startup scan. Skipped in embedded peer Editor iframes.
    // autoSync: false so _wireConnection() finishes sys.info + FS backend setup first.
    this.pexUi = embed ? null : startUiHost(this, { autoSync: false });
    // Live-reload for PEX panes, extensions, feature packs, and assets.
    this.liveReload = embed ? null : startLiveReload(this);
    // Toolbar links to other web apps (launchers.js): a manifest under
    // apps/ or sd/apps/, or addLauncher from code already on this page.
    this._launchers = createRegistry();
    this._wireToolbar();
    this._wireHostedConnect();
    this._wireConnection();
    this.freshness = embed ? null : new SessionFreshness(this);

    if (this._peerBridge) {
      if (this.ws.connected) queueMicrotask(() => this.ws.triggerLocalOpen());
    } else if (initTarget?.url) {
      this.ws.connect();
    }
    requestAnimationFrame((t) => this._frame(t));
    this._startFeatures();
  }

  // --- features (js/features.js) ---------------------------------------------

  // Every feature this build has loads now, one after another, the ones
  // with a window on screen first. Windows fill in and Settings sections
  // appear as each arrives; the toolbar shows how far along it is.
  _startFeatures() {
    this._featureBar = document.getElementById('feature-progress');
    this._featurePop = null;
    this._wireFeatureProgressPopover();
    this.features.onChange((id, st) => this._onFeature(id, st));
    assetProgress.onChange(() => this._renderFeatureBar());
    const onScreen = [];
    for (const id of this._visible) {
      const f = this.windows.get(id)?.def.feature;
      if (f && !onScreen.includes(f)) onScreen.push(f);
    }
    this.featuresReady = this.features.loadAll(this, onScreen).then(() => {
      this._renderFeatureBar();
      this._notifyMissingTiles();
    });
  }

  _onFeature(id, st) {
    for (const [, w] of this.windows) {
      if (w.def.feature === id && w.win?.lazy) w.win.progress(st);
    }
    if (st.state === 'failed') this.log('!', `feature ${id}: ${st.error}`);
    this._renderFeatureBar();
  }

  // Called by Features.load once a feature's code is here (and installed):
  // its windows and Settings sections, built before it counts as ready.
  async featureLoaded(id) {
    const fills = [];
    for (const [wid, w] of this.windows) {
      if (w.def.feature === id && w.win?.lazy) fills.push(this._fillWindow(wid));
    }
    await Promise.all(fills);
    await this._addSections(id);
  }

  // Called by Features.reload after a feature pack or unpacked module is refreshed.
  // Hot-swaps windows, Settings sections, and device plugins in place without
  // tearing down layout or dropping active WS/BLE connections.
  async featureReloaded(id, rev) {
    for (const [wid, w] of this.windows) {
      if (w.def.feature !== id || w.win?.lazy) continue;
      await this._reloadFeatureWindow(wid, rev);
    }
    await this._reloadSections(id, rev);
    if (id.startsWith('dev-')) {
      const prefix = id.slice(4);
      if (this.deviceHost?.reloadPlugin) await this.deviceHost.reloadPlugin(prefix, rev);
      if (this.peerHost?.reloadPlugin) await this.peerHost.reloadPlugin(prefix, rev);
    }
  }

  async _reloadFeatureWindow(id, rev) {
    const rec = this.windows.get(id);
    if (!rec || rec.win?.lazy) return;
    try {
      const m = await this.features.import(rec.def.module, { rev });
      const Cls = m[rec.def.export];
      if (typeof Cls !== 'function') throw new Error(`${rec.def.module} has no ${rec.def.export}`);
      if (this.windows.get(id) !== rec) return;
      let saved;
      try { saved = rec.win.saveState?.(); } catch {}
      const visible = this._visible.has(id);
      if (visible) rec.win.onHide?.();
      rec.win.dispose?.();
      rec.el.replaceChildren();
      const win = new Cls(rec.el, this._ctx(id));
      rec.win = win;
      if (this.keys) win.attachKeys?.(this.keys);
      if (saved !== undefined) {
        try { win.restoreState?.(saved); } catch {}
      }
      if (visible) { win.onShow?.(); win.onResize?.(); }
      if (this.ws.connected && !(win.ws && win.ws !== this.ws)) win.onConnect?.();
    } catch (e) {
      this.log('!', `window ${id} reload: ${e?.message || e}`);
    }
  }

  async _reloadSections(feature, rev) {
    for (const def of this.features.table[feature]?.sections || []) {
      const idx = this.sections.findIndex((s) => s.id === def.id);
      if (idx < 0) continue;
      try {
        const m = await this.features.import(def.module, { rev });
        const S = m[def.export];
        if (typeof S !== 'function') continue;
        const oldEl = document.getElementById(def.id);
        const wasOpen = !!oldEl?.open;
        this.sections[idx].dispose?.();
        oldEl?.remove();
        const sec = new S(this, this.settingsModal);
        this.sections[idx] = sec;
        const newEl = document.getElementById(sec.id);
        placeSection(newEl);
        if (wasOpen && newEl) newEl.open = true;
        if (this.ws.connected) sec.onConnect?.();
        this.settingsModal.arrived(sec.id);
      } catch (e) {
        this.log('!', `settings ${def.id} reload: ${e?.message || e}`);
      }
    }
    if (!this._settingsPeer) this.settingsModal.applyCapabilities(this.sysInfo || null);
    else this.settingsModal.applyCapabilities(this._deviceInfo);
  }

  notifyCoreUpdate(ev) {
    const btn = document.getElementById('reload-ui-btn');
    if (!btn) return;
    btn.hidden = false;
    if (ev?.reason === 'version' && ev?.to) {
      btn.textContent = 'Update UI ↻';
      btn.title = ev.from
        ? `Server firmware updated (${ev.from} → ${ev.to}) — click to reload UI`
        : `Server firmware updated (${ev.to}) — click to reload UI`;
    } else if (ev?.reason === 'assets') {
      btn.textContent = 'Update UI ↻';
      btn.title = 'Server UI files updated — click to reload UI';
    } else {
      btn.textContent = 'Reload UI ↻';
      btn.title = ev?.path
        ? `Web app updated (${ev.path}) — click to reload page`
        : 'Web app updated — click to reload page';
    }
  }

  _resetBoardUi() {
    this._extLoadedForConn = false;
    this._loadedBoardKey = null;
    this._loadedServerVer = null;
    this._loadedAssetSig = null;
    this.pexUi?.clearAll?.();
    unloadExtensions(this);
    clearBoardModuleCache();
    const rbtn = document.getElementById('reload-ui-btn');
    if (rbtn) rbtn.hidden = true;
  }

  async _checkServerAssetsChanged() {
    try {
      const r = await readText('.btgw-assets.json');
      if (!r?.ok || typeof r.text !== 'string' || !r.text) return;
      const sig = r.text;
      if (!this._loadedAssetSig) {
        this._loadedAssetSig = sig;
      } else if (this._loadedAssetSig !== sig) {
        this.notifyCoreUpdate({ reason: 'assets' });
      }
    } catch { /* board may not have an asset manifest */ }
  }

  _wireFeatureProgressPopover() {
    const bar = this._featureBar;
    if (!bar || this._featurePop) return;
    const pop = document.createElement('div');
    pop.id = 'feature-progress-popover';
    pop.className = 'fp-pop';
    pop.hidden = true;
    pop.setAttribute('role', 'dialog');
    pop.setAttribute('aria-label', 'Active transfers');
    document.body.appendChild(pop);
    this._featurePop = pop;

    const closePop = () => {
      pop.hidden = true;
      bar.setAttribute('aria-expanded', 'false');
    };
    const openPop = () => {
      pop.hidden = false;
      bar.setAttribute('aria-expanded', 'true');
      const r = bar.getBoundingClientRect();
      const top = Math.min(window.innerHeight - 60, Math.max(36, Math.round(r.bottom + 6)));
      const left = Math.min(window.innerWidth - 398, Math.max(8, Math.round(r.left)));
      pop.style.top = `${top}px`;
      pop.style.left = `${left}px`;
      this._renderFeaturePopover();
    };
    bar.addEventListener('click', (e) => {
      e.stopPropagation();
      if (pop.hidden) openPop();
      else closePop();
    });
    document.addEventListener('pointerdown', (e) => {
      if (pop.hidden) return;
      if (pop.contains(e.target) || bar.contains(e.target)) return;
      closePop();
    });
    document.addEventListener('keydown', (e) => {
      if (e.key === 'Escape' && !pop.hidden) closePop();
    });
    pop.addEventListener('click', (e) => {
      const btn = e.target?.closest?.('[data-fp-settings]');
      if (btn) {
        closePop();
        this.settingsModal?.open?.('sect-ui');
      }
    });
  }

  _renderFeaturePopover() {
    const pop = this._featurePop;
    if (!pop || pop.hidden) return;
    const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
    const fmtRate = (bps) => (bps > 0 ? `${fmtAssetKb(bps)}/s` : '');
    const t = this.ws?.transport || 'ws';
    const modeLbl = t === 'ble' ? 'BLE NUS' : t === 'serial' ? 'USB Serial' : (this.prefs?.preferHttpBulk ? 'HTTP Range' : 'WebSocket');

    const rows = [];
    // 1. Active feature packs
    for (const [id, st] of this.features?.status || []) {
      if (st.state !== 'loading' && st.state !== 'waiting') continue;
      const title = this.features.table?.[id]?.title || id;
      const total = Number(st.total) || 0;
      const got = Number(st.got) || 0;
      const pct = total > 0 ? Math.min(100, Math.round((got / total) * 100)) : 0;
      const meta = st.state === 'waiting'
        ? 'Queued'
        : (total > 0 ? `${fmtAssetKb(got)} / ${fmtAssetKb(total)} (${pct}%)` : 'Loading…');
      rows.push(`<div class="fp-pop-item"><div class="fp-pop-row"><span class="fp-pop-name">${esc(title)}</span><span class="fp-pop-pill">Pack</span></div><div class="fp-pop-track"><div class="fp-pop-fill" style="width:${pct}%"></div></div><div class="fp-pop-meta"><span>${esc(meta)}</span><span></span></div></div>`);
    }

    // 2. Active board/peer/lib asset transfers
    const det = assetProgress.details();
    for (const a of det.active) {
      const pct = a.total > 0 ? Math.min(100, Math.round(a.frac * 100)) : 0;
      const sz = a.total > 0 ? `${fmtAssetKb(a.got)} / ${fmtAssetKb(a.total)} (${pct}%)` : (a.got > 0 ? fmtAssetKb(a.got) : 'Starting…');
      const rate = fmtRate(a.bps);
      const sec = a.elapsedMs >= 1000 ? `${(a.elapsedMs / 1000).toFixed(1)}s` : '';
      rows.push(`<div class="fp-pop-item"><div class="fp-pop-row"><span class="fp-pop-name" title="${esc(a.path)}">${esc(a.label)}</span>${a.transport ? `<span class="fp-pop-pill">${esc(a.transport)}</span>` : ''}</div><div class="fp-pop-track"><div class="fp-pop-fill" style="width:${a.total > 0 ? pct : 35}%"></div></div><div class="fp-pop-meta"><span>${esc(sz)}</span><span>${esc([rate, sec].filter(Boolean).join(' · '))}</span></div></div>`);
    }

    // 3. Recently completed items in this batch
    for (const r of det.recent.slice(0, 5)) {
      const mark = r.ok ? '✓' : '✕';
      const sec = r.elapsedMs >= 1000 ? `${(r.elapsedMs / 1000).toFixed(1)}s` : `${r.elapsedMs}ms`;
      const meta = r.ok
        ? `${fmtAssetKb(r.total)} in ${sec}${r.bps > 0 ? ` (${fmtRate(r.bps)})` : ''}`
        : (r.error || 'Failed');
      rows.push(`<div class="fp-pop-item fp-pop-done"><div class="fp-pop-row"><span class="fp-pop-name">${mark} ${esc(r.label)}</span>${r.transport ? `<span class="fp-pop-pill">${esc(r.transport)}</span>` : ''}</div><div class="fp-pop-meta"><span>${esc(meta)}</span><span></span></div></div>`);
    }

    if (!rows.length) {
      rows.push('<div class="dim">All assets loaded.</div>');
    }

    pop.innerHTML = `
      <div class="fp-pop-hdr"><span>Asset &amp; Feature Transfers</span><span class="fp-pop-mode">${esc(modeLbl)}</span></div>
      <div class="fp-pop-list">${rows.join('')}</div>
      <div class="fp-pop-foot"><span class="dim">Transport setting: Settings → UI &amp; Transfers</span><button type="button" class="pane-btn" data-fp-settings="1">Settings…</button></div>`;
  }

  _renderFeatureBar() {
    const bar = this._featureBar;
    if (!bar) return;
    const fill = bar.querySelector('.fp-fill');
    const txt = bar.querySelector('.fp-text');
    const s = this.features.summary();
    const featBusy = s.total > 0 && s.done < s.total;
    if (featBusy) {
      bar.hidden = false;
      const frac = (s.done + (s.current?.frac || 0)) / s.total;
      if (fill) {
        fill.classList.remove('fp-indet');
        fill.style.width = `${Math.round(frac * 100)}%`;
      }
      if (txt) {
        txt.textContent = s.current
          ? `Loading ${s.current.title} (${s.done + 1} of ${s.total})`
          : `Loading (${s.done} of ${s.total})`;
      }
      this._renderFeaturePopover();
      return;
    }
    const ap = formatAssetProgress(assetProgress.summary());
    bar.hidden = !ap.busy;
    if (!ap.busy) {
      if (fill) {
        fill.classList.remove('fp-indet');
        fill.style.width = '0%';
      }
      if (this._featurePop && !this._featurePop.hidden) {
        this._renderFeaturePopover();
      }
      return;
    }
    if (fill) {
      fill.classList.toggle('fp-indet', !!ap.indeterminate);
      fill.style.width = ap.indeterminate ? '35%' : `${Math.round(ap.frac * 100)}%`;
    }
    if (txt) txt.textContent = ap.text;
    this._renderFeaturePopover();
  }

  // The real window into a LazyWindow's place, in the state it was left in.
  async _fillWindow(id) {
    const rec = this.windows.get(id);
    if (!rec?.win?.lazy) return;
    const shell = rec.win;
    try {
      const m = await this.features.import(rec.def.module);
      const Cls = m[rec.def.export];
      if (typeof Cls !== 'function') throw new Error(`${rec.def.module} has no ${rec.def.export}`);
      if (this.windows.get(id) !== rec || rec.win !== shell) return;
      rec.el.replaceChildren();
      const win = new Cls(rec.el, this._ctx(id));
      rec.win = win;
      if (this.keys) win.attachKeys?.(this.keys);
      if (this.ws.connected && !(win.ws && win.ws !== this.ws)) win.onConnect?.();
      if (this._visible.has(id) && this._embedVisible && !this._dormant) { win.onShow?.(); win.onResize?.(); }
      rec.ready?.resolve(win);
    } catch (e) {
      shell.progress({ state: 'failed', error: e.message });
      this.log('!', `window ${id}: ${e.message}`);
    }
  }

  // A window, once its feature has loaded (now, if it has).
  windowReady(id) {
    const rec = this.windows.get(id);
    if (!rec) return Promise.resolve(null);
    if (!rec.win?.lazy) return Promise.resolve(rec.win);
    return rec.ready.promise;
  }

  async _addSections(feature) {
    for (const def of this.features.table[feature]?.sections || []) {
      if (this.sections.some((s) => s.id === def.id)) continue;
      try {
        const m = await this.features.import(def.module);
        const S = m[def.export];
        const sec = new S(this, this.settingsModal);
        this.sections.push(sec);
        placeSection(document.getElementById(sec.id));
        if (this.ws.connected) sec.onConnect?.();
        this.settingsModal.arrived(sec.id);
      } catch (e) {
        this.log('!', `settings ${def.id}: ${e.message}`);
      }
    }
    if (!this._settingsPeer) this.settingsModal.applyCapabilities(this.sysInfo || null);
    else this.settingsModal.applyCapabilities(this._deviceInfo);
  }

  // --- windows ---------------------------------------------------------------

  // The core windows, built now, and a LazyWindow for each window a
  // feature of this build brings (filled in by _fillWindow), in WINDOW_ORDER.
  _buildWindows() {
    const park = document.getElementById('pane-park');
    const defs = [
      ...CORE_WINDOWS.map((d) => ({ ...d, feature: 'core' })),
      ...this.features.defs('windows').filter((d) => d.feature !== 'core'),
    ];
    const rank = (id) => { const i = WINDOW_ORDER.indexOf(id); return i < 0 ? WINDOW_ORDER.length : i; };
    defs.sort((a, b) => rank(a.id) - rank(b.id));
    for (const def of defs) {
      if (this.windows.has(def.id)) continue;
      const el = document.createElement('section');
      el.className = `pane pane-${def.id}`;
      el.id = `pane-${def.id}`;
      park.appendChild(el);
      if (def.create) {
        this.windows.set(def.id, { def, el, win: new def.create(el, this._ctx(def.id)) });
        continue;
      }
      let resolve;
      const promise = new Promise((r) => { resolve = r; });
      this.windows.set(def.id, { def, el, win: new LazyWindow(el, def), ready: { promise, resolve } });
    }
  }

  _ctx(owner) {
    return { app: this, ws: this.ws, bus: this.bus.owner(), owner };
  }

  _paneList() {
    return [...this.windows.entries()].map(([id, w]) => ({
      id, title: w.def.title, group: w.def.group, short: w.def.short || w.def.title, el: w.el,
    }));
  }

  // The socket Settings talks to. Empty peer means this page's board.
  settingsSocket() {
    return this._settingsSock || this.ws;
  }

  settingsPeer() {
    return this._settingsPeer || '';
  }

  // Settings and the tool windows share the page socket. Releasing the hold
  // does not close it, and does not close the board's view of that socket.
  dropSettingsPeer() {
    if (this._settingsHold) {
      this.peerHost?.sessionFor(this._settingsHold)?.release();
      this._settingsHold = '';
    }
    this._settingsSock = null;
  }

  // The board's shared socket, held until Settings closes. Null when that
  // board has no session yet (the caller opens a private one then).
  _holdSettings(peer) {
    const session = this.peerHost?.sessionFor(peer);
    if (!session) return null;
    session.acquire();
    this._settingsHold = peer;
    return session.ws;
  }

  // Remote boards that currently have a window. Each local tool gains
  // [Local] only while that list is non-empty, and the Settings device
  // control appears with the same list.
  peersChanged(names) {
    const list = Array.isArray(names) ? names : [];
    const remote = list.length > 0;
    for (const [id, w] of this.windows) {
      if (w.def.group !== 'Tools' || id.includes('@')) continue;
      this._layout.setPaneTitle(id, remote ? `${w.def.title} [Local]` : w.def.title);
    }
    this.settingsModal.setDevices(list);
    this._notifyMissingTiles();
    if (this._settingsPeer && !list.includes(this._settingsPeer)) {
      this.dropSettingsPeer();
      this._settingsPeer = '';
      this._deviceInfo = null;
      this.settingsModal.setDeviceNote('');
      this.settingsModal.applyCapabilities(this.sysInfo);
    }
  }

  async selectSettingsDevice(name) {
    const peer = name || '';
    if (peer === this._settingsPeer && this._settingsSock?.connected) {
      this.settingsModal.applyCapabilities(this._deviceInfo);
      return;
    }
    if (!peer) {
      this.dropSettingsPeer();
      this._settingsPeer = '';
      this._deviceInfo = null;
      this.settingsModal.setDeviceNote('');
      this.settingsModal.applyCapabilities(this.sysInfo);
      return;
    }
    // Drop the previous board first. A window that is still on screen keeps
    // its own hold. The call goes out on the page socket with `node` set.
    this.dropSettingsPeer();
    const sock = this._holdSettings(peer) || this.ws.scope(peer);
    this.settingsModal.setDeviceNote('Reading capabilities…');
    try {
      await waitOpen(sock);
      const info = await sock.call('sys.info');
      if (this.settingsModal._pick.value !== peer) return;
      this._settingsPeer = peer;
      this._settingsSock = sock;
      this._deviceInfo = info;
      this.settingsModal.setDeviceNote('');
      this.settingsModal.applyCapabilities(info);
    } catch (e) {
      if (this.settingsModal._pick.value !== peer) return;
      // The page socket stays up. The dropdown goes back to the board that
      // last answered.
      this.dropSettingsPeer();
      this.settingsModal._pick.value = this._settingsPeer;
      this.settingsModal.setDeviceNote(e?.message || 'Could not read that board', true);
    }
  }

  // Open a file in the editor window of a remote board.
  openPeerFile(name, path) {
    const id = `editor@${name}`;
    this.show(id);
    const send = () => {
      const frame = this.windows.get(id)?.el.querySelector('iframe');
      if (!frame) return false;
      const go = () => frame.contentWindow?.postMessage({ type: 'btgw-open', path }, location.origin);
      if (frame.contentDocument?.readyState === 'complete') requestAnimationFrame(go);
      else frame.addEventListener('load', () => requestAnimationFrame(go), { once: true });
      return true;
    };
    if (!send()) requestAnimationFrame(() => { if (!send()) requestAnimationFrame(send); });
  }

  // Bring a window into view and focus it -- used by other windows ("open in
  // the editor", "show in GATT") so a request never lands in a parked pane.
  show(paneId) {
    if (!this.windows.has(paneId)) return null;
    // showPane puts it in the active tile; focus() takes a TILE id, so it is
    // the active tile that gets focus, not the pane id (which focus ignored).
    this._layout.showPane(paneId);
    this._layout.focus(this._layout.activeId, { dom: true });
    return this.windows.get(paneId).win;
  }

  window(paneId) {
    return this.windows.get(paneId)?.win ?? null;
  }

  get peers() {
    return this.peerHost || null;
  }

  // Query local and/or LAN peer boards for available windows and whether each
  // PEX module backend is running, loaded, installed (stopped), or missing.
  queryWindows(opts = {}) {
    return queryAllWindows(this, opts);
  }

  // Load/start the PEX backend for a window on its local or LAN peer board.
  startWindowBackend(target, opts = {}) {
    return startWindowBackend(this, target, opts);
  }

  // A window that arrives at runtime -- a device's. `create(el)` builds it.
  // If a saved arrangement already has a place for this id (a device seen
  // in an earlier session), addPane puts it straight there.
  addWindow(id, meta, create) {
    const have = this.windows.get(id);
    if (have) return have.win;
    const el = document.createElement('section');
    el.className = 'pane pane-device';
    document.getElementById('pane-park').appendChild(el);
    const win = create(el);
    this.windows.set(id, { def: { id, ...meta }, el, win });
    if (this._paneMeta && meta && (meta.title || meta.short || meta.group)) {
      this._paneMeta.set(id, {
        title: meta.title || meta.short || id,
        short: meta.short || meta.title || id,
        group: meta.group || '',
      });
    }
    // Built after the key map exists. A window registered later still gets it,
    // before addPane mounts it and triggers onShow().
    if (this.keys) win?.attachKeys?.(this.keys);
    this._layout.addPane({ id, title: meta.title, group: meta.group, short: meta.short, peer: meta.peer || '', el });
    return win;
  }

  removeWindow(id) {
    const w = this.windows.get(id);
    if (!w) return;
    if (this._visible.has(id)) w.win.onHide?.();
    this._visible.delete(id);
    w.win.dispose?.();
    this.keys?.unregisterHints?.(id);
    this.windows.delete(id);
    this._layout.removePane(id);
    w.el.remove();
  }

  // Dynamic hierarchical dropdown menus registered into the Editor toolbar
  // by PEX UI modules (e.g. mcu_commander) or extensions.
  registerEditorMenu(spec) {
    if (!spec || typeof spec.id !== 'string' || !spec.id) return false;
    if (!this._editorMenus) this._editorMenus = new Map();
    this._editorMenus.set(spec.id, spec);
    const ed = this.windows.get('editor')?.win;
    ed?.registerMenu?.(spec);
    return true;
  }

  unregisterEditorMenu(id) {
    const had = !!this._editorMenus?.delete(id);
    const ed = this.windows.get('editor')?.win;
    ed?.unregisterMenu?.(id);
    return had;
  }

  // Register hierarchical items directly inside the Editor's PEX dropdown.
  registerPexMenuItems(ownerId, items, onAction) {
    if (!ownerId || !Array.isArray(items) || !items.length) return false;
    if (!this._pexMenuItems) this._pexMenuItems = new Map();
    this._pexMenuItems.set(ownerId, { items, onAction });
    const ed = this.windows.get('editor')?.win;
    ed?.registerPexMenuItems?.(ownerId, items, onAction);
    return true;
  }

  unregisterPexMenuItems(ownerId) {
    const had = !!this._pexMenuItems?.delete(ownerId);
    const ed = this.windows.get('editor')?.win;
    ed?.unregisterPexMenuItems?.(ownerId);
    return had;
  }

  // Register a virtual tab ('pex://...') that opens inside the Editor window.
  registerEditorTab(path, spec) {
    if (!path || typeof spec?.create !== 'function') return false;
    if (!this._editorTabs) this._editorTabs = new Map();
    this._editorTabs.set(path, spec);
    const ed = this.windows.get('editor')?.win;
    ed?.registerVirtualTab?.(path, spec);
    return true;
  }

  unregisterEditorTab(path) {
    const had = !!this._editorTabs?.delete(path);
    const ed = this.windows.get('editor')?.win;
    ed?.unregisterVirtualTab?.(path);
    return had;
  }

  async openEditorTab(path) {
    this.show('editor');
    const slot = this.windows.get('editor');
    if (slot?.ready?.promise) await slot.ready.promise;
    const ed = this.windows.get('editor')?.win;
    return ed?.open?.(path);
  }

  // A toolbar button. href is a path on this device; onClick is for code
  // that is already running here and is used only when href is absent.
  // The same id replaces the previous button.
  addLauncher(spec) {
    const n = normalizeLauncher(spec);
    if (!n.ok) {
      this.log('!', `launcher ${spec?.id || '?'}: ${n.error}`);
      return false;
    }
    if (this._launchers.set(n.launcher)) this.log('app', `launcher ${n.launcher.id} replaced`);
    this._renderLaunchers();
    return true;
  }

  removeLauncher(id) {
    const gone = this._launchers.remove(id);
    if (gone) this._renderLaunchers();
    return gone;
  }

  _renderLaunchers() {
    const nav = document.getElementById('launchers');
    if (!nav) return;
    nav.replaceChildren();
    for (const L of this._launchers.list()) {
      const el = L.href ? document.createElement('a') : document.createElement('button');
      el.className = 'app-link';
      el.dataset.launcher = L.id;
      el.textContent = L.label;
      if (L.href) {
        el.href = L.href;
      } else {
        el.type = 'button';
        el.addEventListener('click', () => L.onClick?.());
      }
      nav.appendChild(el);
    }
  }

  // Manifests under apps/ and, when the card is in this image, sd/apps/.
  // A listing that fails leaves that volume's buttons as they were.
  async _scanLaunchers() {
    const gen = (this._scanGen = (this._scanGen || 0) + 1);
    let found;
    try {
      found = await loadFolderLaunchers({
        listDir: list,
        absent: absentAtRoot,
        readText,
        sd: (this.sysInfo?.modules || []).includes('sd'),
        log: (src, text) => this.log(src, text),
      });
    } catch (e) {
      this.log('!', `launchers: ${e?.message || e}`);
      found = null;
    }
    // Only a build for the BTGW host (or the whole tree) asks the host for
    // its apps: a board's own pack leaves host-assets out, and saves the 404.
    let hostApps = null;
    try {
      if (this.features?.has('host-assets') ?? true) hostApps = await loadHostLaunchers();
    } catch (e) {
      this.log('!', `launchers: ${e?.message || e}`);
    }
    if (gen !== this._scanGen) return;
    found = found || {};
    found.host = hostApps;
    for (const volume of ['lfs', 'sd', 'host']) {
      const apps = found[volume];
      if (!apps) continue;
      for (const id of this._launchers.replaceVolume(volume, apps)) {
        this.log('app', `launcher ${id} replaced`);
      }
    }
    this._renderLaunchers();
  }

  // A line in the Console, from any window. The Console keeps it whether or
  // not it is on screen.
  log(src, text, level = src === '!' ? 'error' : undefined) {
    this.window('console')?.add('info', src, text, level);
  }

  // A file in the editor. The Editor replaces this with its own once it
  // has loaded (windows/editor.js); until then the request waits for it.
  openFile(path) {
    if (!this.show('editor')) return Promise.resolve(false);
    return this.windowReady('editor').then((w) => w?.open?.(path));
  }

  // Reveal (and expand, if a directory) a path in the Editor's file tree.
  revealPath(path) {
    if (!this.show('editor')) return Promise.resolve(false);
    return this.windowReady('editor').then((w) => w?.revealPath?.(path));
  }

  showDevice(addr) {
    if (!this.show('gatt')) return;
    this.windowReady('gatt').then((w) => w?.showDevice?.(addr));
  }

  // --- layout ----------------------------------------------------------------

  _initLayout() {
    const known = [...this.windows.keys()];
    this._staticWindows = new Set(known);
    const q = new URLSearchParams(location.search);
    const embed = q.get('embed') === '1';
    const stored = embed
      ? { mode: 'auto', layout: Layout.single('editor', known), active: 0, meta: {} }
      : readLayoutStore(
          { mode: 'auto', layout: () => Layout.fromJSON({ tree: pruneTree(DEFAULT_TREE, known) ?? known[0], floating: [] }, known) },
          known,
        );
    this._paneMeta = new Map(Object.entries(stored.meta || {}));
    this._layout = new LayoutManager({
      panes: this._paneList(),
      layout: stored.layout,
      mode: stored.mode,
      active: stored.active,
      onChange: () => this._afterLayout(),
      // A dynamic window (PEX, extension, device, or peer) that a saved
      // arrangement remembers before it has registered: the tile keeps its
      // place and displays its remembered title/group until it arrives.
      paneTitle: (id) => paneTitleFallback(id, this._paneMeta),
      paneParts: (id) => panePartsFallback(id, this._paneMeta),
      onMissingTile: (id, ph) => this._wireMissingTile(id, ph),
    });
    this.wm = this._layout;
    if (!embed) this._layout.onCommit(() => this._persistLayout());
    // The manager builds nothing until asked: apply() is the first render, and
    // it ends in onChange, which runs _afterLayout.
    this._layout.apply();
    const peer = q.get('peer');
    if (peer) this._layout.setPaneTitle('editor', peer);
  }

  _wireMissingTile(paneId, ph) {
    return wireMissingTileProgress(this, paneId, ph);
  }

  _notifyMissingTiles() {
    if (!this._missingTileChecks) return;
    for (const fn of [...this._missingTileChecks]) fn();
  }

  _collectLayoutMeta(state) {
    const meta = {};
    for (const id of layoutPaneIds(state)) {
      if (this._staticWindows?.has(id)) continue;
      const w = this.windows.get(id);
      if (w?.def) {
        meta[id] = {
          title: w.def.title || w.def.short || id,
          short: w.def.short || w.def.title || id,
          group: w.def.group || '',
        };
      } else if (this._paneMeta?.has(id)) {
        meta[id] = this._paneMeta.get(id);
      }
    }
    return meta;
  }

  _persistLayout() {
    if (this._isEmbed || this._unloading) return;
    const state = this._layout.state;
    writeLayoutStore({ ...state, meta: this._collectLayoutMeta(state) });
  }

  _setEmbedVisible(visible) {
    const next = !!visible;
    if (next === this._embedVisible) return;
    this._embedVisible = next;
    for (const id of this._visible) {
      const win = this.windows.get(id)?.win;
      if (next) {
        win?.onShow?.();
        win?.onResize?.();
      } else {
        win?.onHide?.();
      }
    }
  }

  // Pause/resume background polling timers on visible tool panes during tab dormancy
  // without unmounting device plugins.
  setDormant(dormant) {
    const next = !!dormant;
    if (next === this._dormant) return;
    this._dormant = next;
    for (const id of this._visible) {
      const base = id.split('@')[0];
      if (base !== 'editor' && base !== 'scanner' && base !== 'hardware') continue;
      const win = this.windows.get(id)?.win;
      if (!win || win.lazy) continue;
      if (next) win.onHide?.();
      else win.onShow?.();
    }
  }

  // After every geometry pass: tell windows whether they are on screen, so a
  // parked one can stop work it only does to be seen. The popover closes on
  // any structural change -- the button it hangs from may have moved.
  _afterLayout() {
    const now = new Set();
    for (const [id, w] of this.windows) {
      if (!w.el.closest('#pane-park')) now.add(id);
    }
    if (this._embedVisible && !this._dormant) {
      for (const id of now) {
        if (!this._visible.has(id)) this.windows.get(id).win.onShow?.();
      }
      for (const id of this._visible) {
        if (!now.has(id)) this.windows.get(id)?.win.onHide?.();
      }
    }
    this._visible = now;
    if (this._layoutVersion !== this._layout.version) {
      this._layoutVersion = this._layout.version;
      if (this.popover.isOpen) this.popover.close();
    }
    if (this._embedVisible && !this._dormant) {
      for (const id of now) this.windows.get(id).win.onResize?.();
    }
  }

  // --- keys ------------------------------------------------------------------

  _initKeys() {
    const layout = this._layout;
    const settings = this.settingsModal;
    const dirs = { left: [-1, 0], right: [1, 0], up: [0, -1], down: [0, 1] };
    const move = (dir) => {
      const ctx = this.getContext();
      if (ctx === 'settings' || ctx === 'jobs') {
        const [dx, dy] = dirs[dir];
        (this.activeDialog() || settings).nudge(dx * NUDGE_PX, dy * NUDGE_PX);
      } else {
        layout.swapDir(dir);
      }
    };
    const resize = (axis, sign) => {
      const ctx = this.getContext();
      if (ctx === 'settings' || ctx === 'jobs') {
        (this.activeDialog() || settings).resizeBy(axis === 'x' ? sign * RESIZE_PX : 0, axis === 'y' ? sign * RESIZE_PX : 0);
      } else {
        layout.resizeActive(axis, sign);
      }
    };
    const activeWin = () => this.windows.get(layout.activeEl()?.dataset.pane || '')?.win;

    const actions = {
      'focus-left': () => layout.focusDir('left'),
      'focus-down': () => layout.focusDir('down'),
      'focus-up': () => layout.focusDir('up'),
      'focus-right': () => layout.focusDir('right'),
      'cycle-next': () => this._cycleWindow(1),
      'cycle-prev': () => this._cycleWindow(-1),
      'move-left': () => move('left'),
      'move-down': () => move('down'),
      'move-up': () => move('up'),
      'move-right': () => move('right'),
      'shrink-x': () => resize('x', -1),
      'grow-x': () => resize('x', 1),
      'shrink-y': () => resize('y', -1),
      'grow-y': () => resize('y', 1),
      'edge-out-x': () => layout.edgeResizeActive('right', true),
      'edge-in-x': () => layout.edgeResizeActive('right', false),
      'edge-out-y': () => layout.edgeResizeActive('down', true),
      'edge-in-y': () => layout.edgeResizeActive('down', false),
      'split-move-arm': () => {
        if (!layout.beginSplitMove()) return;
        this.keys.arm('split-move', {
          sticky: true,
          altUp: true,
          onDisarm: (released) => {
            if (!released) return layout.cancelSplitMove();
            this.keys.arm('split-side', { sticky: true, onDisarm: () => layout.cancelSplitMove() });
            return undefined;
          },
        });
      },
      'split-pick-left': () => layout.stepSplitTarget('left'),
      'split-pick-down': () => layout.stepSplitTarget('down'),
      'split-pick-up': () => layout.stepSplitTarget('up'),
      'split-pick-right': () => layout.stepSplitTarget('right'),
      'split-side-left': () => layout.previewSplitSide('left'),
      'split-side-down': () => layout.previewSplitSide('down'),
      'split-side-up': () => layout.previewSplitSide('up'),
      'split-side-right': () => layout.previewSplitSide('right'),
      'split-confirm': () => {
        this.keys.disarm(true);
        layout.confirmSplitMove();
      },
      'split-h': () => layout.split('row'),
      'split-v': () => layout.split('col'),
      'swap-splits': () => this._swapSplits(),
      'toggle-tabs': () => this._toggleTabs(),
      ...Object.fromEntries(
        Array.from({ length: 9 }, (_, i) => [`tab-${i + 1}`, () => layout.focusTab(i + 1)]),
      ),
      float: () => layout.toggleFloat(),
      close: () => {
        const ctx = this.getContext();
        if (ctx === 'settings' || ctx === 'jobs') this._closeSettingsByKey();
        else layout.close();
      },
      'pick-pane': () => layout.focusPicker(),
      'pane-settings': () => activeWin()?.openSettings?.(),
      settings: () => {
        if (settings.isOpen) {
          settings.close();
          this._layout.focus(this._layout.activeId, { dom: true });
        } else {
          settings.open();
        }
      },
      operations: () => this._toggleOperations(),
      menubar: () => this._toggleWindowMenuBar(),
      toolbar: () => this._toggleToolbar(),
      'jobs-clear': () => this._getJobList()?.clearDone(),
      help: () => this.helpModal.toggle(),
      escape: () => {
        const ctx = this.getContext();
        if (ctx === 'help') this.helpModal.escape();
        else if (ctx === 'drag') layout.cancelDrag();
        else if (ctx === 'popover') this.popover.close();
        else if (ctx === 'toolbar') this._layout.focus(this._layout.activeId, { dom: true });
        else if (ctx === 'settings' || ctx === 'jobs' || ctx === 'confirm') this._closeSettingsByKey();
      },
    };
    // Window-specific actions (the editor's save/run/sidebar) are looked up on
    // whichever window is active, so a binding only does something where it
    // means something.
    for (const id of ['editor-save', 'editor-run', 'editor-stop', 'editor-sidebar', 'editor-to-files', 'editor-to-text',
      'editor-help', 'editor-search-files', 'editor-search-next', 'editor-search-prev', 'editor-split-grow', 'editor-split-shrink', 'editor-split-even', 'editor-tab-next', 'editor-tab-prev', 'editor-tab-right', 'editor-tab-left', 'editor-tab-close',
      'editor-split', 'editor-split-flip', 'editor-other', 'editor-to-other',
      'scanner-filter', 'scanner-filter-next', 'scanner-filter-prev', 'scanner-columns', 'scanner-clear',
      'events-search', 'events-next', 'events-prev', 'events-columns']) {
      actions[id] = () => activeWin()?.action?.(id);
    }

    this.keys = new Keys({
      actions,
      getContext: () => this.getContext(),
      getNavRoots: () => this.getNavRoots(),
      onPopoverKey: (e) => this.popover.handleKey(e),
      isTabs: () => layout.mode === 'tabs',
      hintEl: document.getElementById('keyhint'),
    });
    for (const [id, hints, opts] of this._pendingHints || []) this.keys.registerHints(id, hints, opts);
    this._pendingHints = null;
    for (const [, w] of this.windows) w.win.attachKeys?.(this.keys);
  }

  getNavRoots() {
    const ctx = this.getContext();
    if (ctx === 'help') return [this.helpModal.panel];
    if (ctx === 'popover') return [this.popover.el];
    if (ctx === 'toolbar') return [document.getElementById('toolbar')];
    const dlg = this.activeDialog();
    if (dlg && (ctx === 'settings' || ctx === 'jobs' || ctx === 'confirm' || ctx === 'scanner-filter')) return [dlg.panel];
    if (ctx === 'settings') return [this.settingsModal.panel];
    const roots = [this._layout.activeEl()];
    if (this._layout.mode === 'tabs') roots.push(document.getElementById('tabbar'));
    return roots;
  }

  getContext() {
    if (this.helpModal?.isOpen) return 'help';
    if (this._layout?.dragging) return 'drag';
    if (this.popover?.isOpen) return 'popover';
    // An open dialog with focus (or, with focus nowhere, the newest one) is
    // the 'settings' context, unless it names one of its own.
    const dlg = this.activeDialog();
    if (dlg) return dlg.context?.() || 'settings';
    const tb = document.getElementById('toolbar');
    if (tb && tb.contains(document.activeElement)) return 'toolbar';
    // A window (core or PEX UI) may claim a context or have registered hints
    // under its pane id — active only while navigation is within that window.
    const activeEl = this._layout?.activeEl();
    const paneId = activeEl?.dataset.pane || '';
    const ae = document.activeElement;
    const inWin = !!(activeEl && (!ae || ae === document.body || activeEl.contains(ae)));
    if (inWin) {
      const w = this.windows.get(paneId)?.win;
      const custom = w?.context?.();
      if (custom) return custom;
      if (paneId && this.keys?.hasHints?.(paneId)) return paneId;
    }
    return 'workspace';
  }

  _getJobList() {
    if (this.jobList) return this.jobList;
    const edWin = this.windows?.get?.('editor')?.win;
    if (edWin?.jobList) {
      this.jobList = edWin.jobList;
      if (edWin.jobs && !this.jobs) this.jobs = edWin.jobs;
      return this.jobList;
    }
    return null;
  }

  async ensureJobList() {
    const existing = this._getJobList();
    if (existing && this.jobs) return existing;
    if (this._jobListPromise) return this._jobListPromise;
    this._jobListPromise = (async () => {
      try {
        if (this.features?.load && this.features.table?.files) {
          await this.features.load('files', this);
        }
        const loaded = this._getJobList();
        if (loaded && this.jobs) return loaded;
        const mod = await (this.features?.import
          ? this.features.import('js/editor/ops.js')
          : import('./editor/ops.js'));
        if (!this.jobs && typeof mod?.createJobs === 'function') {
          this.jobs = mod.createJobs();
        }
        if (!this.jobList && this.jobs && typeof mod?.JobList === 'function') {
          this.jobList = new mod.JobList(this, this.jobs);
        }
        return this.jobList || null;
      } catch {
        return this._getJobList();
      } finally {
        this._jobListPromise = null;
      }
    })();
    return this._jobListPromise;
  }

  // Starts a tracked operation in the global Operations dialog (#jobs-dlg) and
  // toolbar progress ring (#jobs-btn). Works synchronously even before the
  // Editor / JobList feature pack has loaded by buffering early ticks until ready.
  startJob(title, { boardId = 0, progress = 0, indeterminate = false, onAbort = null, onBoard = null } = {}) {
    const ctl = new AbortController();
    let settled = false;
    let id = 0;
    let jobs = this.jobs || this.windows?.get?.('editor')?.win?.jobs || null;
    let pendingLine = title || 'Working';
    let pendingProgress = progress;
    let pendingIndet = indeterminate;
    let pendingFinish = null;
    let abortRequested = false;

    const attach = (targetJobs) => {
      if (!targetJobs || id) return;
      jobs = targetJobs;
      id = jobs.start({
        title: title || 'Working',
        progress: pendingProgress,
        indeterminate: pendingIndet,
        boardId,
        onAbort: () => { ctl.abort(); onAbort?.(); },
        onBoard,
      });
      if (pendingLine && pendingLine !== (title || 'Working')) {
        jobs.update(id, { line: pendingLine, progress: pendingProgress, indeterminate: pendingIndet });
      }
      if (abortRequested && !pendingFinish) jobs.requestAbort(id);
      if (pendingFinish) {
        if (pendingFinish.line) jobs.update(id, { line: pendingFinish.line, progress: 1, indeterminate: false });
        jobs.finish(id, pendingFinish.opts);
      }
    };

    if (jobs) {
      if (!this.jobs) this.jobs = jobs;
      attach(jobs);
    } else {
      this.ensureJobList().then((jl) => {
        const j = this.jobs || jl?.jobs || null;
        if (j) attach(j);
      }).catch(() => {});
    }

    const settle = (opts, line) => {
      if (settled) return;
      settled = true;
      if (jobs && id) {
        if (line && !opts?.aborted && !opts?.error) jobs.update(id, { line, progress: 1, indeterminate: false });
        jobs.finish(id, opts);
      } else {
        pendingFinish = { opts, line };
      }
    };

    return {
      get id() { return id; },
      boardId,
      signal: ctl.signal,
      set(line, frac, opts = null) {
        if (settled) return;
        const indet = opts?.indeterminate !== undefined ? !!opts.indeterminate : (frac === null ? true : undefined);
        if (line != null) pendingLine = line;
        if (frac != null) pendingProgress = frac;
        if (indet !== undefined) pendingIndet = indet;
        if (jobs && id) jobs.update(id, { line, progress: frac, indeterminate: indet });
      },
      done(line) {
        if (ctl.signal.aborted) settle({ aborted: true });
        else settle({}, line);
      },
      fail(error) {
        if (ctl.signal.aborted) settle({ aborted: true });
        else settle({ error: error || 'failed' });
      },
      aborted() {
        settle({ aborted: true });
      },
      request() {
        abortRequested = true;
        if (jobs && id) jobs.requestAbort(id);
        else { ctl.abort(); try { onAbort?.(); } catch {} }
      },
    };
  }

  _toggleOperations() {
    const jl = this._getJobList();
    if (jl) {
      jl.toggle();
      if (!jl.dlg.isOpen && (!document.activeElement || document.activeElement === document.body)) {
        this._layout.focus(this._layout.activeId, { dom: true });
      }
      return;
    }
    const dlg = (this.dialogs || []).find((d) => d._overlay?.id === 'jobs-dlg');
    if (dlg) {
      dlg.toggle();
      return;
    }
    this.ensureJobList().then((loaded) => {
      if (loaded && !loaded.dlg.isOpen) loaded.toggle();
    }).catch(() => {});
  }

  _toggleWindowMenuBar() {
    const tile = this._layout?.activeEl();
    if (!tile) return;
    const bar = tile.querySelector('[role="menubar"], .btgw-bar, .um-bar, .pane-bar');
    if (!bar) return;
    const ae = document.activeElement;
    if (ae && bar.contains(ae)) {
      const back = this._menuBarBack;
      this._menuBarBack = null;
      if (back && back.isConnected && tile.contains(back) && !bar.contains(back)) {
        back.focus({ preventScroll: true });
      } else {
        this._layout.focus(this._layout.activeId, { dom: true });
      }
      return;
    }
    this._menuBarBack = ae && tile.contains(ae) ? ae : null;
    const items = controlsIn([bar]);
    const target = items.find((el) => el.classList?.contains('ed-m')) || items[0];
    target?.focus?.({ preventScroll: true });
  }

  _toggleToolbar() {
    const tb = document.getElementById('toolbar');
    if (!tb) return;
    if (tb.contains(document.activeElement)) {
      this._layout.focus(this._layout.activeId, { dom: true });
      return;
    }
    const items = controlsIn([tb]);
    const target = items[0] || document.getElementById('settings-btn');
    target?.focus?.({ preventScroll: true });
  }

  registerDialog(d) { (this.dialogs ||= []).push(d); return d; }

  unregisterDialog(d) {
    if (!this.dialogs) return;
    const i = this.dialogs.indexOf(d);
    if (i >= 0) this.dialogs.splice(i, 1);
  }

  activeDialog() {
    const open = (this.dialogs || []).filter((d) => d.isOpen);
    if (!open.length) return null;
    const focused = open.find((d) => d.hasFocus);
    if (focused) return focused;
    const ae = document.activeElement;
    if (!ae || ae === document.body) return open.sort((a, b) => b.openedAt - a.openedAt)[0];
    return null;
  }

  _closeSettingsByKey() {
    const d = this.activeDialog() || this.settingsModal;
    d.close();
    // Settings hands the keyboard back to the window; a window's own dialog
    // has already put it back where it was opened from.
    if (d === this.settingsModal || document.activeElement === document.body) {
      this._layout.focus(this._layout.activeId, { dom: true });
    }
  }

  _cycleWindow(step) {
    if (this._layout.mode === 'tabs') { this._cycleTab(step); return; }
    const ring = this._layout.ring().map((id) => ({ kind: 'win', id }));
    if (this.settingsModal.isOpen) ring.push({ kind: 'settings' });
    const jl = this._getJobList();
    if (jl?.dlg?.isOpen) ring.push({ kind: 'jobs' });
    if (!ring.length) return;
    const ctx = this.getContext();
    let i = ring.findIndex((r) =>
      (ctx === 'settings' ? r.kind === 'settings'
        : ctx === 'jobs' ? r.kind === 'jobs'
          : r.kind === 'win' && r.id === this._layout.activeId));
    if (i < 0) i = 0;
    const n = ring.length;
    const next = ring[(((i + step) % n) + n) % n];
    if (next.kind === 'settings') this.settingsModal.focusPanel();
    else if (next.kind === 'jobs') jl._focusInitial();
    else this._layout.focus(next.id, { dom: true });
  }

  // Tabbed mode: one tab at a time, in the tab bar's order, wrapping; an open
  // Settings panel is one more stop past either end. Showing a tab is what
  // clicking it does (showPane), and the keyboard stays on the window.
  _cycleTab(step) {
    const ids = this._layout.tabOrder();
    const n = ids.length;
    if (!n) return;
    const show = (k) => {
      this._layout.showPane(ids[((k % n) + n) % n]);
      this._layout.focus(this._layout.activeId, { dom: true });
    };
    if (this.getContext() === 'settings') { show(step > 0 ? 0 : n - 1); return; }
    const j = Math.max(0, this._layout.activeTabIndex()) + step;
    if (this.settingsModal.isOpen && (j >= n || j < 0)) { this.settingsModal.focusPanel(); return; }
    show(j);
  }

  // --- toolbar -----------------------------------------------------------------

  _wireToolbar() {
    this._swapSplitsBtn = document.getElementById('swap-splits-btn');
    this._tabsBtn = document.getElementById('tabs-btn');
    this._swapSplitsBtn.addEventListener('click', () => this._swapSplits());
    this._tabsBtn.addEventListener('click', () => this._toggleTabs());
    document.getElementById('reload-ui-btn')?.addEventListener('click', async () => {
      try { clearBoardModuleCache(); } catch {}
      try { await globalThis.btgwPack?.clearCoreCache?.(); } catch {}
      location.reload();
    });
    this.syncLayoutButtons();
  }

  // Also called by the Settings -> UI section, which holds the same choice.
  setLayoutMode(mode) {
    this._layout.setMode(mode);
    this.syncLayoutButtons();
    this._persistLayout();
  }

  get layoutMode() { return this._layout.override; }

  // The app is exactly as tall as what is visible -- above an on-screen
  // keyboard too -- and never scrolls as a page: a phone keyboard otherwise
  // pushed the top of the app (the Console's log) off screen to reveal the
  // text box. The viewport tag's interactive-widget=resizes-content does
  // this natively on Android; this covers the browsers that ignore it.
  _fitViewport() {
    const vv = window.visualViewport;
    if (!vv) return;
    const fit = () => {
      const h = Math.round(vv.height);
      const kb = Math.max(0, Math.round(window.innerHeight - h));
      document.documentElement.style.setProperty('--app-h', `${h}px`);
      document.documentElement.style.setProperty('--kb-h', `${kb}px`);
      if (window.scrollY || vv.offsetTop) window.scrollTo(0, 0);
    };
    vv.addEventListener('resize', fit);
    vv.addEventListener('scroll', fit);
    fit();
  }

  // Whether the workspace is showing tabs right now (forced on a small screen
  // or chosen) -- the GATT window offers its events split only then.
  get tabsMode() { return this._layout?.mode === 'tabs'; }

  syncLayoutButtons() {
    const tabs = this._layout.mode === 'tabs';
    const forced = tabs && !this._layout.roomyForTiles;
    this._tabsBtn.setAttribute('aria-pressed', String(tabs));
    this._tabsBtn.disabled = forced;
    this._tabsBtn.title = forced
      ? 'Tabbed view — no room for two windows on this screen'
      : 'Tabbed view — one window at a time (Alt+Shift+T)';
    this._swapSplitsBtn.disabled = tabs;
    for (const s of this.sections) s.syncLayout?.();
  }

  _swapSplits() {
    if (!this._layout.transpose()) return;
    this.syncLayoutButtons();
    this._persistLayout();
  }

  _toggleTabs() {
    if (!this._layout.toggleTabs()) return;
    this.syncLayoutButtons();
    this._persistLayout();
  }

  // A window whose def names `needs` (features.json) is offered only while
  // this board's sys.info meets them -- the Hardware window wants the io
  // module. It leaves the pickers otherwise; a tile that held it keeps its
  // place for when a board that has it connects.
  _gateWindows(info) {
    for (const [id, w] of this.windows) {
      if (!w.def.needs || id.includes('@')) continue;
      const on = needsMet(w.def.needs, info);
      if (on && !this._layout.hasPane(id)) {
        this._layout.addPane({ id, title: w.def.title, group: w.def.group, short: w.def.short || w.def.title, el: w.el });
      } else if (!on && this._layout.hasPane(id)) {
        this._layout.removePane(id);
      }
    }
  }

  // --- hosted connect (BLE + Serial + dynamic host + pack versions) ----------

  _wireHostedConnect() {
    this._bleBtn = document.getElementById('ble-connect-btn');
    this._serialBtn = document.getElementById('serial-connect-btn');
    this._hostBtn = document.getElementById('host-connect-btn');
    this._lanLink = document.getElementById('lan-ui-link');
    this._connModal = document.getElementById('connect-modal');
    if (!this._bleBtn || !this._hostBtn || !this._connModal) return;

    const q = new URLSearchParams(location.search);
    const showBle = this.hostedMode || !!(typeof navigator !== 'undefined' && navigator.bluetooth && q.get('ble') === '1');
    const showSerial = this.hostedMode || !!(typeof navigator !== 'undefined' && navigator.serial && q.get('serial') === '1');
    this._bleBtn.hidden = !showBle;
    if (this._serialBtn) this._serialBtn.hidden = !showSerial;
    this._hostBtn.hidden = !this.hostedMode;

    const closeModal = () => { this._connModal.hidden = true; };
    const openModal = () => {
      this._renderConnectModal();
      this._connModal.hidden = false;
      document.getElementById('cm-host-input')?.focus();
    };

    this._bleBtn.addEventListener('click', () => {
      if (this.bleLink?.connected) this.disconnectActive();
      else this.connectBle();
    });
    this._serialBtn?.addEventListener('click', () => {
      if (this.serialLink?.connected) this.disconnectActive();
      else this.connectSerial();
    });
    this._hostBtn.addEventListener('click', openModal);
    document.getElementById('connect-close-btn')?.addEventListener('click', closeModal);
    this._connModal.addEventListener('click', (ev) => { if (ev.target === this._connModal) closeModal(); });

    document.getElementById('cm-ble-btn')?.addEventListener('click', async () => {
      if (await this.connectBle()) closeModal();
    });
    document.getElementById('cm-serial-btn')?.addEventListener('click', async () => {
      const baud = Number(document.getElementById('cm-serial-baud')?.value) || 115200;
      if (await this.connectSerial({ baudRate: baud })) closeModal();
    });
    document.getElementById('cm-disc-btn')?.addEventListener('click', () => {
      this.disconnectActive();
      this._renderConnectModal();
    });
    document.getElementById('cm-ws-form')?.addEventListener('submit', (ev) => {
      ev.preventDefault();
      const raw = document.getElementById('cm-host-input')?.value?.trim();
      if (!raw) return;
      this.connectHost(raw);
      closeModal();
    });

    if (this.hostedMode) this._loadHostedPacksIndex();
    this._syncHostButtons();
  }

  _readRecentHosts() {
    try {
      const a = JSON.parse(localStorage.getItem(RECENT_HOSTS_KEY) || '[]');
      return Array.isArray(a) ? a.filter((x) => typeof x === 'string' && x) : [];
    } catch { return []; }
  }

  _rememberHost(hostSpec) {
    const clean = String(hostSpec || '').trim();
    if (!clean) return;
    const prev = this._readRecentHosts().filter((h) => h !== clean);
    prev.unshift(clean);
    try { localStorage.setItem(RECENT_HOSTS_KEY, JSON.stringify(prev.slice(0, 8))); } catch {}
  }

  _renderConnectModal() {
    const errEl = document.getElementById('cm-err');
    if (errEl) { errEl.hidden = true; errEl.textContent = ''; }
    const discBtn = document.getElementById('cm-disc-btn');
    const bleNote = document.getElementById('cm-ble-note');
    const serialNote = document.getElementById('cm-serial-note');
    const bleOn = this.ws.transport === 'ble' && this.ws.connected;
    const serialOn = this.ws.transport === 'serial' && this.ws.connected;
    if (discBtn) discBtn.hidden = !this.ws.connected;
    if (bleNote) {
      if (bleOn && this.bleLink) {
        const smpVia = this._bleWsSmp ? 'NUS' : (this.bleLink.hasSmp ? 'GATT' : 'off');
        bleNote.textContent = `Connected to ${this.bleLink.name} (NUS=${this.bleLink.hasNus ? 'on' : 'off'}, SMP=${smpVia})`;
      } else if (!navigator.bluetooth) {
        bleNote.textContent = 'Web Bluetooth requires Chrome/Edge/Bluefy over HTTPS or localhost.';
      } else {
        bleNote.textContent = '';
      }
    }
    if (serialNote) {
      if (serialOn && this.serialLink) {
        serialNote.textContent = `Connected to ${this.serialLink.name} @ ${this.serialLink.baudRate}`;
      } else if (typeof navigator === 'undefined' || !navigator.serial) {
        serialNote.textContent = 'Web Serial requires Chrome/Edge/Brave over HTTPS or localhost.';
      } else {
        serialNote.textContent = '';
      }
    }
    const hint = document.getElementById('cm-ws-hint');
    if (hint && location.protocol === 'https:' && this.hostedMode) {
      hint.textContent = 'Enter a board IP or .local hostname. Routed via this host server\'s HTTPS WebSocket proxy.';
    }
    const recBox = document.getElementById('cm-recent');
    if (recBox) {
      recBox.replaceChildren(...this._readRecentHosts().map((h) => {
        const b = document.createElement('button');
        b.type = 'button';
        b.className = 'host-btn';
        b.textContent = h;
        b.addEventListener('click', () => {
          this.connectHost(h);
          this._connModal.hidden = true;
        });
        return b;
      }));
    }
  }

  async _loadHostedPacksIndex() {
    const meta = document.querySelector('meta[name="btgw-packs"]');
    if (!meta?.content) return;
    try {
      const r = await fetch(meta.content, { cache: 'no-store' });
      if (!r.ok) return;
      const idx = await r.json();
      const versions = Object.keys(idx?.versions || {});
      if (!versions.length) return;
      const wrap = document.getElementById('cm-packs-wrap');
      const sel = document.getElementById('cm-pack-select');
      const btn = document.getElementById('cm-pack-apply');
      if (!wrap || !sel || !btn) return;
      const curPack = new URLSearchParams(location.search).get('pack') || idx.latest || versions[0];
      sel.replaceChildren(...versions.map((v) => {
        const o = document.createElement('option');
        o.value = v;
        o.textContent = v === idx.latest ? `${v} (latest)` : v;
        o.selected = v === curPack;
        return o;
      }));
      btn.addEventListener('click', () => {
        const u = new URL(location.href);
        u.searchParams.set('pack', sel.value);
        location.href = u.href;
      });
      wrap.hidden = false;
    } catch {}
  }

  _syncHostButtons() {
    if (this._bleBtn) {
      if (this._bleStage === 'connecting') {
        this._bleBtn.textContent = 'Negotiating BLE…';
      } else if (this._bleStage === 'gatt') {
        this._bleBtn.textContent = 'Updating GATT…';
      } else {
        const bleOn = !!this.bleLink?.connected;
        this._bleBtn.textContent = bleOn ? 'Disconnect BLE' : 'Connect BLE';
      }
    }
    if (this._serialBtn) {
      if (this._serialStage === 'connecting') {
        this._serialBtn.textContent = 'Opening Serial…';
      } else {
        const serialOn = !!this.serialLink?.connected;
        this._serialBtn.textContent = serialOn ? 'Disconnect Serial' : 'Connect Serial';
      }
    }
  }

  _setSerialStatus(stage, label) {
    this._serialStage = stage === 'connecting' ? stage : '';
    const status = document.getElementById('conn-status');
    const serialNote = document.getElementById('cm-serial-note');
    if (stage === 'connecting') {
      if (status) {
        status.textContent = label || 'Opening Serial…';
        status.className = 'connecting';
      }
      if (serialNote) serialNote.textContent = label || 'Opening Serial…';
    } else if (stage === 'connected') {
      if (status && this.ws.transport === 'serial' && this.ws.connected) {
        status.textContent = 'Connected (Serial)';
        status.className = 'connected';
      }
    } else if (stage === 'disconnected') {
      if (status && !this.ws.connected) {
        status.textContent = 'Disconnected';
        status.className = 'disconnected';
      }
    }
    this._syncHostButtons();
  }

  _setBleStatus(stage, label) {
    this._bleStage = (stage === 'connecting' || stage === 'gatt') ? stage : '';
    const status = document.getElementById('conn-status');
    const bleNote = document.getElementById('cm-ble-note');
    if (stage === 'connecting' || stage === 'gatt') {
      if (status) {
        status.textContent = label || (stage === 'gatt' ? 'Updating GATT cache…' : 'Negotiating BLE…');
        status.className = 'connecting';
      }
      if (bleNote) bleNote.textContent = label || 'Negotiating BLE…';
    } else if (stage === 'connected') {
      if (status && this.ws.transport === 'ble' && this.ws.connected) {
        status.textContent = 'Connected (BLE)';
        status.className = 'connected';
      }
    } else if (stage === 'disconnected') {
      if (status && !this.ws.connected) {
        status.textContent = 'Disconnected';
        status.className = 'disconnected';
      }
    }
    this._syncHostButtons();
  }

  async connectBle() {
    const errEl = document.getElementById('cm-err');
    try {
      if (this.serialLink?.connected) await this.serialLink.disconnect();
      if (!this.bleLink) {
        const { BTGWBluetooth } = await this.features.import('js/ble_link.js');
        this.bleLink = new BTGWBluetooth();
      }
      this.bleLink.onLog = (dir, text) => this.log('ble', `[${dir}] ${text}`);
      this.bleLink.onServicesChanged = () => {
        if (this.bleLink?.connected && this.bleLink.hasNus && (!this.ws.connected || this.ws.transport !== 'ble')) {
          const smpFb = this.bleLink.hasSmp ? createSmpFsBackend(this.bleLink, { transport: 'ble' }) : null;
          this._bleWsFs = createWsFsBackend(this.ws, { transport: 'ble', fallback: smpFb });
          setFsBackend(this._bleWsFs);
          this.ws.attachBle(this.bleLink);
        }
        this._syncHostButtons();
        this._notifyMissingTiles();
      };
      this.bleLink.onStatus = (stage, label) => {
        this._setBleStatus(stage, label);
        this._notifyMissingTiles();
      };
      await this.bleLink.connect();
      this._bleWsSmp = null;
      this._bleWsFs = null;
      this._resetBoardUi();
      setTargetHost(null);
      const smpFallback = this.bleLink.hasSmp ? createSmpFsBackend(this.bleLink, { transport: 'ble' }) : null;
      if (this.bleLink.hasNus) {
        this._bleWsFs = createWsFsBackend(this.ws, { transport: 'ble', fallback: smpFallback });
        setFsBackend(this._bleWsFs);
      } else if (smpFallback) {
        setFsBackend(smpFallback);
      }
      this._extLoadedForConn = false;
      this.ws.attachBle(this.bleLink);
      if (!this.bleLink.hasNus) {
        const msg = 'Connected to SMP only — NUS BLE-WS (6e400001) was not in your OS BLE cache. Clear cached device (e.g. "bluetoothctl remove <MAC>" on Linux or toggle Bluetooth) and reconnect.';
        this.log('!', msg);
        if (errEl) { errEl.textContent = msg; errEl.hidden = false; }
      }
      this._syncHostButtons();
      this._notifyMissingTiles();
      return this.bleLink.hasNus;
    } catch (e) {
      this._setBleStatus('disconnected', 'Disconnected');
      const msg = e?.message || String(e);
      if (!/cancelled|canceled/i.test(msg)) {
        this.log('!', `BLE connect: ${msg}`);
        if (errEl) { errEl.textContent = msg; errEl.hidden = false; }
      }
      return false;
    }
  }

  async connectSerial({ baudRate } = {}) {
    const errEl = document.getElementById('cm-err');
    try {
      if (this.bleLink?.connected) {
        this.ws.detachBle();
        this.bleLink.disconnect();
      }
      if (!this.serialLink) {
        const { BTGWSerial } = await this.features.import('js/serial_link.js');
        this.serialLink = new BTGWSerial();
      }
      this.serialLink.onLog = (dir, text) => this.log('serial', `[${dir}] ${text}`);
      this.serialLink.onRawLog = (line) => this.log('serial', line);
      this.serialLink.onStatus = (stage, label) => {
        this._setSerialStatus(stage, label);
        this._notifyMissingTiles();
      };
      const baud = Number(baudRate) || Number(document.getElementById('cm-serial-baud')?.value) || 115200;
      await this.serialLink.connect({ baudRate: baud });
      this._bleWsSmp = null;
      this._bleWsFs = null;
      this._resetBoardUi();
      setTargetHost(null);
      const smpFallback = this.serialLink.smp ? createSmpFsBackend(this.serialLink.smp, { transport: 'serial' }) : null;
      setFsBackend(createWsFsBackend(this.ws, { transport: 'serial', fallback: smpFallback }));
      this.ws.attachSerial(this.serialLink);
      this._syncHostButtons();
      return true;
    } catch (e) {
      this._setSerialStatus('disconnected', 'Disconnected');
      const msg = e?.message || String(e);
      if (!/cancelled|canceled|No port selected/i.test(msg)) {
        this.log('!', `Serial connect: ${msg}`);
        if (errEl) { errEl.textContent = msg; errEl.hidden = false; }
      }
      return false;
    }
  }

  // When connected over BLE with NUS up, prefer WsSmpAdapter (smp.call over NUS)
  // whenever firmware advertises smp_max > 0 (or on-demand probe succeeds when
  // native GATT SMP is off), falling back to BleSmpAdapter on older firmware.
  async _maybeUpgradeBleSmp(sysInfo) {
    if (this.ws.transport !== 'ble' || !this.ws.connected || !this.bleLink?.hasNus) return null;
    if (this._bleWsSmp) return this._bleWsSmp;
    const smpMax = Number(sysInfo?.smp_max) || 0;
    if (smpMax <= 0 && this.bleLink.hasSmp) return null;
    try {
      const { SmpClient, WsSmpAdapter } = await this.features.import('js/smp.js');
      const adapter = new WsSmpAdapter(this.ws, { maxFrameSize: smpMax > 0 ? smpMax : 700 });
      const client = new SmpClient(adapter, { bufSize: smpMax > 0 ? smpMax : 700 });
      if (smpMax <= 0) {
        // On-demand probe when sys.info omitted smp_max and GATT SMP is absent.
        const rsp = await client.smpCall(0, 0, 6, {}, 3000);
        if (rsp && typeof rsp.buf_size === 'number' && rsp.buf_size > 0) {
          adapter.maxFrameSize = Math.min(1600, rsp.buf_size);
          client.smpBufSize = adapter.maxFrameSize;
        }
      }
      if (this.ws.transport !== 'ble' || !this.ws.connected) return null;
      this._bleWsSmp = client;
      const smpFs = createSmpFsBackend(client, { transport: 'ble' });
      if (this._bleWsFs) {
        this._bleWsFs.setFallback(smpFs);
      } else {
        this._bleWsFs = createWsFsBackend(this.ws, { transport: 'ble', fallback: smpFs });
        setFsBackend(this._bleWsFs);
      }
      this.log('ble', `[sys] Using smp.call over NUS (smp_max=${client.smpBufSize})`);
      return client;
    } catch {
      return null;
    }
  }

  // Unified MCUmgr SMP client across WebSocket (including peer-forwarded nodes),
  // BLE (preferring smp.call over NUS with native GATT fallback), and Web Serial.
  async getSmpClient(sock = null, info = null) {
    const targetWs = sock || this.ws;
    const isPeer = targetWs !== this.ws;

    if (!isPeer && this._peerBridge?.peerSmp) {
      return this.ws.connected ? this._peerBridge.peerSmp : null;
    }

    if (!isPeer && !this._peerBridge) {
      if (this.ws.transport === 'serial') {
        return this.serialLink?.connected ? this.serialLink.smp : null;
      }
      if (this.ws.transport === 'ble') {
        if (this._bleWsSmp && this.ws.connected) return this._bleWsSmp;
        if (this.ws.connected && this.bleLink?.hasNus) {
          const upgraded = await this._maybeUpgradeBleSmp(info || this.sysInfo);
          if (upgraded) return upgraded;
        }
        return (this.bleLink?.connected && this.bleLink.hasSmp) ? this.bleLink : null;
      }
    }

    if (!targetWs?.connected) return null;
    const meta = info || (isPeer ? this._deviceInfo : this.sysInfo);
    const smpMax = Number(meta?.smp_max) || 0;
    if (smpMax <= 0) return null;
    const forwarded = isPeer || !!pagePeer();
    const effMax = forwarded ? Math.min(smpMax, 600) : smpMax;
    const cached = this._wsSmpCache.get(targetWs);
    if (cached) {
      cached.adapter.maxFrameSize = effMax;
      cached.smpBufSize = Math.min(cached.smpBufSize, effMax);
      return cached;
    }
    try {
      const { SmpClient, WsSmpAdapter } = await this.features.import('js/smp.js');
      const client = new SmpClient(new WsSmpAdapter(targetWs, { maxFrameSize: effMax }), { bufSize: effMax });
      this._wsSmpCache.set(targetWs, client);
      return client;
    } catch {
      return null;
    }
  }

  // Sync the active fs.js backend with the current transport and preferHttpBulk
  // preference. When preferHttpBulk is false (default), reuse the existing WS
  // via createWsFsBackend (with HTTP fallback only on legacy unknown_op).
  _syncFsBackend() {
    if (this._peerBridge) {
      if (this._peerBridge.peerFs) setFsBackend(this._peerBridge.peerFs);
      return;
    }
    if (this.ws.transport === 'ble' || this.ws.transport === 'serial') return;
    if (!this.prefs.preferHttpBulk) {
      if (!this._wsFs) {
        this._wsFs = createWsFsBackend(this.ws, {
          transport: 'ws',
          fallback: createHttpFsFallback(),
        });
      }
      setFsBackend(this._wsFs);
    } else {
      setFsBackend(null);
      if (pagePeer() && this.ws.connected) {
        this._maybeFallbackPeerFs(this.sysInfo);
      }
    }
  }

  // Inside a ?peer=<name> iframe, probe /api/peer/<name>/api/fs/; if the host
  // board has no HTTP peer reverse proxy (e.g. ESP32-C5/C6), fall back to
  // WebSocket fs.* (with SMP-over-WS fallback on older boards).
  async _maybeFallbackPeerFs(info) {
    if (!pagePeer() || !this.ws.connected) return;
    if (!this.prefs.preferHttpBulk) {
      this._syncFsBackend();
      return;
    }
    setFsBackend(null);
    const r = await list('');
    if (r && r.ok) return;
    const client = await this.getSmpClient(this.ws, info);
    if (!this.ws.connected) return;
    const smpFallback = client ? createSmpFsBackend(client, { transport: 'ws' }) : null;
    setFsBackend(createWsFsBackend(this.ws, { transport: 'ws', fallback: smpFallback }));
    this.log('fs', `Using WebSocket FS for peer ${pagePeer()} (HTTP proxy unavailable)`);
  }

  connectHost(hostSpec) {
    const t = buildTargetWsUrl(hostSpec, this.hostedMode);
    if (!t.url) return;
    this._rememberHost(t.host);
    this._bleWsSmp = null;
    this._bleWsFs = null;
    this._wsFs = null;
    if (this.bleLink?.connected) this.bleLink.disconnect();
    if (this.serialLink?.connected) this.serialLink.disconnect();
    this._resetBoardUi();
    setTargetHost(t.host, { viaProxy: t.viaProxy });
    this.ws.setUrl(t.url);
    this._syncFsBackend();
    this._syncHostButtons();
  }

  async reconnectTransport() {
    if (this.ws.transport === 'ble' && this.bleLink?.device) {
      const dev = this.bleLink.device;
      this.ws.detachBle();
      try {
        await this.bleLink.connect(dev);
        this._bleWsSmp = null;
        this._bleWsFs = null;
        const smpFallback = this.bleLink.hasSmp ? createSmpFsBackend(this.bleLink, { transport: 'ble' }) : null;
        if (this.bleLink.hasNus) {
          this._bleWsFs = createWsFsBackend(this.ws, { transport: 'ble', fallback: smpFallback });
          setFsBackend(this._bleWsFs);
        } else if (smpFallback) {
          setFsBackend(smpFallback);
        }
        this.ws.attachBle(this.bleLink);
        return true;
      } catch (e) {
        this.log('!', `BLE reconnect: ${e?.message || e}`);
        this._setBleStatus('disconnected', 'Disconnected');
        return false;
      }
    }
    if (this.ws.transport === 'serial' && this.serialLink?.port) {
      const port = this.serialLink.port;
      const baudRate = this.serialLink.baudRate || 115200;
      this.ws.detachSerial();
      try {
        await this.serialLink.connect({ baudRate, port });
        this._bleWsFs = null;
        const smpFallback = this.serialLink.smp ? createSmpFsBackend(this.serialLink.smp, { transport: 'serial' }) : null;
        setFsBackend(createWsFsBackend(this.ws, { transport: 'serial', fallback: smpFallback }));
        this.ws.attachSerial(this.serialLink);
        return true;
      } catch (e) {
        this.log('!', `Serial reconnect: ${e?.message || e}`);
        this._setSerialStatus('disconnected', 'Disconnected');
        return false;
      }
    }
    return this.ws.reconnectNow?.() || false;
  }

  disconnectActive() {
    this._bleWsSmp = null;
    this._bleWsFs = null;
    this._wsFs = null;
    this._resetBoardUi();
    setFsBackend(null);
    if (this.ws.transport === 'serial' || this.serialLink?.connected) {
      this.ws.detachSerial();
      this.serialLink?.disconnect();
    } else if (this.ws.transport === 'ble' || this.bleLink?.connected) {
      this.ws.detachBle();
      this.bleLink?.disconnect();
    } else {
      this.ws.park();
    }
    this.updateLanLink(null);
    this._syncHostButtons();
    this._notifyMissingTiles();
  }

  updateLanLink(wifiSt) {
    const el = this._lanLink;
    if (!el) return;
    if (!wifiSt || (this.ws.transport !== 'ble' && this.ws.transport !== 'serial' && !this.hostedMode)) {
      el.hidden = true;
      return;
    }
    const ip = wifiSt.ip && wifiSt.ip !== '0.0.0.0' && !String(wifiSt.ip).startsWith('169.254.') ? wifiSt.ip : '';
    const sta = wifiSt.mode === 'sta' || wifiSt.mode === 'apsta';
    const leasedIp = sta ? ip : '';
    const hostRaw = String(this.sysInfo?.hostname || '').trim().replace(/\.local\.?$/i, '');
    const mdns = hostRaw ? `${hostRaw}.local` : '';
    if (!leasedIp && !mdns) {
      el.hidden = true;
      return;
    }
    const isLite = this.sysInfo?.assets === 0;
    const targetHost = leasedIp || mdns;
    if (isLite) {
      el.href = `${location.origin}${location.pathname}?host=${encodeURIComponent(targetHost)}`;
      el.textContent = `LAN WS (${targetHost}) ↗`;
    } else {
      el.href = mdns ? `http://${mdns}/` : `http://${leasedIp}/`;
      el.textContent = `Open ${mdns || leasedIp} ↗`;
    }
    el.hidden = false;
  }

  // --- connection ----------------------------------------------------------------

  _wireConnection() {
    const status = document.getElementById('conn-status');
    const info = document.getElementById('conn-info');
    this.ws.on('_open', async () => {
      const isBle = this.ws.transport === 'ble';
      const isSerial = this.ws.transport === 'serial';
      status.textContent = isSerial ? 'Connected (Serial)' : isBle ? 'Connected (BLE)' : 'Connected';
      status.className = 'connected';
      this._syncHostButtons();
      if (this._peerBridge?.peerFs) {
        setFsBackend(this._peerBridge.peerFs);
      } else if (!isBle && !isSerial) {
        this._syncFsBackend();
      }
      try {
        const s = await this.ws.call('sys.info');
        const boardKey = `${s.hostname || s.name || ''}|${s.board || ''}`;
        if (this._loadedBoardKey && boardKey && this._loadedBoardKey !== boardKey) {
          this._resetBoardUi();
        }
        if (boardKey) this._loadedBoardKey = boardKey;
        const serverVer = s.build_number || s.version || '';
        if (this._loadedServerVer && serverVer && this._loadedServerVer !== serverVer) {
          this.notifyCoreUpdate({ reason: 'version', from: this._loadedServerVer, to: serverVer });
        } else if (!this._loadedServerVer && serverVer) {
          this._loadedServerVer = serverVer;
        }
        this.sysInfo = s;
        this.freshness?.observeInfo(s);
        if (isBle && !this._peerBridge) await this._maybeUpgradeBleSmp(s);
        if (!isBle && !isSerial && !this._peerBridge && pagePeer()) await this._maybeFallbackPeerFs(s);
        if (isSerial && !this._peerBridge && this.serialLink?.smp && Number(s.smp_max) > 0) {
          this.serialLink.smpAdapter.maxFrameSize = Number(s.smp_max);
          this.serialLink.smp.smpBufSize = Math.min(this.serialLink.smp.smpBufSize, Number(s.smp_max));
        }
        setSd(fsSupportsSd() && (s.modules || []).includes('sd'));    // the editor's sd/ folder (fs.js)
        this._gateWindows(s);
        const liteTag = s.assets === 0 ? 'Lite' : '';
        info.textContent = liteTag;
        const verTag = s.version ? `v${String(s.version).replace(/^v/i, '')}` : '';
        status.title = [s.name || s.board || '', verTag].filter(Boolean).join(' · ');
        boardName(this.ws, s).then((nm) => {
          showTabName(nm);
          if (nm) status.title = [nm, verTag].filter(Boolean).join(' · ');
        });
      } catch {
        info.textContent = '';
      } finally {
        this._notifyMissingTiles();
      }
      if (this.pexUi) this.pexUi.sync();
      if (!this._isEmbed && !this._peerBridge && !isBle && !isSerial) {
        this._checkServerAssetsChanged();
      }
      if (!this._isEmbed && !this._peerBridge && (isBle || isSerial || this.hostedMode || isWsFs()) && !this._extLoadedForConn) {
        this._extLoadedForConn = true;
        this.extensions = loadExtensions(this);
      }
      if (!this._isEmbed && !this._peerBridge && (isBle || isSerial || this.hostedMode)) {
        this.ws.call('wifi.status').then((st) => this.updateLanLink(st)).catch(() => {});
      }
      // Host apps are on this machine. Scan them even when no board answered.
      if (!this._isEmbed) this._scanLaunchers();
      for (const [, w] of this.windows) {
        // A remote tool's socket is not this page's. Its own session tells it.
        if (w.win.ws && w.win.ws !== this.ws) continue;
        w.win.onConnect?.();
      }
      for (const s of this.sections) s.onConnect?.();
      if (!this._settingsPeer) this.settingsModal.applyCapabilities(this.sysInfo);
    });
    this.ws.on('_close', () => {
      status.textContent = 'Disconnected';
      status.className = 'disconnected';
      info.textContent = '';
      this.sysInfo = null;
      this._bleWsSmp = null;
      this._bleWsFs = null;
      if (!this._peerBridge && (this.ws.transport === 'ble' || this.ws.transport === 'serial' || (pagePeer() && this.prefs.preferHttpBulk))) setFsBackend(null);
      // Keep loaded PEX UIs (e.g. Meter Graph), extensions, and board module
      // cache in memory across transient disconnects (mobile tab suspend / VPN
      // hiccup) so resuming catches up with server state instead of reloading.
      // Explicit board/transport switches call _resetBoardUi().
      this.updateLanLink(null);
      this._syncHostButtons();
      this._notifyMissingTiles();
      for (const [, w] of this.windows) {
        if (w.win.ws && w.win.ws !== this.ws) continue;
        w.win.onDisconnect?.();
      }
    });
  }

  setPref(key, value) {
    this.prefs[key] = value;
    writePrefs({ [key]: value });
    if (key === 'preferHttpBulk') this._syncFsBackend();
    if (key.startsWith('opsAuto')) this.jobList?.syncPrefs?.();
    for (const [, w] of this.windows) {
      // A remote window keeps its own copy. Writing scan filters here must
      // not repaint that board's scanner with this board's prefs.
      if (w.win.app && w.win.app !== this) continue;
      w.win.onPrefs?.(this.prefs);
    }
  }

  // --- the frame -------------------------------------------------------------------

  _frame(t) {
    if (!document.hidden) {
      for (const id of this._visible) this.windows.get(id)?.win.render?.(t);
      if (this.settingsModal.isOpen) for (const s of this.sections) s.render?.(t);
    }
    requestAnimationFrame((tt) => this._frame(tt));
  }
}

// The feature table first (packed: already in the page; unpacked: one fetch
// of features.json), then the app. The page waits on __btgwReady.
window.__btgwReady = Features.boot().then((features) => {
  restoreTabName();
  window.__btgwApp = new App(features);
  return window.__btgwApp;
});
