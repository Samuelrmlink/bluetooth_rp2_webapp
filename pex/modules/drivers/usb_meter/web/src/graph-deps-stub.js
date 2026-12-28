// Lightweight zero-tsgraph stub substituted for ./graph-deps.js in `dist/index.js`.
// Real HistStore / ViewportLoader / coverageBands / planner attach lazily when
// `./graph.js` is imported on demand (Meter Graph or Logging dialog).

export const isStub = true;

export const TIERS = Object.freeze(['raw', 't100ms', 't1s', 't10s', 't1m']);
export const TIER_BIT = Object.freeze({
  raw:    1 << 0,
  t100ms: 1 << 1,
  t1s:    1 << 2,
  t10s:   1 << 3,
  t1m:    1 << 4,
});
export const TIER_BUCKET_US = Object.freeze({
  raw:    0,
  t100ms: 100_000,
  t1s:    1_000_000,
  t10s:   10_000_000,
  t1m:    60_000_000,
});
export const TIER_MASK_COARSE   = TIER_BIT.t1s | TIER_BIT.t10s | TIER_BIT.t1m;
export const TIER_MASK_HIGH_RES = TIER_BIT.raw | TIER_BIT.t100ms;
export const CH_ENERGY = 1 << 7;

export function tierIndex(name) {
  const i = TIERS.indexOf(name);
  return i >= 0 ? i : 0;
}

export function applyHighResCap(tiersMask, highResEnabled) {
  const raw = (Number(tiersMask) || 0) & 0x1f;
  if (highResEnabled) return raw || TIER_BIT.raw;
  const coarse = raw & TIER_MASK_COARSE;
  return coarse || raw || TIER_BIT.raw;
}

export function sourceTiersMask(source) {
  const m = Number(source?.tiersMask ?? source?.desc?.tiersMask ?? source?.meta?.tiers_mask ?? 0);
  return (Number.isFinite(m) && m > 0) ? (m & 0x1f) : TIER_BIT.raw;
}
