// Central per-app USB Meter state store, visibility & transport-aware
// subscription lease manager, reconnect gap-fill & history cache coordinator,
// and dynamic window lifecycle manager.
// Wire-compatible with pex/modules/drivers/usb_meter/usb_meter_app.c.

import {
  normalizeMeter,
  decodeSampleBatch,
  decodeRollupBatch,
  decodePdEvent,
  detectTransport,
  transportSubscribePolicy,
  defaultChannels,
  TIER_BITS,
} from './protocol.js';
import { SampleRing, PdRing, UsbRing } from './ring.js';
import { btgwFs } from './host-deps.js';
import * as initialGraphDeps from './graph-deps.js';
import {
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  TIER_MASK_COARSE,
  TIER_MASK_HIGH_RES,
  applyHighResCap,
  tierIndex,
  CH_ENERGY,
  sourceTiersMask,
} from './graph-deps.js';

export const WIN_IDS = Object.freeze({
  HUB:     'usb_meter',
  READOUT: 'usb_meter.readout',
  GRAPH:   'usb_meter.graph',
  PD:      'usb_meter.pd',
  TRIGGER: 'usb_meter.trigger',
  FLASHER: 'usb_meter.flasher',
});

const LEASE_TTL_MS = 30000;
const LEASE_RENEW_MS = 15000;
const ASYNC_QUERY_TIMEOUT_MS = 12000;
const RESUME_GAP_US = 2_000_000;
const RESUME_GAP_PERIODS = 20;
const EVICT_BATCH_MAX = 8192;
const RING_SHARE = 0.75;
const THEME_STORAGE_KEY = 'btgw.usb_meter.readoutTheme';
const LOGCFG_STORAGE_KEY = 'btgw.usb_meter.logCfg';
const HIGH_RES_STORAGE_KEY = 'btgw.usb_meter.highResDetail';
const ALLOWED_TIERS_STORAGE_KEY = 'btgw.usb_meter.allowedTiersMask';

function readStorageMask(key, fallback) {
  try {
    if (typeof localStorage === 'undefined') return fallback;
    const v = localStorage.getItem(key);
    if (v === null || v === undefined || v === '') return fallback;
    const n = Number(v);
    return (Number.isFinite(n) && n > 0) ? (n & 0x1f) : fallback;
  } catch {
    return fallback;
  }
}

function readStorageBool(key, fallback) {
  try {
    if (typeof localStorage === 'undefined') return fallback;
    const v = localStorage.getItem(key);
    if (v === null || v === undefined || v === '') return fallback;
    return v !== 'false' && v !== '0';
  } catch {
    return fallback;
  }
}

const DEFAULT_LOG_CFG = Object.freeze({
  ramMb: 64,
  diskMb: 256,
  saveToDisk: false,
  chMask: 0x3f,
  pd: true,
});

function readStorageJson(key, fallback) {
  try {
    if (typeof localStorage === 'undefined') return { ...fallback };
    const raw = localStorage.getItem(key);
    if (!raw) return { ...fallback };
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === 'object' ? { ...fallback, ...parsed } : { ...fallback };
  } catch {
    return { ...fallback };
  }
}

function readStorageStr(key, fallback) {
  try {
    if (typeof localStorage === 'undefined') return fallback;
    const v = localStorage.getItem(key);
    return v || fallback;
  } catch {
    return fallback;
  }
}

function nowPerfMs() {
  return (typeof performance !== 'undefined' && typeof performance.now === 'function')
    ? performance.now()
    : Date.now();
}

export class UsbMeterStore {
  constructor(app, factories = {}) {
    this.app = app;
    this.ws = app.ws;
    this.bus = app.bus?.owner ? app.bus.owner() : null;
    this._factories = factories;

    this.host = { backend: 0, vbus_ctrl: false, vbus_on: true, max_devices: 0 };
    this.sdInfo = {
      state: 'none',
      auto_log: false,
      default_sps: 10,
      ram_only: false,
      quota_mb: 100,
      max_mb: 100,
      min_free_pct: 5,
      used_bytes: 0,
      free_bytes: 0,
      total_bytes: 0,
      sessions: 0,
    };
    this.drivers = [];
    this.meters = new Map();
    this.offlineSessions = new Map();
    this.sdLogs = { sessions: [], meter_recordings: [], scanning: false };

    this.selectedSourceId = '';
    this.selectedPd = -1;
    this.selectedUsb = -1;
    this.viewWindow = { fromUs: 0, toUs: 0 };
    this._lastPlotPx = 600;
    this.graphPdVisible = false;
    this.themeId = readStorageStr(THEME_STORAGE_KEY, 'km003c');
    this.highResEnabled = readStorageBool(HIGH_RES_STORAGE_KEY, true);
    this.allowedTiersMask = readStorageMask(
      ALLOWED_TIERS_STORAGE_KEY,
      this.highResEnabled ? 0x1f : TIER_MASK_COARSE,
    );
    this.highResEnabled = !!(this.allowedTiersMask & TIER_MASK_HIGH_RES);

    this.logCfg = readStorageJson(LOGCFG_STORAGE_KEY, DEFAULT_LOG_CFG);
    this._g = factories.graphDeps || (initialGraphDeps.isStub ? null : initialGraphDeps);
    this._graphLoader = typeof factories.loadGraphBundle === 'function' ? factories.loadGraphBundle : null;
    this._logDialogLoader = typeof factories.loadLogDialog === 'function' ? factories.loadLogDialog : null;
    this._graphBundlePromise = null;
    this.histBudget = null;
    this.viewportLoader = null;

    this._listeners = new Set();
    this._leases = new Map();         // owner -> { devId, wantPd }
    this._activeSub = null;           // { serial, maxSps, batchHz, pd } | null
    this._leaseRenewTimer = null;
    this._pendingQueries = new Map(); // query_id -> { resolve, reject, timer, offCancel }
    this._lateCancelledQueries = new Map(); // query_id -> { source, store, tier, expiresAt }
    this._registeredWins = new Set();
    this._dialogs = new Set();
    this._logDialog = null;
    this._exportDialog = null;
    this._pdExportDialog = null;
    this._hiddenAt = 0;
    this._attachGen = 0;
    this._disposed = false;
    this._visHandler = null;
    this._backfillActive = new Set();
    this._backfillRetryTimers = new Map();
    this._backfillRetries = new Map();
    this._sdScanTimer = null;
    this._sdScanRetries = 0;
    this._queryQueue = [];
    this._activeQuery = null;
    this._querySeq = 0;
    this._retryBackoffsMs = [250, 500, 1000];

    if (this._g) {
      this.attachGraphDeps(this._g);
    } else {
      this._applyLogConfig();
    }

    this._wireBus();
    if (typeof document !== 'undefined' && typeof document.addEventListener === 'function') {
      this._visHandler = () => this._onVisibilityChange();
      document.addEventListener('visibilitychange', this._visHandler);
    }
  }

  attachGraphDeps(deps) {
    if (!deps || deps.isStub) return;
    this._g = deps;
    if (!this.histBudget) {
      this.histBudget = new deps.HistBudget();
    }
    if (!this.viewportLoader) {
      this.viewportLoader = new deps.ViewportLoader({
        fetchPage: (source, params, vpSignal) => this._fetchViewportPage(source, params, vpSignal),
        onUpdate: (source) => {
          if (source?.kind === 'sd' && source.meta?.t_end_us > source.meta?.t_start_us && !source._boundsNotified) {
            source._boundsNotified = true;
            this.emit('sd-bounds');
          }
          this.emit('backlog');
        },
        onStatus: (source, note) => {
          if (!source) return;
          source.backlogBusy = !!note;
          source.backlogNote = note || '';
          this.emit('backlog');
        },
        onCancel: (sourceId) => {
          this._cancelQueriesByKey(`viewport:${sourceId}`, { cancelActive: true });
        },
        getCurrentViewport: (sourceId) => {
          if (!this.viewWindow || !(this.viewWindow.toUs > this.viewWindow.fromUs)) return null;
          const cur = this.getSource();
          if (!cur || cur.id !== sourceId) return null;
          const pol = this.transportPolicyForSource(cur);
          const mask = this.effectiveTiersMask(cur);
          const plotPx = this._lastPlotPx || 600;
          const targetTier = deps.chooseViewportTier(
            cur,
            Math.max(1, this.viewWindow.toUs - this.viewWindow.fromUs),
            plotPx,
            mask,
            pol,
          );
          return {
            a: this.viewWindow.fromUs,
            b: this.viewWindow.toUs,
            plotPx,
            targetTier,
          };
        },
        isConnected: () => !!this.ws?.connected && !this._disposed,
      });
    }
    this._applyLogConfig();
    for (const session of this.meters.values()) {
      if (!session.hist) this._ensureHist(session);
    }
  }

  async ensureGraphBundle() {
    if (this._graphBundlePromise) return this._graphBundlePromise;
    if (!this._graphLoader) {
      throw new Error('Meter Graph bundle loader unavailable');
    }
    const p = Promise.resolve()
      .then(() => this._graphLoader())
      .then((mod) => {
        if (mod?.graphDeps) this.attachGraphDeps(mod.graphDeps);
        return mod;
      })
      .catch((err) => {
        if (this._graphBundlePromise === p) this._graphBundlePromise = null;
        throw err;
      });
    this._graphBundlePromise = p;
    return p;
  }

  subscribe(fn) {
    this._listeners.add(fn);
    return () => this._listeners.delete(fn);
  }

  emit(reason = 'change') {
    for (const fn of this._listeners) {
      try { fn(reason); } catch {}
    }
  }

  trackDialog(dlg) {
    if (dlg) this._dialogs.add(dlg);
    return dlg;
  }

  setThemeId(id) {
    const next = String(id || 'km003c');
    if (this.themeId === next) return;
    this.themeId = next;
    try { localStorage?.setItem?.(THEME_STORAGE_KEY, next); } catch {}
    this.emit('theme');
  }

  setViewWindow(fromUs, toUs, plotPx = 0) {
    this.viewWindow = { fromUs: Number(fromUs) || 0, toUs: Number(toUs) || 0 };
    if (plotPx > 0) this._lastPlotPx = plotPx;
    this._cancelIrrelevantBackfill();
    this.emit('view-window');
  }

  _cancelIrrelevantBackfill(source = this.getSource(), a = this.viewWindow.fromUs, b = this.viewWindow.toUs, plotPx = this._lastPlotPx) {
    if (!this._g || !source || source.kind !== 'meter' || !(b > a)) return;
    const pol = this.transportPolicyForSource(source);
    const mask = this.effectiveTiersMask(source);
    const targetTier = this._g.chooseViewportTier(source, Math.max(1, b - a), plotPx || 600, mask, pol);
    const rawRelevant = targetTier === 'raw'
      && (mask & TIER_BIT.raw) !== 0
      && (source.ringHoles || []).some((h) => h[0] < b && h[1] > a);
    if (!rawRelevant) {
      this._clearBackfillTimers(source.devId);
      this._cancelQueriesByKey(`backfill:${source.devId}`, { cancelActive: true });
    }
  }

  setHighResEnabled(enabled) {
    const next = !!enabled;
    const nextMask = next
      ? (this.allowedTiersMask | TIER_MASK_HIGH_RES)
      : (this.allowedTiersMask & ~TIER_MASK_HIGH_RES) || TIER_MASK_COARSE;
    if (this.highResEnabled === next && this.allowedTiersMask === nextMask) return;
    this.highResEnabled = next;
    this.allowedTiersMask = nextMask & 0x1f;
    try {
      localStorage?.setItem?.(HIGH_RES_STORAGE_KEY, next ? 'true' : 'false');
      localStorage?.setItem?.(ALLOWED_TIERS_STORAGE_KEY, String(this.allowedTiersMask));
    } catch {}
    if (!next && this.viewportLoader) {
      // Immediately cancel any active high-res (raw/t100ms) viewport fetches
      for (const src of this.allSources()) {
        const active = this.viewportLoader.getActiveFetch(src.id);
        if (active && (active.tier === 'raw' || active.tier === 't100ms')) {
          this.viewportLoader.cancel(src.id);
        }
      }
    }
    this.emit('highres');
  }

  isTierEnabled(tierName) {
    const bit = TIER_BIT[tierName] || 0;
    return bit ? !!(this.allowedTiersMask & bit) : false;
  }

  setTierEnabled(tierName, enabled) {
    const bit = TIER_BIT[tierName] || 0;
    if (!bit) return;
    const nextMask = enabled ? (this.allowedTiersMask | bit) : (this.allowedTiersMask & ~bit);
    if (nextMask === 0) return; // keep at least one tier ticked
    if (nextMask === this.allowedTiersMask) return;
    this.allowedTiersMask = nextMask & 0x1f;
    this.highResEnabled = !!(this.allowedTiersMask & TIER_MASK_HIGH_RES);
    try {
      localStorage?.setItem?.(ALLOWED_TIERS_STORAGE_KEY, String(this.allowedTiersMask));
      localStorage?.setItem?.(HIGH_RES_STORAGE_KEY, this.highResEnabled ? 'true' : 'false');
    } catch {}
    if (!enabled && this.viewportLoader) {
      for (const src of this.allSources()) {
        const active = this.viewportLoader.getActiveFetch(src.id);
        if (active && active.tier === tierName) {
          this.viewportLoader.cancel(src.id);
        }
      }
    }
    this.emit('highres');
  }

  effectiveTiersMask(session) {
    const rawMask = sourceTiersMask(session);
    const masked = rawMask & (this.allowedTiersMask & 0x1f);
    if (masked > 0) return masked;
    // Fallback to coarsest available bit so graph never goes blank
    for (let i = TIERS.length - 1; i >= 0; i--) {
      if (rawMask & (1 << i)) return 1 << i;
    }
    return applyHighResCap(rawMask, this.highResEnabled);
  }

  isPdWindowOpen() {
    return this._leases.has('pd') || !!this.app?.window?.(WIN_IDS.PD)?._visible;
  }

  // --- Browser RAM & IndexedDB cache budget ---------------------------------

  setLogConfig(partial) {
    const next = { ...this.logCfg, ...(partial || {}) };
    next.ramMb = Math.max(8, Math.min(4096, Number(next.ramMb) || DEFAULT_LOG_CFG.ramMb));
    next.diskMb = Math.max(16, Math.min(65536, Number(next.diskMb) || DEFAULT_LOG_CFG.diskMb));
    next.saveToDisk = !!next.saveToDisk;
    next.pd = !!next.pd;
    next.chMask = Number.isFinite(Number(next.chMask)) ? (Number(next.chMask) & 0xff) : 0x3f;
    this.logCfg = next;
    try { localStorage?.setItem?.(LOGCFG_STORAGE_KEY, JSON.stringify(next)); } catch {}
    if (next.saveToDisk) this._g?.requestPersist?.();
    this._applyLogConfig();
    this.emit('logcfg');
  }

  _applyLogConfig() {
    const ramBytes = Math.max(8, this.logCfg.ramMb || 64) * 1024 * 1024;
    if (this.histBudget) {
      this.histBudget.limitBytes = Math.max(1024 * 1024, Math.floor(ramBytes * (1 - RING_SHARE)));
      this.histBudget.saveToDisk = !!this.logCfg.saveToDisk;
      this.histBudget.diskLimitBytes = Math.max(16, this.logCfg.diskMb || 256) * 1024 * 1024;
    }
    const nMeters = Math.max(1, this.meters.size);
    const ringBudgetEach = Math.floor((ramBytes * RING_SHARE) / nMeters);
    for (const s of this.meters.values()) {
      const bps = s.ring.bytesPerSample ? s.ring.bytesPerSample() : 52;
      s.ring.maxCap = Math.max(4096, Math.min(1_728_000, Math.floor(ringBudgetEach / bps)));
    }
    this.histBudget?.enforce();
  }

  memoryUsage() {
    let ringBytes = 0;
    let histBytes = 0;
    for (const s of this.meters.values()) {
      ringBytes += s.ring.byteSize ? s.ring.byteSize() : (s.ring.cap * 52);
      if (s.hist) histBytes += s.hist.ramBytes();
    }
    for (const s of this.offlineSessions.values()) {
      ringBytes += s.ring.byteSize ? s.ring.byteSize() : (s.ring.cap * 52);
      if (s.hist) histBytes += s.hist.ramBytes();
    }
    const budgetBytes = Math.max(8, this.logCfg.ramMb || 64) * 1024 * 1024;
    return { ringBytes, histBytes, budgetBytes };
  }

  async _loadLogDialogBundle() {
    if (this._logDialogLoader) return await this._logDialogLoader();
    if (this._graphLoader) {
      const mod = await this.ensureGraphBundle();
      if (mod?.LogDialog || mod?.ExportCsvDialog || mod?.PdExportDialog) return mod;
      if (typeof mod?.loadLogDialog === 'function') return await mod.loadLogDialog();
    }
    return null;
  }

  openLogDialog(source = this.getSource(), opts = null) {
    if (!this._logDialog && typeof this._factories.createLogDialog === 'function') {
      this._logDialog = this._factories.createLogDialog(this);
    }
    if (this._logDialog) {
      this._logDialog.open(source, opts);
      return Promise.resolve(this._logDialog);
    }
    return Promise.resolve(this._loadLogDialogBundle())
      .then((mod) => {
        if (this._disposed || !mod) return null;
        const LogDialogCtor = mod.LogDialog || mod.default;
        if (!LogDialogCtor) return null;
        if (!this._logDialog) this._logDialog = new LogDialogCtor(this);
        this._logDialog.open(source, opts);
        return this._logDialog;
      })
      .catch(() => null);
  }

  openExportDialog(target = this.getSource(), opts = null) {
    if (!this._exportDialog && typeof this._factories.createExportDialog === 'function') {
      this._exportDialog = this._factories.createExportDialog(this);
    }
    if (this._exportDialog) {
      this._exportDialog.open(target, opts);
      return Promise.resolve(this._exportDialog);
    }
    return Promise.resolve(this._loadLogDialogBundle())
      .then((mod) => {
        if (this._disposed || !mod) return null;
        const ExportDialogCtor = mod.ExportCsvDialog;
        if (!ExportDialogCtor) return null;
        if (!this._exportDialog) this._exportDialog = new ExportDialogCtor(this);
        this._exportDialog.open(target, opts);
        return this._exportDialog;
      })
      .catch(() => null);
  }

  openPdExportDialog(opts = null) {
    if (!this._pdExportDialog && typeof this._factories.createPdExportDialog === 'function') {
      this._pdExportDialog = this._factories.createPdExportDialog(this);
    }
    if (this._pdExportDialog) {
      this._pdExportDialog.open(opts);
      return Promise.resolve(this._pdExportDialog);
    }
    return Promise.resolve(this._loadLogDialogBundle())
      .then((mod) => {
        if (this._disposed || !mod) return null;
        const PdExportCtor = mod.PdExportDialog;
        if (!PdExportCtor) return null;
        if (!this._pdExportDialog) this._pdExportDialog = new PdExportCtor(this);
        this._pdExportDialog.open(opts);
        return this._pdExportDialog;
      })
      .catch(() => null);
  }

  get transport() {
    return detectTransport(this.app);
  }

  transportPolicyFor(devId) {
    const m = this.meters.get(Number(devId));
    const reqSps = m?.desc?.sps || 0;
    const pol = transportSubscribePolicy(this.transport, reqSps);
    if (m && pol.transport === 'ws' && m.adaptiveMaxSps > 0 && m.adaptiveMaxSps < pol.maxSps) {
      pol.maxSps = m.adaptiveMaxSps;
      pol.throttled = reqSps > pol.maxSps;
      pol.fetchOnZoom = true;
    }
    return pol;
  }

  transportPolicyForSource(source) {
    if (source?.kind === 'meter') return this.transportPolicyFor(source.devId);
    return transportSubscribePolicy(this.transport, 0);
  }

  // --- Visibility & transport-aware TTL leases ------------------------------

  acquireLease(owner, devId, { wantPd = false } = {}) {
    if (this._disposed) return;
    const isNew = !this._leases.has(owner);
    if (devId == null || !this.meters.has(Number(devId))) {
      this._leases.delete(owner);
    } else {
      this._leases.set(owner, { devId: Number(devId), wantPd: !!wantPd });
    }
    this._reconcileSubscriptions(isNew);
  }

  releaseLease(owner) {
    if (!this._leases.has(owner)) return;
    this._leases.delete(owner);
    this._reconcileSubscriptions();
  }

  _isPageHidden() {
    return typeof document !== 'undefined' && document.visibilityState === 'hidden';
  }

  _onVisibilityChange() {
    if (this._disposed) return;
    if (this._isPageHidden()) {
      this._hiddenAt = Date.now();
      this._reconcileSubscriptions();
      return;
    }
    const sleptMs = this._hiddenAt ? (Date.now() - this._hiddenAt) : 0;
    this._hiddenAt = 0;
    this._backfillRetries.clear();
    this.viewportLoader?.clearCooldowns?.();
    this._reconcileSubscriptions(true);
    if (sleptMs > 1500) {
      if (this.ws?.connected) this.refreshAll();
      const cur = this.getSource();
      if (cur && (cur.kind === 'meter' || cur.kind === 'sd') && this.viewWindow.toUs > this.viewWindow.fromUs) {
        const { fromUs, toUs } = this.viewWindow;
        this.requestViewport(cur, fromUs, toUs, this._lastPlotPx || 600, { immediate: true });
        if (cur.kind === 'meter') {
          if (cur.ringHoles?.length) this.pumpBackfill(cur.devId);
          if (cur.desc.caps.pd && (this.graphPdVisible || this.isPdWindowOpen())) {
            this.queryPdBacklog(cur.devId, fromUs, toUs, {
              supersedeKey: `viewport-pd:${cur.devId}`,
              priority: 1,
            });
          }
        }
      }
      this.emit('resume');
    }
  }

  _reconcileSubscriptions(forceRenew = false) {
    if (this._disposed || !this.ws?.connected) return;
    const hidden = this._isPageHidden();

    let want = null;
    if (!hidden) {
      const devIds = new Set();
      let maxSps = 0;
      let batchHz = 0;
      let wantPd = false;
      for (const lease of this._leases.values()) {
        const m = this.meters.get(lease.devId);
        if (!m || m.desc.isBootloader) continue;
        devIds.add(lease.devId);
        const pol = this.transportPolicyFor(lease.devId);
        maxSps = Math.max(maxSps, pol.maxSps);
        batchHz = Math.max(batchHz, pol.pushHz);
        if (m.desc.caps.pd) wantPd = true;
      }
      if (devIds.size > 0) {
        const single = devIds.size === 1 ? this.meters.get([...devIds][0]) : null;
        want = {
          serial: single?.desc.serial || '',
          maxSps,
          batchHz,
          pd: wantPd,
        };
      }
    }

    const subClientId = this.viewportLoader?.clientId || (this._subClientId ||= `c${Math.random().toString(36).slice(2, 10)}`);

    if (!want) {
      clearInterval(this._leaseRenewTimer);
      this._leaseRenewTimer = null;
      if (this._activeSub) {
        this._activeSub = null;
        this.ws.__umSubs?.delete(this);
        if (!this.ws.__umSubs?.size) {
          this.ws.call('usb_meter.subscribe', { client_id: subClientId, ttl_ms: 0 }).catch(() => {});
        }
      }
      return;
    }

    (this.ws.__umSubs ||= new Set()).add(this);
    const prev = this._activeSub;
    const changed = forceRenew || !prev
      || prev.serial !== want.serial
      || prev.maxSps !== want.maxSps
      || prev.batchHz !== want.batchHz
      || prev.pd !== want.pd;

    if (changed) {
      this._activeSub = want;
      this.ws.call('usb_meter.subscribe', {
        client_id: subClientId,
        serial: want.serial,
        max_sps: want.maxSps,
        batch_hz: want.batchHz,
        pd: want.pd,
        ttl_ms: LEASE_TTL_MS,
      }).catch(() => {});
    }

    if (!this._leaseRenewTimer) {
      this._leaseRenewTimer = setInterval(() => {
        if (this._disposed || !this._activeSub || this._isPageHidden() || !this.ws?.connected) return;
        this.ws.call('usb_meter.subscribe', {
          client_id: subClientId,
          serial: this._activeSub.serial,
          max_sps: this._activeSub.maxSps,
          batch_hz: this._activeSub.batchHz,
          pd: this._activeSub.pd,
          ttl_ms: LEASE_TTL_MS,
        }).catch(() => {});
      }, LEASE_RENEW_MS);
      this._leaseRenewTimer.unref?.();
    }
  }

  // --- Bus events & RPC sync ------------------------------------------------

  _wireBus() {
    const on = (topic, fn) => {
      if (this.bus?.on) this.bus.on(topic, fn);
      else this.ws?.on?.(topic, fn);
    };
    on('_open', () => this.refreshAll());
    on('_close', () => {
      // Never wipe session rings / pdRings on WS disconnect — preserve history
      // so reconnect creates a tracked gap in ringHoles and backfills cleanly.
      this._activeSub = null;
      clearInterval(this._leaseRenewTimer);
      this._leaseRenewTimer = null;
      for (const q of this._pendingQueries.values()) {
        clearTimeout(q.timer);
        q.offCancel?.();
        q.reject(new Error('disconnected'));
      }
      this._pendingQueries.clear();
      this._lateCancelledQueries.clear();
      this.viewportLoader?.cancelAll();
      this._cancelAllQueries();
      this._clearBackfillTimers();
      this.emit('disconnect');
    });
    on('usb_meter.roster', () => this.refreshAll());
    on('usb_meter.adc', (d) => this._onSamples(d));
    on('usb_meter.readout', (d) => this._onReadout(d));
    on('usb_meter.pd', (d) => this._onPd(d));
    on('usb_meter.log_chunk', (d) => this._resolvePendingQuery(d));
    on('usb_meter.pd_chunk', (d) => this._resolvePendingQuery(d));
    on('usb_meter.warn', (d) => {
      this.app.log?.('usb_meter', d?.msg || JSON.stringify(d), 'warn');
    });
    // Additional aliases for unit tests / extensions
    on('usb_meter.attached', (d) => this._upsertMeter(d));
    on('usb_meter.detached', (d) => this._removeMeter(Number(d?.dev_id ?? d?.id ?? 0), d?.reason));
    on('usb_meter.state', (d) => this._onReadout(d));
    on('usb_meter.samples', (d) => this._onSamples(d));
  }

  _registerLateCancelledQuery(queryId, meta) {
    if (!queryId || !meta?.source || !meta?.store) return;
    const now = Date.now();
    for (const [k, v] of this._lateCancelledQueries.entries()) {
      if (v.expiresAt <= now) this._lateCancelledQueries.delete(k);
    }
    if (this._lateCancelledQueries.size >= 16) {
      const oldest = this._lateCancelledQueries.keys().next().value;
      if (oldest !== undefined) this._lateCancelledQueries.delete(oldest);
    }
    this._lateCancelledQueries.set(queryId, {
      source: meta.source,
      store: meta.store,
      tier: meta.tier || 'raw',
      expiresAt: now + 8000,
    });
  }

  _retainLateLogChunk(meta, res) {
    if (!this._g || !meta?.source || !meta?.store || !res || res.cancelled === true || res.error || this._disposed) return false;
    const kept = this._g.retainLogPageChunk(meta.source, meta.store, res, { fallbackTier: meta.tier || 'raw' });
    if (kept) {
      this.emit('backlog');
      return true;
    }
    return false;
  }

  _resolvePendingQuery(d) {
    const qid = Number(d?.query_id ?? 0);
    if (!qid) return;
    if (this._pendingQueries.has(qid)) {
      const entry = this._pendingQueries.get(qid);
      this._pendingQueries.delete(qid);
      clearTimeout(entry.timer);
      entry.offCancel?.();
      if (d?.error) entry.reject(new Error(`SD query error (${d.error})`));
      else entry.resolve(d);
      return;
    }
    if (this._lateCancelledQueries.has(qid)) {
      const late = this._lateCancelledQueries.get(qid);
      this._lateCancelledQueries.delete(qid);
      if (late.expiresAt > Date.now() && !d?.cancelled && !d?.error) {
        this._retainLateLogChunk(late, d);
      }
    }
  }

  _waitAsyncQuery(queryId, signal = null, meta = null) {
    if (signal?.cancelled) {
      this._registerLateCancelledQuery(queryId, meta);
      return Promise.resolve({ __cancelled: true, cancelled: true });
    }
    return new Promise((resolve, reject) => {
      let done = false;
      const cleanup = () => {
        clearTimeout(timer);
        if (offCancel) { offCancel(); offCancel = null; }
        this._pendingQueries.delete(queryId);
      };
      const timer = setTimeout(() => {
        if (done) return;
        done = true;
        cleanup();
        reject(new Error('SD query timed out'));
      }, ASYNC_QUERY_TIMEOUT_MS);
      let offCancel = signal?.onCancel
        ? signal.onCancel(() => {
          if (done) return;
          done = true;
          cleanup();
          this._registerLateCancelledQuery(queryId, meta);
          resolve({ __cancelled: true, cancelled: true });
        })
        : null;
      this._pendingQueries.set(queryId, {
        resolve: (val) => {
          if (done) return;
          done = true;
          resolve(val);
        },
        reject: (err) => {
          if (done) return;
          done = true;
          reject(err);
        },
        timer,
        offCancel,
      });
    });
  }

  async refreshAll() {
    if (this._disposed || !this.ws?.connected) return;
    const reqGen = this._attachGen;
    try {
      const r = await this.ws.call('usb_meter.status');
      if (this._disposed) return;
      if (r?.host && typeof r.host === 'object') this.host = { ...this.host, ...r.host };
      if (r?.sd && typeof r.sd === 'object') this.sdInfo = { ...this.sdInfo, ...r.sd };
      if (r?.log && typeof r.log === 'object') {
        this.sdInfo = {
          ...this.sdInfo,
          ...r.log,
          default_sps: Number(r.log.default_sps) || this.sdInfo.default_sps || 10,
          quota_mb: r.log.max_mb ?? r.log.quota_mb ?? this.sdInfo.quota_mb,
          max_mb: r.log.max_mb ?? r.log.quota_mb ?? this.sdInfo.max_mb,
          min_free_pct: r.log.min_free_pct ?? this.sdInfo.min_free_pct,
        };
      }
      if (Array.isArray(r?.drivers)) this.drivers = r.drivers;
      const list = Array.isArray(r?.meters) ? r.meters : [];
      const seen = new Set();
      for (const raw of list) {
        const devId = this._upsertMeter(raw, { silent: true, fromList: true });
        if (devId > 0) seen.add(devId);
      }
      for (const [devId, session] of [...this.meters.entries()]) {
        if (!seen.has(devId) && (session.attachedGen || 0) <= reqGen) {
          this._removeMeter(devId, 'gone', { silent: true });
        }
      }
      this._applyLogConfig();
      this._syncDynamicWindows();
      this._reconcileSubscriptions();
      this._backfillRetries.clear();
      this.viewportLoader?.clearCooldowns?.();
      this.emit('list');
      this.emit('resume');
      for (const [devId, session] of this.meters.entries()) {
        if (session.ringHoles?.length) this.pumpBackfill(devId);
      }
    } catch {
      // Coordinator may still be starting up
    }
    this.refreshSdLogs(false).catch(() => {});
  }

  _clearSdScanTimer() {
    if (this._sdScanTimer) {
      clearTimeout(this._sdScanTimer);
      this._sdScanTimer = null;
    }
  }

  async _fsListDir(path) {
    try {
      if (this.app?.peerFs?.list) return await this.app.peerFs.list(path);
      if (typeof btgwFs?.list === 'function' && typeof fetch === 'function') {
        return await btgwFs.list(path);
      }
    } catch {}
    return null;
  }

  async _listSdMeterLogsFallback(existingSessions) {
    const rootRes = await this._fsListDir('sd/meter_logs');
    const dirs = (rootRes?.ok && Array.isArray(rootRes.files))
      ? rootRes.files.filter((f) => f && f.dir && f.name)
      : [];
    if (!dirs.length) return [];

    const modelBySerial = new Map();
    for (const m of this.meters.values()) {
      if (m?.desc?.serial && m?.desc?.model) modelBySerial.set(m.desc.serial, m.desc.model);
    }
    for (const s of existingSessions) {
      if (s?.serial && s?.model) modelBySerial.set(s.serial, s.model);
    }

    const seen = new Set(existingSessions.map((s) => `${s.serial || ''}/${s.session_id}`));
    const extras = [];

    for (const d of dirs) {
      if (this._disposed) break;
      const serial = String(d.name);
      const subRes = await this._fsListDir(`sd/meter_logs/${serial}`);
      if (!subRes?.ok || !Array.isArray(subRes.files)) continue;
      const byId = new Map();
      for (const f of subRes.files) {
        if (!f || f.dir || !f.name) continue;
        const name = String(f.name);
        const dot = name.lastIndexOf('.');
        if (dot <= 0) continue;
        const sid = name.slice(0, dot);
        const ext = name.slice(dot + 1).toLowerCase();
        if (!['mlog', 'm100ms', 'm1s', 'm10s', 'm1m', 'mpd'].includes(ext)) continue;
        let rec = byId.get(sid);
        if (!rec) {
          rec = {
            session_id: sid,
            serial,
            model: modelBySerial.get(serial) || '',
            source: 'sd',
            active: false,
            has_pd: false,
            mlog_bytes: 0,
            mpd_bytes: 0,
            rollup_bytes: 0,
            tiers_mask: 0,
            samples: 0,
            t_start_us: 0,
            t_end_us: 0,
          };
          byId.set(sid, rec);
        }
        const sz = Number(f.size) || 0;
        if (ext === 'mlog') { rec.mlog_bytes = sz; rec.tiers_mask |= TIER_BITS.raw; }
        else if (ext === 'm100ms') { rec.rollup_bytes += sz; rec.tiers_mask |= TIER_BITS.t100ms; }
        else if (ext === 'm1s') { rec.rollup_bytes += sz; rec.tiers_mask |= TIER_BITS.t1s; }
        else if (ext === 'm10s') { rec.rollup_bytes += sz; rec.tiers_mask |= TIER_BITS.t10s; }
        else if (ext === 'm1m') { rec.rollup_bytes += sz; rec.tiers_mask |= TIER_BITS.t1m; }
        else if (ext === 'mpd') { rec.mpd_bytes = sz; rec.has_pd = sz > 0; }
      }
      for (const rec of byId.values()) {
        if (rec.mlog_bytes <= 0 && rec.rollup_bytes <= 0) continue;
        if (!rec.tiers_mask) rec.tiers_mask = TIER_BITS.raw;
        const key = `${rec.serial}/${rec.session_id}`;
        if (!seen.has(key)) {
          seen.add(key);
          extras.push(rec);
        }
      }
    }

    extras.sort((a, b) => (b.mlog_bytes - a.mlog_bytes) || String(b.session_id).localeCompare(String(a.session_id)));
    return extras;
  }

  async refreshSdLogs(refresh = false) {
    if (this._disposed || !this.ws?.connected) return;
    if (refresh) this._sdScanRetries = 0;
    this._clearSdScanTimer();
    try {
      const mapRow = (s) => {
        const rm = Number(s?.tiers_mask ?? s?.tiersMask ?? 0);
        return { ...s, tiers_mask: (Number.isFinite(rm) && rm > 0) ? (rm & 0x1f) : TIER_BITS.raw };
      };
      const r = await this.ws.call('usb_meter.log_sessions', refresh ? { refresh: true } : {});
      if (this._disposed) return;
      const mapped = (Array.isArray(r?.sessions) ? r.sessions : []).map(mapRow);
      const seenKeys = new Set(mapped.map((s) => `${s.serial || ''}/${s.session_id}`));
      let scanning = !!r?.scanning;
      let truncated = !!r?.truncated;
      let nextOffset = Number(r?.next_offset || 0);
      const meterRecs = Array.isArray(r?.meter_recordings) ? r.meter_recordings : [];

      // Paginate through all coordinator-cached sessions (each with hydrated Wh & length)
      for (let page = 0; page < 8 && truncated && nextOffset > 0 && !this._disposed && this.ws?.connected; page++) {
        const r2 = await this.ws.call('usb_meter.log_sessions', { offset: nextOffset });
        if (this._disposed || !r2) break;
        const more = (Array.isArray(r2.sessions) ? r2.sessions : []).map(mapRow);
        for (const row of more) {
          const k = `${row.serial || ''}/${row.session_id}`;
          if (!seenKeys.has(k)) {
            seenKeys.add(k);
            mapped.push(row);
          }
        }
        if (r2.scanning) scanning = true;
        truncated = !!r2.truncated;
        const next2 = Number(r2.next_offset || 0);
        if (!more.length || next2 <= nextOffset) break;
        nextOffset = next2;
      }

      this.sdLogs = {
        sessions: mapped,
        meter_recordings: meterRecs,
        scanning,
        truncated,
      };
      this._syncDynamicWindows();
      this.emit('logs');

      if (scanning && this._sdScanRetries < 15) {
        this._sdScanRetries++;
        this._sdScanTimer = setTimeout(() => {
          this._sdScanTimer = null;
          this.refreshSdLogs(false).catch(() => {});
        }, 600);
        this._sdScanTimer.unref?.();
      } else {
        this._sdScanRetries = 0;
        if (truncated || (!mapped.length && (this.sdInfo?.state === 'ok' || this.sdInfo?.state === 'mounted'))) {
          const extras = await this._listSdMeterLogsFallback(mapped);
          if (!this._disposed && extras.length) {
            this.sdLogs = {
              ...this.sdLogs,
              sessions: [...mapped, ...extras],
            };
            this._syncDynamicWindows();
            this.emit('logs');
          }
        }
      }
    } catch {}
  }

  _findMeter(devId, serial) {
    if (devId && this.meters.has(Number(devId))) return this.meters.get(Number(devId));
    if (serial) {
      for (const m of this.meters.values()) {
        if (m.desc.serial === serial) return m;
      }
    }
    return null;
  }

  _ensureHist(session) {
    if (!this._g || !this.histBudget) return null;
    const sessId = session.logSessionId || 'live';
    const serial = session.desc.serial || String(session.devId);
    if (session.hist && session.hist.session === sessId && session.hist.serial === serial) {
      if (!session.hist.t0Us && session.captureT0Us) session.hist.t0Us = session.captureT0Us;
      return session.hist;
    }
    if (session.hist) session.hist.dispose();
    session.hist = new this._g.HistStore({
      serial,
      session: sessId,
      t0Us: session.captureT0Us || 0,
      budget: this.histBudget,
    });
    // Eagerly hydrate IDB index so diskListed is ready before the user zooms
    session.hist.listDisk().catch(() => {});
    return session.hist;
  }

  _upsertMeter(raw, { silent = false, fromList = false } = {}) {
    const desc = normalizeMeter(raw);
    if (!desc.devId) return 0;
    const gen = fromList ? 0 : ++this._attachGen;
    let session = this.meters.get(desc.devId);
    if (!session) {
      const logSessionId = String(raw?.log_session_id || '');
      session = {
        id: `meter:${desc.devId}`,
        kind: 'meter',
        devId: desc.devId,
        desc,
        ring: new SampleRing(desc.channels, 4096),
        pdRing: new PdRing(),
        usbRing: new UsbRing(),
        ringHoles: [],
        hist: null,
        captureT0Us: desc.logTStartUs > 0 ? desc.logTStartUs : 0,
        lastLiveUs: 0,
        lastLivePerfMs: 0,
        haveAdcSeq: false,
        lastAdcSeq: 0,
        lastAdcUs: 0,
        dropWinStartMs: 0,
        dropWinCount: 0,
        adaptiveMaxSps: 0,
        statusPerfMs: nowPerfMs(),
        lastSampleWallMs: 0,
        streamStartedWallMs: desc.streaming ? Date.now() : 0,
        attachedGen: gen,
        logSessionId,
        tiersMask: desc.tiersMask,
        backlogBusy: false,
        backlogNote: '',
        initialBackfillDone: false,
        liveSeamSealed: false,
        pendingSps: 0,
        ratePendingUntil: 0,
        pushSeq: 0,
        stateSeq: 1,
      };
      this._ensureHist(session);
      session.usbRing.push({
        tUs: Date.now() * 1000,
        connect: true,
        bus: desc.hubAddr,
        addr: desc.hubPort,
        serial: desc.serial,
        model: desc.model,
      });
      this.meters.set(desc.devId, session);
      if (!this.selectedSourceId) this.selectedSourceId = session.id;
    } else {
      const chChanged = session.desc.channels.length !== desc.channels.length
        || session.desc.channels.some((c, i) => c.id !== desc.channels[i]?.id);
      if (session.pendingSps > 0) {
        if (desc.sps === session.pendingSps) {
          session.pendingSps = 0;
          session.ratePendingUntil = 0;
        } else if (Date.now() < session.ratePendingUntil) {
          desc.sps = session.pendingSps;
        } else {
          session.pendingSps = 0;
          session.ratePendingUntil = 0;
        }
      }
      const prevStreaming = session.desc.streaming;
      session.desc = desc;
      session.tiersMask = desc.tiersMask;
      if (!prevStreaming && desc.streaming) {
        session.streamStartedWallMs = Date.now();
      } else if (!desc.streaming) {
        session.streamStartedWallMs = 0;
      }
      session.stateSeq++;
      session.statusPerfMs = nowPerfMs();
      if (desc.logTStartUs > 0 && (!session.captureT0Us || desc.logTStartUs < session.captureT0Us)) {
        session.captureT0Us = desc.logTStartUs;
      }
      if (raw?.log_session_id && String(raw.log_session_id) !== session.logSessionId) {
        const nextSid = String(raw.log_session_id);
        const hadPrev = !!session.logSessionId;
        if (hadPrev) {
          this._resetForNewLogSession(session, nextSid, {
            preserveDesc: true,
            silent: true,
          });
        } else {
          session.logSessionId = nextSid;
          session.captureT0Us = desc.logTStartUs > 0 ? desc.logTStartUs : 0;
          session.initialBackfillDone = false;
          session.liveSeamSealed = false;
          this._ensureHist(session);
        }
      }
      if (chChanged) {
        session.ring = new SampleRing(desc.channels, 4096);
        session.ringHoles = [];
        session.captureT0Us = 0;
        session.haveAdcSeq = false;
        session.lastAdcSeq = 0;
        session.lastAdcUs = 0;
      }
    }

    const latestTs = Number(raw?.latest?.ts_us ?? raw?.latest?.tsUs ?? 0) || 0;
    if (latestTs > 0 && latestTs > session.lastLiveUs) {
      session.lastLiveUs = latestTs;
      session.lastLivePerfMs = nowPerfMs();
    }
    if (raw?.latest && Array.isArray(raw.latest.values) && session.ring.n === 0) {
      if (latestTs > 0) {
        if (!session.captureT0Us) session.captureT0Us = latestTs;
        session.ring.pushSample(latestTs, Number(raw.latest.seq || 0), raw.latest.values, desc.energyNwh, desc.chargeNah);
        session.lastLiveUs = latestTs;
        session.lastLivePerfMs = nowPerfMs();
        session.lastSampleWallMs = Date.now();
        session.pushSeq++;
      }
    }
    if (!silent) {
      this._applyLogConfig();
      this._syncDynamicWindows();
      this._reconcileSubscriptions();
      this.emit('meters');
    }
    return desc.devId;
  }

  _removeMeter(devId, reason = 0, { silent = false } = {}) {
    const session = this.meters.get(devId);
    if (!session) return;
    this.viewportLoader?.cancel(session.id);
    this._clearBackfillTimers(devId);
    session.hist?.dispose();
    this.meters.delete(devId);
    for (const [owner, lease] of [...this._leases.entries()]) {
      if (lease.devId === devId) this._leases.delete(owner);
    }
    if (this.selectedSourceId === `meter:${devId}`) {
      const next = this.allSources()[0];
      this.selectedSourceId = next ? next.id : '';
      this.selectedPd = -1;
      this.selectedUsb = -1;
    }
    if (!silent) {
      this._applyLogConfig();
      this._syncDynamicWindows();
      this._reconcileSubscriptions();
      this.emit('meters');
    }
    void reason;
  }

  // Called on explicit fresh START or when rotating to a new SD log session.
  clearSessionRings(devId) {
    const session = this.meters.get(Number(devId));
    if (!session) return;
    session.ring.clear();
    session.pdRing.clear();
    session.usbRing.clear();
    session.ringHoles = [];
    session.captureT0Us = 0;
    session.lastLiveUs = 0;
    session.lastLivePerfMs = 0;
    session.haveAdcSeq = false;
    session.lastAdcSeq = 0;
    session.lastAdcUs = 0;
    session.dropWinStartMs = 0;
    session.dropWinCount = 0;
    session.adaptiveMaxSps = 0;
    session.lastSampleWallMs = 0;
    session.streamStartedWallMs = Date.now();
    session.pushSeq++;
    this.selectedPd = -1;
    this.selectedUsb = -1;
    this.emit('samples');
  }

  _resetForNewLogSession(session, newSessionId = '', { preserveDesc = false, silent = false } = {}) {
    if (!session || session.kind !== 'meter') return;
    this.viewportLoader?.cancel(session.id);
    this._clearBackfillTimers(session.devId);
    this._cancelQueriesByKey(`viewport:${session.id}`, { cancelActive: true });
    this._cancelQueriesByKey(`backfill:${session.devId}`, { cancelActive: true });
    this._cancelQueriesByKey(`viewport-pd:${session.devId}`, { cancelActive: true });

    session.ring.clear();
    session.pdRing.clear();
    session.usbRing.clear();
    session.ringHoles = [];
    session.captureT0Us = preserveDesc && session.desc.logTStartUs > 0 ? session.desc.logTStartUs : 0;
    session.lastLiveUs = 0;
    session.lastLivePerfMs = 0;
    session.haveAdcSeq = false;
    session.lastAdcSeq = 0;
    session.lastAdcUs = 0;
    session.dropWinStartMs = 0;
    session.dropWinCount = 0;
    session.adaptiveMaxSps = 0;
    session.lastSampleWallMs = 0;
    session.initialBackfillDone = false;
    session.liveSeamSealed = false;
    session.backlogBusy = false;
    session.backlogNote = '';

    const sid = String(newSessionId || '');
    session.logSessionId = sid;
    session.desc.logSessionId = sid;
    if (!preserveDesc) {
      session.desc.energyNwh = 0;
      session.desc.chargeNah = 0;
      session.desc.logTStartUs = 0;
      session.desc.logTEndUs = 0;
      session.desc.logSamples = 0;
      session.desc.logBytes = 0;
    }

    if (session.hist) {
      session.hist.dispose();
      session.hist = null;
    }
    this._ensureHist(session);

    session.pushSeq++;
    session.stateSeq++;
    if (this.selectedSourceId === session.id) {
      this.selectedPd = -1;
      this.selectedUsb = -1;
      this.viewWindow = { fromUs: 0, toUs: 0 };
    }
    this.emit('session-reset');
    if (!silent) {
      this.emit('meters');
      this.emit('samples');
    }
  }

  _maybeEvictRing(session, incomingCount = 1) {
    const ring = session.ring;
    if (ring.n + incomingCount <= ring.maxCap) return;
    const k = Math.max(incomingCount, Math.min(EVICT_BATCH_MAX, ring.cap >> 3));
    if (this._g && this.logCfg.saveToDisk && session.hist && ring.n > k) {
      const chunk = this._g.chunkFromRing(ring, 0, k, session.captureT0Us || ring.timeAt(0), (this.logCfg.chMask & 0x3f) | CH_ENERGY);
      if (chunk.n > 0) {
        chunk.from = chunk.t[0];
        chunk.to = ring.timeAt(k);
        session.hist.toDisk(chunk);
      }
    }
    ring.dropOldest(k);
  }

  _gapThresholdUs(session) {
    let effSps = session.desc.sps > 0 ? session.desc.sps : 50;
    if (session.rateSwitchGraceUntil && Date.now() < session.rateSwitchGraceUntil && session.prevSps > 0) {
      effSps = Math.min(effSps, session.prevSps);
    }
    const periodUs = 1e6 / effSps;
    return Math.max(150_000, Math.min(RESUME_GAP_US, 10 * periodUs));
  }

  _pushRingHole(session, fromUs, toUs) {
    if (!(toUs > fromUs)) return false;
    const last = session.ringHoles[session.ringHoles.length - 1];
    if (last && fromUs <= last[1] && toUs >= last[0]) {
      if (fromUs < last[0]) last[0] = fromUs;
      if (toUs > last[1]) last[1] = toUs;
      return true;
    }
    session.ringHoles.push([fromUs, toUs]);
    return true;
  }

  _noteLiveSeqDrop(session) {
    if (!session || this.transport !== 'ws' || (session.desc?.sps || 0) < 100) return;
    const now = Date.now();
    if (!session.dropWinStartMs || (now - session.dropWinStartMs) > 5000) {
      session.dropWinStartMs = now;
      session.dropWinCount = 1;
      return;
    }
    session.dropWinCount++;
    if (session.dropWinCount >= 3) {
      session.dropWinStartMs = now;
      session.dropWinCount = 0;
      const curCap = session.adaptiveMaxSps || 1000;
      const nextCap = curCap > 200 ? 200 : (curCap > 50 ? 50 : 50);
      if (nextCap !== session.adaptiveMaxSps) {
        session.adaptiveMaxSps = nextCap;
        this._reconcileSubscriptions(true);
      }
    }
  }

  _recordGapIfNeeded(session, firstNewTsUs) {
    if (!session.ring.n || !firstNewTsUs) return false;
    const prevLast = session.ring.timeAt(session.ring.n - 1);
    const gap = firstNewTsUs - prevLast;
    if (gap > this._gapThresholdUs(session)) {
      return this._pushRingHole(session, prevLast, firstNewTsUs);
    }
    return false;
  }

  _recordBatchGaps(session, batch) {
    if (!Array.isArray(batch) || !batch.length) return false;
    let sawGap = this._recordGapIfNeeded(session, batch[0].tUs);
    const first = batch[0];
    const inRateGrace = !!(session.rateSwitchGraceUntil && Date.now() < session.rateSwitchGraceUntil);
    // Detect dropped WS frames via hardware/decimator seq discontinuities
    // (catches 20-200 ms dropped frames at 50-1000 SPS even below time threshold).
    if (!inRateGrace && session.haveAdcSeq && Number.isFinite(first.seq) && first.seq > session.lastAdcSeq + 1) {
      const missed = first.seq - session.lastAdcSeq - 1;
      if (missed >= 2 && missed < 100_000 && first.tUs > session.lastAdcUs) {
        this._pushRingHole(session, session.lastAdcUs, first.tUs);
        this._noteLiveSeqDrop(session);
        sawGap = true;
      }
    }
    const thresh = this._gapThresholdUs(session);
    for (let i = 1; i < batch.length; i++) {
      const prevT = batch[i - 1].tUs;
      const curT = batch[i].tUs;
      const prevSeq = batch[i - 1].seq;
      const curSeq = batch[i].seq;
      const seqGap = !inRateGrace && Number.isFinite(prevSeq) && Number.isFinite(curSeq)
        && curSeq > prevSeq + 1 && (curSeq - prevSeq - 1) >= 2 && (curSeq - prevSeq - 1) < 100_000;
      if ((curT - prevT > thresh) || (seqGap && curT > prevT)) {
        this._pushRingHole(session, prevT, curT);
        sawGap = true;
      }
    }
    const last = batch[batch.length - 1];
    if (Number.isFinite(last.seq)) {
      session.haveAdcSeq = true;
      session.lastAdcSeq = last.seq;
      session.lastAdcUs = last.tUs;
    }
    return sawGap;
  }

  _pruneRingHoles(session) {
    if (!session.ringHoles?.length) return;
    const ringStart = session.ring.n ? session.ring.timeAt(0) : Infinity;
    session.ringHoles = session.ringHoles.filter((h) => h[1] > ringStart);
  }

  _onReadout(d) {
    const session = this._findMeter(d?.dev_id ?? d?.devId, d?.serial);
    if (!session) return;
    const prevStreaming = session.desc.streaming;
    const prevSps = session.desc.sps;
    const prevPd = session.desc.pdOn;
    if (d.streaming !== undefined) {
      const nextStreaming = !!d.streaming;
      if (!prevStreaming && nextStreaming) session.streamStartedWallMs = Date.now();
      else if (!nextStreaming) session.streamStartedWallMs = 0;
      session.desc.streaming = nextStreaming;
    }
    if (d.sps !== undefined) {
      const nextSps = Number(d.sps);
      if (Number.isFinite(nextSps) && nextSps > 0) {
        if (session.pendingSps > 0) {
          if (nextSps === session.pendingSps) {
            session.pendingSps = 0;
            session.ratePendingUntil = 0;
            session.desc.sps = nextSps;
          } else if (Date.now() >= session.ratePendingUntil) {
            session.pendingSps = 0;
            session.ratePendingUntil = 0;
            session.desc.sps = nextSps;
          }
        } else {
          session.desc.sps = nextSps;
        }
      }
    }
    if (d.pd_on !== undefined) session.desc.pdOn = !!d.pd_on;
    if (d.energy_nwh !== undefined) session.desc.energyNwh = Number(d.energy_nwh) || 0;
    if (d.charge_nah !== undefined) session.desc.chargeNah = Number(d.charge_nah) || 0;
    if (d.live_drops !== undefined) session.desc.liveDrops = Number(d.live_drops) || 0;
    session.stateSeq++;

    let sawGap = false;
    let wasEmptyRing = false;
    if (Array.isArray(d.values) && d.ts_us) {
      const ts = Number(d.ts_us);
      if (!session.captureT0Us && ts > 0) session.captureT0Us = ts;
      if (ts > session.lastLiveUs) {
        wasEmptyRing = session.ring.n === 0;
        sawGap = this._recordGapIfNeeded(session, ts);
        this._maybeEvictRing(session, 1);
        session.ring.pushSample(ts, Number(d.seq || 0), d.values, session.desc.energyNwh, session.desc.chargeNah);
        session.lastLiveUs = ts;
        session.lastLivePerfMs = nowPerfMs();
        if (session.desc.recState === 'recording' && ts > session.desc.logTEndUs) {
          session.desc.logTEndUs = ts;
        }
        session.lastSampleWallMs = Date.now();
        session.pushSeq++;
      }
    }
    const stateChanged = (prevStreaming !== session.desc.streaming)
      || (prevSps !== session.desc.sps)
      || (prevPd !== session.desc.pdOn);
    if (wasEmptyRing && !session.liveSeamSealed) this._maybeSealLiveSeam(session);
    if (sawGap) this.pumpBackfill(session.devId);
    if (prevSps !== session.desc.sps) this._reconcileSubscriptions();
    if (stateChanged) this.emit('meters');
    this.emit('samples');
  }

  _onSamples(d) {
    const session = this._findMeter(d?.dev_id ?? d?.devId, d?.serial);
    if (!session) return;
    const batch = decodeSampleBatch(d, session.desc.channels);
    if (!batch.length) return;
    if (d.energy_nwh !== undefined) session.desc.energyNwh = Number(d.energy_nwh) || 0;
    if (d.charge_nah !== undefined) session.desc.chargeNah = Number(d.charge_nah) || 0;

    if (!session.captureT0Us && batch[0].tUs > 0) {
      session.captureT0Us = batch[0].tUs;
      if (session.hist && !session.hist.t0Us) session.hist.t0Us = batch[0].tUs;
    }

    const wasEmptyRing = session.ring.n === 0;
    const sawGap = this._recordBatchGaps(session, batch);
    this._maybeEvictRing(session, batch.length);
    session.ring.mergeSortedBatch(batch);
    const tailTs = batch[batch.length - 1].tUs;
    if (tailTs > session.lastLiveUs) {
      session.lastLiveUs = tailTs;
      session.lastLivePerfMs = nowPerfMs();
    }
    if (session.desc.recState === 'recording' && tailTs > session.desc.logTEndUs) {
      session.desc.logTEndUs = tailTs;
    }
    session.lastSampleWallMs = Date.now();
    session.pushSeq++;

    if (wasEmptyRing && !session.liveSeamSealed) {
      this._maybeSealLiveSeam(session);
    }
    if (sawGap) {
      this.pumpBackfill(session.devId);
      this.emit('gap');
    }
    this.emit('samples');
  }

  // Ensures zero blank gap at the history <-> live-stream seam when a tab loads
  // mid-stream and the first live sample arrives after status.log_t_end_us.
  _maybeSealLiveSeam(session) {
    if (!session || session.kind !== 'meter' || session.liveSeamSealed) return;
    if (!session.ring?.n || !this.isSessionLogged(session)) return;
    const ringStart = session.ring.timeAt(0);
    const logStart = session.desc?.logTStartUs || 0;
    if (!(logStart > 0 && ringStart > logStart)) return;
    session.liveSeamSealed = true;
    const vw = this.viewWindow;
    const hasView = !!(vw && vw.toUs > vw.fromUs);
    // Do not hijack the viewport if the user is paused looking at older off-seam history
    if (hasView && (ringStart < vw.fromUs || ringStart > vw.toUs + 5_000_000)) return;
    const spanUs = hasView ? (vw.toUs - vw.fromUs) : 10_000_000;
    const fromUs = hasView ? Math.max(logStart, vw.fromUs) : Math.max(logStart, ringStart - spanUs);
    const toUs = hasView ? Math.min(vw.toUs, ringStart) : ringStart;
    if (!(toUs > fromUs) || !this.viewportLoader) return;
    const active = this.viewportLoader.getActiveFetch(session.id);
    if (active && active.from <= fromUs && active.to >= toUs) return;
    this.requestViewport(session, fromUs, toUs, this._lastPlotPx || 600, { immediate: true });
  }

  _onPd(d) {
    const session = this._findMeter(d?.dev_id ?? d?.devId, d?.serial);
    if (!session) return;
    const rawList = Array.isArray(d?.events) ? d.events : [d];
    let added = 0;
    for (const item of rawList) {
      const ev = decodePdEvent(item);
      if (!ev) continue;
      if (!session.captureT0Us && ev.tUs > 0) session.captureT0Us = ev.tUs;
      session.pdRing.push(ev);
      added++;
    }
    if (added > 0) {
      session.pushSeq++;
      this.emit('pd');
    }
  }

  // --- Coverage bands, history provider, and newest-first hole backfill -----

  isLiveStale(session, nowMs = Date.now()) {
    if (!session || session.kind !== 'meter' || !session.desc.streaming || session.desc.isBootloader) {
      return false;
    }
    const staleAfterMs = Math.max(3500, Math.round(3500 / Math.max(0.5, session.desc.sps || 2)));
    const refMs = session.lastSampleWallMs || session.streamStartedWallMs;
    if (!refMs) return false;
    return (nowMs - refMs) > staleAfterMs;
  }

  isSessionLogged(session) {
    if (!session || session.kind !== 'meter') return false;
    return !!(this.ws?.connected && (this.sdInfo.state === 'ok' || this.sdInfo.state === 'mounted' || this.sdInfo.auto_log || session.logSessionId));
  }

  histChunksForSession(session, a, b, plotPx) {
    if (!this._g || !session || (session.kind !== 'meter' && session.kind !== 'sd') || !session.hist) {
      return { chunks: [], fallbackChunks: [], targetTier: 'raw', liveIsThrottled: false };
    }
    const store = session.hist;
    const pol = this.transportPolicyForSource(session);
    const availMask = this.effectiveTiersMask(session);
    const targetTier = this._g.chooseViewportTier(session, Math.max(1, b - a), plotPx || 600, availMask, pol);
    const liveIsThrottled = !!(
      session.kind === 'meter'
      && (pol.throttled || pol.fetchOnZoom)
      && targetTier === 'raw'
      && (session.desc?.sps || 0) > pol.maxSps
    );

    if (!store.diskListed) {
      store.listDisk().then(() => this.emit('backlog'));
    } else {
      const disk = store.diskWanted(targetTier, a, b);
      if (disk.length) {
        store.loadFromDisk(disk[disk.length - 1]).then(() => this.emit('backlog'));
      }
    }

    const chunks = store.query(targetTier, a, b);

    // Collect instant fallback chunks from other cached tiers (finest-coarser -> coarsest, then finer)
    const fallbackChunks = [];
    const tIdx = tierIndex(targetTier);
    for (let i = tIdx + 1; i < TIERS.length; i++) {
      const fb = store.query(TIERS[i], a, b);
      if (fb.length) fallbackChunks.push(...fb);
    }
    for (let i = tIdx - 1; i >= 0; i--) {
      const fb = store.query(TIERS[i], a, b);
      if (fb.length) fallbackChunks.push(...fb);
    }

    return { chunks, fallbackChunks, targetTier, liveIsThrottled };
  }

  bandsForSession(session, a, b, plotPx) {
    if (!this._g || !this.viewportLoader || !session || (session.kind !== 'meter' && session.kind !== 'sd')) return [];
    if (session.kind === 'meter') this._pruneRingHoles(session);
    const { chunks, fallbackChunks, targetTier } = this.histChunksForSession(session, a, b, plotPx);
    const ring = session.ring;
    const ringStart = (session.kind === 'meter' && ring.n) ? ring.timeAt(0) : Infinity;
    const logged = session.kind === 'sd' ? !!this.ws?.connected : this.isSessionLogged(session);
    const absent = session.hist ? (session.hist.absent.get(targetTier) || []) : [];
    const active = this.viewportLoader.getActiveFetch(session.id);
    const refiningSpans = (active && active.tier === targetTier && active.isRefining && active.spans.length)
      ? active.spans
      : [];
    const t0Us = session.captureT0Us || session.desc?.logTStartUs || session.meta?.t_start_us || 0;
    const tEndUs = session.kind === 'sd'
      ? (Number(session.meta?.t_end_us) || 0)
      : (session.desc?.recState && session.desc.recState !== 'recording' ? (Number(session.desc.logTEndUs) || 0) : 0);
    return this._g.coverageBands({
      a,
      b,
      t0Us,
      tEndUs,
      ringStart,
      ringHoles: session.ringHoles,
      logged,
      chunks,
      fallbackChunks,
      refiningSpans,
      absent,
      gapUs: this._g.holeUs(targetTier, TIER_BUCKET_US[targetTier] || 0, session.desc?.sps || 50),
      minUs: ((b - a) / Math.max(64, plotPx || 600)) * 2,
    });
  }

  requestViewport(source, a, b, plotPx = 600, opts = {}) {
    if (!this.viewportLoader || !source || !source.hist || !this.ws?.connected || this._disposed) {
      return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false });
    }
    if (source.kind === 'meter' && !this.isSessionLogged(source)) {
      return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false });
    }
    const effPx = plotPx || this._lastPlotPx || 600;
    if (b > a) this._cancelIrrelevantBackfill(source, a, b, effPx);
    const policy = this.transportPolicyForSource(source);
    return this.viewportLoader.request({
      source,
      a,
      b,
      plotPx: effPx,
      chMask: opts.chMask ?? 0,
      policy,
      highResEnabled: this.highResEnabled,
      allowedTiersMask: this.allowedTiersMask,
      immediate: !!opts.immediate,
      maxPagesOverride: opts.maxPages || 0,
    });
  }

  _fetchViewportPage(source, params, vpSignal) {
    if (vpSignal?.cancelled || this._disposed || !this.ws?.connected) {
      return Promise.resolve({ __cancelled: true, cancelled: true });
    }
    return this._enqueueQuery({
      supersedeKey: `viewport:${source.id}`,
      priority: 2,
      cancellable: true,
      cancelledValue: { __cancelled: true, cancelled: true },
      run: (qSignal) => {
        if (vpSignal?.cancelled || qSignal.cancelled) {
          return { __cancelled: true, cancelled: true };
        }
        const combined = this._makeQuerySignal();
        const offVp = vpSignal?.onCancel ? vpSignal.onCancel(() => combined.cancel()) : null;
        const offQ = qSignal.onCancel(() => combined.cancel());
        const meta = { source, store: source.hist, tier: params.tier || 'raw' };
        return Promise.resolve(this._callQueryPageWithRetry('log', params, combined, meta))
          .finally(() => {
            offVp?.();
            offQ?.();
          });
      },
    });
  }

  // --- Serialized, cancellable, transport-paced historical query queue ------

  _makeQuerySignal() {
    let listeners = [];
    const sig = {
      cancelled: false,
      _wake: null,
      onCancel(fn) {
        if (typeof fn !== 'function') return () => {};
        if (sig.cancelled) {
          try { fn(); } catch {}
          return () => {};
        }
        listeners.push(fn);
        return () => {
          const idx = listeners.indexOf(fn);
          if (idx >= 0) listeners.splice(idx, 1);
        };
      },
      cancel() {
        if (sig.cancelled) return;
        sig.cancelled = true;
        const wake = sig._wake;
        sig._wake = null;
        if (wake) {
          try { wake(); } catch {}
        }
        const fns = listeners.splice(0);
        for (const fn of fns) {
          try { fn(); } catch {}
        }
      },
    };
    return sig;
  }

  _sleep(ms, signal) {
    if (!ms || ms <= 0 || signal?.cancelled || this._disposed) return Promise.resolve();
    return new Promise((resolve) => {
      let off = null;
      const done = () => {
        clearTimeout(timer);
        if (off) { off(); off = null; }
        resolve();
      };
      const timer = setTimeout(done, ms);
      if (signal?.onCancel) off = signal.onCancel(done);
    });
  }

  _isRetryableQueryError(errOrRes) {
    const code = typeof errOrRes === 'object' && errOrRes ? String(errOrRes.code || '').toLowerCase() : '';
    if (code === 'peer_fwd_busy' || code === 'busy' || code === 'timeout' || code === 'ebusy' || code === 'etimedout') {
      return true;
    }
    const raw = typeof errOrRes === 'string'
      ? errOrRes
      : (errOrRes?.queryError ?? errOrRes?.error ?? errOrRes?.message ?? '');
    const msg = String(raw).toLowerCase();
    return msg.includes('busy') || msg.includes('timeout') || msg.includes('timed out') || msg.includes('ebusy') || msg.includes('etimedout');
  }

  _cancelQueriesByKey(supersedeKey, { cancelActive = true } = {}) {
    if (!supersedeKey) return;
    for (let i = this._queryQueue.length - 1; i >= 0; i--) {
      const queued = this._queryQueue[i];
      if (queued.supersedeKey === supersedeKey) {
        this._queryQueue.splice(i, 1);
        queued.signal.cancel();
        queued.resolve(queued.cancelledValue);
      }
    }
    if (cancelActive && this._activeQuery && this._activeQuery.supersedeKey === supersedeKey && this._activeQuery.cancellable) {
      this._activeQuery.signal.cancel();
    }
  }

  _cancelAllQueries() {
    if (this._activeQuery) {
      this._activeQuery.signal.cancel();
    }
    const queued = this._queryQueue.splice(0);
    for (const job of queued) {
      job.signal.cancel();
      job.resolve(job.cancelledValue);
    }
  }

  _enqueueQuery({ supersedeKey = '', priority = 1, cancellable = true, cancelledValue = 0, run }) {
    if (this._disposed) return Promise.resolve(cancelledValue);

    if (supersedeKey) {
      this._cancelQueriesByKey(supersedeKey, { cancelActive: true });
    }
    // Interactive viewport loads (priority >= 2) immediately preempt background raw backfill (priority 0)
    // and obsolete viewport-scoped PD queries ('viewport-pd:*').
    if (priority >= 2) {
      const shouldPreempt = (job) => job.cancellable
        && (job.priority === 0 || (typeof job.supersedeKey === 'string' && job.supersedeKey.startsWith('viewport-pd:')));
      for (let i = this._queryQueue.length - 1; i >= 0; i--) {
        const queued = this._queryQueue[i];
        if (shouldPreempt(queued)) {
          this._queryQueue.splice(i, 1);
          queued.signal.cancel();
          queued.resolve(queued.cancelledValue);
        }
      }
      if (this._activeQuery && shouldPreempt(this._activeQuery)) {
        this._activeQuery.signal.cancel();
      }
    }

    return new Promise((resolve, reject) => {
      const job = {
        id: ++this._querySeq,
        supersedeKey,
        priority,
        cancellable,
        cancelledValue,
        signal: this._makeQuerySignal(),
        run,
        resolve,
        reject,
      };
      let insertAt = this._queryQueue.length;
      for (let i = 0; i < this._queryQueue.length; i++) {
        if (this._queryQueue[i].priority < priority) {
          insertAt = i;
          break;
        }
      }
      this._queryQueue.splice(insertAt, 0, job);
      this._drainQueryQueue();
    });
  }

  _drainQueryQueue() {
    if (this._activeQuery || !this._queryQueue.length) return;
    const job = this._queryQueue.shift();
    if (job.signal.cancelled || this._disposed) {
      job.resolve(job.cancelledValue);
      this._drainQueryQueue();
      return;
    }
    this._activeQuery = job;
    Promise.resolve()
      .then(() => job.run(job.signal))
      .then((val) => job.resolve(val), (err) => job.reject(err))
      .finally(() => {
        if (this._activeQuery === job) this._activeQuery = null;
        this._drainQueryQueue();
      });
  }

  async _callQueryPageWithRetry(kind, params, signal, meta = null) {
    const backoffs = this._retryBackoffsMs || [250, 500, 1000];
    for (let attempt = 0; attempt <= backoffs.length; attempt++) {
      if (signal?.cancelled || this._disposed || !this.ws?.connected) {
        return { __cancelled: true, cancelled: true };
      }
      try {
        const res = kind === 'pd'
          ? await this._callPdQueryPage(params, signal)
          : await this._callLogQueryPage(params, signal, meta);
        if (res?.__cancelled || res?.cancelled === true || String(res?.error || '').toLowerCase() === 'cancelled') {
          return { __cancelled: true, cancelled: true };
        }
        if (res && !res.error) return res;
        const err = new Error(res?.error ? `SD query error (${res.error})` : 'SD query returned empty response');
        err.queryError = res?.error || 'empty';
        if (this._isRetryableQueryError(err) && attempt < backoffs.length && !signal?.cancelled && !this._disposed && this.ws?.connected) {
          await this._sleep(backoffs[attempt], signal);
          continue;
        }
        throw err;
      } catch (err) {
        if (signal?.cancelled) return { __cancelled: true, cancelled: true };
        if (this._isRetryableQueryError(err) && attempt < backoffs.length && !signal?.cancelled && !this._disposed && this.ws?.connected) {
          const isProxyBusy = String(err?.code || '').toLowerCase() === 'peer_fwd_busy';
          const delay = isProxyBusy ? Math.min(backoffs[attempt], 60 * (attempt + 1)) : backoffs[attempt];
          await this._sleep(delay, signal);
          continue;
        }
        throw err;
      }
    }
    return { __cancelled: true, cancelled: true };
  }

  async _execLogSlice(session, fromUs, toUs, opts = {}, signal = null) {
    if (!session || !this.ws?.connected) return 0;
    const lo = Math.max(0, Math.floor(fromUs));
    const hi = Math.max(lo + 1, Math.ceil(toUs));
    const pol = this.transportPolicyFor(session.devId);
    const maxPoints = Number(opts.maxPoints) > 0 ? Number(opts.maxPoints) : pol.targetPts;
    const maxPages = Number(opts.maxPages) > 0 ? Number(opts.maxPages) : pol.maxPages;
    const perPage = Math.max(18, Math.min(260, maxPoints));
    const reqTier = opts.tier || 'raw';
    const addToHist = opts.addToHist !== false;
    const showBusyStatus = !!opts.showBusyStatus;
    const store = addToHist ? this._ensureHist(session) : null;

    if (showBusyStatus) {
      session.backlogBusy = true;
      session.backlogNote = opts.note || 'Fetching backlog…';
      this.emit('backlog');
    }

    let totalAdded = 0;
    let hadError = false;
    let cancelled = false;
    let reachedEnd = false;
    const fetchedRaw = [];
    let actualRawTier = 'raw';

    try {
      let cursor = 0;
      for (let page = 0; page < maxPages; page++) {
        if (signal?.cancelled || this._disposed || !this.ws?.connected) {
          cancelled = true;
          break;
        }
        if (page > 0 && pol.queryDelayMs > 0) {
          await this._sleep(pol.queryDelayMs, signal);
          if (signal?.cancelled || this._disposed || !this.ws?.connected) {
            cancelled = true;
            break;
          }
        }
        const res = await this._callQueryPageWithRetry('log', {
          serial: session.desc.serial,
          session_id: session.logSessionId || '',
          tier: reqTier,
          t_start_us: lo,
          t_end_us: hi,
          target_points: perPage,
          max_points: perPage,
          ch_mask: opts.chMask ?? 0,
          max_frame: pol.maxFrame,
          supersede: opts.supersede !== undefined ? !!opts.supersede : true,
          client_id: opts.clientId || this.viewportLoader?.clientId || 'um',
          cursor,
        }, signal, store ? { source: session, store, tier: reqTier } : null);
        if (res?.__cancelled || res?.cancelled === true) {
          cancelled = true;
          break;
        }
        if (res?.error) {
          hadError = true;
          break;
        }
        if (Number(res.fmt) === 4) {
          const decoded = decodeRollupBatch(res, session.desc.channels);
          if (decoded && decoded.n > 0) {
            if (!session.captureT0Us && (decoded.t0Us || decoded.t[0])) {
              session.captureT0Us = decoded.t0Us || decoded.t[0];
            }
            if (store && this._g) {
              const chunk = this._g.chunkFromRollup(decoded, session.desc.channels, {
                from: page === 0 ? lo : decoded.t[0],
                to: res.done ? hi : (decoded.t[decoded.n - 1] + Math.max(1, decoded.bucketUs)),
                t0Us: session.captureT0Us || decoded.t0Us,
              });
              if (chunk) {
                store.add(chunk);
                this.emit('backlog');
              }
            }
            totalAdded += decoded.n;
          }
        } else {
          const batch = decodeSampleBatch(res, session.desc.channels);
          if (batch.length) {
            if (!session.captureT0Us) session.captureT0Us = batch[0].tUs;
            if (res.tier) actualRawTier = String(res.tier);
            totalAdded += batch.length;
            fetchedRaw.push(...batch);
          }
        }
        const nextCur = Number(res.cursor_next || 0);
        if (res.done || !nextCur || nextCur <= cursor) {
          reachedEnd = true;
          break;
        }
        if (totalAdded >= maxPoints) break;
        cursor = nextCur;
      }

      const liveTailRef = Math.max(
        session.ring?.n ? session.ring.timeAt(session.ring.n - 1) : 0,
        Number(session.lastLiveUs || 0),
        Number(session.desc?.logTEndUs || 0),
      );
      const isNearLive = liveTailRef > 0 && hi >= (liveTailRef - 8_000_000);
      const samplePeriodUs = Math.max(1_000, Math.round(1e6 / Math.max(1, Number(session.desc?.sps) || 50)));
      const seamSlackUs = 2 * samplePeriodUs;

      if (fetchedRaw.length > 0) {
        if (store && this._g) {
          fetchedRaw.sort((a, b) => a.tUs - b.tUs);
          const dataEnd = fetchedRaw[fetchedRaw.length - 1].tUs + 1;
          const nearLiveGap = isNearLive && (hi - dataEnd > seamSlackUs);
          const chunk = this._g.chunkFromBatch(fetchedRaw, session.desc.channels, {
            from: lo,
            to: (reachedEnd && !nearLiveGap) ? hi : dataEnd,
            t0Us: session.captureT0Us || fetchedRaw[0].tUs,
            tier: actualRawTier,
          });
          store.add(chunk);
          this.emit('backlog');
        }
      } else if (totalAdded === 0 && !hadError && !cancelled && reachedEnd && store && !isNearLive && !opts.noMarkAbsent) {
        // Only mark absent after a clean, non-errored, non-cancelled empty reply
        // well behind the live tail (never mark an active reconnect / SD-flush seam as permanent nodata).
        store.markAbsent(reqTier, lo, hi);
        this.emit('backlog');
      }

      if (showBusyStatus) {
        session.backlogNote = totalAdded > 0 ? `+${totalAdded} backlog pts` : '';
      }
      return totalAdded;
    } catch {
      hadError = true;
      if (showBusyStatus) session.backlogNote = '';
      return totalAdded;
    } finally {
      if (showBusyStatus) {
        session.backlogBusy = false;
        this.emit('backlog');
      }
    }
  }

  _clearBackfillTimers(devId = null) {
    if (devId != null) {
      const id = Number(devId);
      const t = this._backfillRetryTimers.get(id);
      if (t) {
        clearTimeout(t);
        this._backfillRetryTimers.delete(id);
      }
      this._backfillRetries.delete(id);
      return;
    }
    for (const t of this._backfillRetryTimers.values()) clearTimeout(t);
    this._backfillRetryTimers.clear();
    this._backfillRetries.clear();
  }

  _scheduleBackfillRetry(devId, delayMs) {
    const id = Number(devId);
    if (this._disposed || !this.ws?.connected || this._backfillRetryTimers.has(id)) return;
    const timer = setTimeout(() => {
      this._backfillRetryTimers.delete(id);
      if (!this._disposed && this.ws?.connected) this.pumpBackfill(id);
    }, delayMs);
    timer.unref?.();
    this._backfillRetryTimers.set(id, timer);
  }

  _relevantRawBackfillHoles(session) {
    if (!this._g || !session?.ringHoles?.length) return [];
    this._pruneRingHoles(session);
    if (!session.ringHoles.length) return [];
    const mask = this.effectiveTiersMask(session);
    if (!(mask & TIER_BIT.raw)) return [];
    const vw = this.viewWindow;
    if (vw && vw.toUs > vw.fromUs) {
      const pol = this.transportPolicyForSource(session);
      const targetTier = this._g.chooseViewportTier(session, Math.max(1, vw.toUs - vw.fromUs), this._lastPlotPx || 600, mask, pol);
      // When zoomed out beyond raw detail, ViewportLoader loads the appropriate coarse tier across ringHoles.
      if (targetTier !== 'raw') return [];
      return session.ringHoles.filter((h) => h[0] < vw.toUs && h[1] > vw.fromUs);
    }
    return session.ringHoles;
  }

  _hasUncoveredRingHole(session) {
    if (!this._g) return false;
    const holes = this._relevantRawBackfillHoles(session);
    if (!holes.length) return false;
    const store = session.hist;
    const covered = store ? store.covered('raw') : [];
    const step = 1e6 / (session.desc.sps > 0 ? session.desc.sps : 50);
    for (let i = holes.length - 1; i >= 0; i--) {
      const hole = holes[i];
      if (this._g.nextRequest(hole[0], hole[1], covered, step, 1)) return true;
    }
    return false;
  }

  // Auto-backfill ringHoles newest-first from board SD history via serialized query queue.
  // Zoom-aware: only fetches 'raw' when raw detail is actually relevant to the current viewport.
  pumpBackfill(devId) {
    if (!this._g || !this.viewportLoader) return Promise.resolve(0);
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected || this._backfillActive.has(id)) return Promise.resolve(0);
    if (!this.isSessionLogged(session)) return Promise.resolve(0);
    const initialHoles = this._relevantRawBackfillHoles(session);
    if (!initialHoles.length) return Promise.resolve(0);
    const pendingTimer = this._backfillRetryTimers.get(id);
    if (pendingTimer) {
      clearTimeout(pendingTimer);
      this._backfillRetryTimers.delete(id);
    }

    this._backfillActive.add(id);
    return this._enqueueQuery({
      supersedeKey: `backfill:${id}`,
      priority: 0,
      cancellable: true,
      cancelledValue: 0,
      run: async (signal) => {
        let filled = 0;
        let madeProgress = false;
        let wasCancelled = false;
        try {
          const cur = this.meters.get(id);
          if (!cur || !this.ws?.connected) return 0;
          const store = this._ensureHist(cur);
          const covBefore = store.covered('raw').reduce((sum, iv) => sum + (iv[1] - iv[0]), 0);
          const pol = this.transportPolicyFor(id);
          const step = 1e6 / (cur.desc.sps > 0 ? cur.desc.sps : 50);
          const holes = this._relevantRawBackfillHoles(cur);
          // Newest-first so the gap nearest "now" fills first
          for (let i = holes.length - 1; i >= 0; i--) {
            if (signal.cancelled || this._disposed || !this.ws?.connected) {
              wasCancelled = true;
              break;
            }
            const hole = holes[i];
            const req = this._g.nextRequest(hole[0], hole[1], store.covered('raw'), step, pol.detailPts);
            if (!req) continue;
            const added = await this._execLogSlice(cur, req.from, req.to, {
              maxPoints: pol.detailPts,
              maxPages: pol.maxPages,
              mergeToRing: false,
              addToHist: true,
              showBusyStatus: false,
              noMarkAbsent: false,
              supersede: false,
              clientId: `${this.viewportLoader.clientId}-bf`,
            }, signal);
            filled += added;
            if (signal.cancelled) {
              wasCancelled = true;
              break;
            }
          }
          const covAfter = store.covered('raw').reduce((sum, iv) => sum + (iv[1] - iv[0]), 0);
          madeProgress = filled > 0 || covAfter > covBefore;
          return filled;
        } finally {
          this._backfillActive.delete(id);
          const cur = this.meters.get(id);
          if (cur && !this._disposed && this.ws?.connected && this._hasUncoveredRingHole(cur)) {
            if (madeProgress) {
              this._backfillRetries.set(id, 0);
              this._scheduleBackfillRetry(id, 120);
            } else if (wasCancelled) {
              this._scheduleBackfillRetry(id, 400);
            } else {
              const retries = (this._backfillRetries.get(id) || 0) + 1;
              if (retries <= 5) {
                this._backfillRetries.set(id, retries);
                const backoffs = [500, 1000, 1500, 2500, 4000];
                this._scheduleBackfillRetry(id, backoffs[retries - 1] || 2000);
              }
            }
          } else {
            this._backfillRetries.delete(id);
          }
        }
      },
    });
  }

  fetchHistorySlice(devId, fromUs, toUs, maxPoints = null, opts = {}) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected) return Promise.resolve(0);
    return this._enqueueQuery({
      supersedeKey: opts.supersedeKey ?? `hist:${id}`,
      priority: opts.priority ?? 1,
      cancellable: opts.cancellable !== false,
      cancelledValue: 0,
      run: (signal) => {
        const cur = this.meters.get(id);
        if (!cur) return 0;
        return this._execLogSlice(cur, fromUs, toUs, {
          maxPoints,
          maxPages: opts.maxPages,
          mergeToRing: false,
          addToHist: true,
          showBusyStatus: false,
        }, signal);
      },
    });
  }

  // --- Seamless sync/async backlog stitching (usb_meter.log_query / pd_query) -

  async _callLogQueryPage(params, signal = null, meta = null) {
    if (signal?.cancelled) return { __cancelled: true, cancelled: true };
    const canPreemptRpc = !!(signal?.onCancel && (this.transport === 'ws' || this.transport === 'peer_fwd'));
    const rpcPromise = this.ws.call('usb_meter.log_query', params);
    let r;
    if (canPreemptRpc) {
      let detached = false;
      r = await new Promise((resolve, reject) => {
        let settled = false;
        const off = signal.onCancel(() => {
          if (settled) return;
          settled = true;
          detached = true;
          resolve({ __cancelled: true, cancelled: true });
        });
        rpcPromise.then((res) => {
          off();
          if (detached) {
            if (res?.pending && res.query_id) {
              this._registerLateCancelledQuery(Number(res.query_id), meta);
            } else if (res && !res.error && !res.cancelled) {
              this._retainLateLogChunk(meta, res);
            }
            return;
          }
          if (!settled) {
            settled = true;
            resolve(res);
          }
        }, (err) => {
          off();
          if (detached || settled) return;
          settled = true;
          reject(err);
        });
      });
      if (detached) return r;
    } else {
      r = await rpcPromise;
      if (signal?.cancelled) {
        if (r?.pending && r.query_id) {
          this._registerLateCancelledQuery(Number(r.query_id), meta);
        } else if (r && !r.error && !r.cancelled) {
          this._retainLateLogChunk(meta, r);
        }
        return { __cancelled: true, cancelled: true };
      }
    }
    if (r?.pending && r.query_id) {
      return this._waitAsyncQuery(Number(r.query_id), signal, meta);
    }
    return r;
  }

  async _callPdQueryPage(params, signal = null) {
    if (signal?.cancelled) return { __cancelled: true, cancelled: true };
    const canPreemptRpc = !!(signal?.onCancel && (this.transport === 'ws' || this.transport === 'peer_fwd'));
    const rpcPromise = this.ws.call('usb_meter.pd_query', params);
    let r;
    if (canPreemptRpc) {
      let detached = false;
      r = await new Promise((resolve, reject) => {
        let settled = false;
        const off = signal.onCancel(() => {
          if (settled) return;
          settled = true;
          detached = true;
          resolve({ __cancelled: true, cancelled: true });
        });
        rpcPromise.then((res) => {
          off();
          if (detached || settled) return;
          settled = true;
          resolve(res);
        }, (err) => {
          off();
          if (detached || settled) return;
          settled = true;
          reject(err);
        });
      });
      if (detached) return r;
    } else {
      r = await rpcPromise;
      if (signal?.cancelled) return { __cancelled: true, cancelled: true };
    }
    if (r?.pending && r.query_id) {
      return this._waitAsyncQuery(Number(r.query_id), signal, null);
    }
    return r;
  }

  queryBacklog(devId, fromUs, toUs, maxPointsOrOpts = null) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected) return Promise.resolve(0);
    const opts = (maxPointsOrOpts && typeof maxPointsOrOpts === 'object')
      ? maxPointsOrOpts
      : { maxPoints: maxPointsOrOpts };
    const supersedeKey = opts.supersedeKey !== undefined ? opts.supersedeKey : `backlog:${id}`;
    return this._enqueueQuery({
      supersedeKey,
      priority: opts.priority ?? 1,
      cancellable: opts.cancellable !== false,
      cancelledValue: 0,
      run: (signal) => {
        const cur = this.meters.get(id);
        if (!cur) return 0;
        return this._execLogSlice(cur, fromUs, toUs, {
          tier: opts.tier || 'raw',
          chMask: opts.chMask ?? 0,
          maxPoints: opts.maxPoints,
          maxPages: opts.maxPages,
          addToHist: true,
          showBusyStatus: true,
          note: opts.note,
        }, signal);
      },
    });
  }

  // Fetch a single viewport-scoped preview (no background trickle-detail or trickle-older dumping).
  async queryBacklogPreview(devId, fromUs, toUs) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected) return 0;
    const pol = this.transportPolicyFor(id);
    const previewPts = Math.max(18, Math.min(54, pol.previewPts));
    const previewPages = Math.max(1, Math.min(2, pol.maxPages));

    return this.queryBacklog(id, fromUs, toUs, {
      maxPoints: previewPts,
      maxPages: previewPages,
      supersedeKey: `preview:${id}`,
      priority: 2,
      note: 'Loading preview…',
    });
  }

  queryPdBacklog(devId, fromUs, toUs, maxPagesOrOpts = null) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected) return Promise.resolve(0);
    const opts = (maxPagesOrOpts && typeof maxPagesOrOpts === 'object')
      ? maxPagesOrOpts
      : { maxPages: maxPagesOrOpts };
    const supersedeKey = opts.supersedeKey !== undefined ? opts.supersedeKey : `pd-backlog:${id}`;
    return this._enqueueQuery({
      supersedeKey,
      priority: opts.priority ?? 1,
      cancellable: opts.cancellable !== false,
      cancelledValue: 0,
      run: async (signal) => {
        const cur = this.meters.get(id);
        if (!cur || !this.ws?.connected) return 0;
        const pol = this.transportPolicyFor(id);
        const effMaxPages = Number(opts.maxPages) > 0
          ? Math.min(Number(opts.maxPages), Math.max(pol.maxPages, 24))
          : pol.maxPages;
        let totalAdded = 0;
        try {
          let cursor = 0;
          for (let page = 0; page < effMaxPages; page++) {
            if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            if (page > 0 && pol.queryDelayMs > 0) {
              await this._sleep(pol.queryDelayMs, signal);
              if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            }
            const res = await this._callQueryPageWithRetry('pd', {
              serial: cur.desc.serial,
              session_id: cur.logSessionId || '',
              t_start_us: Math.max(0, Math.floor(fromUs)),
              t_end_us: Math.max(0, Math.ceil(toUs)),
              max_events: 10,
              cursor,
            }, signal);
            if (res?.__cancelled || res?.error) break;
            const decoded = (Array.isArray(res?.events) ? res.events : []).map(decodePdEvent).filter(Boolean);
            if (decoded.length) {
              totalAdded += cur.pdRing.mergeEvents(decoded);
              cur.pushSeq++;
              this.emit('pd');
            }
            const nextCur = Number(res.cursor_next || 0);
            if (res.done || !nextCur || nextCur <= cursor) break;
            cursor = nextCur;
          }
          return totalAdded;
        } catch {
          return totalAdded;
        }
      },
    });
  }

  // Lazy SD session opener: constructs a HistStore-backed SD session immediately
  // from sdEntry metadata (t_start_us, t_end_us, tiers_mask) and issues a single
  // overview request through ViewportLoader instead of 24+32 sequential pages.
  async openSdSession(sdEntry) {
    if (!sdEntry?.session_id) return null;
    const id = `sd:${sdEntry.serial || ''}/${sdEntry.session_id}`;
    if (this.offlineSessions.has(id)) {
      const existing = this.offlineSessions.get(id);
      this.selectSource(id);
      return existing;
    }

    const channels = defaultChannels({ cc: true, dpdm: true });
    const tStartUs = Number(sdEntry.t_start_us ?? sdEntry.tStartUs ?? 0) || 0;
    const tEndUs = Number(sdEntry.t_end_us ?? sdEntry.tEndUs ?? 0)
      || (tStartUs > 0 && sdEntry.dur_us ? tStartUs + Number(sdEntry.dur_us) : 0);
    const rawMask = Number(sdEntry.tiers_mask ?? sdEntry.tiersMask ?? 0);
    const tiersMask = (Number.isFinite(rawMask) && rawMask > 0) ? (rawMask & 0x1f) : TIER_BITS.raw;

    if (!this._g && this._graphLoader) {
      await this.ensureGraphBundle();
    }
    const hist = (this._g && this.histBudget)
      ? new this._g.HistStore({
        serial: sdEntry.serial || '',
        session: String(sdEntry.session_id),
        t0Us: tStartUs,
        budget: this.histBudget,
      })
      : null;
    hist?.listDisk().catch(() => {});

    const session = {
      id,
      kind: 'sd',
      sessionId: sdEntry.session_id,
      logSessionId: sdEntry.session_id,
      serial: sdEntry.serial || '',
      tiersMask,
      name: `${sdEntry.model || sdEntry.serial || 'SD'} · ${sdEntry.session_id}`,
      desc: normalizeMeter({
        dev_id: 0,
        model: sdEntry.model || 'SD Log',
        serial: sdEntry.serial || '',
        channels,
        caps: { pd: !!sdEntry.has_pd, cc: true, dpdm: true },
        tiers_mask: tiersMask,
        log_t_start_us: tStartUs,
        log_t_end_us: tEndUs,
        online: false,
      }),
      ring: new SampleRing(channels, 16),
      pdRing: new PdRing(512),
      usbRing: new UsbRing(16),
      ringHoles: [],
      hist,
      captureT0Us: tStartUs,
      meta: { ...sdEntry, t_start_us: tStartUs, t_end_us: tEndUs, tiers_mask: tiersMask },
      backlogBusy: false,
      backlogNote: '',
      pushSeq: 1,
      stateSeq: 1,
    };

    this.offlineSessions.set(id, session);
    this.selectSource(id);
    this._syncDynamicWindows();
    this.emit('offline');

    // Issue ONE lazy overview request via ViewportLoader (non-blocking).
    // When bounds were unknown (!(tEndUs > tStartUs)), pass (0, 0) to probe
    // the file's true start/end timestamps so the graph can fit the full span.
    if (this.ws?.connected) {
      const probeA = tEndUs > tStartUs ? tStartUs : 0;
      const probeB = tEndUs > tStartUs ? tEndUs : 0;
      this.requestViewport(session, probeA, probeB, this._lastPlotPx || 600, {
        immediate: true,
        maxPages: 1,
      }).then(() => {
        if (this._disposed) return;
        if (session.meta?.t_end_us > session.meta?.t_start_us && !session._boundsNotified) {
          session._boundsNotified = true;
          this.emit('sd-bounds');
        }
      }).catch(() => {});
    }

    return session;
  }

  querySdPdBacklog(session, fromUs, toUs, opts = {}) {
    if (!session || session.kind !== 'sd' || !this.ws?.connected) return Promise.resolve(0);
    const supersedeKey = opts.supersedeKey !== undefined ? opts.supersedeKey : `viewport-pd:${session.id}`;
    return this._enqueueQuery({
      supersedeKey,
      priority: opts.priority ?? 1,
      cancellable: opts.cancellable !== false,
      cancelledValue: 0,
      run: async (signal) => {
        if (!this.offlineSessions.has(session.id) || !this.ws?.connected) return 0;
        const pol = this.transportPolicyForSource(session);
        const effMaxPages = Number(opts.maxPages) > 0
          ? Math.min(Number(opts.maxPages), Math.max(pol.maxPages, 24))
          : pol.maxPages;
        let totalAdded = 0;
        try {
          let cursor = 0;
          for (let page = 0; page < effMaxPages; page++) {
            if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            if (page > 0 && pol.queryDelayMs > 0) {
              await this._sleep(pol.queryDelayMs, signal);
              if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            }
            const res = await this._callQueryPageWithRetry('pd', {
              serial: session.desc.serial || session.serial || '',
              session_id: session.logSessionId || session.sessionId || '',
              source: session.meta?.source || 'sd',
              t_start_us: Math.max(0, Math.floor(fromUs)),
              t_end_us: Math.max(0, Math.ceil(toUs)),
              max_events: 10,
              cursor,
            }, signal);
            if (res?.__cancelled || res?.error) break;
            const decoded = (Array.isArray(res?.events) ? res.events : []).map(decodePdEvent).filter(Boolean);
            if (decoded.length) {
              totalAdded += session.pdRing.mergeEvents(decoded);
              session.pushSeq++;
              this.emit('pd');
            }
            const nextCur = Number(res.cursor_next || 0);
            if (res.done || !nextCur || nextCur <= cursor) break;
            cursor = nextCur;
          }
          return totalAdded;
        } catch {
          return totalAdded;
        }
      },
    });
  }

  addOfflineCapture({ id, name, ring, channels, pd, meta = {} }) {
    const key = id || `offline:${name || Date.now()}`;
    const chs = channels || ring?.channels || defaultChannels({ cc: true, dpdm: true });
    const t0 = ring && ring.n > 0 ? ring.timeAt(0) : (pd && pd.n > 0 ? pd.timeAt(0) : 0);
    const session = {
      id: key,
      kind: 'offline',
      name: name || meta.name || 'Capture',
      desc: normalizeMeter({
        dev_id: 0,
        model: meta.model || 'Offline Capture',
        serial: meta.serial || '',
        channels: chs,
        caps: { pd: !!(pd && pd.n > 0), cc: true, dpdm: true },
        online: false,
      }),
      ring: ring || new SampleRing(chs, 16),
      pdRing: pd || new PdRing(64),
      usbRing: new UsbRing(16),
      ringHoles: [],
      hist: null,
      captureT0Us: t0,
      meta,
      pushSeq: 1,
      stateSeq: 1,
    };
    this.offlineSessions.set(key, session);
    this.selectSource(key);
    this._syncDynamicWindows();
    this.emit('offline');
    return session;
  }

  removeOfflineSession(id) {
    const existing = this.offlineSessions.get(id);
    if (!existing) return;
    this.viewportLoader?.cancel(id);
    existing.hist?.dispose();
    this.offlineSessions.delete(id);
    if (this.selectedSourceId === id) {
      const next = this.allSources()[0];
      this.selectedSourceId = next ? next.id : '';
    }
    this._syncDynamicWindows();
    this.emit('offline');
  }

  // --- Source selection & cursor sync ---------------------------------------

  allSources() {
    const out = [];
    for (const s of this.meters.values()) out.push(s);
    for (const s of this.offlineSessions.values()) out.push(s);
    return out;
  }

  getSource(id = this.selectedSourceId) {
    if (!id) return this.allSources()[0] || null;
    if (id.startsWith('meter:')) {
      const m = this.meters.get(Number(id.slice(6)));
      if (m) return m;
    }
    if (this.offlineSessions.has(id)) return this.offlineSessions.get(id);
    return this.allSources()[0] || null;
  }

  selectSource(id) {
    if (this.selectedSourceId === id) return;
    this.selectedSourceId = id;
    this.selectedPd = -1;
    this.selectedUsb = -1;
    this.emit('selection');
  }

  setEventSelection(selectedPd, selectedUsb) {
    this.selectedPd = selectedPd;
    this.selectedUsb = selectedUsb;
    this.emit('event-selection');
  }

  // --- Control RPC helpers matching usb_meter_app.c -------------------------

  control(devId, cmd, extra = {}) {
    const m = this.meters.get(Number(devId));
    const serial = m?.desc?.serial || '';
    if (cmd === 'start' && m && !m.desc.streaming) {
      // Explicit fresh START on an idle meter clears its rings
      this.clearSessionRings(devId);
    }
    if (cmd === 'usb_reset') {
      return this.ws.call('usb_meter.reset', { serial, handle: m?.desc?.usbHandle || 0 });
    }
    let setPendingSps = false;
    if ((cmd === 'set_rate' || cmd === 'start') && m) {
      const reqSps = Number(extra?.sps);
      if (Number.isFinite(reqSps) && reqSps > 0) {
        m.prevSps = m.desc.sps || reqSps;
        m.rateSwitchGraceUntil = Date.now() + 2500;
        m.haveAdcSeq = false;
        m.adaptiveMaxSps = 0;
        m.dropWinCount = 0;
        m.desc.sps = reqSps;
        m.pendingSps = reqSps;
        m.ratePendingUntil = Date.now() + 3000;
        m.stateSeq++;
        setPendingSps = true;
        this._reconcileSubscriptions();
        this.emit('meters');
      }
    }
    const mapped = cmd === 'set_rate' ? 'rate'
      : cmd === 'pd_enable' ? 'pd'
      : cmd === 'read_regs' ? 'regs'
      : cmd;
    const p = this.ws.call('usb_meter.control', { serial, dev_id: Number(devId), cmd: mapped, ...extra });
    if (setPendingSps && p && typeof p.catch === 'function') {
      return p.catch((err) => {
        if (m.pendingSps === Number(extra?.sps)) {
          m.pendingSps = 0;
          m.ratePendingUntil = 0;
        }
        throw err;
      });
    }
    return p;
  }

  setVbus(on) {
    return this.ws.call('usb_meter.vbus', { on: !!on });
  }

  logConfig(cfg) {
    return this.ws.call('usb_meter.log_config', cfg);
  }

  async logControl(devId, action) {
    const m = this.meters.get(Number(devId));
    const serial = m?.desc?.serial || '';
    const prevSid = m?.logSessionId || '';
    const prevState = String(m?.desc?.recState || '').toLowerCase();

    const callAct = async (act) => {
      const res = await this.ws.call('usb_meter.log_control', { serial, dev_id: Number(devId) || 0, action: act });
      if (res && typeof res === 'object' && res.error) {
        const err = new Error(res.message || res.error);
        err.code = String(res.error);
        throw err;
      }
      return res;
    };

    let r;
    try {
      r = await callAct(action);
    } catch (err) {
      // Backwards-compatibility fallback if talking to older firmware without `restart`
      if (action === 'restart' && (err?.code === 'bad_action' || String(err?.message || '').includes('bad_action'))) {
        if (prevState && prevState !== 'stopped') {
          await callAct('stop');
        }
        for (let attempt = 0; attempt < 8; attempt++) {
          try {
            r = await callAct('start');
            break;
          } catch (startErr) {
            if (attempt < 7 && (startErr?.code === 'busy' || String(startErr?.message || '').toLowerCase().includes('busy'))) {
              await new Promise((res) => setTimeout(res, 180));
              continue;
            }
            throw startErr;
          }
        }
      } else {
        throw err;
      }
    }

    if (m && r && typeof r === 'object') {
      const nextSid = r.session_id ? String(r.session_id) : prevSid;
      const startedFresh = Boolean(
        r.new_session
        || r.pending_restart
        || action === 'restart'
        || (nextSid && nextSid !== prevSid)
        || (prevState === 'stopped' && (action === 'start' || action === 'resume')),
      );
      if (r.rec_state) m.desc.recState = String(r.rec_state);
      if (startedFresh) {
        this._resetForNewLogSession(m, nextSid, { preserveDesc: false, silent: true });
      } else if (nextSid) {
        m.desc.logSessionId = nextSid;
        m.logSessionId = nextSid;
      }
      if (r.energy_nwh !== undefined) m.desc.energyNwh = Number(r.energy_nwh) || 0;
      if (r.charge_nah !== undefined) m.desc.chargeNah = Number(r.charge_nah) || 0;
      m.stateSeq++;
      this.emit('meters');
      if (startedFresh) this.emit('samples');
      if (r.pending_restart) {
        const t = setTimeout(() => {
          if (!this._disposed && this.ws?.connected) this.refreshAll();
        }, 250);
        t.unref?.();
      }
    }
    this.refreshAll();
    return r;
  }

  async logRename(serial, sessionId, newName) {
    const r = await this.ws.call('usb_meter.log_rename', {
      serial: String(serial || ''),
      session_id: String(sessionId || ''),
      new_name: String(newName || ''),
    });
    if (r && typeof r === 'object' && r.error) {
      const err = new Error(r.message || r.error);
      err.code = String(r.error);
      throw err;
    }
    const nextSid = String(r?.session_id || newName || '').trim();
    if (nextSid && nextSid !== sessionId) {
      if (Array.isArray(this.sdLogs?.sessions)) {
        this.sdLogs = {
          ...this.sdLogs,
          sessions: this.sdLogs.sessions.map((s) => (
            (s.serial || '') === (serial || '') && s.session_id === sessionId
              ? { ...s, session_id: nextSid }
              : s
          )),
        };
      }
      const oldId = `sd:${serial || ''}/${sessionId}`;
      const newId = `sd:${serial || ''}/${nextSid}`;
      const opened = this.offlineSessions.get(oldId);
      if (opened) {
        this.offlineSessions.delete(oldId);
        opened.id = newId;
        opened.sessionId = nextSid;
        opened.logSessionId = nextSid;
        opened.name = `${opened.meta?.model || opened.serial || 'SD'} · ${nextSid}`;
        if (opened.meta) opened.meta = { ...opened.meta, session_id: nextSid };
        if (opened.desc) opened.desc.logSessionId = nextSid;
        this.offlineSessions.set(newId, opened);
        if (this.selectedSourceId === oldId) this.selectedSourceId = newId;
        this.emit('offline');
      }
      this.emit('logs');
    }
    this.refreshSdLogs(false).catch(() => {});
    return r;
  }

  logDelete(serial, sessionId, source = 'sd') {
    return this.ws.call('usb_meter.log_delete', { serial, session_id: sessionId, source });
  }

  // --- Board filesystem helpers (HTTP / BLE SMP / Serial SMP / Peer / WS RPC)

  async fsReadText(path) {
    try {
      if (this.app?.peerFs?.readText) return await this.app.peerFs.readText(path);
      if (typeof btgwFs.readText === 'function') {
        const r = await btgwFs.readText(path);
        if (r && (r.ok || r.status === 404)) return r;
      }
    } catch {}
    if (this.ws?.connected) {
      try {
        const r = await this.ws.call('fs.read', { path });
        if (r && typeof r.text === 'string') return { ok: true, text: r.text };
        if (r && typeof r.data === 'string') return { ok: true, text: r.data };
      } catch {}
    }
    return { ok: false, error: 'not found', status: 404 };
  }

  async fsWriteBytes(path, data) {
    if (this.app?.peerFs?.write) return this.app.peerFs.write(path, data);
    if (typeof btgwFs.writeBytes === 'function') return btgwFs.writeBytes(path, data);
    if (typeof btgwFs.write === 'function') {
      const r = await btgwFs.write(path, data);
      if (r && r.ok) return r;
      if (r && !r.offline) return r;
    }
    if (this.ws?.connected && typeof data === 'string') {
      try {
        await this.ws.call('fs.write', { path, data });
        return { ok: true };
      } catch (e) {
        return { ok: false, error: e?.message || 'fs.write failed' };
      }
    }
    return { ok: false, error: 'filesystem unavailable' };
  }

  async fsRemove(path) {
    try {
      if (this.app?.peerFs?.remove) return await this.app.peerFs.remove(path);
      if (typeof btgwFs.remove === 'function') {
        const r = await btgwFs.remove(path);
        if (r && (r.ok || r.status === 404)) return r;
      }
    } catch {}
    if (this.ws?.connected) {
      try {
        await this.ws.call('fs.rm', { path });
        return { ok: true };
      } catch {}
    }
    return { ok: false, error: 'remove failed' };
  }

  async stageFirmwareBytes(path, bytes) {
    return this.fsWriteBytes(path, bytes);
  }

  // --- Dynamic window registration / teardown -------------------------------

  wantReadoutWindow() {
    return this.meters.size > 0 || this.offlineSessions.size > 0;
  }

  wantGraphWindow() {
    return this.meters.size > 0 || this.offlineSessions.size > 0 || (this.sdLogs?.sessions?.length > 0);
  }

  wantPdWindow() {
    for (const m of this.meters.values()) {
      if (m.desc.caps.pd || m.desc.caps.regs) return true;
    }
    for (const s of this.offlineSessions.values()) {
      if (s.pdRing && s.pdRing.n > 0) return true;
    }
    return false;
  }

  wantTriggerWindow() {
    for (const m of this.meters.values()) {
      if (m.desc.caps.pdtest || m.desc.caps.qctest) return true;
    }
    return false;
  }

  wantFlasherWindow() {
    for (const m of this.meters.values()) {
      if (m.desc.caps.dfu || m.desc.isBootloader) return true;
    }
    return false;
  }

  _ensureWindow(id, want, meta, factory) {
    if (want && !this._registeredWins.has(id) && typeof factory === 'function') {
      this._registeredWins.add(id);
      this.app.addWindow?.(id, meta, (el) => factory(el, this));
    } else if (!want && this._registeredWins.has(id)) {
      this._registeredWins.delete(id);
      this.app.removeWindow?.(id);
    }
  }

  _syncDynamicWindows() {
    if (this._disposed) return;
    this._ensureWindow(
      WIN_IDS.READOUT,
      this.wantReadoutWindow(),
      { title: 'Meter Readout', short: 'Readout', group: 'USB Meters' },
      this._factories.createReadout,
    );
    this._ensureWindow(
      WIN_IDS.GRAPH,
      this.wantGraphWindow(),
      { title: 'USB Meter Graph', short: 'Meter Graph', group: 'USB Meters' },
      this._factories.createGraph,
    );
    this._ensureWindow(
      WIN_IDS.PD,
      this.wantPdWindow(),
      { title: 'USB-PD Analyzer', short: 'USB-PD', group: 'USB Meters' },
      this._factories.createPd,
    );
    this._ensureWindow(
      WIN_IDS.TRIGGER,
      this.wantTriggerWindow(),
      { title: 'Protocol Trigger', short: 'Trigger', group: 'USB Meters' },
      this._factories.createTrigger,
    );
    this._ensureWindow(
      WIN_IDS.FLASHER,
      this.wantFlasherWindow(),
      { title: 'KM003C DFU Flasher', short: 'DFU Flasher', group: 'USB Meters' },
      this._factories.createFlasher,
    );
  }

  saveState() {
    return { selectedSourceId: this.selectedSourceId, themeId: this.themeId };
  }

  restoreState(st) {
    if (!st || typeof st !== 'object') return;
    if (typeof st.themeId === 'string') this.themeId = st.themeId;
    if (typeof st.selectedSourceId === 'string') this.selectedSourceId = st.selectedSourceId;
    this.emit('restore');
  }

  dispose() {
    if (this._disposed) return;
    this._disposed = true;
    clearInterval(this._leaseRenewTimer);
    this._leaseRenewTimer = null;
    if (this._visHandler && typeof document !== 'undefined') {
      document.removeEventListener('visibilitychange', this._visHandler);
      this._visHandler = null;
    }
    for (const q of this._pendingQueries.values()) {
      clearTimeout(q.timer);
      q.offCancel?.();
      q.reject(new Error('disposed'));
    }
    this._pendingQueries.clear();
    this._lateCancelledQueries.clear();
    this.viewportLoader?.cancelAll();
    this._cancelAllQueries();
    this._clearBackfillTimers();
    this._clearSdScanTimer();

    for (const s of this.meters.values()) s.hist?.dispose();
    for (const s of this.offlineSessions.values()) s.hist?.dispose();

    if (this._activeSub && this.ws?.connected) {
      this.ws.__umSubs?.delete(this);
      if (!this.ws.__umSubs?.size) {
        const subClientId = this.viewportLoader?.clientId || this._subClientId || 'um';
        this.ws.call('usb_meter.subscribe', { client_id: subClientId, ttl_ms: 0 }).catch(() => {});
      }
    }
    this._activeSub = null;
    this._leases.clear();

    for (const id of [WIN_IDS.FLASHER, WIN_IDS.TRIGGER, WIN_IDS.PD, WIN_IDS.GRAPH, WIN_IDS.READOUT]) {
      if (this._registeredWins.has(id)) {
        this._registeredWins.delete(id);
        this.app.removeWindow?.(id);
      }
    }

    this._logDialog?.dispose?.();
    this._exportDialog?.dispose?.();
    this._pdExportDialog?.dispose?.();
    for (const dlg of this._dialogs) {
      try { dlg.close?.(); } catch {}
      try { dlg._overlay?.remove?.(); } catch {}
      if (Array.isArray(this.app.dialogs)) {
        const idx = this.app.dialogs.indexOf(dlg);
        if (idx >= 0) this.app.dialogs.splice(idx, 1);
      }
    }
    this._dialogs.clear();
    this._logDialog = null;
    this._exportDialog = null;
    this._pdExportDialog = null;

    this.bus?.dispose?.();
    this._listeners.clear();
  }
}
