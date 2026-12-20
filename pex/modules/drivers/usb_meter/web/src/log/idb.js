// Browser-disk IndexedDB cache (`btgw-meter-log`) for USB meter history chunks.
// Gracefully degrades to a no-op if IndexedDB is unavailable, blocked, or over quota.

const DB_NAME = 'btgw-meter-log';
const DB_VERSION = 1;

let dbPromise = null;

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

function open() {
  if (dbPromise) return dbPromise;
  dbPromise = new Promise((resolve) => {
    if (!idbAvailable()) {
      resolve(null);
      return;
    }
    let r;
    try {
      r = indexedDB.open(DB_NAME, DB_VERSION);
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

export function sessKey(serial, session) {
  return `${serial}|${session}`;
}

export function chunkKey(serial, session, tier, from) {
  return `${serial}|${session}|${tier}|${from}`;
}

export async function putChunk(serial, session, chunk) {
  const db = await open();
  if (!db) return null;
  const key = chunkKey(serial, session, chunk.tier, chunk.from);
  const meta = {
    key,
    sess: sessKey(serial, session),
    serial,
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

export async function getChunk(key) {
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

export async function listSession(serial, session) {
  const db = await open();
  if (!db) return [];
  try {
    const tx = db.transaction('meta', 'readonly');
    const rows = await req(tx.objectStore('meta').index('sess').getAll(sessKey(serial, session)));
    return rows || [];
  } catch {
    return [];
  }
}

export async function listAll() {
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
  } catch {
    /* best effort */
  }
}

export async function enforceDiskBudget(maxBytes) {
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

export async function clearSerial(serial) {
  const rows = await listAll();
  await deleteKeys(rows.filter((r) => !serial || r.serial === serial).map((r) => r.key));
}

export async function diskUsage() {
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
  } catch {
    /* not offered */
  }
  return { bytes, chunks: rows.length, quota, usage };
}

let persistAsked = false;
export function requestPersist() {
  if (persistAsked) return;
  persistAsked = true;
  try {
    if (typeof navigator !== 'undefined' && navigator.storage && navigator.storage.persist) {
      navigator.storage.persist().catch(() => {});
    }
  } catch {
    /* not offered */
  }
}
