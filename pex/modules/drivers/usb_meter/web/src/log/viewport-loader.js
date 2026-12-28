// USB meter ViewportLoader wrapper binding binary protocol decoders into tsgraph's ViewportLoader.

import { decodeRollupBatch, decodeSampleBatch } from '../protocol.js';
import {
  ViewportLoader as BaseViewportLoader,
  chooseViewportTier,
  retainLogPageChunk as baseRetainLogPageChunk,
  sessionBoundsFor,
  sourceTiersMask,
  hasCoarseFallbackCovering,
  TIER_BIT,
} from '../../../../../../../web/js/libs/tsgraph/src/log/viewport-loader.js';

export {
  chooseViewportTier,
  sessionBoundsFor,
  sourceTiersMask,
  hasCoarseFallbackCovering,
  TIER_BIT,
};

export function retainLogPageChunk(source, store, res, opts = {}) {
  return baseRetainLogPageChunk(source, store, res, {
    decodeRollup: decodeRollupBatch,
    decodeSamples: decodeSampleBatch,
    ...opts,
  });
}

export class ViewportLoader extends BaseViewportLoader {
  constructor(opts = {}) {
    super({
      decodeRollup: decodeRollupBatch,
      decodeSamples: decodeSampleBatch,
      ...opts,
    });
  }
}
