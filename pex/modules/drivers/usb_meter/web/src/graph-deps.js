// Real graph/LOD history dependencies (used directly in Node tests and bundled
// into the lazy `graph.js` chunk in production builds).

export const isStub = false;

export { HistBudget, HistStore } from './log/histstore.js';
export { coverageBands, holeUs } from './log/bands.js';
export {
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  TIER_MASK_COARSE,
  TIER_MASK_HIGH_RES,
  applyHighResCap,
  chooseTier,
  nextRequest,
  chunkFromRing,
  chunkFromBatch,
  chunkFromRollup,
  tierIndex,
  CH_ENERGY,
} from './log/planner.js';
export {
  ViewportLoader,
  chooseViewportTier,
  retainLogPageChunk,
  sourceTiersMask,
} from './log/viewport-loader.js';
export { requestPersist } from './log/idb.js';
