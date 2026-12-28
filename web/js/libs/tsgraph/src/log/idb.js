// Parameterized IndexedDB chunk cache for tsgraph history stores.
// Gracefully degrades to a no-op if IndexedDB is unavailable, blocked, or over quota.

function req(r) {
  return new Promise((resolve, reject) => {
    r.onsuccess = () => resolve(r.result);
    r.onerror = () => reject(r.error);
  });
}

function txDone(tx) {
  return new Promise((resolve, reject) => {
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error);
    tx.onabort = () => reject(tx.error);
  });
}

export function idbAvailable() {
  try {
    return typeof indexedDB !== 'undefined' && indexedDB !== null;
  } catch {
    return false;
  }
}

export function sessKey(namespace, session) {
  return `${namespace}|${session}`;
}

export function chunkKey(namespace, session, tier, from) {
  return `${namespace}|${session}|${tier}|${from}`;
}

export function createIdbCache(dbName = 'tsgraph-cache', dbVersion = 1) {
  let dbPromise = null;
  let persistAsked = false;

  function open() {
    if (dbPromise) return dbPromise;
    dbPromise = new Promise((resolve) => {
      if (!idbAvailable()) {
        resolve(null);
        return;
      }
      let r;
      try {
        r = indexedDB.open(dbName, dbVersion);
      } catch {
        resolve(null);
        return;
      }
      r.onupgradeneeded = () => {
        const db = r.result;
        if (!db.objectStoreNames.contains('meta')) {
          const m = db.createObjectStore('meta', { keyPath: 'key' });
          m.createIndex('sess', 'sess');
          m.createIndex('ts', 'ts');
        }
        if (!db.objectStoreNames.contains('data')) db.createObjectStore('data', { keyPath: 'key' });
      };
      r.onsuccess = () => resolve(r.result);
      r.onerror = () => resolve(null);
      r.onblocked = () => resolve(null);
    });
    return dbPromise;
  }

  async function putChunk(namespace, session, chunk) {
    const db = await open();
    if (!db) return null;
    const key = chunkKey(namespace, session, chunk.tier, chunk.from);
    const meta = {
      key,
      sess: sessKey(namespace, session),
      serial: namespace,
      namespace,
      session,
      tier: chunk.tier,
      from: chunk.from,
      to: chunk.to,
      n: chunk.n,
      bytes: chunk.bytes,
      ts: Date.now(),
    };
    const data = { key };
    for (const k of ['tier', 'ch', 'nCh', 'bucketUs', 't0Us', 'n', 't', 'energy', 'v', 'mean', 'min', 'max', 'count', 'from', 'to', 'bytes']) {
      if (chunk[k] !== undefined) data[k] = chunk[k];
    }
    try {
      const tx = db.transaction(['meta', 'data'], 'readwrite');
      tx.objectStore('meta').put(meta);
      tx.objectStore('data').put(data);
      await txDone(tx);
      return meta;
    } catch {
      return null;
    }
  }

  async function getChunk(key) {
    const db = await open();
    if (!db) return null;
    try {
      const tx = db.transaction('data', 'readonly');
      const v = await req(tx.objectStore('data').get(key));
      return v || null;
    } catch {
      return null;
    }
  }

  async function listSession(namespace, session) {
    const db = await open();
    if (!db) return [];
    try {
      const tx = db.transaction('meta', 'readonly');
      const rows = await req(tx.objectStore('meta').index('sess').getAll(sessKey(namespace, session)));
      return rows || [];
    } catch {
      return [];
    }
  }

  async function listAll() {
    const db = await open();
    if (!db) return [];
    try {
      const tx = db.transaction('meta', 'readonly');
      return (await req(tx.objectStore('meta').getAll())) || [];
    } catch {
      return [];
    }
  }

  async function deleteKeys(keys) {
    const db = await open();
    if (!db || !keys.length) return;
    try {
      const tx = db.transaction(['meta', 'data'], 'readwrite');
      for (const k of keys) {
        tx.objectStore('meta').delete(k);
        tx.objectStore('data').delete(k);
      }
      await txDone(tx);
    } catch { /* best effort */ }
  }

  async function enforceDiskBudget(maxBytes) {
    const rows = await listAll();
    let used = 0;
    for (const r of rows) used += r.bytes || 0;
    if (used <= maxBytes) return used;
    rows.sort((a, b) => a.ts - b.ts);
    const drop = [];
    for (const r of rows) {
      if (used <= maxBytes) break;
      drop.push(r.key);
      used -= r.bytes || 0;
    }
    await deleteKeys(drop);
    return used;
  }

  async function clearSerial(namespace) {
    const rows = await listAll();
    await deleteKeys(rows.filter((r) => !namespace || r.serial === namespace || r.namespace === namespace).map((r) => r.key));
  }

  async function diskUsage() {
    const rows = await listAll();
    let bytes = 0;
    for (const r of rows) bytes += r.bytes || 0;
    let quota = 0;
    let usage = 0;
    try {
      if (typeof navigator !== 'undefined' && navigator.storage && navigator.storage.estimate) {
        const e = await navigator.storage.estimate();
        quota = e.quota || 0;
        usage = e.usage || 0;
      }
    } catch { /* not offered */ }
    return { bytes, chunks: rows.length, quota, usage };
  }

  function requestPersist() {
    if (persistAsked) return;
    persistAsked = true;
    try {
      if (typeof navigator !== 'undefined' && navigator.storage && navigator.storage.persist) {
        navigator.storage.persist().catch(() => {});
      }
    } catch { /* not offered */ }
  }

  return {
    dbName,
    idbAvailable,
    sessKey,
    chunkKey,
    putChunk,
    getChunk,
    listSession,
    listAll,
    enforceDiskBudget,
    clearSerial,
    clearNamespace: clearSerial,
    diskUsage,
    requestPersist,
  };
}

const defaultIdb = createIdbCache('tsgraph-cache', 1);

export const putChunk = defaultIdb.putChunk;
export const getChunk = defaultIdb.getChunk;
export const listSession = defaultIdb.listSession;
export const listAll = defaultIdb.listAll;
export const enforceDiskBudget = defaultIdb.enforceDiskBudget;
export const clearSerial = defaultIdb.clearSerial;
export const diskUsage = defaultIdb.diskUsage;
export const requestPersist = defaultIdb.requestPersist;
