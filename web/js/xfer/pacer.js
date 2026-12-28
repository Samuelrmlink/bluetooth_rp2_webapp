/* Adaptive transfer pacer for board file downloads (both HTTP Range slices
 * and WebSocket fs.read chunks). Keeps throughput bounded and dynamically
 * backs off whenever live WebSocket telemetry or interactive RPC latency
 * increases, so single-threaded ESP32 httpd, RP2350 SD/peer_proxy slots, and
 * live PEX telemetry are never starved. */

export const PACE_MODES = Object.freeze({
  auto: Object.freeze({
    id: 'auto',
    label: 'Auto',
    maxBytesPerSec: 96 * 1024,
    minBytesPerSec: 24 * 1024,
    quietBytesPerSec: 128 * 1024,
    httpSliceBytes: 32768,
    minGapMs: 20,
    adaptive: true,
  }),
  gentle: Object.freeze({
    id: 'gentle',
    label: 'Gentle',
    maxBytesPerSec: 32 * 1024,
    minBytesPerSec: 32 * 1024,
    quietBytesPerSec: 32 * 1024,
    httpSliceBytes: 16384,
    minGapMs: 40,
    adaptive: false,
  }),
  balanced: Object.freeze({
    id: 'balanced',
    label: 'Balanced',
    maxBytesPerSec: 96 * 1024,
    minBytesPerSec: 96 * 1024,
    quietBytesPerSec: 96 * 1024,
    httpSliceBytes: 32768,
    minGapMs: 20,
    adaptive: false,
  }),
  fast: Object.freeze({
    id: 'fast',
    label: 'Fast',
    maxBytesPerSec: 256 * 1024,
    minBytesPerSec: 256 * 1024,
    quietBytesPerSec: 256 * 1024,
    httpSliceBytes: 49152,
    minGapMs: 10,
    adaptive: false,
  }),
});

export function createAbortError(msg = 'aborted') {
  const err = new Error(msg);
  err.name = 'AbortError';
  err.aborted = true;
  return err;
}

const defaultNow = () => (typeof performance !== 'undefined' && typeof performance.now === 'function'
  ? performance.now()
  : Date.now());

function sleepAbortable(ms, signal, sleepImpl) {
  if (signal?.aborted) return Promise.reject(createAbortError());
  const wait = Math.max(0, Number(ms) || 0);
  if (sleepImpl) {
    return new Promise((resolve, reject) => {
      let settled = false;
      const onAbort = () => {
        if (settled) return;
        settled = true;
        reject(createAbortError());
      };
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
      Promise.resolve(sleepImpl(wait, signal)).then(
        () => {
          if (settled) return;
          settled = true;
          signal?.removeEventListener('abort', onAbort);
          if (signal?.aborted) reject(createAbortError());
          else resolve();
        },
        (e) => {
          if (settled) return;
          settled = true;
          signal?.removeEventListener('abort', onAbort);
          reject(e);
        },
      );
    });
  }
  return new Promise((resolve, reject) => {
    let timer = null;
    const onAbort = () => {
      if (timer != null) {
        clearTimeout(timer);
        timer = null;
      }
      reject(createAbortError());
    };
    if (signal) signal.addEventListener('abort', onAbort, { once: true });
    timer = setTimeout(() => {
      timer = null;
      signal?.removeEventListener('abort', onAbort);
      if (signal?.aborted) reject(createAbortError());
      else resolve();
    }, wait);
  });
}

const TRAFFIC_WINDOW_MS = 1500;
const RATE_WINDOW_MS = 2500;
const HIGH_RTT_MS = 120;
const SEVERE_RTT_MS = 240;

export class TransferPacer {
  constructor({
    mode = 'auto',
    maxBytesPerSec = 0,
    minGapMs = null,
    httpSliceBytes = 0,
    now = defaultNow,
    sleep = null,
  } = {}) {
    this._now = now;
    this._sleep = sleep;
    this._mode = mode in PACE_MODES ? mode : 'auto';
    this._customMaxBps = Number(maxBytesPerSec) > 0 ? Number(maxBytesPerSec) : 0;
    this._customMinGapMs = minGapMs != null && Number(minGapMs) >= 0 ? Number(minGapMs) : null;
    this._customSliceBytes = Number(httpSliceBytes) > 0 ? Number(httpSliceBytes) : 0;

    this._paused = false;
    this._resumeWaiters = new Set();

    this._autoCapBps = PACE_MODES.auto.maxBytesPerSec;
    this._debtMs = 0;
    this._bytesTransferred = 0;
    this._startedAt = 0;
    this._rateSamples = [];      // [{ at, bytes }]

    this._trafficSamples = [];   // [{ at, bytes }]
    this._lastTrafficAt = -Infinity;
    this._baselineRpcMs = 0;
    this._baselineBulkMs = 0;
    this._recentRpcMs = 0;
    this._lastRpcAt = -Infinity;
    this._inflightRpcs = 0;

    this._wsDetachers = [];
  }

  get mode() { return this._mode; }
  get paused() { return this._paused; }

  get preset() {
    return PACE_MODES[this._mode] || PACE_MODES.auto;
  }

  setMode(mode) {
    if (!(mode in PACE_MODES)) return false;
    this._mode = mode;
    this._customMaxBps = 0;
    this._customMinGapMs = null;
    this._customSliceBytes = 0;
    if (mode === 'auto') {
      this._autoCapBps = PACE_MODES.auto.maxBytesPerSec;
    }
    this._debtMs = Math.min(this._debtMs, 100);
    return true;
  }

  pause() {
    this._paused = true;
  }

  resume() {
    if (!this._paused) return;
    this._paused = false;
    this._debtMs = 0;
    const waiters = [...this._resumeWaiters];
    this._resumeWaiters.clear();
    for (const wake of waiters) wake();
  }

  _waitIfPaused(signal) {
    if (signal?.aborted) return Promise.reject(createAbortError());
    if (!this._paused) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const wake = () => {
        signal?.removeEventListener('abort', onAbort);
        this._resumeWaiters.delete(wake);
        if (signal?.aborted) reject(createAbortError());
        else resolve();
      };
      const onAbort = () => {
        this._resumeWaiters.delete(wake);
        reject(createAbortError());
      };
      this._resumeWaiters.add(wake);
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
    });
  }

  _pruneTraffic(now) {
    const cutoff = now - TRAFFIC_WINDOW_MS;
    while (this._trafficSamples.length && this._trafficSamples[0].at < cutoff) {
      this._trafficSamples.shift();
    }
  }

  _liveTrafficStats(now) {
    this._pruneTraffic(now);
    let total = 0;
    for (const s of this._trafficSamples) total += s.bytes;
    return {
      count: this._trafficSamples.length,
      bytes: total,
      bps: (total * 1000) / TRAFFIC_WINDOW_MS,
      active: (now - this._lastTrafficAt) < TRAFFIC_WINDOW_MS && this._trafficSamples.length > 0,
    };
  }

  noteLiveTraffic(bytes = 64) {
    const now = this._now();
    const n = Math.max(1, Number(bytes) || 64);
    this._trafficSamples.push({ at: now, bytes: n });
    this._lastTrafficAt = now;
    this._pruneTraffic(now);

    if (this.preset.adaptive && !this._customMaxBps) {
      const { count, bps } = this._liveTrafficStats(now);
      const target = (count >= 4 || bps >= 2048 || this._inflightRpcs > 0)
        ? PACE_MODES.auto.minBytesPerSec
        : 32 * 1024;
      this._autoCapBps = Math.max(PACE_MODES.auto.minBytesPerSec, Math.min(this._autoCapBps, target));
    }
  }

  noteRpcLatency(ms) {
    const rtt = Math.max(0, Number(ms) || 0);
    const now = this._now();
    this._lastRpcAt = now;
    const hadBaseline = this._baselineRpcMs > 0;
    // On high-RTT WAN/WireGuard links where bulk reads have already established
    // a steady baseline (e.g. 220-450ms), inherit that baseline so normal pings
    // don't permanently look "severely congested". Without a prior bulk baseline
    // (LAN or first-ever slow RPC), keep the strict 80ms floor.
    if (!hadBaseline) {
      this._baselineRpcMs = this._baselineBulkMs > 80
        ? Math.min(rtt, this._baselineBulkMs)
        : Math.min(rtt, 80);
    } else if (rtt < this._baselineRpcMs) {
      this._baselineRpcMs = this._baselineRpcMs * 0.7 + rtt * 0.3;
    } else {
      this._baselineRpcMs = this._baselineRpcMs * 0.95 + rtt * 0.05;
    }
    this._recentRpcMs = this._recentRpcMs > 0
      ? this._recentRpcMs * 0.4 + rtt * 0.6
      : rtt;

    if (this.preset.adaptive && !this._customMaxBps) {
      const delta = rtt - this._baselineRpcMs;
      const severe = this._baselineBulkMs > 80
        ? (delta >= SEVERE_RTT_MS && rtt >= this._baselineRpcMs * 1.8)
        : (rtt >= SEVERE_RTT_MS);
      const elevated = this._baselineBulkMs > 80
        ? (delta >= HIGH_RTT_MS && rtt >= this._baselineRpcMs * 1.5)
        : (rtt >= HIGH_RTT_MS || (this._baselineRpcMs > 0 && rtt > this._baselineRpcMs * 2.5 && rtt > 80));
      if (severe) {
        this._autoCapBps = PACE_MODES.auto.minBytesPerSec;
      } else if (elevated) {
        this._autoCapBps = Math.max(
          PACE_MODES.auto.minBytesPerSec,
          Math.min(this._autoCapBps * 0.65, 32 * 1024),
        );
      }
    }
  }

  beginRpc() {
    this._inflightRpcs++;
    if (this.preset.adaptive && !this._customMaxBps) {
      this._autoCapBps = Math.min(this._autoCapBps, 32 * 1024);
    }
  }

  endRpc(dtMs) {
    this._inflightRpcs = Math.max(0, this._inflightRpcs - 1);
    if (dtMs != null && Number.isFinite(dtMs)) {
      this.noteRpcLatency(dtMs);
    }
  }

  attachWs(wsApi) {
    if (!wsApi || typeof wsApi.on !== 'function') return () => {};
    const offEvt = wsApi.on('*', (ev) => {
      const name = String(ev?.evt || '');
      if (!name || name.startsWith('fs.') || name.startsWith('_')) return;
      let approx = 64;
      try {
        if (ev?.data != null) approx = Math.max(32, JSON.stringify(ev.data).length);
      } catch { /* ignore */ }
      this.noteLiveTraffic(approx);
    }, { passive: true });

    let restoreCall = null;
    if (typeof wsApi.call === 'function') {
      const origCall = wsApi.call;
      const pacer = this;
      try {
        const wrappedCall = function wrappedPacerCall(op, params, node, timeoutMs) {
          const isBulkRead = op === 'fs.read';
          const t0 = pacer._now();
          if (!isBulkRead) pacer.beginRpc();
          let p;
          try {
            p = origCall.call(this, op, params, node, timeoutMs);
          } catch (e) {
            if (!isBulkRead) pacer.endRpc(pacer._now() - t0);
            throw e;
          }
          if (p && typeof p.then === 'function') {
            p.then(
              () => {
                const dt = pacer._now() - t0;
                if (isBulkRead) {
                  // Learn link baseline RTT (e.g., 220-450ms over WireGuard VPN) so
                  // normal WAN RTT never false-triggers congestion, while sudden RTT
                  // spikes above baseline still back off immediately.
                  if (pacer._baselineBulkMs <= 0) {
                    pacer._baselineBulkMs = dt;
                  } else if (dt < pacer._baselineBulkMs) {
                    pacer._baselineBulkMs = pacer._baselineBulkMs * 0.7 + dt * 0.3;
                  } else {
                    pacer._baselineBulkMs = pacer._baselineBulkMs * 0.95 + dt * 0.05;
                  }
                  if (dt > pacer._baselineBulkMs * 1.8 && (dt - pacer._baselineBulkMs) >= HIGH_RTT_MS) {
                    pacer.noteRpcLatency(dt);
                  }
                } else {
                  pacer.endRpc(dt);
                }
              },
              (err) => {
                const dt = pacer._now() - t0;
                if (!isBulkRead) pacer.endRpc(dt);
                if (err?.code === 'busy' || err?.code === 'peer_fwd_busy' || err?.code === 'timeout') {
                  pacer.noteRpcLatency(Math.max(dt, SEVERE_RTT_MS));
                }
              },
            );
          } else if (!isBulkRead) {
            pacer.endRpc(pacer._now() - t0);
          }
          return p;
        };
        wsApi.call = wrappedCall;
        restoreCall = () => {
          if (wsApi.call === wrappedCall) wsApi.call = origCall;
        };
      } catch {
        // Read-only wsApi object: rely on passive wildcard listener alone.
      }
    }

    let detached = false;
    const detach = () => {
      if (detached) return;
      detached = true;
      try { offEvt?.(); } catch { /* ignore */ }
      try { restoreCall?.(); } catch { /* ignore */ }
      const idx = this._wsDetachers.indexOf(detach);
      if (idx >= 0) this._wsDetachers.splice(idx, 1);
    };
    this._wsDetachers.push(detach);
    return detach;
  }

  detachWs() {
    for (const fn of [...this._wsDetachers]) fn();
    this._wsDetachers.length = 0;
  }

  _isCongested(now = this._now()) {
    if (!this.preset.adaptive || this._customMaxBps) return false;
    const live = this._liveTrafficStats(now);
    if (live.active || this._inflightRpcs > 0) return true;
    const rpcThresh = this._baselineBulkMs > 80
      ? Math.max(HIGH_RTT_MS, this._baselineRpcMs + HIGH_RTT_MS)
      : HIGH_RTT_MS;
    if ((now - this._lastRpcAt) < 2000 && this._recentRpcMs >= rpcThresh) return true;
    return false;
  }

  suggestedWindow(maxInflight = 6) {
    const cap = Math.max(1, Number(maxInflight) || 1);
    if (this._paused) return 0;
    const now = this._now();
    const rpcThresh = this._baselineBulkMs > 80
      ? Math.max(HIGH_RTT_MS, this._baselineRpcMs + HIGH_RTT_MS)
      : HIGH_RTT_MS;
    const rttSpike = (now - this._lastRpcAt) < 2000 && this._recentRpcMs >= rpcThresh;
    if (rttSpike) return 1;
    const live = this._liveTrafficStats(now);
    // Heavy telemetry bursts drop to W=1 immediately; routine trickle telemetry
    // (e.g. 1 Hz tel.sample / 4 Hz readout) or a single ping keeps W=4 pipelining
    // active so high-RTT WireGuard WS transfers stay fast without starving telemetry.
    if (live.count >= 8 || live.bps >= 4096) return 1;
    if (live.active || this._inflightRpcs > 0) return Math.min(4, cap);
    if (this._mode === 'gentle') return Math.min(2, cap);
    return cap;
  }

  get effectiveCapBps() {
    if (this._customMaxBps > 0) return this._customMaxBps;
    if (!this.preset.adaptive) return this.preset.maxBytesPerSec;
    const now = this._now();
    let cap = this._autoCapBps;
    if (this._inflightRpcs > 0) {
      cap = Math.min(cap, PACE_MODES.auto.minBytesPerSec);
    } else if (this._liveTrafficStats(now).active) {
      cap = Math.min(cap, 32 * 1024);
    }
    return Math.max(PACE_MODES.auto.minBytesPerSec, Math.round(cap));
  }

  get httpSliceBytes() {
    if (this._customSliceBytes > 0) return this._customSliceBytes;
    if (this.preset.adaptive && this._isCongested()) {
      return 16384;
    }
    return this.preset.httpSliceBytes;
  }

  _effectiveMinGapMs(now = this._now()) {
    const base = this._customMinGapMs != null ? this._customMinGapMs : this.preset.minGapMs;
    if (!this.preset.adaptive || this._customMinGapMs != null) return base;
    if (this._inflightRpcs > 0) return Math.max(base, 50);
    if (this._liveTrafficStats(now).active) return Math.max(base, 40);
    if ((now - this._lastRpcAt) < 2000 && this._recentRpcMs >= HIGH_RTT_MS) {
      return Math.max(base, this._recentRpcMs >= SEVERE_RTT_MS ? 60 : 40);
    }
    return base;
  }

  async beforeChunk(signal) {
    if (signal?.aborted) throw createAbortError();
    while (this._paused) {
      await this._waitIfPaused(signal);
    }
    if (this.preset.adaptive && this._inflightRpcs > 0) {
      await sleepAbortable(this._effectiveMinGapMs(), signal, this._sleep);
      while (this._paused) {
        await this._waitIfPaused(signal);
      }
    }
  }

  beforeSlice(signal) {
    return this.beforeChunk(signal);
  }

  async afterChunk(bytes, dtMs = 0, signal, { isSlice = false } = {}) {
    if (signal?.aborted) throw createAbortError();
    const now = this._now();
    const n = Math.max(0, Number(bytes) || 0);
    if (!this._startedAt) this._startedAt = now;
    this._bytesTransferred += n;
    if (n > 0) {
      this._rateSamples.push({ at: now, bytes: n });
      const cutoff = now - RATE_WINDOW_MS;
      while (this._rateSamples.length > 1 && this._rateSamples[0].at < cutoff) {
        this._rateSamples.shift();
      }
    }

    // In auto mode, ramp back up gently once live traffic & high RTT subside.
    if (this.preset.adaptive && !this._customMaxBps) {
      const congested = this._isCongested(now);
      if (!congested) {
        const quietMs = Math.min(now - this._lastTrafficAt, now - this._lastRpcAt);
        const ceiling = quietMs > 3000 ? PACE_MODES.auto.quietBytesPerSec : PACE_MODES.auto.maxBytesPerSec;
        if (this._autoCapBps < ceiling) {
          const step = Math.max(4096, Math.round(this._autoCapBps * 0.15));
          this._autoCapBps = Math.min(ceiling, this._autoCapBps + step);
        }
        if ((now - this._lastRpcAt) >= 2000) {
          this._recentRpcMs *= 0.8;
        }
      }
    }

    const cap = this.effectiveCapBps;
    const costMs = cap > 0 ? (n / cap) * 1000 : 0;
    const elapsed = Math.max(0, Number(dtMs) || 0);
    this._debtMs = Math.max(0, this._debtMs + costMs - elapsed);
    const gap = this._effectiveMinGapMs(now);

    let waitMs = 0;
    if (isSlice) {
      waitMs = Math.max(gap, this._debtMs);
      this._debtMs = 0;
    } else if (this._debtMs >= gap) {
      waitMs = this._debtMs;
      this._debtMs = 0;
    } else if (this._isCongested(now)) {
      waitMs = Math.max(gap, this._debtMs);
      this._debtMs = 0;
    }

    if (waitMs > 0) {
      await sleepAbortable(waitMs, signal, this._sleep);
    } else {
      await sleepAbortable(0, signal, this._sleep);
    }
    while (this._paused) {
      await this._waitIfPaused(signal);
    }
  }

  afterSlice(bytes, dtMs = 0, signal) {
    return this.afterChunk(bytes, dtMs, signal, { isSlice: true });
  }

  _measuredBytesPerSec(now = this._now()) {
    if (!this._rateSamples.length) return 0;
    const cutoff = now - RATE_WINDOW_MS;
    let total = 0;
    let oldest = now;
    for (const s of this._rateSamples) {
      if (s.at < cutoff) continue;
      total += s.bytes;
      if (s.at < oldest) oldest = s.at;
    }
    const spanMs = Math.max(100, now - Math.min(oldest, this._startedAt || oldest));
    return Math.round((total * 1000) / Math.min(RATE_WINDOW_MS, spanMs));
  }

  stats() {
    const now = this._now();
    const live = this._liveTrafficStats(now);
    return {
      bytesPerSec: this._measuredBytesPerSec(now),
      mode: this._mode,
      paused: this._paused,
      effectiveCapBps: this.effectiveCapBps,
      httpSliceBytes: this.httpSliceBytes,
      bytesTransferred: this._bytesTransferred,
      congested: this._isCongested(now),
      avgRpcLatencyMs: Math.round(this._recentRpcMs),
      liveTrafficBps: Math.round(live.bps),
    };
  }
}
