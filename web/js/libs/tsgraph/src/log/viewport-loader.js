// Generic viewport-driven lazy history loader with adaptive debounce,
// immediate supersede/cancellation, late-chunk retention, IndexedDB-first lookup,
// coarse-first overview, and per-transport page caps. Pure and DOM-free.

import { mergeIntervals, subtractIntervals } from './intervals.js';
import {
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  applyHighResCap,
  chooseOverviewTier,
  chooseTier,
  chunkFromBatch,
  chunkFromRollup,
  isViewportFetchRelevant,
  tierIndex,
} from './planner.js';

const NEAR_LIVE_WINDOW_US = 15_000_000;
const NEAR_LIVE_EMPTY_COOLDOWN_MS = 1500;

export function chooseViewportTier(source, spanUs, plotPx, effectiveMask, policy = null) {
  const bias = policy?.tierBias ?? 1.5;
  const opts = {
    targetPts: policy?.targetPts || 260,
    sps: source?.kind === 'meter' ? (Number(source?.desc?.sps) || 0) : (Number(source?.sps) || 0),
  };
  return chooseTier(spanUs, plotPx, effectiveMask, bias, opts);
}

function defaultDecodeSamples(res) {
  if (Array.isArray(res?.samples)) return res.samples;
  return [];
}

function defaultDecodeRollup(res) {
  if (res && res.t && res.mean) return res;
  return null;
}

// Conservatively caches valid, already-received samples/rollups into HistStore
// (bounded strictly to [dataStart, dataEnd], never over-stamping requested span
// and never marking absent) when a request is cancelled mid-flight right as data arrives.
export function retainLogPageChunk(source, store, res, {
  fallbackTier = 'raw',
  decodeRollup = defaultDecodeRollup,
  decodeSamples = defaultDecodeSamples,
} = {}) {
  if (!source || !store || !res || res.__cancelled || res.cancelled === true || res.error) return null;
  if (source.hist && source.hist !== store) return null;
  const channels = source.desc?.channels || source.channels;
  if (res.chunk && res.chunk.n > 0) {
    store.add(res.chunk);
    return res.chunk;
  }
  if (Number(res.fmt) === 4 || (res.t && res.mean)) {
    const decoded = decodeRollup(res, channels);
    if (!decoded || decoded.n <= 0) return null;
    const effBucket = Math.max(1, decoded.effectiveBucketUs || decoded.bucketUs || 1);
    const dataStart = decoded.t[0];
    const dataEnd = decoded.t[decoded.n - 1] + effBucket;
    if (!source.captureT0Us && (source.desc?.logTStartUs || decoded.t0Us || dataStart)) {
      source.captureT0Us = source.desc?.logTStartUs || decoded.t0Us || dataStart;
      if (!store.t0Us) store.t0Us = source.captureT0Us;
    }
    const chunk = chunkFromRollup(decoded, channels, {
      from: dataStart,
      to: dataEnd,
      t0Us: source.captureT0Us || decoded.t0Us,
    });
    if (chunk) {
      store.add(chunk);
      return chunk;
    }
    return null;
  }
  const batch = decodeSamples(res, channels);
  if (!batch.length) return null;
  const actualTier = res.tier || fallbackTier || 'raw';
  const dataStart = batch[0].tUs;
  const dataEnd = batch[batch.length - 1].tUs + 1;
  if (!source.captureT0Us && (source.desc?.logTStartUs || dataStart > 0)) {
    source.captureT0Us = source.desc?.logTStartUs || dataStart;
    if (!store.t0Us) store.t0Us = source.captureT0Us;
  }
  const chunk = chunkFromBatch(batch, channels, {
    from: dataStart,
    to: dataEnd,
    t0Us: source.captureT0Us || dataStart,
    tier: actualTier,
  });
  store.add(chunk);
  return chunk;
}

function makeSignal() {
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

function makeClientId() {
  return `c${Math.random().toString(36).slice(2, 8)}`;
}

export function sessionBoundsFor(source) {
  if (!source) return { startUs: 0, endUs: 0 };
  if (typeof source.getBounds === 'function') {
    const b = source.getBounds();
    if (b) return { startUs: Number(b.startUs || 0) || 0, endUs: Number(b.endUs || 0) || 0 };
  }
  if (source.kind === 'sd') {
    const startUs = Number(source.meta?.t_start_us ?? source.captureT0Us ?? 0) || 0;
    const endUs = Number(source.meta?.t_end_us ?? 0)
      || (startUs > 0 && source.meta?.dur_us ? startUs + Number(source.meta.dur_us) : 0);
    return { startUs, endUs };
  }
  const startUs = Number(source.desc?.logTStartUs || source.captureT0Us || 0) || 0;
  const ringStart = source.ring?.n ? source.ring.timeAt(0) : 0;
  const ringEnd = source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0;
  const endUs = Math.max(
    Number(source.desc?.logTEndUs || 0) || 0,
    Number(source.lastLiveUs || 0) || 0,
    ringStart,
    ringEnd,
  );
  return { startUs, endUs };
}

export function sourceTiersMask(source) {
  const raw = Number(source?.tiersMask ?? source?.desc?.tiersMask ?? source?.meta?.tiers_mask ?? 0);
  return (Number.isFinite(raw) && raw > 0) ? (raw & 0x1f) : TIER_BIT.raw;
}

export function hasCoarseFallbackCovering(store, targetTier, spans, viewA = -Infinity, viewB = Infinity) {
  if (!store || !spans?.length) return false;
  const tIdx = tierIndex(targetTier);
  for (let i = tIdx + 1; i < TIERS.length; i++) {
    const tier = TIERS[i];
    for (const [s0, s1] of spans) {
      const wholeView = s0 <= viewA && s1 >= viewB;
      const chunks = store.query(tier, s0, s1);
      for (const c of chunks) {
        if (!c || !c.n) continue;
        if (wholeView) return true;
        const cf = Math.max(s0, c.from);
        const ct = Math.min(s1, c.to);
        if (ct <= cf) continue;
        const halfB = (c.bucketUs || 0) * 0.5;
        for (let k = 0; k < c.n; k++) {
          const mid = c.t[k] + halfB;
          if (mid >= cf && mid <= ct) return true;
          if (mid > ct) break;
        }
      }
    }
  }
  return false;
}

export class ViewportLoader {
  constructor({
    fetchPage,
    decodeRollup = defaultDecodeRollup,
    decodeSamples = defaultDecodeSamples,
    onUpdate = null,
    onStatus = null,
    onCancel = null,
    getCurrentViewport = null,
    isConnected = null,
    clientId = makeClientId(),
  } = {}) {
    this._fetchPage = fetchPage;
    this._decodeRollup = decodeRollup || defaultDecodeRollup;
    this._decodeSamples = decodeSamples || defaultDecodeSamples;
    this._onUpdate = onUpdate;
    this._onStatus = onStatus;
    this._onCancel = onCancel;
    this._getCurrentViewport = getCurrentViewport;
    this._isConnected = isConnected;
    this.clientId = String(clientId || makeClientId());
    this._entries = new Map();
    this._lastReqAt = new Map();
    this._lastTier = new Map();
    this._nearLiveCooldown = new Map();
    this._gen = 0;
  }

  _spanCooldownKey(sourceId, tier, fromUs, toUs) {
    return `${sourceId}:${tier}:${Math.round(fromUs / 5e5)}-${Math.round(toUs / 5e5)}`;
  }

  _noteNearLiveEmpty(sourceId, tier, fromUs, toUs) {
    const now = Date.now();
    for (const [k, exp] of this._nearLiveCooldown.entries()) {
      if (exp <= now) this._nearLiveCooldown.delete(k);
    }
    this._nearLiveCooldown.set(this._spanCooldownKey(sourceId, tier, fromUs, toUs), now + NEAR_LIVE_EMPTY_COOLDOWN_MS);
  }

  _pickMissingSpan(sourceId, tier, missing) {
    const now = Date.now();
    for (let i = missing.length - 1; i >= 0; i--) {
      const [f, t] = missing[i];
      const exp = this._nearLiveCooldown.get(this._spanCooldownKey(sourceId, tier, f, t)) || 0;
      if (exp <= now) return { span: missing[i], cooledOnly: false };
    }
    return { span: missing[missing.length - 1], cooledOnly: true };
  }

  clearCooldowns(sourceId = null) {
    if (!sourceId) { this._nearLiveCooldown.clear(); return; }
    const pfx = `${sourceId}:`;
    for (const k of [...this._nearLiveCooldown.keys()]) {
      if (k.startsWith(pfx)) this._nearLiveCooldown.delete(k);
    }
  }

  _sleep(ms, signal) {
    if (!ms || ms <= 0 || signal?.cancelled) return Promise.resolve();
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

  _computeDebounceMs(sourceId, targetTier, policy, immediate) {
    if (immediate) return 0;
    const rawMs = Math.max(0, Number(policy?.debounceMs ?? 150));
    if (rawMs <= 50) return rawMs;

    const now = Date.now();
    const prevAt = this._lastReqAt.get(sourceId) || 0;
    const prevTier = this._lastTier.get(sourceId) || '';
    const isBurst = prevAt > 0 && (now - prevAt) < 180;
    const tierChanged = !!(prevTier && prevTier !== targetTier);
    const transport = String(policy?.transport || 'ws').toLowerCase();

    if (transport === 'ble') return Math.min(rawMs, isBurst ? 180 : 140);
    if (transport === 'serial') return Math.min(rawMs, isBurst ? 140 : 110);
    if (transport === 'peer_fwd') {
      if (tierChanged && !isBurst) return Math.min(rawMs, 55);
      return Math.min(rawMs, isBurst ? 95 : 75);
    }
    if (tierChanged && !isBurst) return Math.min(rawMs, 45);
    return Math.min(rawMs, isBurst ? 75 : 60);
  }

  _isEntryRelevant(sourceId, entry) {
    if (!entry || entry.signal.cancelled) return false;
    if (typeof this._getCurrentViewport !== 'function') return true;
    const cur = this._getCurrentViewport(sourceId);
    if (!cur) return true;
    return isViewportFetchRelevant(entry, cur.a, cur.b, cur.targetTier);
  }

  getActiveFetch(sourceId) {
    const e = this._entries.get(sourceId);
    if (!e || e.signal.cancelled || !e.spans?.length) return null;
    return {
      tier: e.tier,
      spans: e.spans,
      from: e.from,
      to: e.to,
      isRefining: e.isRefining,
    };
  }

  cancel(sourceId) {
    const prev = this._entries.get(sourceId);
    if (!prev) return;
    if (prev.timer) {
      clearTimeout(prev.timer);
      prev.timer = null;
    }
    this._entries.delete(sourceId);
    prev.signal.cancel();
    this._onCancel?.(sourceId, prev);
    if (prev.source) {
      if (prev.statusShown) {
        this._onStatus?.(prev.source, '', { tier: prev.tier, isRefining: false });
      }
      this._onUpdate?.(prev.source, prev.tier);
    }
  }

  cancelIfIrrelevant(sourceId, a, b, targetTier) {
    const cur = this._entries.get(sourceId);
    if (!cur || cur.signal.cancelled) return false;
    if (!isViewportFetchRelevant(cur, a, b, targetTier)) {
      this.cancel(sourceId);
      return true;
    }
    return false;
  }

  cancelAll() {
    for (const id of [...this._entries.keys()]) {
      this.cancel(id);
    }
  }

  _computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled) {
    if (reqA === 0 && reqB === 0 && source.kind === 'sd') {
      return store.chunks.size === 0 ? [[0, 0]] : [];
    }
    const cov = [...store.covered(targetTier)];
    if ((source.kind === 'meter' || source.ring) && source.ring?.n > 0 && !(liveIsThrottled && targetTier === 'raw')) {
      const rStart = source.ring.timeAt(0);
      const rEnd = source.ring.timeAt(source.ring.n - 1) + 1;
      const liveSpans = subtractIntervals(rStart, rEnd, mergeIntervals(source.ringHoles || []));
      for (const iv of liveSpans) cov.push(iv);
    }
    return subtractIntervals(reqA, reqB, mergeIntervals(cov));
  }

  request({
    source,
    a,
    b,
    plotPx = 600,
    chMask = 0,
    policy = {},
    highResEnabled = true,
    allowedTiersMask = 0,
    immediate = false,
    maxPagesOverride = 0,
  } = {}) {
    if (!source || !source.hist || typeof this._fetchPage !== 'function') {
      return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 });
    }
    const sourceId = source.id || String(source.devId ?? '');
    const { startUs, endUs } = sessionBoundsFor(source);

    const sdUnknownBounds = source.kind === 'sd' && !(endUs > startUs) && (!(b > a) || source.hist.chunks.size === 0);
    let reqA = 0;
    let reqB = 0;
    if (!sdUnknownBounds) {
      if (!(b > a)) {
        this.cancel(sourceId);
        return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 });
      }
      reqA = startUs > 0 ? Math.max(a, startUs) : Math.max(0, a);
      reqB = endUs > 0 ? Math.min(b, endUs) : b;
      if (reqB <= reqA) {
        this.cancel(sourceId);
        return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 });
      }
    }

    this.cancel(sourceId);

    const rawAvailMask = sourceTiersMask(source);
    let effectiveMask;
    if (typeof allowedTiersMask === 'number' && allowedTiersMask > 0) {
      const masked = rawAvailMask & (allowedTiersMask & 0x1f);
      if (masked > 0) {
        effectiveMask = masked;
      } else {
        let coarsestBit = TIER_BIT.raw;
        for (let i = TIERS.length - 1; i >= 0; i--) {
          if (rawAvailMask & (1 << i)) { coarsestBit = 1 << i; break; }
        }
        effectiveMask = coarsestBit;
      }
    } else {
      effectiveMask = applyHighResCap(rawAvailMask, highResEnabled);
    }
    const spanUs = sdUnknownBounds ? 3_600_000_000 : Math.max(1, b - a);
    const targetTier = chooseViewportTier(source, spanUs, plotPx, effectiveMask, policy);
    const liveIsThrottled = !!(
      (source.kind === 'meter' || source.isLive)
      && (policy.throttled || policy.fetchOnZoom)
      && (source.desc?.sps || source.sps || 0) > (policy.maxSps || Infinity)
    );

    const debounceMs = this._computeDebounceMs(sourceId, targetTier, policy, immediate);
    this._lastReqAt.set(sourceId, Date.now());
    this._lastTier.set(sourceId, targetTier);

    const store = source.hist;
    const preMissing = store.diskListed
      ? this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled)
      : [[reqA, reqB]];
    if (!preMissing.length) {
      return Promise.resolve({ fetched: 0, tier: targetTier, cancelled: false, remaining: 0 });
    }

    const gen = ++this._gen;
    const signal = makeSignal();
    const isRefiningInit = hasCoarseFallbackCovering(store, targetTier, preMissing, reqA, reqB)
      || (liveIsThrottled && targetTier === 'raw' && source.ring?.n > 0);
    const entry = {
      gen,
      source,
      signal,
      tier: targetTier,
      from: reqA,
      to: reqB,
      spans: preMissing,
      isRefining: isRefiningInit,
      timer: null,
      statusShown: false,
    };
    this._entries.set(sourceId, entry);

    return new Promise((resolve) => {
      let settled = false;
      const finish = (val) => {
        if (settled) return;
        settled = true;
        resolve(val);
      };
      let started = false;
      const startRun = async () => {
        entry.timer = null;
        if (signal.cancelled || this._entries.get(sourceId)?.gen !== gen) {
          finish({ fetched: 0, tier: targetTier, cancelled: true, remaining: 0 });
          return;
        }
        started = true;
        const result = await this._runFetch(sourceId, entry, {
          source,
          store,
          reqA,
          reqB,
          targetTier,
          effectiveMask,
          chMask: chMask >>> 0,
          policy,
          liveIsThrottled,
          maxPagesOverride,
        });
        finish(result);
      };

      if (debounceMs <= 0) {
        startRun();
      } else {
        entry.timer = setTimeout(startRun, debounceMs);
        signal.onCancel(() => {
          if (entry.timer) {
            clearTimeout(entry.timer);
            entry.timer = null;
          }
          if (!started) {
            finish({ fetched: 0, tier: targetTier, cancelled: true, remaining: 0 });
          }
        });
      }
    });
  }

  async _runFetch(sourceId, entry, {
    source,
    store,
    reqA,
    reqB,
    targetTier,
    effectiveMask,
    chMask,
    policy,
    liveIsThrottled,
    maxPagesOverride,
  }) {
    const { signal, gen } = entry;
    let totalFetched = 0;
    let cancelled = false;
    let hadError = false;
    let reachedEnd = false;

    try {
      if (!store.diskListed) {
        await store.listDisk();
        if (signal.cancelled) return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
      }
      if (reqB > reqA) {
        const disk = store.diskWanted(targetTier, reqA, reqB);
        for (let i = disk.length - 1; i >= 0; i--) {
          if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
            return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
          }
          const ok = await store.loadFromDisk(disk[i]);
          if (ok) this._onUpdate?.(source, targetTier);
          if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
            return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
          }
        }
      }

      if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
        return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
      }

      const missing = this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled);
      entry.spans = missing;
      if (!missing.length) {
        return { fetched: 0, tier: targetTier, cancelled: false, remaining: 0 };
      }

      if (this._isConnected && !this._isConnected()) {
        return { fetched: 0, tier: targetTier, cancelled: true, remaining: missing.length };
      }

      const maxPages = Math.max(1, Math.min(4, Number(maxPagesOverride) || Number(policy.maxPages) || 3));
      const targetPts = Math.max(18, Number(policy.targetPts) || 200);
      const maxFrame = Math.max(512, Number(policy.maxFrame) || 3000);
      const queryDelayMs = Math.max(0, Number(policy.queryDelayMs) || 0);
      const channels = source.desc?.channels || source.channels;

      let isRefining = hasCoarseFallbackCovering(store, targetTier, missing, reqA, reqB)
        || (liveIsThrottled && targetTier === 'raw' && source.ring?.n > 0);

      if (!isRefining && (targetTier === 'raw' || targetTier === 't100ms') && reqB > reqA && maxPages > 1) {
        const overviewTier = chooseOverviewTier(reqB - reqA, effectiveMask, targetTier);
        if (overviewTier) {
          const ovMissing = this._computeMissing(source, store, overviewTier, reqA, reqB, false);
          if (ovMissing.length) {
            const [ovFrom, ovTo] = ovMissing[ovMissing.length - 1];
            if (ovTo - ovFrom >= Math.max(5_000_000, (TIER_BUCKET_US[overviewTier] || 1_000_000) * 5)) {
              if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
                return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
              }
              entry.isRefining = false;
              entry.statusShown = true;
              this._onStatus?.(source, `Loading ${overviewTier}…`, { tier: overviewTier, isRefining: false });
              this._onUpdate?.(source, overviewTier);
              const ovParams = {
                serial: source.desc?.serial || source.serial || '',
                session_id: source.logSessionId || source.sessionId || '',
                tier: overviewTier,
                t_start_us: Math.floor(ovFrom),
                t_end_us: Math.ceil(ovTo),
                target_points: Math.min(targetPts, 120),
                max_points: Math.min(targetPts, 120),
                ch_mask: chMask,
                max_frame: maxFrame,
                order: 'desc',
                supersede: true,
                client_id: this.clientId,
                cursor: 0,
              };
              if (source.kind === 'sd') ovParams.source = source.meta?.source || 'sd';
              const ovRes = await this._fetchPage(source, ovParams, signal);
              if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
                const kept = retainLogPageChunk(source, store, ovRes, {
                  fallbackTier: overviewTier,
                  decodeRollup: this._decodeRollup,
                  decodeSamples: this._decodeSamples,
                });
                if (kept) {
                  totalFetched += kept.n;
                  this._onUpdate?.(source, kept.tier);
                }
                return { fetched: totalFetched, tier: targetTier, cancelled: true, remaining: 0 };
              }
              if (ovRes?.__cancelled || ovRes?.cancelled === true) {
                return { fetched: 0, tier: targetTier, cancelled: true, remaining: entry.spans.length };
              }
              if (ovRes && !ovRes.error && (Number(ovRes.fmt) === 4 || (ovRes.t && ovRes.mean))) {
                const ovDec = this._decodeRollup(ovRes, channels);
                if (ovDec && ovDec.n > 0) {
                  const effB = ovDec.effectiveBucketUs || ovDec.bucketUs || 1_000_000;
                  const ovDataEnd = ovDec.t[ovDec.n - 1] + effB;
                  const ovTailRef = source.kind === 'meter'
                    ? Math.max(
                      source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0,
                      source.ring?.n ? source.ring.timeAt(0) : 0,
                      Number(source.lastLiveUs || 0),
                      Number(source.desc?.logTEndUs || 0),
                    )
                    : 0;
                  const ovNearLiveGap = source.kind === 'meter'
                    && ovTailRef > 0
                    && ovTo >= (ovTailRef - NEAR_LIVE_WINDOW_US)
                    && (ovTo - ovDataEnd > effB);
                  const ovChunk = chunkFromRollup(ovDec, channels, {
                    from: ovRes.done ? Math.min(ovFrom, ovDec.t[0]) : ovDec.t[0],
                    to: (!ovNearLiveGap && ovRes.order === 'desc') ? Math.max(ovDataEnd, ovTo) : ovDataEnd,
                    t0Us: source.captureT0Us || ovDec.t0Us,
                  });
                  if (ovChunk) {
                    store.add(ovChunk);
                    totalFetched += ovDec.n;
                    isRefining = true;
                    this._onUpdate?.(source, overviewTier);
                  }
                }
              }
            }
          }
        }
      }

      if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
        return { fetched: totalFetched, tier: targetTier, cancelled: true, remaining: 0 };
      }

      entry.isRefining = isRefining;
      entry.statusShown = true;
      const note = isRefining ? `Refining ${targetTier}…` : `Loading ${targetTier}…`;
      this._onStatus?.(source, note, { tier: targetTier, isRefining });
      this._onUpdate?.(source, targetTier);

      const picked = this._pickMissingSpan(sourceId, targetTier, missing);
      const [spanFrom, spanTo] = picked.span;
      const ringStart = (source.kind === 'meter' && source.ring?.n) ? source.ring.timeAt(0) : 0;
      const ringEnd = (source.kind === 'meter' && source.ring?.n) ? source.ring.timeAt(source.ring.n - 1) : 0;
      const liveTailRef = source.kind === 'meter'
        ? Math.max(ringEnd, ringStart, Number(source.lastLiveUs || 0), Number(source.desc?.logTEndUs || 0))
        : 0;
      const isNearLive = source.kind === 'meter'
        && liveTailRef > 0
        && spanTo >= (liveTailRef - NEAR_LIVE_WINDOW_US);
      const samplePeriodUs = Math.max(1_000, Math.round(1e6 / Math.max(1, Number(source.desc?.sps || source.sps) || 50)));
      const tierBucketUs = TIER_BUCKET_US[targetTier] || 0;
      const seamOverlapUs = (source.kind === 'meter' && ringStart > 0 && spanTo >= ringStart - NEAR_LIVE_WINDOW_US && spanTo <= ringStart + 1)
        ? Math.max(tierBucketUs, samplePeriodUs)
        : 0;
      const wireEndUs = spanTo > 0 ? Math.ceil(spanTo + seamOverlapUs) : 0;
      const seamSlackUs = Math.max(tierBucketUs, 2 * samplePeriodUs);

      let cursor = 0;
      let prevChunkTo = 0;
      let prevChunkFrom = 0;
      let maxDataEnd = 0;

      for (let page = 0; page < maxPages; page++) {
        if (signal.cancelled || !this._isEntryRelevant(sourceId, entry) || (this._isConnected && !this._isConnected())) {
          cancelled = true;
          break;
        }
        if (page > 0 && queryDelayMs > 0) {
          await this._sleep(queryDelayMs, signal);
          if (signal.cancelled || !this._isEntryRelevant(sourceId, entry) || (this._isConnected && !this._isConnected())) {
            cancelled = true;
            break;
          }
        }

        const params = {
          serial: source.desc?.serial || source.serial || '',
          session_id: source.logSessionId || source.sessionId || '',
          tier: targetTier,
          t_start_us: Math.floor(spanFrom),
          t_end_us: wireEndUs,
          target_points: targetPts,
          max_points: targetPts,
          ch_mask: chMask,
          max_frame: maxFrame,
          order: 'desc',
          supersede: true,
          client_id: this.clientId,
          cursor,
        };
        if (source.kind === 'sd') params.source = source.meta?.source || 'sd';

        const res = await this._fetchPage(source, params, signal);
        if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
          const kept = retainLogPageChunk(source, store, res, {
            fallbackTier: targetTier,
            decodeRollup: this._decodeRollup,
            decodeSamples: this._decodeSamples,
          });
          if (kept) {
            totalFetched += kept.n;
            this._onUpdate?.(source, kept.tier);
          }
          cancelled = true;
          break;
        }
        if (!res || res.__cancelled || res.cancelled === true) {
          cancelled = true;
          break;
        }
        if (res.error) {
          hadError = true;
          break;
        }

        const nextCur = Number(res.cursor_next || 0);
        const isLastPage = !!(res.done || !nextCur || nextCur <= cursor);
        const isDesc = res.order === 'desc';
        const fileTStart = Number(res.file_t_start_us || 0);

        if (res.chunk && res.chunk.n > 0) {
          store.add(res.chunk);
          prevChunkFrom = res.chunk.from;
          prevChunkTo = res.chunk.to;
          totalFetched += res.chunk.n;
        } else if (Number(res.fmt) === 4 || (res.t && res.mean)) {
          const decoded = this._decodeRollup(res, channels);
          if (decoded && decoded.n > 0) {
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const effBucket = Math.max(1, decoded.effectiveBucketUs || decoded.bucketUs);
            const dataStart = decoded.t[0];
            const dataEnd = decoded.t[decoded.n - 1] + effBucket;
            const nearLiveGap = isNearLive && (spanTo - dataEnd > Math.max(seamSlackUs, effBucket));
            const bridgeCap = Math.max(4 * effBucket, 10_000_000);
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = decoded.tStartUs;
              cTo = decoded.tEndUs;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              const canBridge = prevChunkFrom > dataEnd && (prevChunkFrom - dataEnd) <= bridgeCap;
              cTo = page === 0
                ? (!nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd)
                : (canBridge ? prevChunkFrom : dataEnd);
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = (isLastPage && !nearLiveGap) ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || fileTStart || decoded.t0Us || dataStart)) {
              source.captureT0Us = source.desc?.logTStartUs || fileTStart || decoded.t0Us || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === 'sd' && unknownSpan && source.meta) {
              const trueStart = fileTStart || decoded.t0Us || (isLastPage ? decoded.tStartUs : 0) || dataStart;
              const totalEnd = (Number(res.total) > 0 && decoded.bucketUs > 0)
                ? ((decoded.t0Us || 0) + Number(res.total) * decoded.bucketUs)
                : 0;
              const trueEnd = Math.max(decoded.tEndUs || 0, dataEnd, totalEnd);
              if (!source.meta.t_start_us && trueStart > 0) source.meta.t_start_us = trueStart;
              if (trueEnd > (source.meta.t_end_us || 0)) source.meta.t_end_us = trueEnd;
              if (source.desc) {
                if (!source.desc.logTStartUs && source.meta.t_start_us > 0) source.desc.logTStartUs = source.meta.t_start_us;
                if (source.meta.t_end_us > (source.desc.logTEndUs || 0)) source.desc.logTEndUs = source.meta.t_end_us;
              }
            }
            const chunk = chunkFromRollup(decoded, channels, {
              from: cFrom,
              to: cTo,
              t0Us: source.captureT0Us || fileTStart || decoded.t0Us,
            });
            if (chunk) {
              store.add(chunk);
              if (chunk.tier && chunk.tier !== targetTier && cTo > cFrom) {
                store.markAbsent(targetTier, cFrom, cTo);
              }
              prevChunkFrom = chunk.from;
              prevChunkTo = chunk.to;
              if (dataEnd > maxDataEnd) maxDataEnd = dataEnd;
              totalFetched += decoded.n;
            }
          }
        } else {
          const batch = this._decodeSamples(res, channels);
          if (batch.length > 0) {
            const actualTier = res.tier || 'raw';
            const decimate = Math.max(1, Number(res.decimate) || 1);
            const decBucketUs = decimate > 1 ? Math.round(decimate * samplePeriodUs) : 0;
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const dataStart = batch[0].tUs;
            const dataEnd = batch[batch.length - 1].tUs + Math.max(1, decBucketUs);
            const nearLiveGap = isNearLive && (spanTo - dataEnd > Math.max(seamSlackUs, decBucketUs));
            const bridgeCap = Math.max(4 * Math.max(samplePeriodUs, decBucketUs), 10_000_000);
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = dataStart;
              cTo = dataEnd;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              const canBridge = prevChunkFrom > dataEnd && (prevChunkFrom - dataEnd) <= bridgeCap;
              cTo = page === 0
                ? (!nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd)
                : (canBridge ? prevChunkFrom : dataEnd);
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = (isLastPage && !nearLiveGap) ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || fileTStart || dataStart > 0)) {
              source.captureT0Us = source.desc?.logTStartUs || fileTStart || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === 'sd' && unknownSpan && source.meta) {
              const trueStart = fileTStart || Number(res.t0_us || 0) || (isLastPage ? dataStart : 0) || dataStart;
              const trueEnd = Math.max(dataEnd, Number(res.t_end_us || 0));
              if (!source.meta.t_start_us && trueStart > 0) source.meta.t_start_us = trueStart;
              if (trueEnd > (source.meta.t_end_us || 0)) source.meta.t_end_us = trueEnd;
              if (Number(res.total) > 0 && !source.meta.samples) source.meta.samples = Number(res.total);
              if (source.desc) {
                if (!source.desc.logTStartUs && source.meta.t_start_us > 0) source.desc.logTStartUs = source.meta.t_start_us;
                if (source.meta.t_end_us > (source.desc.logTEndUs || 0)) source.desc.logTEndUs = source.meta.t_end_us;
              }
            }
            const chunk = chunkFromBatch(batch, channels, {
              from: cFrom,
              to: cTo,
              t0Us: source.captureT0Us || fileTStart || dataStart,
              tier: actualTier,
              bucketUs: decBucketUs,
            });
            store.add(chunk);
            if (actualTier !== targetTier && cTo > cFrom) {
              store.markAbsent(targetTier, cFrom, cTo);
            }
            prevChunkFrom = chunk.from;
            prevChunkTo = chunk.to;
            if (dataEnd > maxDataEnd) maxDataEnd = dataEnd;
            totalFetched += batch.length;
          }
        }

        entry.spans = this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled);
        this._onUpdate?.(source, targetTier);

        if (isLastPage) {
          reachedEnd = true;
          break;
        }
        cursor = nextCur;
      }

      // When a rollup tier (e.g. t100ms/t1s) lags behind live because SD blocks haven't
      // flushed yet, pull 1 fast page from the board's raw RAM ring so a near-live resume
      // ringHole renders real samples immediately instead of showing "loading..." until SD flushes.
      if (
        !hadError
        && !cancelled
        && reachedEnd
        && targetTier !== 'raw'
        && isNearLive
        && (effectiveMask & TIER_BIT.raw)
        && source.kind === 'meter'
        && (source.ringHoles?.length > 0)
        && (totalFetched === 0 || (maxDataEnd > 0 && spanTo - maxDataEnd > seamSlackUs))
      ) {
        const ramFrom = Math.max(spanFrom, maxDataEnd > 0 ? maxDataEnd : spanFrom, liveTailRef - NEAR_LIVE_WINDOW_US);
        if (spanTo > ramFrom && (!this._isConnected || this._isConnected())) {
          const ramParams = {
            serial: source.desc?.serial || source.serial || '',
            session_id: source.logSessionId || source.sessionId || '',
            tier: 'raw',
            t_start_us: Math.floor(ramFrom),
            t_end_us: wireEndUs,
            target_points: Math.min(targetPts, 160),
            max_points: Math.min(targetPts, 160),
            ch_mask: chMask,
            max_frame: maxFrame,
            order: 'desc',
            supersede: false,
            client_id: `${this.clientId}-ram`,
            cursor: 0,
          };
          const ramRes = await this._fetchPage(source, ramParams, signal);
          if (ramRes && !ramRes.__cancelled && ramRes.cancelled !== true && !ramRes.error) {
            const kept = retainLogPageChunk(source, store, ramRes, {
              fallbackTier: 'raw',
              decodeRollup: this._decodeRollup,
              decodeSamples: this._decodeSamples,
            });
            if (kept) {
              totalFetched += kept.n;
              this._onUpdate?.(source, kept.tier);
            }
          }
        }
      }

      if (totalFetched === 0 && !hadError && !cancelled && reachedEnd && spanTo > spanFrom) {
        if (!isNearLive) {
          store.markAbsent(targetTier, spanFrom, spanTo);
          this._onUpdate?.(source, targetTier);
        } else {
          // Near-live empty reply (e.g. SD flush lag): briefly cool down this sliver so
          // older missing spans (like the bulk of a phone-sleep gap) are fetched next instead of starved.
          this._noteNearLiveEmpty(sourceId, targetTier, spanFrom, spanTo);
        }
      } else if (isNearLive && targetTier !== 'raw' && maxDataEnd < spanTo - seamSlackUs) {
        // Cool down the unflushed rollup tail while RAM raw fallback displays it so older
        // paused spans in the viewport are never starved behind SD rollup flush lag.
        this._noteNearLiveEmpty(sourceId, targetTier, Math.max(spanFrom, maxDataEnd || spanFrom), spanTo);
      }

      return { fetched: totalFetched, tier: targetTier, cancelled, remaining: entry.spans.length };
    } catch {
      hadError = true;
      return { fetched: totalFetched, tier: targetTier, cancelled: false, remaining: entry.spans?.length || 0 };
    } finally {
      if (this._entries.get(sourceId)?.gen === gen) {
        this._entries.delete(sourceId);
        if (entry.statusShown) {
          this._onStatus?.(source, '', { tier: targetTier, isRefining: false });
        }
        this._onUpdate?.(source, targetTier);
      }
    }
  }
}

export { TIER_BIT };
