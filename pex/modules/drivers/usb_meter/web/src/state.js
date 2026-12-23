// Central per-app USB Meter state store, visibility & transport-aware
// subscription lease manager, reconnect gap-fill & history cache coordinator,
// and dynamic window lifecycle manager.
// Wire-compatible with pex/modules/drivers/usb_meter/usb_meter_app.c.

import {
  normalizeMeter,
  decodeSampleBatch,
  decodePdEvent,
  detectTransport,
  transportSubscribePolicy,
  defaultChannels,
} from './protocol.js';
import { SampleRing, PdRing, UsbRing } from './ring.js';
import { btgwFs } from './host-deps.js';
import { HistBudget, HistStore } from './log/histstore.js';
import { coverageBands, holeUs } from './log/bands.js';
import { nextRequest, chunkFromRing, chunkFromBatch, CH_ENERGY } from './log/planner.js';
import { requestPersist } from './log/idb.js';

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
    this.themeId = readStorageStr(THEME_STORAGE_KEY, 'km003c');

    this.logCfg = readStorageJson(LOGCFG_STORAGE_KEY, DEFAULT_LOG_CFG);
    this.histBudget = new HistBudget();
    this._applyLogConfig();

    this._listeners = new Set();
    this._leases = new Map();         // owner -> { devId, wantPd }
    this._activeSub = null;           // { serial, maxSps, batchHz, pd } | null
    this._leaseRenewTimer = null;
    this._pendingQueries = new Map(); // query_id -> { resolve, reject, timer }
    this._registeredWins = new Set();
    this._dialogs = new Set();
    this._logDialog = null;
    this._hiddenAt = 0;
    this._attachGen = 0;
    this._disposed = false;
    this._visHandler = null;
    this._backfillActive = new Set();
    this._queryQueue = [];
    this._activeQuery = null;
    this._querySeq = 0;
    this._retryBackoffsMs = [250, 500, 1000];

    this._wireBus();
    if (typeof document !== 'undefined' && typeof document.addEventListener === 'function') {
      this._visHandler = () => this._onVisibilityChange();
      document.addEventListener('visibilitychange', this._visHandler);
    }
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

  setViewWindow(fromUs, toUs) {
    this.viewWindow = { fromUs: Number(fromUs) || 0, toUs: Number(toUs) || 0 };
    this.emit('view-window');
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
    if (next.saveToDisk) requestPersist();
    this._applyLogConfig();
    this.emit('logcfg');
  }

  _applyLogConfig() {
    const ramBytes = Math.max(8, this.logCfg.ramMb || 64) * 1024 * 1024;
    this.histBudget.limitBytes = Math.max(1024 * 1024, Math.floor(ramBytes * (1 - RING_SHARE)));
    this.histBudget.saveToDisk = !!this.logCfg.saveToDisk;
    this.histBudget.diskLimitBytes = Math.max(16, this.logCfg.diskMb || 256) * 1024 * 1024;
    const nMeters = Math.max(1, this.meters.size);
    const ringBudgetEach = Math.floor((ramBytes * RING_SHARE) / nMeters);
    for (const s of this.meters.values()) {
      const bps = s.ring.bytesPerSample ? s.ring.bytesPerSample() : 52;
      s.ring.maxCap = Math.max(4096, Math.min(1_728_000, Math.floor(ringBudgetEach / bps)));
    }
    this.histBudget.enforce();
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
    }
    const budgetBytes = Math.max(8, this.logCfg.ramMb || 64) * 1024 * 1024;
    return { ringBytes, histBytes, budgetBytes };
  }

  openLogDialog(source = this.getSource()) {
    if (!this._logDialog && typeof this._factories.createLogDialog === 'function') {
      this._logDialog = this._factories.createLogDialog(this);
    }
    this._logDialog?.open(source);
  }

  get transport() {
    return detectTransport(this.app);
  }

  transportPolicyFor(devId) {
    const m = this.meters.get(Number(devId));
    const reqSps = m?.desc?.sps || 0;
    return transportSubscribePolicy(this.transport, reqSps);
  }

  // --- Visibility & transport-aware TTL leases ------------------------------

  acquireLease(owner, devId, { wantPd = false } = {}) {
    if (this._disposed) return;
    if (devId == null || !this.meters.has(Number(devId))) {
      this._leases.delete(owner);
    } else {
      this._leases.set(owner, { devId: Number(devId), wantPd: !!wantPd });
    }
    this._reconcileSubscriptions();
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
    this._reconcileSubscriptions(true);
    if (sleptMs > 1500) {
      for (const [devId, session] of this.meters) {
        if (session.lastLiveUs > 0) {
          const gapUs = Math.min(sleptMs * 1000 + 2_000_000, 3_600_000_000);
          this.queryBacklog(devId, session.lastLiveUs, session.lastLiveUs + gapUs);
          if (session.desc.caps.pd) {
            this.queryPdBacklog(devId, session.lastLiveUs, session.lastLiveUs + gapUs);
          }
        }
      }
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

    if (!want) {
      clearInterval(this._leaseRenewTimer);
      this._leaseRenewTimer = null;
      if (this._activeSub) {
        this._activeSub = null;
        this.ws.call('usb_meter.subscribe', { ttl_ms: 0 }).catch(() => {});
      }
      return;
    }

    const prev = this._activeSub;
    const changed = forceRenew || !prev
      || prev.serial !== want.serial
      || prev.maxSps !== want.maxSps
      || prev.batchHz !== want.batchHz
      || prev.pd !== want.pd;

    if (changed) {
      this._activeSub = want;
      this.ws.call('usb_meter.subscribe', {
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
        q.reject(new Error('disconnected'));
      }
      this._pendingQueries.clear();
      this._cancelAllQueries();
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

  _resolvePendingQuery(d) {
    const qid = Number(d?.query_id ?? 0);
    if (!qid || !this._pendingQueries.has(qid)) return;
    const entry = this._pendingQueries.get(qid);
    this._pendingQueries.delete(qid);
    clearTimeout(entry.timer);
    if (d?.error) entry.reject(new Error(`SD query error (${d.error})`));
    else entry.resolve(d);
  }

  _waitAsyncQuery(queryId) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this._pendingQueries.delete(queryId);
        reject(new Error('SD query timed out'));
      }, ASYNC_QUERY_TIMEOUT_MS);
      this._pendingQueries.set(queryId, { resolve, reject, timer });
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
      this.emit('list');
    } catch {
      // Coordinator may still be starting up
    }
    this.refreshSdLogs(false).catch(() => {});
  }

  async refreshSdLogs(refresh = false) {
    if (this._disposed || !this.ws?.connected) return;
    try {
      const r = await this.ws.call('usb_meter.log_sessions', refresh ? { refresh: true } : {});
      if (this._disposed) return;
      this.sdLogs = {
        sessions: Array.isArray(r?.sessions) ? r.sessions : [],
        meter_recordings: Array.isArray(r?.meter_recordings) ? r.meter_recordings : [],
        scanning: !!r?.scanning,
      };
      this.emit('logs');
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
    const sessId = session.logSessionId || 'live';
    const serial = session.desc.serial || String(session.devId);
    if (session.hist && session.hist.session === sessId && session.hist.serial === serial) {
      if (!session.hist.t0Us && session.captureT0Us) session.hist.t0Us = session.captureT0Us;
      return session.hist;
    }
    if (session.hist) session.hist.dispose();
    session.hist = new HistStore({
      serial,
      session: sessId,
      t0Us: session.captureT0Us || 0,
      budget: this.histBudget,
    });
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
        lastSampleWallMs: 0,
        streamStartedWallMs: desc.streaming ? Date.now() : 0,
        attachedGen: gen,
        logSessionId,
        backlogBusy: false,
        backlogNote: '',
        initialBackfillDone: false,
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
      if (!prevStreaming && desc.streaming) {
        session.streamStartedWallMs = Date.now();
      } else if (!desc.streaming) {
        session.streamStartedWallMs = 0;
      }
      session.stateSeq++;
      if (desc.logTStartUs > 0 && (!session.captureT0Us || desc.logTStartUs < session.captureT0Us)) {
        session.captureT0Us = desc.logTStartUs;
      }
      if (raw?.log_session_id && String(raw.log_session_id) !== session.logSessionId) {
        session.logSessionId = String(raw.log_session_id);
        session.captureT0Us = desc.logTStartUs > 0 ? desc.logTStartUs : 0;
        session.initialBackfillDone = false;
        this._ensureHist(session);
      }
      if (chChanged) {
        session.ring = new SampleRing(desc.channels, 4096);
        session.ringHoles = [];
        session.captureT0Us = 0;
      }
    }

    if (raw?.latest && Array.isArray(raw.latest.values) && session.ring.n === 0) {
      const ts = Number(raw.latest.ts_us || 0);
      if (ts > 0) {
        if (!session.captureT0Us) session.captureT0Us = ts;
        session.ring.pushSample(ts, Number(raw.latest.seq || 0), raw.latest.values, desc.energyNwh, desc.chargeNah);
        session.lastLiveUs = ts;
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

  // Called only on explicit fresh START when meter was idle.
  clearSessionRings(devId) {
    const session = this.meters.get(Number(devId));
    if (!session) return;
    session.ring.clear();
    session.pdRing.clear();
    session.usbRing.clear();
    session.ringHoles = [];
    session.captureT0Us = 0;
    session.lastLiveUs = 0;
    session.lastSampleWallMs = 0;
    session.streamStartedWallMs = Date.now();
    session.pushSeq++;
    this.selectedPd = -1;
    this.selectedUsb = -1;
    this.emit('samples');
  }

  _maybeEvictRing(session, incomingCount = 1) {
    const ring = session.ring;
    if (ring.n + incomingCount <= ring.maxCap) return;
    const k = Math.max(incomingCount, Math.min(EVICT_BATCH_MAX, ring.cap >> 3));
    if (this.logCfg.saveToDisk && session.hist && ring.n > k) {
      const chunk = chunkFromRing(ring, 0, k, session.captureT0Us || ring.timeAt(0), (this.logCfg.chMask & 0x3f) | CH_ENERGY);
      if (chunk.n > 0) {
        chunk.from = chunk.t[0];
        chunk.to = ring.timeAt(k);
        session.hist.toDisk(chunk);
      }
    }
    ring.dropOldest(k);
  }

  _recordGapIfNeeded(session, firstNewTsUs) {
    if (!session.ring.n || !firstNewTsUs) return false;
    const prevLast = session.ring.timeAt(session.ring.n - 1);
    const periodUs = 1e6 / (session.desc.sps > 0 ? session.desc.sps : 50);
    const gap = firstNewTsUs - prevLast;
    if (gap > Math.max(RESUME_GAP_US, RESUME_GAP_PERIODS * periodUs)) {
      session.ringHoles.push([prevLast, firstNewTsUs]);
      return true;
    }
    return false;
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
    if (Array.isArray(d.values) && d.ts_us) {
      const ts = Number(d.ts_us);
      if (!session.captureT0Us && ts > 0) session.captureT0Us = ts;
      if (ts > session.lastLiveUs) {
        sawGap = this._recordGapIfNeeded(session, ts);
        this._maybeEvictRing(session, 1);
        session.ring.pushSample(ts, Number(d.seq || 0), d.values, session.desc.energyNwh, session.desc.chargeNah);
        session.lastLiveUs = ts;
        session.lastSampleWallMs = Date.now();
        session.pushSeq++;
      }
    }
    const stateChanged = (prevStreaming !== session.desc.streaming)
      || (prevSps !== session.desc.sps)
      || (prevPd !== session.desc.pdOn);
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
    if (d.energy_nwh !== undefined) session.desc.energyNwh = Number(d.energy_nwh) || session.desc.energyNwh;
    if (d.charge_nah !== undefined) session.desc.chargeNah = Number(d.charge_nah) || session.desc.chargeNah;

    if (!session.captureT0Us && batch[0].tUs > 0) {
      session.captureT0Us = batch[0].tUs;
      if (session.hist && !session.hist.t0Us) session.hist.t0Us = batch[0].tUs;
    }

    const sawGap = this._recordGapIfNeeded(session, batch[0].tUs);
    this._maybeEvictRing(session, batch.length);
    session.ring.mergeSortedBatch(batch);
    const tailTs = batch[batch.length - 1].tUs;
    if (tailTs > session.lastLiveUs) session.lastLiveUs = tailTs;
    session.lastSampleWallMs = Date.now();
    session.pushSeq++;

    if (sawGap) this.pumpBackfill(session.devId);
    this.emit('samples');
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
    if (!session || session.kind !== 'meter' || !session.hist) return [];
    const store = session.hist;
    if (!store.diskListed) {
      store.listDisk().then(() => this.emit('backlog'));
    } else {
      const disk = store.diskWanted('raw', a, b);
      if (disk.length) {
        store.loadFromDisk(disk[disk.length - 1]).then(() => this.emit('backlog'));
      }
    }
    void plotPx;
    return store.query('raw', a, b);
  }

  bandsForSession(session, a, b, plotPx) {
    if (!session || session.kind !== 'meter') return [];
    this._pruneRingHoles(session);
    const ring = session.ring;
    const ringStart = ring.n ? ring.timeAt(0) : Infinity;
    const logged = this.isSessionLogged(session);
    const chunks = session.hist ? session.hist.query('raw', a, b) : [];
    const absent = session.hist ? (session.hist.absent.get('raw') || []) : [];
    return coverageBands({
      a,
      b,
      t0Us: session.captureT0Us || 0,
      ringStart,
      ringHoles: session.ringHoles,
      logged,
      chunks,
      absent,
      gapUs: holeUs('raw', 0, session.desc.sps),
      minUs: ((b - a) / Math.max(64, plotPx || 600)) * 2,
    });
  }

  // --- Serialized, cancellable, transport-paced historical query queue ------

  _makeQuerySignal() {
    const sig = {
      cancelled: false,
      _wake: null,
      cancel() {
        if (sig.cancelled) return;
        sig.cancelled = true;
        if (sig._wake) {
          const fn = sig._wake;
          sig._wake = null;
          fn();
        }
      },
    };
    return sig;
  }

  _sleep(ms, signal) {
    if (!ms || ms <= 0 || signal?.cancelled || this._disposed) return Promise.resolve();
    return new Promise((resolve) => {
      const done = () => {
        clearTimeout(timer);
        if (signal && signal._wake === done) signal._wake = null;
        resolve();
      };
      const timer = setTimeout(done, ms);
      if (signal) signal._wake = done;
    });
  }

  _isRetryableQueryError(errOrRes) {
    const raw = typeof errOrRes === 'string'
      ? errOrRes
      : (errOrRes?.queryError ?? errOrRes?.error ?? errOrRes?.message ?? '');
    const msg = String(raw).toLowerCase();
    return msg.includes('busy') || msg.includes('timeout') || msg.includes('timed out') || msg.includes('ebusy') || msg.includes('etimedout');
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
      for (let i = this._queryQueue.length - 1; i >= 0; i--) {
        const queued = this._queryQueue[i];
        if (queued.supersedeKey === supersedeKey) {
          this._queryQueue.splice(i, 1);
          queued.signal.cancel();
          queued.resolve(queued.cancelledValue);
        }
      }
      if (this._activeQuery && this._activeQuery.supersedeKey === supersedeKey && this._activeQuery.cancellable) {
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

  async _callQueryPageWithRetry(kind, params, signal) {
    const backoffs = this._retryBackoffsMs || [250, 500, 1000];
    for (let attempt = 0; attempt <= backoffs.length; attempt++) {
      if (signal?.cancelled || this._disposed || !this.ws?.connected) {
        return { __cancelled: true };
      }
      try {
        const res = kind === 'pd'
          ? await this._callPdQueryPage(params)
          : await this._callLogQueryPage(params);
        if (res && !res.error) return res;
        const err = new Error(res?.error ? `SD query error (${res.error})` : 'SD query returned empty response');
        err.queryError = res?.error || 'empty';
        if (this._isRetryableQueryError(err) && attempt < backoffs.length && !signal?.cancelled && !this._disposed && this.ws?.connected) {
          await this._sleep(backoffs[attempt], signal);
          continue;
        }
        throw err;
      } catch (err) {
        if (this._isRetryableQueryError(err) && attempt < backoffs.length && !signal?.cancelled && !this._disposed && this.ws?.connected) {
          await this._sleep(backoffs[attempt], signal);
          continue;
        }
        throw err;
      }
    }
    return { __cancelled: true };
  }

  async _execLogSlice(session, fromUs, toUs, opts = {}, signal = null) {
    if (!session || !this.ws?.connected) return 0;
    const lo = Math.max(0, Math.floor(fromUs));
    const hi = Math.max(lo + 1, Math.ceil(toUs));
    const pol = this.transportPolicyFor(session.devId);
    const maxPoints = Number(opts.maxPoints) > 0 ? Number(opts.maxPoints) : pol.detailPts;
    const maxPages = Number(opts.maxPages) > 0 ? Number(opts.maxPages) : pol.maxPages;
    const perPage = Math.max(18, Math.min(200, maxPoints));
    const mergeToRing = !!opts.mergeToRing;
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
    const fetched = [];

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
          t_start_us: lo,
          t_end_us: hi,
          max_points: perPage,
          cursor,
        }, signal);
        if (res?.__cancelled) {
          cancelled = true;
          break;
        }
        if (res?.error) {
          hadError = true;
          break;
        }
        const batch = decodeSampleBatch(res, session.desc.channels);
        if (batch.length) {
          if (!session.captureT0Us) session.captureT0Us = batch[0].tUs;
          if (mergeToRing) {
            totalAdded += session.ring.mergeSortedBatch(batch);
            session.pushSeq++;
            this.emit('samples');
          } else {
            totalAdded += batch.length;
          }
          fetched.push(...batch);
        }
        const nextCur = Number(res.cursor_next || 0);
        if (res.done || !nextCur || nextCur <= cursor) {
          reachedEnd = true;
          break;
        }
        if (fetched.length >= maxPoints) break;
        cursor = nextCur;
      }

      if (fetched.length > 0) {
        if (store) {
          fetched.sort((a, b) => a.tUs - b.tUs);
          const chunk = chunkFromBatch(fetched, session.desc.channels, {
            from: lo,
            to: hi,
            t0Us: session.captureT0Us || fetched[0].tUs,
          });
          store.add(chunk);
          this.emit('backlog');
        }
      } else if (!hadError && !cancelled && reachedEnd && store) {
        // Only mark absent after a clean, non-errored, non-cancelled empty reply.
        store.markAbsent('raw', lo, hi);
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

  // Auto-backfill ringHoles newest-first from board SD history via serialized query queue.
  pumpBackfill(devId) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected || this._backfillActive.has(id)) return Promise.resolve(0);
    if (!this.isSessionLogged(session)) return Promise.resolve(0);
    this._pruneRingHoles(session);
    if (!session.ringHoles.length) return Promise.resolve(0);

    this._backfillActive.add(id);
    return this._enqueueQuery({
      supersedeKey: `backfill:${id}`,
      priority: 0,
      cancellable: true,
      cancelledValue: 0,
      run: async (signal) => {
        let filled = 0;
        try {
          const cur = this.meters.get(id);
          if (!cur || !this.ws?.connected) return 0;
          const store = this._ensureHist(cur);
          const pol = this.transportPolicyFor(id);
          const step = 1e6 / (cur.desc.sps > 0 ? cur.desc.sps : 50);
          // Newest-first so the gap nearest "now" fills first
          for (let i = cur.ringHoles.length - 1; i >= 0; i--) {
            if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            const hole = cur.ringHoles[i];
            const req = nextRequest(hole[0] + 1, hole[1], store.covered('raw'), step, pol.detailPts);
            if (!req) continue;
            const added = await this._execLogSlice(cur, req.from, req.to, {
              maxPoints: pol.detailPts,
              maxPages: pol.maxPages,
              mergeToRing: false,
              addToHist: true,
              showBusyStatus: false,
            }, signal);
            filled += added;
          }
          return filled;
        } finally {
          this._backfillActive.delete(id);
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

  async _callLogQueryPage(params) {
    const r = await this.ws.call('usb_meter.log_query', params);
    if (r?.pending && r.query_id) {
      return this._waitAsyncQuery(Number(r.query_id));
    }
    return r;
  }

  async _callPdQueryPage(params) {
    const r = await this.ws.call('usb_meter.pd_query', params);
    if (r?.pending && r.query_id) {
      return this._waitAsyncQuery(Number(r.query_id));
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
          maxPoints: opts.maxPoints,
          maxPages: opts.maxPages,
          mergeToRing: true,
          addToHist: true,
          showBusyStatus: true,
          note: opts.note,
        }, signal);
      },
    });
  }

  // Fetch a fast coarse decimated preview (1-3 pages = 18-54 pts) first,
  // then gently trickle-fill finer detail and older slices while idle.
  async queryBacklogPreview(devId, fromUs, toUs, { trickleOlder = true } = {}) {
    const id = Number(devId);
    const session = this.meters.get(id);
    if (!session || !this.ws?.connected) return 0;
    const pol = this.transportPolicyFor(id);
    const previewPts = Math.max(18, Math.min(54, pol.previewPts));
    const previewPages = Math.max(1, Math.min(3, pol.maxPages));

    const previewAdded = await this.queryBacklog(id, fromUs, toUs, {
      maxPoints: previewPts,
      maxPages: previewPages,
      supersedeKey: `preview:${id}`,
      priority: 2,
      note: 'Loading preview…',
    });

    if (this._disposed || !this.ws?.connected) return previewAdded;
    const cur = this.meters.get(id);
    if (!cur) return previewAdded;

    // Gentle low-priority trickle-fill of finer detail over the visible window
    if (pol.detailPts > previewPts) {
      this._enqueueQuery({
        supersedeKey: `trickle-detail:${id}`,
        priority: 0,
        cancellable: true,
        cancelledValue: 0,
        run: async (signal) => {
          await this._sleep(pol.queryDelayMs * 2, signal);
          if (signal.cancelled || this._disposed || !this.ws?.connected) return 0;
          const m = this.meters.get(id);
          if (!m) return 0;
          return this._execLogSlice(m, fromUs, toUs, {
            maxPoints: pol.detailPts,
            maxPages: pol.maxPages,
            mergeToRing: true,
            addToHist: true,
            showBusyStatus: false,
          }, signal);
        },
      });
    }

    // Optional older pre-window trickle slice when earlier SD history exists
    const spanUs = Math.max(1, toUs - fromUs);
    const startUs = cur.desc.logTStartUs || 0;
    if (trickleOlder && startUs > 0 && fromUs > startUs) {
      const olderFrom = Math.max(startUs, fromUs - spanUs);
      const olderTo = fromUs;
      this._enqueueQuery({
        supersedeKey: `trickle-older:${id}`,
        priority: 0,
        cancellable: true,
        cancelledValue: 0,
        run: async (signal) => {
          await this._sleep(pol.queryDelayMs * 3, signal);
          if (signal.cancelled || this._disposed || !this.ws?.connected) return 0;
          const m = this.meters.get(id);
          if (!m) return 0;
          return this._execLogSlice(m, olderFrom, olderTo, {
            maxPoints: pol.previewPts,
            maxPages: Math.max(1, Math.min(4, pol.maxPages)),
            mergeToRing: false,
            addToHist: true,
            showBusyStatus: false,
          }, signal);
        },
      });
    }

    return previewAdded;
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

  openSdSession(sdEntry) {
    if (!sdEntry?.session_id || !this.ws?.connected) return Promise.resolve(null);
    return this._enqueueQuery({
      supersedeKey: `open-sd:${sdEntry.serial || ''}/${sdEntry.session_id}`,
      priority: 2,
      cancellable: true,
      cancelledValue: null,
      run: async (signal) => {
        const id = `sd:${sdEntry.serial || ''}/${sdEntry.session_id}`;
        const channels = defaultChannels({ cc: true, dpdm: true });
        const ring = new SampleRing(channels, 2048);
        const pol = transportSubscribePolicy(this.transport, 0);

        let cursor = 0;
        for (let page = 0; page < 24; page++) {
          if (signal.cancelled || this._disposed || !this.ws?.connected) return null;
          if (page > 0 && pol.queryDelayMs > 0) {
            await this._sleep(pol.queryDelayMs, signal);
            if (signal.cancelled || this._disposed || !this.ws?.connected) return null;
          }
          const res = await this._callQueryPageWithRetry('log', {
            serial: sdEntry.serial || '',
            session_id: sdEntry.session_id,
            source: sdEntry.source || 'sd',
            t_start_us: 0,
            t_end_us: 0,
            max_points: 200,
            cursor,
          }, signal);
          if (res?.__cancelled || res?.error) break;
          const batch = decodeSampleBatch(res, channels);
          if (batch.length) ring.mergeSortedBatch(batch);
          const nextCur = Number(res.cursor_next || 0);
          if (res.done || !nextCur || nextCur <= cursor) break;
          cursor = nextCur;
        }

        let pdRing = null;
        if (sdEntry.has_pd && !signal.cancelled && !this._disposed && this.ws?.connected) {
          pdRing = new PdRing(512);
          let pdCursor = 0;
          for (let page = 0; page < 32; page++) {
            if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            if (pol.queryDelayMs > 0) {
              await this._sleep(pol.queryDelayMs, signal);
              if (signal.cancelled || this._disposed || !this.ws?.connected) break;
            }
            try {
              const pr = await this._callQueryPageWithRetry('pd', {
                serial: sdEntry.serial || '',
                session_id: sdEntry.session_id,
                source: sdEntry.source || 'sd',
                t_start_us: 0,
                t_end_us: 0,
                max_events: 10,
                cursor: pdCursor,
              }, signal);
              if (pr?.__cancelled || pr?.error) break;
              const evs = (Array.isArray(pr?.events) ? pr.events : []).map(decodePdEvent).filter(Boolean);
              if (evs.length) pdRing.mergeEvents(evs);
              const nextCur = Number(pr.cursor_next || 0);
              if (pr.done || !nextCur || nextCur <= pdCursor) break;
              pdCursor = nextCur;
            } catch { break; }
          }
        }

        const t0 = ring.n > 0 ? ring.timeAt(0) : (pdRing && pdRing.n > 0 ? pdRing.timeAt(0) : 0);
        const session = {
          id,
          kind: 'sd',
          sessionId: sdEntry.session_id,
          serial: sdEntry.serial || '',
          name: `${sdEntry.model || sdEntry.serial || 'SD'} · ${sdEntry.session_id}`,
          desc: normalizeMeter({
            dev_id: 0,
            model: sdEntry.model || 'SD Log',
            serial: sdEntry.serial || '',
            channels,
            caps: { pd: !!(pdRing && pdRing.n > 0), cc: true, dpdm: true },
            online: false,
          }),
          ring,
          pdRing: pdRing || new PdRing(64),
          usbRing: new UsbRing(16),
          ringHoles: [],
          hist: null,
          captureT0Us: t0,
          meta: sdEntry,
          pushSeq: 1,
          stateSeq: 1,
        };
        this.offlineSessions.set(id, session);
        this.selectSource(id);
        this._syncDynamicWindows();
        this.emit('offline');
        return session;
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
    if (!this.offlineSessions.delete(id)) return;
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
        m.desc.sps = reqSps;
        m.pendingSps = reqSps;
        m.ratePendingUntil = Date.now() + 1500;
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
    const r = await this.ws.call('usb_meter.log_control', { serial, dev_id: Number(devId) || 0, action });
    if (m && r && typeof r === 'object') {
      if (r.rec_state) m.desc.recState = String(r.rec_state);
      if (r.session_id) {
        m.desc.logSessionId = String(r.session_id);
        m.logSessionId = String(r.session_id);
      }
      m.stateSeq++;
      this.emit('meters');
    }
    this.refreshAll();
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
    return this.meters.size > 0 || this.offlineSessions.size > 0;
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
      q.reject(new Error('disposed'));
    }
    this._pendingQueries.clear();
    this._cancelAllQueries();

    for (const s of this.meters.values()) s.hist?.dispose();

    if (this._activeSub && this.ws?.connected) {
      this.ws.call('usb_meter.subscribe', { ttl_ms: 0 }).catch(() => {});
    }
    this._activeSub = null;
    this._leases.clear();

    for (const id of [WIN_IDS.FLASHER, WIN_IDS.TRIGGER, WIN_IDS.PD, WIN_IDS.GRAPH, WIN_IDS.READOUT]) {
      if (this._registeredWins.has(id)) {
        this._registeredWins.delete(id);
        this.app.removeWindow?.(id);
      }
    }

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

    this.bus?.dispose?.();
    this._listeners.clear();
  }
}
