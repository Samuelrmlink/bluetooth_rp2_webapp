// Strict viewport-driven lazy history loader with debounce, immediate
// supersede/cancellation, IndexedDB-first lookup, and per-transport page caps.
// Pure and DOM-free.

import { decodeRollupBatch, decodeSampleBatch, TIER_BITS } from '../protocol.js';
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
  tierIndex,
} from './planner.js';

const NEAR_LIVE_WINDOW_US = 5_000_000;

function makeSignal() {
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

function makeClientId() {
  return `c${Math.random().toString(36).slice(2, 8)}`;
}

export function sessionBoundsFor(source) {
  if (!source) return { startUs: 0, endUs: 0 };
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
  return (Number.isFinite(raw) && raw > 0) ? (raw & 0x1f) : TIER_BITS.raw;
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
    onUpdate = null,
    onStatus = null,
    isConnected = null,
    clientId = makeClientId(),
  } = {}) {
    this._fetchPage = fetchPage;
    this._onUpdate = onUpdate;
    this._onStatus = onStatus;
    this._isConnected = isConnected;
    this.clientId = String(clientId || makeClientId());
    this._entries = new Map(); // sourceId -> active/debouncing state
    this._gen = 0;
  }

  _sleep(ms, signal) {
    if (!ms || ms <= 0 || signal?.cancelled) return Promise.resolve();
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
    if (prev.timer) clearTimeout(prev.timer);
    prev.signal.cancel();
    this._entries.delete(sourceId);
    if (prev.source && prev.statusShown) {
      this._onStatus?.(prev.source, '', { tier: prev.tier, isRefining: false });
    }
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
    if (source.kind === 'meter' && source.ring?.n > 0 && !(liveIsThrottled && targetTier === 'raw')) {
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

    const sdUnknownBounds = source.kind === 'sd' && startUs === 0 && endUs === 0 && (!(b > a));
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

    // Immediately cancel any previous pending or in-flight fetch for this source
    this.cancel(sourceId);

    const rawAvailMask = sourceTiersMask(source);
    let effectiveMask;
    if (typeof allowedTiersMask === 'number' && allowedTiersMask > 0) {
      const masked = rawAvailMask & (allowedTiersMask & 0x1f);
      if (masked > 0) {
        effectiveMask = masked;
      } else {
        // Fallback to coarsest available bit so user can never blank the graph
        let coarsestBit = TIER_BITS.raw;
        for (let i = TIERS.length - 1; i >= 0; i--) {
          if (rawAvailMask & (1 << i)) { coarsestBit = 1 << i; break; }
        }
        effectiveMask = coarsestBit;
      }
    } else {
      effectiveMask = applyHighResCap(rawAvailMask, highResEnabled);
    }
    const spanUs = sdUnknownBounds ? 3_600_000_000 : Math.max(1, b - a);
    const targetTier = chooseTier(spanUs, plotPx, effectiveMask, policy.tierBias ?? 1.5);
    const liveIsThrottled = !!(
      source.kind === 'meter'
      && (policy.throttled || policy.fetchOnZoom)
      && (source.desc?.sps || 0) > (policy.maxSps || Infinity)
    );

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

    const debounceMs = immediate ? 0 : Math.max(0, Number(policy.debounceMs ?? 150));

    return new Promise((resolve) => {
      const startRun = async () => {
        entry.timer = null;
        if (signal.cancelled || this._entries.get(sourceId)?.gen !== gen) {
          resolve({ fetched: 0, tier: targetTier, cancelled: true, remaining: 0 });
          return;
        }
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
        resolve(result);
      };

      if (debounceMs <= 0) {
        startRun();
      } else {
        entry.timer = setTimeout(startRun, debounceMs);
        signal._wake = () => {
          if (entry.timer) {
            clearTimeout(entry.timer);
            entry.timer = null;
          }
          resolve({ fetched: 0, tier: targetTier, cancelled: true, remaining: 0 });
        };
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
      // 1. Load overlapping IndexedDB chunks first before hitting the wire
      if (!store.diskListed) {
        await store.listDisk();
        if (signal.cancelled) return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
      }
      if (reqB > reqA) {
        const disk = store.diskWanted(targetTier, reqA, reqB);
        for (let i = disk.length - 1; i >= 0; i--) {
          if (signal.cancelled) return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
          const ok = await store.loadFromDisk(disk[i]);
          if (ok) this._onUpdate?.(source, targetTier);
        }
      }

      // 2. Recompute exact missing sub-spans strictly inside [reqA, reqB]
      const missing = this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled);
      entry.spans = missing;
      if (!missing.length) {
        return { fetched: 0, tier: targetTier, cancelled: false, remaining: 0 };
      }

      if (this._isConnected && !this._isConnected()) {
        return { fetched: 0, tier: targetTier, cancelled: true, remaining: missing.length };
      }

      // 2b. Coarse-first progressive overview: when a high-res viewport (raw / t100ms)
      // has NO coarse data at all yet and a coarser rollup tier is available on the board,
      // fetch 1 fast coarse overview page FIRST so the graph paints immediately before refining!
      const maxPages = Math.max(1, Math.min(4, Number(maxPagesOverride) || Number(policy.maxPages) || 3));
      const targetPts = Math.max(18, Number(policy.targetPts) || 200);
      const maxFrame = Math.max(512, Number(policy.maxFrame) || 3000);
      const queryDelayMs = Math.max(0, Number(policy.queryDelayMs) || 0);
      const channels = source.desc?.channels;

      let isRefining = hasCoarseFallbackCovering(store, targetTier, missing, reqA, reqB)
        || (liveIsThrottled && targetTier === 'raw' && source.ring?.n > 0);

      if (!isRefining && (targetTier === 'raw' || targetTier === 't100ms') && reqB > reqA && maxPages > 1) {
        const overviewTier = chooseOverviewTier(reqB - reqA, effectiveMask, targetTier);
        if (overviewTier) {
          const ovMissing = this._computeMissing(source, store, overviewTier, reqA, reqB, false);
          if (ovMissing.length) {
            const [ovFrom, ovTo] = ovMissing[ovMissing.length - 1];
            if (ovTo - ovFrom >= (TIER_BUCKET_US[overviewTier] || 1_000_000) * 2) {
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
              if (signal.cancelled || ovRes?.__cancelled || ovRes?.cancelled === true) {
                return { fetched: 0, tier: targetTier, cancelled: true, remaining: entry.spans.length };
              }
              if (ovRes && !ovRes.error && Number(ovRes.fmt) === 4) {
                const ovDec = decodeRollupBatch(ovRes, channels);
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

      entry.isRefining = isRefining;
      entry.statusShown = true;
      const note = isRefining ? `Refining ${targetTier}…` : `Loading ${targetTier}…`;
      this._onStatus?.(source, note, { tier: targetTier, isRefining });
      this._onUpdate?.(source, targetTier);

      // 3. Fetch ONLY the newest missing sub-span, hard-capped to policy.maxPages (2-4 max),
      // requesting newest-first pagination (`order: 'desc'`) so recent history appears first!
      const [spanFrom, spanTo] = missing[missing.length - 1];

      // History <-> live-stream seam handling:
      // - When a meter is streaming and the span tail touches the live seam (within 5s of ringStart / live tail),
      //   include 1 small overlap bucket so the seam into ringStart seals cleanly with zero gap.
      // - Never call markAbsent() on a near-live span that may simply not have flushed to SD yet.
      const ringStart = (source.kind === 'meter' && source.ring?.n) ? source.ring.timeAt(0) : 0;
      const ringEnd = (source.kind === 'meter' && source.ring?.n) ? source.ring.timeAt(source.ring.n - 1) : 0;
      const liveTailRef = source.kind === 'meter'
        ? Math.max(ringEnd, ringStart, Number(source.lastLiveUs || 0), Number(source.desc?.logTEndUs || 0))
        : 0;
      const isNearLive = source.kind === 'meter'
        && liveTailRef > 0
        && spanTo >= (liveTailRef - NEAR_LIVE_WINDOW_US);
      const samplePeriodUs = Math.max(1_000, Math.round(1e6 / Math.max(1, Number(source.desc?.sps) || 50)));
      const tierBucketUs = TIER_BUCKET_US[targetTier] || 0;
      const seamOverlapUs = (source.kind === 'meter' && ringStart > 0 && spanTo >= ringStart - NEAR_LIVE_WINDOW_US && spanTo <= ringStart + 1)
        ? Math.max(tierBucketUs, samplePeriodUs)
        : 0;
      const wireEndUs = spanTo > 0 ? Math.ceil(spanTo + seamOverlapUs) : 0;
      const seamSlackUs = Math.max(tierBucketUs, 2 * samplePeriodUs);

      let cursor = 0;
      let prevChunkTo = 0;
      let prevChunkFrom = 0;

      for (let page = 0; page < maxPages; page++) {
        if (signal.cancelled || (this._isConnected && !this._isConnected())) {
          cancelled = true;
          break;
        }
        if (page > 0 && queryDelayMs > 0) {
          await this._sleep(queryDelayMs, signal);
          if (signal.cancelled || (this._isConnected && !this._isConnected())) {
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
        if (!res || res.__cancelled || res.cancelled === true || signal.cancelled) {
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

        if (Number(res.fmt) === 4) {
          const decoded = decodeRollupBatch(res, channels);
          if (decoded && decoded.n > 0) {
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const effBucket = Math.max(1, decoded.effectiveBucketUs || decoded.bucketUs);
            const dataStart = decoded.t[0];
            const dataEnd = decoded.t[decoded.n - 1] + effBucket;
            const nearLiveGap = isNearLive && (spanTo - dataEnd > Math.max(seamSlackUs, effBucket));
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = decoded.tStartUs;
              cTo = decoded.tEndUs;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              cTo = page === 0
                ? (!nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd)
                : Math.max(dataEnd, prevChunkFrom || dataEnd);
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = (isLastPage && !nearLiveGap) ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || decoded.t0Us || dataStart)) {
              source.captureT0Us = source.desc?.logTStartUs || decoded.t0Us || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === 'sd' && unknownSpan && source.meta) {
              if (!source.meta.t_start_us && decoded.tStartUs) source.meta.t_start_us = decoded.tStartUs;
              if (!source.meta.t_end_us && decoded.tEndUs) source.meta.t_end_us = decoded.tEndUs;
            }
            const chunk = chunkFromRollup(decoded, channels, {
              from: cFrom,
              to: cTo,
              t0Us: source.captureT0Us || decoded.t0Us,
            });
            if (chunk) {
              store.add(chunk);
              prevChunkFrom = chunk.from;
              prevChunkTo = chunk.to;
              totalFetched += decoded.n;
            }
          }
        } else {
          const batch = decodeSampleBatch(res, channels);
          if (batch.length > 0) {
            const actualTier = res.tier || 'raw';
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const dataStart = batch[0].tUs;
            const dataEnd = batch[batch.length - 1].tUs + 1;
            const nearLiveGap = isNearLive && (spanTo - dataEnd > seamSlackUs);
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = dataStart;
              cTo = dataEnd;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              cTo = page === 0
                ? (!nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd)
                : Math.max(dataEnd, prevChunkFrom || dataEnd);
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = (isLastPage && !nearLiveGap) ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || dataStart > 0)) {
              source.captureT0Us = source.desc?.logTStartUs || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === 'sd' && unknownSpan && source.meta) {
              if (!source.meta.t_start_us) source.meta.t_start_us = dataStart;
              if (!source.meta.t_end_us) source.meta.t_end_us = dataEnd;
            }
            const chunk = chunkFromBatch(batch, channels, {
              from: cFrom,
              to: cTo,
              t0Us: source.captureT0Us || dataStart,
              tier: actualTier,
            });
            store.add(chunk);
            prevChunkFrom = chunk.from;
            prevChunkTo = chunk.to;
            totalFetched += batch.length;
          }
        }

        // Dynamically shrink active loading/refining spans after every chunk
        entry.spans = this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled);
        this._onUpdate?.(source, targetTier);

        if (isLastPage) {
          reachedEnd = true;
          break;
        }
        cursor = nextCur;
      }

      // Never mark a near-live span absent (SD flush / PSRAM may simply lag a couple seconds behind live).
      if (totalFetched === 0 && !hadError && !cancelled && reachedEnd && spanTo > spanFrom && !isNearLive) {
        store.markAbsent(targetTier, spanFrom, spanTo);
        this._onUpdate?.(source, targetTier);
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
