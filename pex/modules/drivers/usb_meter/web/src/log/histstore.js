// Bounded RAM (LRU) + IndexedDB history chunk store backed by tsgraph.

import { HistBudget as BaseHistBudget, HistStore as BaseHistStore } from '../../../../../../../web/js/libs/tsgraph/src/log/histstore.js';
import { meterIdb } from './idb.js';

export class HistBudget extends BaseHistBudget {
  constructor(opts = {}) {
    super({ limitBytes: 16 * 1024 * 1024, idb: meterIdb, ...opts });
  }
}

export class HistStore extends BaseHistStore {
  constructor(opts = {}) {
    super({ idb: meterIdb, ...opts });
  }
}
