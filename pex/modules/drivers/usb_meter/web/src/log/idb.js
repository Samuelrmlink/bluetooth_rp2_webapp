// Browser-disk IndexedDB cache (`btgw-meter-log`) backed by tsgraph's createIdbCache.

import { createIdbCache, idbAvailable, sessKey, chunkKey } from '../../../../../../../web/js/libs/tsgraph/src/log/idb.js';

export const meterIdb = createIdbCache('btgw-meter-log', 1);

export { idbAvailable, sessKey, chunkKey };
export const putChunk = meterIdb.putChunk;
export const getChunk = meterIdb.getChunk;
export const listSession = meterIdb.listSession;
export const listAll = meterIdb.listAll;
export const enforceDiskBudget = meterIdb.enforceDiskBudget;
export const clearSerial = meterIdb.clearSerial;
export const diskUsage = meterIdb.diskUsage;
export const requestPersist = meterIdb.requestPersist;
