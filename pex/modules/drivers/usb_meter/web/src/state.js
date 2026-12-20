// Central per-app USB Meter state store, visibility & transport-aware
// subscription lease manager, sync/async backlog stitcher, and dynamic window coordinator.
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

export const WIN_IDS = Object.freeze({
  HUB:     'usb_meter',
  GRAPH:   'usb_meter.graph',
  PD:      'usb_meter.pd',
  TRIGGER: 'usb_meter.trigger',
  FLASHER: 'usb_meter.flasher',
});

const LEASE_TTL_MS = 30000;
const LEASE_RENEW_MS = 15000;
const ASYNC_QUERY_TIMEOUT_MS = 12000;

export class UsbMeterStore {
  constructor(app, factories = {}) {
    this.app = app;
    this.ws = app.ws;
    this.bus = app.bus?.owner ? app.bus.owner() : null;
    this._factories = factories;

    this.host = { backend: 0, vbus_ctrl: false, vbus_on: true, max_devices: 0 };
    this.sdInfo = { state: 'none', auto_log: false, ram_only: false, quota_mb: 100, used_bytes: 0, free_bytes: 0, total_bytes: 0, sessions: 0 };
    this.drivers = [];
    this.meters = new Map();          // devId -> { id, kind:'meter', devId, desc, ring, pdRing, usbRing, captureT0Us, lastLiveUs, attachedGen, backlogBusy, backlogNote }
    this.offlineSessions = new Map(); // id -> { id, kind:'offline'|'sd', name, sessionId?, serial?, desc, ring, pdRing, usbRing, captureT0Us, meta }
    this.sdLogs = { sessions: [], meter_recordings: [], scanning: false };

    this.selectedSourceId = '';       // 'meter:<devId>' | 'sd:<serial>/<session_id>' | 'offline:<id>'
    this.selectedPd = -1;
    this.selectedUsb = -1;
    this.themeId = 'km003c';

    this._listeners = new Set();
    this._leases = new Map();         // owner -> { devId, wantPd }
    this._activeSub = null;           // { serial, maxSps, batchHz, pd } | null
    this._leaseRenewTimer = null;
    this._pendingQueries = new Map(); // query_id -> { resolve, reject, timer }
    this._registeredWins = new Set();
    this._dialogs = new Set();
    this._hiddenAt = 0;
    this._attachGen = 0;
    this._disposed = false;
    this._visHandler = null;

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

    // Aggregate active visible leases (usb_meter_app.c maintains one subscription
    // slot with optional serial filter, max_sps, batch_hz, pd, ttl_ms).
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
        if (lease.wantPd && m.desc.caps.pd) wantPd = true;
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
      this._activeSub = null;
      clearInterval(this._leaseRenewTimer);
      this._leaseRenewTimer = null;
      for (const q of this._pendingQueries.values()) {
        clearTimeout(q.timer);
        q.reject(new Error('disconnected'));
      }
      this._pendingQueries.clear();
      this.emit('disconnect');
    });
    // Exact usb_meter_app.c topics
    on('usb_meter.roster', () => this.refreshAll());
    on('usb_meter.adc', (d) => this._onSamples(d));
    on('usb_meter.readout', (d) => this._onReadout(d));
    on('usb_meter.pd', (d) => this._onPd(d));
    on('usb_meter.log_chunk', (d) => this._resolvePendingQuery(d));
    on('usb_meter.pd_chunk', (d) => this._resolvePendingQuery(d));
    on('usb_meter.warn', (d) => {
      this.app.log?.('usb_meter', d?.msg || JSON.stringify(d), 'warn');
    });
    // Additional event aliases for unit tests / extensions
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

  _upsertMeter(raw, { silent = false, fromList = false } = {}) {
    const desc = normalizeMeter(raw);
    if (!desc.devId) return 0;
    const gen = fromList ? 0 : ++this._attachGen;
    let session = this.meters.get(desc.devId);
    if (!session) {
      session = {
        id: `meter:${desc.devId}`,
        kind: 'meter',
        devId: desc.devId,
        desc,
        ring: new SampleRing(desc.channels, 4096),
        pdRing: new PdRing(),
        usbRing: new UsbRing(),
        captureT0Us: 0,
        lastLiveUs: 0,
        attachedGen: gen,
        logSessionId: String(raw?.log_session_id || ''),
        backlogBusy: false,
        backlogNote: '',
      };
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
      session.desc = desc;
      if (raw?.log_session_id) session.logSessionId = String(raw.log_session_id);
      if (chChanged) {
        session.ring = new SampleRing(desc.channels, 4096);
        session.captureT0Us = 0;
      }
    }
    // Seed initial latest sample if status included one
    if (raw?.latest && Array.isArray(raw.latest.values) && session.ring.n === 0) {
      const ts = Number(raw.latest.ts_us || 0);
      if (ts > 0) {
        session.captureT0Us = ts;
        session.ring.pushSample(ts, Number(raw.latest.seq || 0), raw.latest.values, desc.energyNwh, desc.chargeNah);
        session.lastLiveUs = ts;
      }
    }
    if (!silent) {
      this._syncDynamicWindows();
      this._reconcileSubscriptions();
      this.emit('meters');
    }
    return desc.devId;
  }

  _removeMeter(devId, reason = 0, { silent = false } = {}) {
    if (!this.meters.has(devId)) return;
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
      this._syncDynamicWindows();
      this._reconcileSubscriptions();
      this.emit('meters');
    }
  }

  _onReadout(d) {
    const session = this._findMeter(d?.dev_id ?? d?.devId, d?.serial);
    if (!session) return;
    const prevSps = session.desc.sps;
    if (d.streaming !== undefined) session.desc.streaming = !!d.streaming;
    if (d.sps !== undefined) session.desc.sps = Number(d.sps) || session.desc.sps;
    if (d.pd_on !== undefined) session.desc.pdOn = !!d.pd_on;
    if (d.energy_nwh !== undefined) session.desc.energyNwh = Number(d.energy_nwh) || 0;
    if (d.charge_nah !== undefined) session.desc.chargeNah = Number(d.charge_nah) || 0;
    if (Array.isArray(d.values) && d.ts_us) {
      const ts = Number(d.ts_us);
      if (!session.captureT0Us && ts > 0) session.captureT0Us = ts;
      if (ts > session.lastLiveUs) {
        session.ring.pushSample(ts, Number(d.seq || 0), d.values, session.desc.energyNwh, session.desc.chargeNah);
        session.lastLiveUs = ts;
      }
    }
    if (prevSps !== session.desc.sps) this._reconcileSubscriptions();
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
    }
    session.ring.mergeSortedBatch(batch);
    const tailTs = batch[batch.length - 1].tUs;
    if (tailTs > session.lastLiveUs) session.lastLiveUs = tailTs;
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
    if (added > 0) this.emit('pd');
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

  async queryBacklog(devId, fromUs, toUs, maxPoints = 600) {
    const session = this.meters.get(Number(devId));
    if (!session || !this.ws?.connected || session.backlogBusy) return 0;
    const lo = Math.max(0, Math.floor(fromUs));
    const hi = Math.max(lo + 1, Math.ceil(toUs));
    session.backlogBusy = true;
    session.backlogNote = 'Fetching backlog…';
    this.emit('backlog');
    let totalAdded = 0;
    try {
      let cursor = 0;
      for (let page = 0; page < 12; page++) {
        const res = await this._callLogQueryPage({
          serial: session.desc.serial,
          session_id: session.logSessionId || '',
          t_start_us: lo,
          t_end_us: hi,
          max_points: Math.min(200, maxPoints),
          cursor,
        });
        const batch = decodeSampleBatch(res, session.desc.channels);
        if (batch.length) {
          if (!session.captureT0Us) session.captureT0Us = batch[0].tUs;
          totalAdded += session.ring.mergeSortedBatch(batch);
          this.emit('samples');
        }
        if (!res || res.done || !res.cursor_next || res.cursor_next <= cursor || totalAdded >= maxPoints) break;
        cursor = Number(res.cursor_next);
      }
      session.backlogNote = totalAdded > 0 ? `+${totalAdded} backlog pts` : '';
      return totalAdded;
    } catch {
      session.backlogNote = '';
      return totalAdded;
    } finally {
      session.backlogBusy = false;
      this.emit('backlog');
    }
  }

  async queryPdBacklog(devId, fromUs, toUs, maxPages = 12) {
    const session = this.meters.get(Number(devId));
    if (!session || !this.ws?.connected) return 0;
    let totalAdded = 0;
    try {
      let cursor = 0;
      for (let page = 0; page < maxPages; page++) {
        const res = await this._callPdQueryPage({
          serial: session.desc.serial,
          session_id: session.logSessionId || '',
          t_start_us: Math.max(0, Math.floor(fromUs)),
          t_end_us: Math.max(0, Math.ceil(toUs)),
          max_events: 10,
          cursor,
        });
        const decoded = (Array.isArray(res?.events) ? res.events : []).map(decodePdEvent).filter(Boolean);
        if (decoded.length) {
          totalAdded += session.pdRing.mergeEvents(decoded);
          this.emit('pd');
        }
        if (!res || res.done || !res.cursor_next || res.cursor_next <= cursor) break;
        cursor = Number(res.cursor_next);
      }
      return totalAdded;
    } catch {
      return totalAdded;
    }
  }

  async openSdSession(sdEntry) {
    if (!sdEntry?.session_id || !this.ws?.connected) return null;
    const id = `sd:${sdEntry.serial || ''}/${sdEntry.session_id}`;
    const channels = defaultChannels({ cc: true, dpdm: true });
    const ring = new SampleRing(channels, 2048);

    let cursor = 0;
    for (let page = 0; page < 24; page++) {
      const res = await this._callLogQueryPage({
        serial: sdEntry.serial || '',
        session_id: sdEntry.session_id,
        source: sdEntry.source || 'sd',
        t_start_us: 0,
        t_end_us: 0,
        max_points: 200,
        cursor,
      });
      const batch = decodeSampleBatch(res, channels);
      if (batch.length) ring.mergeSortedBatch(batch);
      if (!res || res.done || !res.cursor_next || res.cursor_next <= cursor) break;
      cursor = Number(res.cursor_next);
    }

    let pdRing = null;
    if (sdEntry.has_pd) {
      pdRing = new PdRing(512);
      let pdCursor = 0;
      for (let page = 0; page < 32; page++) {
        try {
          const pr = await this._callPdQueryPage({
            serial: sdEntry.serial || '',
            session_id: sdEntry.session_id,
            source: sdEntry.source || 'sd',
            t_start_us: 0,
            t_end_us: 0,
            max_events: 10,
            cursor: pdCursor,
          });
          const evs = (Array.isArray(pr?.events) ? pr.events : []).map(decodePdEvent).filter(Boolean);
          if (evs.length) pdRing.mergeEvents(evs);
          if (!pr || pr.done || !pr.cursor_next || pr.cursor_next <= pdCursor) break;
          pdCursor = Number(pr.cursor_next);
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
      captureT0Us: t0,
      meta: sdEntry,
    };
    this.offlineSessions.set(id, session);
    this.selectSource(id);
    this._syncDynamicWindows();
    this.emit('offline');
    return session;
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
      captureT0Us: t0,
      meta,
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
    if (cmd === 'usb_reset') {
      return this.ws.call('usb_meter.reset', { serial, handle: m?.desc?.usbHandle || 0 });
    }
    // Map friendly aliases to usb_meter_app.c's exact map_ctrl_cmd() strings
    const mapped = cmd === 'set_rate' ? 'rate'
      : cmd === 'pd_enable' ? 'pd'
      : cmd === 'read_regs' ? 'regs'
      : cmd;
    return this.ws.call('usb_meter.control', { serial, dev_id: Number(devId), cmd: mapped, ...extra });
  }

  setVbus(on) {
    return this.ws.call('usb_meter.vbus', { on: !!on });
  }

  logConfig(cfg) {
    return this.ws.call('usb_meter.log_config', cfg);
  }

  logDelete(serial, sessionId, source = 'sd') {
    return this.ws.call('usb_meter.log_delete', { serial, session_id: sessionId, source });
  }

  async stageFirmwareBytes(path, bytes) {
    if (this.app?.peerFs?.write) return this.app.peerFs.write(path, bytes);
    if (typeof btgwFs.writeBytes === 'function') return btgwFs.writeBytes(path, bytes);
    return btgwFs.write(path, bytes);
  }

  // --- Dynamic window registration / teardown -------------------------------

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

    if (this._activeSub && this.ws?.connected) {
      this.ws.call('usb_meter.subscribe', { ttl_ms: 0 }).catch(() => {});
    }
    this._activeSub = null;
    this._leases.clear();

    for (const id of [WIN_IDS.FLASHER, WIN_IDS.TRIGGER, WIN_IDS.PD, WIN_IDS.GRAPH]) {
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

    this.bus?.dispose?.();
    this._listeners.clear();
  }
}
