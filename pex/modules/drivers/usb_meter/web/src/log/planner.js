// LOD tier planning & chunk helpers re-exported from tsgraph (with 1e-6 fallback scale).

import {
  TIERS,
  TIER_BUCKET_US,
  TIER_BIT,
  TIER_MASK_HIGH_RES,
  TIER_MASK_COARSE,
  CH_ENERGY,
  tierIndex,
  applyHighResCap,
  chooseTier,
  isViewportFetchRelevant,
  chooseOverviewTier,
  nextRequest,
  stepUs,
  tiersOfMask,
  lowerBound,
  chunkBytes,
  chunkFromRing,
  chunkFromBatch as baseChunkFromBatch,
  chunkFromRollup,
} from '../../../../../../../web/js/libs/tsgraph/src/log/planner.js';

export {
  TIERS,
  TIER_BUCKET_US,
  TIER_BIT,
  TIER_MASK_HIGH_RES,
  TIER_MASK_COARSE,
  CH_ENERGY,
  tierIndex,
  applyHighResCap,
  chooseTier,
  isViewportFetchRelevant,
  chooseOverviewTier,
  nextRequest,
  stepUs,
  tiersOfMask,
  lowerBound,
  chunkBytes,
  chunkFromRing,
  chunkFromRollup,
};

export function chunkFromBatch(batch, channels, opts = {}) {
  const nCh = Math.max(1, channels?.length || (Array.isArray(batch) && batch.length ? batch[0].values.length : 2));
  const scaled = channels && channels.length
    ? channels
    : Array.from({ length: nCh }, (_, i) => ({ id: `ch${i}`, scale: 1e-6 }));
  return baseChunkFromBatch(batch, scaled, opts);
}
