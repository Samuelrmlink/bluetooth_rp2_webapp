// Session freshness, sleep/wake liveness probing, dormancy quiet mode, and
// tiered single-flight catch-up across WebSocket, BLE-WS, Serial-WS, and peers.
//
// DOM-optional and unit-tested: browser globals (`document`, `window`) and
// timers can be injected for deterministic Node tests.

import { TOPIC_BITS, TOPIC_MASK_ALL } from './wsapi.js';

export const GRACE_MS = 15000;
export const WATCHDOG_INTERVAL_MS = 5000;
export const WATCHDOG_DRIFT_MS = 15000;
export const DORMANT_DELAY_MS = 5000;
export const HIDDEN_THRESHOLD_WS_MS = 10000;
export const HIDDEN_THRESHOLD_SLOW_MS = 3000;
export const PROBE_TIMEOUT_WS_MS = 3000;
export const PROBE_TIMEOUT_SLOW_MS = 4000;

export const QUIET_MASK_WS =
  TOPIC_MASK_ALL & ~(TOPIC_BITS.scan | TOPIC_BITS.gatt | TOPIC_BITS.gatt_raw | TOPIC_BITS.tel | TOPIC_BITS.log);

export const QUIET_MASK_SLOW =
  QUIET_MASK_WS & ~TOPIC_BITS.profile;

function isUnknownOp(err) {
  return err?.code === 'unknown_op' || err?.code === 'unsupported'
    || /unknown_op|unknown op/i.test(String(err?.message || ''));
}

export class SessionFreshness {
  constructor(app, opts = {}) {
    this.app = app;
    this._now = opts.now || (() => Date.now());
    this._doc = opts.doc !== undefined ? opts.doc : (typeof document !== 'undefined' ? document : null);
    this._win = opts.win !== undefined ? opts.win : (typeof window !== 'undefined' ? window : null);
    this._setInterval = opts.setInterval || ((fn, ms) => setInterval(fn, ms));
    this._clearInterval = opts.clearInterval || ((id) => clearInterval(id));
    this._setTimeout = opts.setTimeout || ((fn, ms) => setTimeout(fn, ms));
    this._clearTimeout = opts.clearTimeout || ((id) => clearTimeout(id));
    this._dormantDelayMs = opts.dormantDelayMs ?? DORMANT_DELAY_MS;
    this._watchdogIntervalMs = opts.watchdogIntervalMs ?? WATCHDOG_INTERVAL_MS;
    this._watchdogDriftMs = opts.watchdogDriftMs ?? WATCHDOG_DRIFT_MS;
    this._graceMs = opts.graceMs ?? GRACE_MS;

    this.dormant = false;
    this._hiddenAt = 0;
    this._offlineAt = 0;
    this._dormantTimer = 0;
    this._watchdogTimer = 0;
    this._lastTickAt = this._now();
    this._lastUptimeMs = null;
    this._lastDropped = null;
    this._hasPing = null;      // null = unknown, true/false cached per connection
    this._inflight = null;
    this._again = false;
    this._againReason = '';
    this._disposed = false;
    this._offs = [];

    this._bind();
  }

  _isSlow() {
    const t = this.app?.ws?.transport;
    return t === 'ble' || t === 'serial';
  }

  _thresholdMs() {
    return this._isSlow() ? HIDDEN_THRESHOLD_SLOW_MS : HIDDEN_THRESHOLD_WS_MS;
  }

  _probeTimeoutMs() {
    return this._isSlow() ? PROBE_TIMEOUT_SLOW_MS : PROBE_TIMEOUT_WS_MS;
  }

  quietMask() {
    return this._isSlow() ? QUIET_MASK_SLOW : QUIET_MASK_WS;
  }

  // Record baseline telemetry counters from sys.info or sys.ping replies.
  observeInfo(info) {
    if (!info || typeof info !== 'object') return { rebooted: false, droppedJump: false };
    let rebooted = false;
    let droppedJump = false;
    if (typeof info.uptime_ms === 'number' && Number.isFinite(info.uptime_ms)) {
      if (this._lastUptimeMs != null && info.uptime_ms < this._lastUptimeMs) {
        rebooted = true;
      }
      this._lastUptimeMs = info.uptime_ms;
    }
    if (typeof info.dropped === 'number' && Number.isFinite(info.dropped)) {
      if (this._lastDropped != null && info.dropped > this._lastDropped) {
        droppedJump = true;
      }
      this._lastDropped = info.dropped;
    }
    return { rebooted, droppedJump };
  }

  _bind() {
    const ws = this.app?.ws;
    if (ws?.on) {
      this._offs.push(ws.on('_open', () => {
        this._hasPing = null;
        this.pauseEviction(this._graceMs);
        if (this.dormant) {
          this._applyDormantCap();
        } else {
          this.catchUp('open', { skipProbe: true });
        }
      }));
      this._offs.push(ws.on('_close', () => {
        this._hasPing = null;
      }));
    }

    const addEv = (target, type, fn) => {
      if (!target?.addEventListener) return;
      target.addEventListener(type, fn);
      this._offs.push(() => target.removeEventListener?.(type, fn));
    };

    if (this._doc) {
      addEv(this._doc, 'visibilitychange', () => this.onVisibilityChange());
      addEv(this._doc, 'resume', () => this.onWakeTrigger('resume'));
    }
    if (this._win) {
      addEv(this._win, 'pageshow', (ev) => {
        if (ev?.persisted || this.dormant || this._awayLongEnough()) {
          this.onWakeTrigger('pageshow');
        }
      });
      addEv(this._win, 'online', () => this.onOnline());
      addEv(this._win, 'offline', () => { this._offlineAt = this._now(); });
    }

    this._lastTickAt = this._now();
    this._watchdogTimer = this._setInterval(() => this.checkWatchdog(), this._watchdogIntervalMs);
    this._watchdogTimer?.unref?.();
  }

  dispose() {
    if (this._disposed) return;
    this._disposed = true;
    this._clearTimeout(this._dormantTimer);
    this._dormantTimer = 0;
    this._clearInterval(this._watchdogTimer);
    this._watchdogTimer = 0;
    for (const off of this._offs) {
      try { off(); } catch {}
    }
    this._offs.length = 0;
    if (this.dormant) {
      this.dormant = false;
      this.app?.ws?.setSubCap?.(null);
      this.app?.peerHost?.setSubCap?.(null);
    }
  }

  _awayLongEnough() {
    const now = this._now();
    const thr = this._thresholdMs();
    if (this._hiddenAt && now - this._hiddenAt >= thr) return true;
    if (this._offlineAt && now - this._offlineAt >= thr) return true;
    return false;
  }

  onVisibilityChange() {
    if (this._disposed || !this._doc) return;
    if (this._doc.hidden) {
      this._hiddenAt = this._now();
      this._clearTimeout(this._dormantTimer);
      this._dormantTimer = this._setTimeout(() => {
        this._dormantTimer = 0;
        if (!this._disposed && this._doc?.hidden) this.enterDormancy();
      }, this._dormantDelayMs);
      this._dormantTimer?.unref?.();
      return;
    }
    this._clearTimeout(this._dormantTimer);
    this._dormantTimer = 0;
    const hiddenFor = this._hiddenAt ? this._now() - this._hiddenAt : 0;
    this._hiddenAt = 0;
    const wasDormant = this.dormant;
    if (wasDormant) this.exitDormancy();
    if (wasDormant || hiddenFor >= this._thresholdMs()) {
      this.catchUp('visible');
    }
  }

  onOnline() {
    if (this._disposed) return;
    const offlineFor = this._offlineAt ? this._now() - this._offlineAt : 0;
    this._offlineAt = 0;
    if (this.dormant && !this._doc?.hidden) this.exitDormancy();
    if (!this.app?.ws?.connected || offlineFor >= this._thresholdMs()) {
      this.catchUp('online');
    }
  }

  onWakeTrigger(reason) {
    if (this._disposed) return;
    const wasDormant = this.dormant;
    if (wasDormant && !this._doc?.hidden) this.exitDormancy();
    if (wasDormant || this._awayLongEnough() || reason === 'resume' || reason === 'drift') {
      this.catchUp(reason);
    }
  }

  // Wall-clock drift check: if a 5 s interval fired after > 15 s, the OS slept.
  checkWatchdog() {
    if (this._disposed) return false;
    const now = this._now();
    const delta = now - this._lastTickAt;
    this._lastTickAt = now;
    if (delta > this._watchdogDriftMs) {
      this.pauseEviction(this._graceMs);
      if (!this._doc?.hidden) {
        if (this.dormant) this.exitDormancy();
        this.catchUp('drift');
      }
      return true;
    }
    return false;
  }

  _applyDormantCap() {
    const mask = this.quietMask();
    this.app?.ws?.setSubCap?.(mask, { immediate: true });
    this.app?.peerHost?.setSubCap?.(mask, { immediate: true });
  }

  enterDormancy() {
    if (this._disposed || this.dormant) return;
    this.dormant = true;
    this.app?.setDormant?.(true);
    this._applyDormantCap();
  }

  exitDormancy() {
    if (!this.dormant) return;
    this.dormant = false;
    this.app?.ws?.setSubCap?.(null);
    this.app?.peerHost?.setSubCap?.(null);
    this.app?.setDormant?.(false);
  }

  // Suppress stale-device eviction for 15 s on local + peer DeviceHosts and Scanners.
  pauseEviction(ms = this._graceMs) {
    this.app?.deviceHost?.pauseEviction?.(ms);
    this.app?.peerHost?.pauseEviction?.(ms);
    if (this.app?.windows) {
      for (const [, rec] of this.app.windows) {
        rec?.win?.pauseEviction?.(ms);
      }
    }
  }

  // Short-timeout liveness probe: sys.ping with fallback to sys.info on older firmware.
  async probe() {
    const ws = this.app?.ws;
    if (!ws?.connected) return { ok: false, reason: 'disconnected' };
    const timeout = this._probeTimeoutMs();
    if (this._hasPing !== false) {
      try {
        const res = await ws.call('sys.ping', {}, undefined, timeout);
        this._hasPing = true;
        const delta = this.observeInfo(res);
        return { ok: true, op: 'sys.ping', res, ...delta };
      } catch (e) {
        if (isUnknownOp(e)) {
          this._hasPing = false;
        } else {
          return { ok: false, reason: e?.code || 'error', error: e };
        }
      }
    }
    try {
      const res = await ws.call('sys.info', {}, undefined, timeout);
      const delta = this.observeInfo(res);
      return { ok: true, op: 'sys.info', res, ...delta };
    } catch (e) {
      return { ok: false, reason: e?.code || 'error', error: e };
    }
  }

  // Single-flight coalesced tiered catch-up (P0 -> P1 -> P2).
  catchUp(reason = 'manual', opts = {}) {
    if (this._disposed) return Promise.resolve({ skipped: true });
    if (this._inflight) {
      this._again = true;
      this._againReason = reason;
      return this._inflight;
    }
    this._inflight = this._runCatchUp(reason, opts).finally(() => {
      this._inflight = null;
      if (this._again && !this._disposed) {
        const nextReason = this._againReason || 'coalesced';
        this._again = false;
        this._againReason = '';
        this.catchUp(nextReason);
      }
    });
    return this._inflight;
  }

  async _runCatchUp(reason, { skipProbe = false } = {}) {
    const ws = this.app?.ws;
    this.pauseEviction(this._graceMs);

    if (!ws?.connected) {
      if (ws?.transport === 'ws') ws.reconnectNow?.();
      else this.app?.reconnectTransport?.();
      return { reason, reconnecting: true };
    }

    // --- P0: Liveness probe, sys.sub sync, ui.list ---
    let probeRes = null;
    if (!skipProbe) {
      probeRes = await this.probe();
      if (!probeRes.ok) {
        if (ws.transport === 'ws') ws.reconnectNow?.();
        else if (typeof this.app?.reconnectTransport === 'function') this.app.reconnectTransport();
        else ws.detachLink?.();
        return { reason, reconnecting: true, probe: probeRes };
      }
      if (probeRes.rebooted) {
        this.app?.deviceHost?.clearAll?.('board rebooted');
      }
    }

    if (!ws.connected || this._disposed) return { reason, aborted: true };
    await ws.syncSub?.({ immediate: true, force: true });

    if (this.app?.pexUi) {
      const uiList = await ws.call('ui.list').catch(() => null);
      if (uiList && ws.connected && !this._disposed) {
        await this.app.pexUi.sync(uiList).catch(() => {});
      }
    }

    // --- P1: Visible local panes + dev.list + local anker.snapshot ---
    const isSlow = this._isSlow();
    const visibleIds = [...(this.app?._visible || [])];
    const p1Steps = [];

    if (this.app?.devices) {
      p1Steps.push(async () => {
        const res = await ws.call('dev.list').catch(() => null);
        const list = res?.devices || res?.connected;
        if (Array.isArray(list)) this.app.devices.reconcileConnected?.(list);
      });
    }

    if (this.app?.deviceHost) {
      p1Steps.push(() => this.app.deviceHost.requestSnapshot?.());
    }

    for (const id of visibleIds) {
      if (id.includes('@')) continue;
      const win = this.app.windows?.get(id)?.win;
      if (!win || win.lazy) continue;
      p1Steps.push(async () => {
        if (typeof win._syncScanList === 'function') await win._syncScanList();
        if (typeof win._refreshDriverState === 'function') await win._refreshDriverState();
        if (typeof win._fill === 'function' && win.addr) await win._fill(win.addr);
        if (typeof win.refresh === 'function') await win.refresh();
        if (typeof win._poll === 'function') await win._poll();
        if (typeof win._adoptFresh === 'function') await win._adoptFresh();
      });
    }

    if (this.app?.settingsModal?.isOpen) {
      for (const s of this.app.sections || []) s.soon?.();
    }

    if (isSlow) {
      for (const step of p1Steps) {
        if (!ws.connected || this._disposed) break;
        await Promise.resolve(step()).catch(() => {});
      }
    } else {
      await Promise.allSettled(p1Steps.map((step) => Promise.resolve(step())));
    }

    // --- P2: mdns.peers + sequential catch-up for discovered peers ---
    if (!ws.connected || this._disposed) return { reason, aborted: true };
    const peerHost = this.app?.peerHost;
    if (peerHost?.enabled) {
      await peerHost._refresh?.().catch(() => {});
      for (const [, row] of [...(peerHost.peers || [])]) {
        if (!ws.connected || this._disposed) break;
        const session = row?.session;
        if (!session) continue;
        await session.ws?.syncSub?.({ immediate: true, force: true }).catch(() => {});
        await session.deviceHost?.requestSnapshot?.().catch(() => {});
        const visTools = (session.toolIds || []).filter((id) => this.app?._visible?.has(id));
        if (visTools.length && session.devices) {
          const res = await session.ws.call('dev.list').catch(() => null);
          const list = res?.devices || res?.connected;
          if (Array.isArray(list)) session.devices.reconcileConnected?.(list);
        }
        for (const id of visTools) {
          const win = this.app.windows?.get(id)?.win;
          if (!win || win.lazy) continue;
          if (typeof win._syncScanList === 'function') await win._syncScanList().catch(() => {});
          if (typeof win._refreshDriverState === 'function') await win._refreshDriverState().catch(() => {});
          if (typeof win._fill === 'function' && win.addr) await win._fill(win.addr).catch(() => {});
          if (typeof win.refresh === 'function') await win.refresh().catch(() => {});
        }
      }
    }

    return { reason, ok: true, probe: probeRes };
  }
}
