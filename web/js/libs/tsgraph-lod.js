var __defProp = Object.defineProperty;
var __export = (target, all) => {
  for (var name in all)
    __defProp(target, name, { get: all[name], enumerable: true });
};

// web/js/libs/tsgraph/src/ring.js
import { SampleRing as BaseSampleRing, ringLowerBound, DEFAULT_MAX_CAP } from "./tsgraph-lite.js";

// web/js/libs/tsgraph/src/log/intervals.js
function mergeIntervals(list) {
  const s = (list || []).filter((iv) => iv && iv[1] > iv[0]).map((iv) => [iv[0], iv[1]]).sort((p, q) => p[0] - q[0]);
  const out = [];
  for (const iv of s) {
    const last = out[out.length - 1];
    if (last && iv[0] <= last[1]) {
      if (iv[1] > last[1]) last[1] = iv[1];
    } else {
      out.push(iv);
    }
  }
  return out;
}
function subtractIntervals(a, b, covered) {
  const out = [];
  let x = a;
  for (const iv of covered || []) {
    if (iv[1] <= x) continue;
    if (iv[0] >= b) break;
    if (iv[0] > x) out.push([x, Math.min(iv[0], b)]);
    x = Math.max(x, iv[1]);
    if (x >= b) break;
  }
  if (x < b) out.push([x, b]);
  return out;
}
function overlaps(iv, a, b) {
  return iv[0] < b && iv[1] > a;
}
function totalLength(list) {
  let n = 0;
  for (const iv of list || []) n += Math.max(0, iv[1] - iv[0]);
  return n;
}

// web/js/libs/tsgraph/src/log/idb.js
var idb_exports = {};
__export(idb_exports, {
  chunkKey: () => chunkKey,
  clearSerial: () => clearSerial,
  createIdbCache: () => createIdbCache,
  diskUsage: () => diskUsage,
  enforceDiskBudget: () => enforceDiskBudget,
  getChunk: () => getChunk,
  idbAvailable: () => idbAvailable,
  listAll: () => listAll,
  listSession: () => listSession,
  putChunk: () => putChunk,
  requestPersist: () => requestPersist,
  sessKey: () => sessKey
});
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
function idbAvailable() {
  try {
    return typeof indexedDB !== "undefined" && indexedDB !== null;
  } catch {
    return false;
  }
}
function sessKey(namespace, session) {
  return `${namespace}|${session}`;
}
function chunkKey(namespace, session, tier, from) {
  return `${namespace}|${session}|${tier}|${from}`;
}
function createIdbCache(dbName = "tsgraph-cache", dbVersion = 1) {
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
        if (!db.objectStoreNames.contains("meta")) {
          const m = db.createObjectStore("meta", { keyPath: "key" });
          m.createIndex("sess", "sess");
          m.createIndex("ts", "ts");
        }
        if (!db.objectStoreNames.contains("data")) db.createObjectStore("data", { keyPath: "key" });
      };
      r.onsuccess = () => resolve(r.result);
      r.onerror = () => resolve(null);
      r.onblocked = () => resolve(null);
    });
    return dbPromise;
  }
  async function putChunk2(namespace, session, chunk) {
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
      ts: Date.now()
    };
    const data = { key };
    for (const k of ["tier", "ch", "nCh", "bucketUs", "t0Us", "n", "t", "energy", "v", "mean", "min", "max", "count", "from", "to", "bytes"]) {
      if (chunk[k] !== void 0) data[k] = chunk[k];
    }
    try {
      const tx = db.transaction(["meta", "data"], "readwrite");
      tx.objectStore("meta").put(meta);
      tx.objectStore("data").put(data);
      await txDone(tx);
      return meta;
    } catch {
      return null;
    }
  }
  async function getChunk2(key) {
    const db = await open();
    if (!db) return null;
    try {
      const tx = db.transaction("data", "readonly");
      const v = await req(tx.objectStore("data").get(key));
      return v || null;
    } catch {
      return null;
    }
  }
  async function listSession2(namespace, session) {
    const db = await open();
    if (!db) return [];
    try {
      const tx = db.transaction("meta", "readonly");
      const rows = await req(tx.objectStore("meta").index("sess").getAll(sessKey(namespace, session)));
      return rows || [];
    } catch {
      return [];
    }
  }
  async function listAll2() {
    const db = await open();
    if (!db) return [];
    try {
      const tx = db.transaction("meta", "readonly");
      return await req(tx.objectStore("meta").getAll()) || [];
    } catch {
      return [];
    }
  }
  async function deleteKeys(keys) {
    const db = await open();
    if (!db || !keys.length) return;
    try {
      const tx = db.transaction(["meta", "data"], "readwrite");
      for (const k of keys) {
        tx.objectStore("meta").delete(k);
        tx.objectStore("data").delete(k);
      }
      await txDone(tx);
    } catch {
    }
  }
  async function enforceDiskBudget2(maxBytes) {
    const rows = await listAll2();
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
  async function clearSerial2(namespace) {
    const rows = await listAll2();
    await deleteKeys(rows.filter((r) => !namespace || r.serial === namespace || r.namespace === namespace).map((r) => r.key));
  }
  async function diskUsage2() {
    const rows = await listAll2();
    let bytes = 0;
    for (const r of rows) bytes += r.bytes || 0;
    let quota = 0;
    let usage = 0;
    try {
      if (typeof navigator !== "undefined" && navigator.storage && navigator.storage.estimate) {
        const e = await navigator.storage.estimate();
        quota = e.quota || 0;
        usage = e.usage || 0;
      }
    } catch {
    }
    return { bytes, chunks: rows.length, quota, usage };
  }
  function requestPersist2() {
    if (persistAsked) return;
    persistAsked = true;
    try {
      if (typeof navigator !== "undefined" && navigator.storage && navigator.storage.persist) {
        navigator.storage.persist().catch(() => {
        });
      }
    } catch {
    }
  }
  return {
    dbName,
    idbAvailable,
    sessKey,
    chunkKey,
    putChunk: putChunk2,
    getChunk: getChunk2,
    listSession: listSession2,
    listAll: listAll2,
    enforceDiskBudget: enforceDiskBudget2,
    clearSerial: clearSerial2,
    clearNamespace: clearSerial2,
    diskUsage: diskUsage2,
    requestPersist: requestPersist2
  };
}
var defaultIdb = createIdbCache("tsgraph-cache", 1);
var putChunk = defaultIdb.putChunk;
var getChunk = defaultIdb.getChunk;
var listSession = defaultIdb.listSession;
var listAll = defaultIdb.listAll;
var enforceDiskBudget = defaultIdb.enforceDiskBudget;
var clearSerial = defaultIdb.clearSerial;
var diskUsage = defaultIdb.diskUsage;
var requestPersist = defaultIdb.requestPersist;

// web/js/libs/tsgraph/src/log/histstore.js
var MOBILE_RAM_LIMIT_BYTES = 10 * 1024 * 1024;
var DESKTOP_RAM_LIMIT_BYTES = 32 * 1024 * 1024;
function isCoarsePointerDevice() {
  try {
    if (typeof window !== "undefined" && typeof window.matchMedia === "function") {
      if (window.matchMedia("(pointer: coarse)").matches) return true;
    }
    if (typeof navigator !== "undefined" && Number(navigator.maxTouchPoints) > 0 && typeof window !== "undefined" && window.innerWidth > 0 && window.innerWidth <= 900) {
      return true;
    }
  } catch {
  }
  return false;
}
function defaultRamLimitBytes(isMobile = isCoarsePointerDevice()) {
  return isMobile ? MOBILE_RAM_LIMIT_BYTES : DESKTOP_RAM_LIMIT_BYTES;
}
var HistBudget = class {
  constructor({ limitBytes, saveToDisk = false, diskLimitBytes = 256 * 1024 * 1024, idb = idb_exports } = {}) {
    this.limitBytes = Number.isFinite(Number(limitBytes)) && Number(limitBytes) > 0 ? Number(limitBytes) : defaultRamLimitBytes();
    this.saveToDisk = !!saveToDisk;
    this.diskLimitBytes = Number.isFinite(Number(diskLimitBytes)) && Number(diskLimitBytes) > 0 ? Number(diskLimitBytes) : 256 * 1024 * 1024;
    this.idb = idb || idb_exports;
    this.used = 0;
    this._stores = /* @__PURE__ */ new Set();
    this._tick = 0;
  }
  register(store) {
    this._stores.add(store);
  }
  unregister(store) {
    for (const list of store.chunks.values()) {
      for (const c of list) this.used -= c.bytes || 0;
    }
    this._stores.delete(store);
    if (this.used < 0) this.used = 0;
  }
  touch(chunk) {
    chunk.lastUsed = ++this._tick;
  }
  added(chunk) {
    this.used += chunk.bytes || 0;
    this.touch(chunk);
    this.enforce();
  }
  enforce(pinnedTick = this._tick) {
    if (this.used <= this.limitBytes) return;
    const all = [];
    for (const s of this._stores) {
      for (const list of s.chunks.values()) {
        for (const c of list) all.push([s, c]);
      }
    }
    all.sort((p, q) => (p[1].lastUsed || 0) - (q[1].lastUsed || 0));
    for (const [s, c] of all) {
      if (this.used <= this.limitBytes) break;
      if ((c.lastUsed || 0) >= pinnedTick) continue;
      s.evict(c, this.saveToDisk);
    }
  }
};
var HistStore = class {
  constructor({ serial = "", namespace = "", session = "", t0Us = 0, budget = null, idb = null } = {}) {
    this.serial = String(namespace || serial || "");
    this.namespace = this.serial;
    this.session = String(session || "");
    this.t0Us = t0Us;
    this.budget = budget;
    this.idb = idb || budget?.idb || idb_exports;
    this.chunks = /* @__PURE__ */ new Map();
    this.onDisk = /* @__PURE__ */ new Map();
    this.absent = /* @__PURE__ */ new Map();
    this.loading = /* @__PURE__ */ new Set();
    this.diskListed = false;
    budget?.register(this);
  }
  dispose() {
    this.budget?.unregister(this);
    this.chunks.clear();
  }
  _list(map, tier) {
    let l = map.get(tier);
    if (!l) {
      l = [];
      map.set(tier, l);
    }
    return l;
  }
  add(chunk) {
    const list = this._list(this.chunks, chunk.tier);
    let i = 0;
    while (i < list.length && list[i].from < chunk.from) i++;
    if (i < list.length && list[i].from === chunk.from && list[i].to === chunk.to) {
      if (this.budget) this.budget.used = Math.max(0, this.budget.used - (list[i].bytes || 0));
      list.splice(i, 1);
    }
    list.splice(i, 0, chunk);
    this.budget?.added(chunk);
  }
  markAbsent(tier, from, to) {
    this._list(this.absent, tier).push([from, to]);
  }
  evict(chunk, toDisk) {
    const list = this.chunks.get(chunk.tier);
    const i = list ? list.indexOf(chunk) : -1;
    if (i < 0) return;
    list.splice(i, 1);
    if (this.budget) this.budget.used = Math.max(0, this.budget.used - (chunk.bytes || 0));
    if (toDisk && chunk.n > 0) this.toDisk(chunk);
  }
  toDisk(chunk) {
    const disk = this._list(this.onDisk, chunk.tier);
    const key = this.idb.chunkKey(this.serial, this.session, chunk.tier, chunk.from);
    const row = { key, tier: chunk.tier, from: chunk.from, to: chunk.to, pending: true };
    disk.push(row);
    this.idb.putChunk(this.serial, this.session, chunk).then((meta) => {
      row.pending = false;
      if (!meta) {
        const j = disk.indexOf(row);
        if (j >= 0) disk.splice(j, 1);
      } else if (this.budget) {
        this.idb.enforceDiskBudget(this.budget.diskLimitBytes);
      }
    });
  }
  async listDisk() {
    if (this.diskListed) return;
    this.diskListed = true;
    const rows = await this.idb.listSession(this.serial, this.session);
    for (const r of rows) {
      this._list(this.onDisk, r.tier).push({
        key: r.key,
        tier: r.tier,
        from: r.from,
        to: r.to,
        pending: false
      });
    }
  }
  covered(tier) {
    const iv = [];
    for (const c of this.chunks.get(tier) || []) iv.push([c.from, c.to]);
    for (const d of this.onDisk.get(tier) || []) iv.push([d.from, d.to]);
    for (const a of this.absent.get(tier) || []) iv.push(a);
    return mergeIntervals(iv);
  }
  query(tier, a, b) {
    const out = [];
    for (const c of this.chunks.get(tier) || []) {
      if (c.n > 0 && overlaps([c.from, c.to], a, b)) {
        this.budget?.touch(c);
        out.push(c);
      }
    }
    return out;
  }
  diskWanted(tier, a, b) {
    const ram = this.chunks.get(tier) || [];
    const out = [];
    for (const d of this.onDisk.get(tier) || []) {
      if (d.pending || !overlaps([d.from, d.to], a, b)) continue;
      if (ram.some((c) => c.from === d.from && c.to === d.to)) continue;
      if (this.loading.has(d.key)) continue;
      out.push(d);
    }
    return out;
  }
  async loadFromDisk(row) {
    this.loading.add(row.key);
    try {
      const chunk = await this.idb.getChunk(row.key);
      if (chunk) {
        chunk.from = row.from;
        chunk.to = row.to;
        this.add(chunk);
        return true;
      }
      const disk = this.onDisk.get(row.tier) || [];
      const i = disk.indexOf(row);
      if (i >= 0) disk.splice(i, 1);
      return false;
    } finally {
      this.loading.delete(row.key);
    }
  }
  ramBytes() {
    let b = 0;
    for (const list of this.chunks.values()) {
      for (const c of list) b += c.bytes || 0;
    }
    return b;
  }
};

// web/js/libs/tsgraph/src/log/planner.js
var TIERS = ["raw", "t100ms", "t1s", "t10s", "t1m"];
var TIER_BUCKET_US = Object.freeze({
  raw: 0,
  t100ms: 1e5,
  t1s: 1e6,
  t10s: 1e7,
  t1m: 6e7
});
var TIER_BIT = Object.freeze({ raw: 1, t100ms: 2, t1s: 4, t10s: 8, t1m: 16 });
var TIER_MASK_HIGH_RES = TIER_BIT.raw | TIER_BIT.t100ms;
var TIER_MASK_COARSE = TIER_BIT.t1s | TIER_BIT.t10s | TIER_BIT.t1m;
var CH_ENERGY = 64;
function tierIndex(tier) {
  const idx = TIERS.indexOf(tier);
  return idx >= 0 ? idx : 0;
}
function applyHighResCap(availMask, highResEnabled = true) {
  const mask = typeof availMask === "number" && Number.isFinite(availMask) && availMask > 0 ? availMask & 31 : TIER_BIT.raw;
  if (highResEnabled) return mask;
  const coarse = mask & TIER_MASK_COARSE;
  return coarse > 0 ? coarse : mask;
}
function chooseTier(spanUs, plotPx, availMask = null, tierBias = 2, opts = null) {
  let px = Math.max(16, plotPx | 0);
  if (opts && typeof opts === "object") {
    const tPts = Number(opts.targetPts);
    const pxCap = Number.isFinite(tPts) && tPts > 0 ? Math.max(600, Math.round(tPts * 3.1)) : 800;
    if (px > pxCap) px = pxCap;
  }
  const bias = Number.isFinite(Number(tierBias)) && Number(tierBias) > 0 ? Number(tierBias) : 2;
  const span = Math.max(0, Number(spanUs) || 0);
  const ideal = span / px;
  let available = null;
  if (typeof availMask === "number") {
    const mask = Number.isFinite(availMask) && availMask > 0 ? availMask & 31 : TIER_BIT.raw;
    if (mask === TIER_BIT.raw) return "raw";
    available = tiersOfMask(mask);
  } else if (Array.isArray(availMask)) {
    available = availMask;
  }
  let best = null;
  for (const name of TIERS) {
    if (available && available.indexOf(name) < 0) continue;
    const b = TIER_BUCKET_US[name];
    if (b <= ideal * bias) best = name;
  }
  if (!best) {
    for (const name of TIERS) {
      if (!available || available.indexOf(name) >= 0) {
        best = name;
        break;
      }
    }
  }
  best = best || "raw";
  if (best === "raw" && opts && typeof opts === "object") {
    const sps = Number(opts.sps) || 0;
    if (sps > 0 && span > 0) {
      const tPts = Number(opts.targetPts) || 260;
      const maxRawSamples = Math.max(600, Math.round(tPts * 6));
      const estRaw = span * 1e-6 * sps;
      if (estRaw > maxRawSamples) {
        for (let i = 1; i < TIERS.length; i++) {
          const name = TIERS[i];
          if (available && available.indexOf(name) < 0) continue;
          const b = TIER_BUCKET_US[name];
          if (b > 0 && span / b >= 4) {
            return name;
          }
        }
      }
    }
  }
  return best;
}
function isViewportFetchRelevant(active, a, b, targetTier) {
  if (!active) return false;
  if (active.from === 0 && active.to === 0) return true;
  if (targetTier && active.tier !== targetTier) return false;
  if (!(b > a)) return false;
  return active.from < b && active.to > a;
}
function chooseOverviewTier(spanUs, availMask, targetTier, maxBuckets = 90) {
  const mask = typeof availMask === "number" && Number.isFinite(availMask) && availMask > 0 ? availMask & 31 : TIER_BIT.raw;
  const tIdx = tierIndex(targetTier);
  const span = Math.max(1, Number(spanUs) || 0);
  let fallback = null;
  for (let i = tIdx + 1; i < TIERS.length; i++) {
    const name = TIERS[i];
    if (!(mask & 1 << i)) continue;
    const b = TIER_BUCKET_US[name];
    if (!b) continue;
    fallback = name;
    const estBuckets = span / b;
    if (estBuckets >= 4 && estBuckets <= maxBuckets) return name;
    if (estBuckets < 4) return fallback;
  }
  return fallback;
}
function nextRequest(a, b, covered, stepUsVal, maxRecs) {
  const missing = subtractIntervals(a, b, covered);
  if (!missing.length) return null;
  const last = missing[missing.length - 1];
  const span = Math.max(1, stepUsVal) * Math.max(1, maxRecs);
  return { from: Math.max(last[0], last[1] - span), to: last[1], missing };
}
function stepUs(tier, rateSps) {
  if (tier === "raw") return 1e6 / (rateSps > 0 ? rateSps : 50);
  if (tier === "pd") return 2e4;
  return TIER_BUCKET_US[tier] || 1e5;
}
function tiersOfMask(mask) {
  const out = [];
  for (let i = 0; i < TIERS.length; i++) if (mask & 1 << i) out.push(TIERS[i]);
  return out;
}
function lowerBound(t, n, x) {
  let lo = 0;
  let hi = n;
  while (lo < hi) {
    const mid = lo + hi >> 1;
    if (t[mid] < x) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}
function chunkBytes(chunk) {
  if (!chunk) return 0;
  let b = (chunk.t ? chunk.t.byteLength : 0) + (chunk.energy ? chunk.energy.byteLength : 0) + 64;
  for (const key of ["v", "mean", "min", "max"]) {
    if (!chunk[key]) continue;
    for (const col of chunk[key]) if (col) b += col.byteLength;
  }
  if (chunk.count) b += chunk.count.byteLength;
  return b;
}
function chunkFromRing(ring, first, count, t0Us, chMask = 255) {
  const n = Math.max(0, Math.min(count, ring.n - first));
  const nCh = ring.nCh;
  const t = new Float64Array(n);
  const energy = chMask & CH_ENERGY ? new Float64Array(n) : null;
  const v = [];
  for (let c = 0; c < nCh; c++) {
    v.push(chMask & 1 << c ? new Float32Array(n) : null);
  }
  for (let i = 0; i < n; i++) {
    const p = ring.at(first + i);
    t[i] = ring.tUs[p];
    for (let c = 0; c < nCh; c++) {
      if (v[c]) v[c][i] = ring.valueAt(c, p);
    }
    if (energy) energy[i] = ring.energyNwh[p];
  }
  const chunk = {
    tier: "raw",
    ch: chMask,
    nCh,
    bucketUs: 0,
    t0Us,
    n,
    t,
    v,
    energy,
    from: n ? t[0] : 0,
    to: n ? t[n - 1] + 1 : 0
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}
function chunkFromBatch(batch, channels, { from, to, t0Us = 0, tier = "raw", bucketUs = 0 } = {}) {
  const n = Array.isArray(batch) ? batch.length : 0;
  const nCh = Math.max(1, channels?.length || (n ? batch[0].values.length : 2));
  const t = new Float64Array(n);
  const energy = new Float64Array(n);
  const v = Array.from({ length: nCh }, () => new Float32Array(n));
  for (let i = 0; i < n; i++) {
    const s = batch[i];
    t[i] = s.tUs;
    energy[i] = s.energyNwh || 0;
    for (let c = 0; c < nCh; c++) {
      const scale = channels?.[c]?.scale ?? 1;
      v[c][i] = (s.values?.[c] ?? 0) * scale;
    }
  }
  const chMask = (1 << Math.min(30, nCh)) - 1 | CH_ENERGY;
  const cFrom = from !== void 0 ? from : n ? t[0] : 0;
  const cTo = to !== void 0 ? to : n ? t[n - 1] + 1 : cFrom;
  const chunk = {
    tier,
    ch: chMask,
    nCh,
    bucketUs,
    t0Us,
    n,
    t,
    v,
    energy,
    from: cFrom,
    to: cTo
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}
function chunkFromRollup(decoded, channels, { from, to, t0Us } = {}) {
  if (!decoded || typeof decoded !== "object") return null;
  const tier = String(decoded.tier || "t1s");
  const rawBucketUs = Number(decoded.bucketUs ?? TIER_BUCKET_US[tier] ?? 1e6) || 1e6;
  const foldStride = Math.max(1, Number(decoded.foldStride ?? 1) || 1);
  const bucketUs = Number(decoded.effectiveBucketUs ?? rawBucketUs * foldStride) || rawBucketUs;
  const n = decoded.n ?? (decoded.t ? decoded.t.length : 0);
  const nCh = Math.max(1, decoded.nCh || channels?.length || decoded.mean?.length || 2);
  const t = decoded.t instanceof Float64Array ? decoded.t : Float64Array.from(decoded.t || []);
  const count = decoded.count instanceof Uint16Array ? decoded.count : Uint16Array.from(decoded.count || []);
  const alreadyScaled = decoded.scaled !== false;
  const scaleCols = (src) => {
    const out = new Array(nCh).fill(null);
    if (!Array.isArray(src)) return out;
    for (let c = 0; c < nCh; c++) {
      const col = src[c];
      if (!col) continue;
      if (alreadyScaled) {
        out[c] = col instanceof Float32Array ? col : Float32Array.from(col);
      } else {
        const scale = channels?.[c]?.scale ?? 1e-6;
        const arr = new Float32Array(n);
        for (let i = 0; i < n; i++) arr[i] = (col[i] ?? 0) * scale;
        out[c] = arr;
      }
    }
    return out;
  };
  const mean = scaleCols(decoded.mean);
  const min = scaleCols(decoded.min);
  const max = scaleCols(decoded.max);
  const cFrom = from !== void 0 ? from : decoded.tStartUs > 0 ? decoded.tStartUs : n ? t[0] : 0;
  const cTo = to !== void 0 ? to : decoded.tEndUs > cFrom ? decoded.tEndUs : n ? t[n - 1] + Math.max(1, bucketUs) : cFrom;
  const effT0Us = t0Us !== void 0 ? t0Us : decoded.t0Us || cFrom;
  const chunk = {
    tier,
    ch: decoded.chMask ?? (1 << Math.min(30, nCh)) - 1,
    nCh,
    bucketUs,
    rawBucketUs,
    foldStride,
    t0Us: effT0Us,
    tStartUs: cFrom,
    tEndUs: cTo,
    from: cFrom,
    to: cTo,
    n,
    t,
    mean,
    min,
    max,
    count
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}
function buildRollupChunkFromRaw(tUs, cols, tier, t0Us = 0) {
  const n = tUs?.length || 0;
  const bucketUs = TIER_BUCKET_US[tier];
  if (!n || !bucketUs) return null;
  const nCh = Array.isArray(cols) ? cols.length : 0;
  if (!nCh) return null;
  const baseT0 = t0Us || tUs[0];
  let buckets = 0;
  let prevB = NaN;
  for (let i = 0; i < n; i++) {
    const b = Math.floor((tUs[i] - baseT0) / bucketUs);
    if (b !== prevB) {
      buckets++;
      prevB = b;
    }
  }
  if (!buckets) return null;
  const tOut = new Float64Array(buckets);
  const cntOut = new Uint16Array(buckets);
  const meanOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const minOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const maxOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const sumTmp = new Float64Array(nCh);
  const cntTmp = new Int32Array(nCh);
  const minTmp = new Float64Array(nCh);
  const maxTmp = new Float64Array(nCh);
  let outIdx = -1;
  let curB = NaN;
  let curSamples = 0;
  const flush = () => {
    if (outIdx < 0) return;
    cntOut[outIdx] = Math.min(65535, curSamples);
    for (let c = 0; c < nCh; c++) {
      if (cntTmp[c] > 0) {
        meanOut[c][outIdx] = sumTmp[c] / cntTmp[c];
        minOut[c][outIdx] = minTmp[c];
        maxOut[c][outIdx] = maxTmp[c];
      } else {
        meanOut[c][outIdx] = NaN;
        minOut[c][outIdx] = NaN;
        maxOut[c][outIdx] = NaN;
      }
    }
  };
  for (let i = 0; i < n; i++) {
    const b = Math.floor((tUs[i] - baseT0) / bucketUs);
    if (b !== curB) {
      flush();
      outIdx++;
      curB = b;
      curSamples = 0;
      tOut[outIdx] = baseT0 + b * bucketUs;
      for (let c = 0; c < nCh; c++) {
        sumTmp[c] = 0;
        cntTmp[c] = 0;
        minTmp[c] = Infinity;
        maxTmp[c] = -Infinity;
      }
    }
    curSamples++;
    for (let c = 0; c < nCh; c++) {
      const val = cols[c][i];
      if (!Number.isFinite(val)) continue;
      sumTmp[c] += val;
      cntTmp[c]++;
      if (val < minTmp[c]) minTmp[c] = val;
      if (val > maxTmp[c]) maxTmp[c] = val;
    }
  }
  flush();
  const from = tUs[0];
  const to = Math.max(tUs[n - 1] + 1, tOut[buckets - 1] + bucketUs);
  const chunk = {
    tier,
    ch: (1 << Math.min(30, nCh)) - 1,
    nCh,
    bucketUs,
    rawBucketUs: bucketUs,
    foldStride: 1,
    t0Us: baseT0,
    tStartUs: from,
    tEndUs: to,
    from,
    to,
    n: buckets,
    t: tOut,
    mean: meanOut,
    min: minOut,
    max: maxOut,
    count: cntOut
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}

// web/js/libs/tsgraph/src/log/bands.js
var LOADING = "loading";
var REFINING = "refining";
var NODATA = "nodata";
function coverageBands(o) {
  const { a, b } = o;
  const out = [];
  const minUs = o.minUs || 0;
  const add = (from, to, kind) => {
    const f = Math.max(from, a);
    const t = Math.min(to, b);
    if (t - f > minUs) out.push({ from: f, to: t, kind });
  };
  const ringStart = o.ringStart === void 0 ? Infinity : o.ringStart;
  const t0 = o.t0Us || 0;
  const tEnd = o.tEndUs && o.tEndUs > t0 ? o.tEndUs : Infinity;
  if (t0 > a) add(a, Math.min(t0, ringStart), NODATA);
  if (Number.isFinite(tEnd) && tEnd < b) add(Math.max(a, tEnd), b, NODATA);
  const hiBound = Math.min(b, tEnd);
  const spans = [[Math.max(a, t0), Math.min(hiBound, ringStart)]];
  for (const h of o.ringHoles || []) {
    spans.push([Math.max(a, t0, h[0]), Math.min(hiBound, h[1])]);
  }
  const chunks = o.chunks || [];
  const fallbackChunks = o.fallbackChunks || [];
  const heldTarget = mergeIntervals(chunks.map((c) => [c.from, c.to]));
  const absent = mergeIntervals(o.absent || []);
  const knownTarget = mergeIntervals([...heldTarget, ...absent]);
  const gapUs = o.gapUs || 2e6;
  const fallbackHasVisibleSample = (fc, cf, ct, isWholeViewport) => {
    if (!fc || !fc.n || ct <= cf) return false;
    if (isWholeViewport) return true;
    const halfB = (fc.bucketUs || 0) * 0.5;
    for (let i = 0; i < fc.n; i++) {
      const mid = fc.t[i] + halfB;
      if (mid >= cf && mid <= ct) return true;
      if (mid > ct) break;
    }
    return false;
  };
  for (const [hs, he] of spans) {
    if (he <= hs) continue;
    if (!o.logged) {
      add(hs, he, NODATA);
      continue;
    }
    for (const iv of absent) add(Math.max(iv[0], hs), Math.min(iv[1], he), NODATA);
    const effFbAll = [];
    for (const [u0, u1] of subtractIntervals(hs, he, knownTarget)) {
      const isWholeViewport = u0 <= a && u1 >= b;
      const effFb = [];
      for (const fc of fallbackChunks) {
        if (!fc || !fc.n) continue;
        const cf = Math.max(u0, fc.from);
        const ct = Math.min(u1, fc.to);
        if (ct > cf && fallbackHasVisibleSample(fc, cf, ct, isWholeViewport)) {
          effFb.push([cf, ct]);
          effFbAll.push([cf, ct]);
        }
      }
      for (const iv of subtractIntervals(u0, u1, mergeIntervals(effFb))) {
        add(iv[0], iv[1], LOADING);
      }
    }
    for (const iv of heldTarget) {
      const f = Math.max(iv[0], hs);
      const t = Math.min(iv[1], he);
      if (t > f) {
        const effTargetGap = Math.max(
          gapUs,
          ...chunks.map((c) => c?.bucketUs ? Math.max(2e6, 3 * c.bucketUs) : 0)
        );
        recordGaps(chunks, f, t, effTargetGap, (x, y) => add(x, y, NODATA));
      }
    }
    if (effFbAll.length) {
      const fbGapUs = Math.max(
        gapUs,
        ...fallbackChunks.map((c) => c?.bucketUs ? Math.max(2e6, 3 * c.bucketUs) : 0)
      );
      for (const sub of mergeIntervals(effFbAll)) {
        recordGaps(fallbackChunks, sub[0], sub[1], fbGapUs, (x, y) => add(x, y, NODATA));
      }
    }
  }
  if (o.logged && Array.isArray(o.refiningSpans) && o.refiningSpans.length) {
    const blocked = mergeIntervals(out.map((band) => [band.from, band.to]));
    const targetDone = mergeIntervals(heldTarget);
    const exclude = mergeIntervals([...blocked, ...targetDone]);
    for (const [rf, rt] of mergeIntervals(o.refiningSpans)) {
      const f = Math.max(a, t0, rf);
      const t = Math.min(hiBound, rt);
      if (t <= f) continue;
      for (const iv of subtractIntervals(f, t, exclude)) {
        add(iv[0], iv[1], REFINING);
      }
    }
  }
  out.sort((p, q) => p.from - q.from);
  const joined = [];
  for (const band of out) {
    const last = joined[joined.length - 1];
    if (last && last.kind === band.kind && band.from <= last.to) {
      if (band.to > last.to) last.to = band.to;
    } else {
      joined.push({ ...band });
    }
  }
  return joined;
}
function recordGaps(chunks, f, t, gapUs, emit) {
  let prev = f;
  for (const c of chunks) {
    if (c.to <= f || c.from >= t || !c.n) continue;
    const bucket = c.bucketUs || 0;
    for (let i = 0; i < c.n; i++) {
      const x = c.t[i];
      if (x < f) continue;
      if (x >= t) break;
      if (x - prev > gapUs) emit(prev, x);
      const end = x + bucket;
      if (end > prev) prev = end;
    }
  }
  if (t - prev > gapUs) emit(prev, t);
}
function holeUs(tier, bucketUs, rateSps) {
  if (tier === "raw" || !bucketUs) {
    return Math.max(2e6, 20 * (1e6 / (rateSps > 0 ? rateSps : 50)));
  }
  return Math.max(2e6, 3 * bucketUs);
}

// web/js/libs/tsgraph/src/log/view.js
var CH_IDX_POWER = -1;
var CH_IDX_ENERGY = -2;
var ENERGY_MAX_GAP_S = 5;
function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}
function integrateSeries(xs, ys, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialValue = 0,
  scale = 1 / 3600,
  anchorValue = null,
  anchorIdx = -1
} = {}) {
  const n = Math.min(xs?.length || 0, ys?.length || 0);
  const out = new Float64Array(n);
  let acc = Number.isFinite(initialValue) ? initialValue : 0;
  let prevX = NaN;
  let prevY = NaN;
  let lastFinite = -1;
  for (let i = 0; i < n; i++) {
    const x = xs[i];
    const y = ys[i];
    if (x === null || x === void 0 || y === null || y === void 0 || !Number.isFinite(x) || !Number.isFinite(y)) {
      out[i] = NaN;
      prevX = NaN;
      prevY = NaN;
      continue;
    }
    if (Number.isFinite(prevX) && Number.isFinite(prevY)) {
      const dt = x - prevX;
      if (dt > 0 && dt <= maxGapSec) {
        acc += 0.5 * (prevY + y) * dt * scale;
      }
    }
    out[i] = acc;
    prevX = x;
    prevY = y;
    lastFinite = i;
  }
  const targetIdx = anchorIdx >= 0 && anchorIdx < n && Number.isFinite(out[anchorIdx]) ? anchorIdx : lastFinite;
  if (anchorValue !== null && anchorValue !== void 0 && Number.isFinite(anchorValue) && targetIdx >= 0) {
    const offset = anchorValue - out[targetIdx];
    if (offset !== 0) {
      for (let i = 0; i < n; i++) {
        if (Number.isFinite(out[i])) out[i] += offset;
      }
    }
  }
  return out;
}
function integrateEnergyWh(xs, ps, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialWh = 0,
  anchorWh = null,
  anchorIdx = -1
} = {}) {
  return integrateSeries(xs, ps, {
    maxGapSec,
    initialValue: initialWh,
    scale: 1 / 3600,
    anchorValue: anchorWh,
    anchorIdx
  });
}
function integrateEnergySegmented(xs, power, recNwh, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialWh = 0
} = {}) {
  const n = Math.min(xs?.length || 0, power?.length || 0);
  const out = new Float64Array(n);
  const raw = new Float64Array(n);
  let runAcc = Number.isFinite(initialWh) ? initialWh : 0;
  let i = 0;
  while (i < n) {
    if (!Number.isFinite(xs[i]) || !Number.isFinite(power[i])) {
      out[i] = NaN;
      i++;
      continue;
    }
    const segStart = i;
    let segEnd = i;
    raw[segStart] = 0;
    while (segEnd + 1 < n) {
      const nx = xs[segEnd + 1];
      const np = power[segEnd + 1];
      if (!Number.isFinite(nx) || !Number.isFinite(np)) break;
      const dt = nx - xs[segEnd];
      if (!(dt >= 0) || dt > maxGapSec) break;
      raw[segEnd + 1] = raw[segEnd] + 0.5 * (power[segEnd] + np) * (dt / 3600);
      segEnd++;
    }
    const cps = [];
    if (recNwh) {
      for (let k = segStart; k <= segEnd; k++) {
        const en = recNwh[k];
        if (!Number.isFinite(en) || en === 0) continue;
        const wh = en * 1e-9;
        if (cps.length && cps[cps.length - 1].wh === wh) {
          cps[cps.length - 1].idx = k;
        } else {
          cps.push({ idx: k, wh });
        }
      }
    }
    if (cps.length >= 3) {
      const c0 = cps[0];
      for (let k = segStart; k <= c0.idx; k++) {
        out[k] = c0.wh - (raw[c0.idx] - raw[k]);
      }
      for (let ci = 0; ci + 1 < cps.length; ci++) {
        const a = cps[ci];
        const b = cps[ci + 1];
        const dRaw = raw[b.idx] - raw[a.idx];
        const residual = b.wh - a.wh - dRaw;
        const spanT = Math.max(1e-9, xs[b.idx] - xs[a.idx]);
        for (let k = a.idx + 1; k <= b.idx; k++) {
          const tFrac = (xs[k] - xs[a.idx]) / spanT;
          out[k] = a.wh + (raw[k] - raw[a.idx]) + tFrac * residual;
        }
      }
      const cl = cps[cps.length - 1];
      for (let k = cl.idx + 1; k <= segEnd; k++) {
        out[k] = cl.wh + (raw[k] - raw[cl.idx]);
      }
      runAcc = out[segEnd];
    } else if (cps.length >= 1) {
      const cl = cps[cps.length - 1];
      const off = cl.wh - raw[cl.idx];
      for (let k = segStart; k <= segEnd; k++) {
        out[k] = raw[k] + off;
      }
      runAcc = out[segEnd];
    } else {
      for (let k = segStart; k <= segEnd; k++) {
        out[k] = runAcc + raw[k];
      }
      runAcc = out[segEnd];
    }
    i = segEnd + 1;
  }
  return out;
}
function deriveSeries(xs, ysById, yMinById, yMaxById, spec, ctx = {}) {
  const n = xs?.length || 0;
  const y = new Float64Array(n);
  const yMin = new Float64Array(n);
  const yMax = new Float64Array(n);
  let lo = Infinity;
  let hi = -Infinity;
  const colsByIdx = ctx.ysMap || /* @__PURE__ */ new Map();
  const minByIdx = ctx.yMinMap || /* @__PURE__ */ new Map();
  const maxByIdx = ctx.yMaxMap || /* @__PURE__ */ new Map();
  const sampleProxy = {
    tSec: 0,
    get(key) {
      const arr = typeof key === "number" ? colsByIdx.get(key) : ysById.get(key);
      return arr ? arr[sampleProxy._i] : NaN;
    },
    getMin(key) {
      const arr = typeof key === "number" ? minByIdx.get(key) : yMinById.get(key);
      if (arr) return arr[sampleProxy._i];
      return sampleProxy.get(key);
    },
    getMax(key) {
      const arr = typeof key === "number" ? maxByIdx.get(key) : yMaxById.get(key);
      if (arr) return arr[sampleProxy._i];
      return sampleProxy.get(key);
    },
    _i: 0
  };
  for (let i = 0; i < n; i++) {
    sampleProxy._i = i;
    sampleProxy.tSec = xs[i];
    const val = Number(spec.derive(sampleProxy, i, ctx));
    if (!Number.isFinite(val)) {
      y[i] = NaN;
      yMin[i] = NaN;
      yMax[i] = NaN;
      continue;
    }
    y[i] = val;
    let loV = val;
    let hiV = val;
    if (typeof spec.deriveBounds === "function") {
      const b = spec.deriveBounds(sampleProxy, i, val, ctx);
      if (Array.isArray(b) && b.length === 2) {
        if (Number.isFinite(b[0])) loV = Math.min(val, b[0]);
        if (Number.isFinite(b[1])) hiV = Math.max(val, b[1]);
      }
    }
    yMin[i] = loV;
    yMax[i] = hiV;
    if (loV < lo) lo = loV;
    if (hiV > hi) hi = hiV;
  }
  return { y, yMin, yMax, lo, hi };
}
function integrateRingPrefixWh(ring, endIdx, maxGapSec = ENERGY_MAX_GAP_S) {
  if (!ring || ring.n < 2 || endIdx <= 0 || endIdx > 5e4) return 0;
  const last = Math.min(endIdx, ring.n - 1);
  let acc = 0;
  let prevT = ring.timeAt(0);
  let prevP = ring.valueAt(CH_IDX_POWER, ring.at(0));
  for (let i = 1; i <= last; i++) {
    const p = ring.at(i);
    const t = ring.tUs[p];
    const pw = ring.valueAt(CH_IDX_POWER, p);
    if (Number.isFinite(prevP) && Number.isFinite(pw)) {
      const dt = (t - prevT) * 1e-6;
      if (dt > 0 && dt <= maxGapSec) {
        acc += 0.5 * (prevP + pw) * (dt / 3600);
      }
    }
    prevT = t;
    prevP = pw;
  }
  return acc;
}
function resolveRequestedChannels(o, nCh) {
  if (Array.isArray(o.channels)) return o.channels;
  const specs = Array.isArray(o.seriesSpecs) ? o.seriesSpecs : [];
  if (!specs.length) return [0, 1];
  const chSet = /* @__PURE__ */ new Set();
  let hasDerive = false;
  for (const s of specs) {
    if (Number.isInteger(s.colIdx) && s.colIdx >= 0) chSet.add(s.colIdx);
    else if (Number.isInteger(s.chIdx)) chSet.add(s.chIdx);
    if (typeof s.derive === "function") hasDerive = true;
  }
  if (hasDerive) {
    for (let c = 0; c < nCh; c++) chSet.add(c);
  }
  return [...chSet];
}
function finalizeDeclarativeSeries(result, o, maxRollupBucketUs, bucketS) {
  const specs = Array.isArray(o.seriesSpecs) ? o.seriesSpecs : null;
  const ysById = /* @__PURE__ */ new Map();
  const yMinById = /* @__PURE__ */ new Map();
  const yMaxById = /* @__PURE__ */ new Map();
  const loById = /* @__PURE__ */ new Map();
  const hiById = /* @__PURE__ */ new Map();
  result.ysById = ysById;
  result.yMinById = yMinById;
  result.yMaxById = yMaxById;
  result.loById = loById;
  result.hiById = hiById;
  if (!specs || !specs.length) return result;
  for (const s of specs) {
    if (s.derive || s.integrateFrom) continue;
    const key = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx;
    if (key !== null && key !== void 0 && result.ysMap.has(key)) {
      ysById.set(s.id, result.ysMap.get(key));
      if (result.yMinMap.has(key)) yMinById.set(s.id, result.yMinMap.get(key));
      if (result.yMaxMap.has(key)) yMaxById.set(s.id, result.yMaxMap.get(key));
      loById.set(s.id, result.loMap.get(key));
      hiById.set(s.id, result.hiMap.get(key));
    }
  }
  const ctx = {
    ysMap: result.ysMap,
    yMinMap: result.yMinMap,
    yMaxMap: result.yMaxMap,
    t0Us: o.t0Us
  };
  for (const s of specs) {
    if (typeof s.derive !== "function") continue;
    const d = deriveSeries(result.xs, ysById, yMinById, yMaxById, s, ctx);
    ysById.set(s.id, d.y);
    yMinById.set(s.id, d.yMin);
    yMaxById.set(s.id, d.yMax);
    loById.set(s.id, d.lo);
    hiById.set(s.id, d.hi);
    if (Number.isInteger(s.chIdx)) {
      result.ysMap.set(s.chIdx, d.y);
      result.yMinMap.set(s.chIdx, d.yMin);
      result.yMaxMap.set(s.chIdx, d.yMax);
      result.loMap.set(s.chIdx, d.lo);
      result.hiMap.set(s.chIdx, d.hi);
    }
  }
  for (const s of specs) {
    if (!s.integrateFrom) continue;
    if (s.chIdx === CH_IDX_ENERGY && result.ysMap.has(CH_IDX_ENERGY)) {
      ysById.set(s.id, result.ysMap.get(CH_IDX_ENERGY));
      loById.set(s.id, result.loMap.get(CH_IDX_ENERGY));
      hiById.set(s.id, result.hiMap.get(CH_IDX_ENERGY));
      continue;
    }
    const srcArr = ysById.get(s.integrateFrom);
    if (!srcArr) continue;
    const rollupS = maxRollupBucketUs * 1e-6;
    const anchorVal = s.anchorKey && o.anchors && Number.isFinite(o.anchors[s.anchorKey]) ? o.anchors[s.anchorKey] : null;
    const ey = integrateSeries(result.xs, srcArr, {
      maxGapSec: Math.max(s.maxGapSec || ENERGY_MAX_GAP_S, bucketS * 1.5, rollupS * 1.5),
      scale: s.integrateScale ?? 1 / 3600,
      anchorValue: anchorVal
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < ey.length; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysById.set(s.id, ey);
    loById.set(s.id, elo);
    hiById.set(s.id, ehi);
    if (Number.isInteger(s.chIdx)) {
      result.ysMap.set(s.chIdx, ey);
      result.loMap.set(s.chIdx, elo);
      result.hiMap.set(s.chIdx, ehi);
    }
  }
  return result;
}
function buildSeries(o) {
  const { a, b, t0Us } = o;
  const chunks = o.chunks || [];
  const fallbackChunks = o.fallbackChunks || [];
  const ring = o.ring && o.ring.n ? o.ring : null;
  const nCh = o.nCh ?? ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || 6);
  const channels = resolveRequestedChannels(o, nCh);
  const vbusIdx = o.vbusIdx ?? ring?.vbusIdx ?? 0;
  const ibusIdx = o.ibusIdx ?? ring?.ibusIdx ?? 1;
  const ringStart = ring ? ring.timeAt(0) : Infinity;
  const ringEnd = ring ? ring.timeAt(ring.n - 1) + 1 : -Infinity;
  const primaryRawIntervals = [];
  for (const c of chunks) {
    if (c && c.n > 0 && c.tier === "raw") primaryRawIntervals.push([c.from, c.to]);
  }
  const rawBeatsRing = !!(o.liveIsThrottled && primaryRawIntervals.length > 0);
  const rawCovered = rawBeatsRing ? mergeIntervals(primaryRawIntervals) : [];
  const ringSlices = [];
  let count = 0;
  if (ring) {
    const holes = o.holes || [];
    const crossesHole = (t1, t2) => {
      for (const h of holes) if (h[0] < t2 && h[1] > t1) return true;
      return false;
    };
    const rWindows = rawBeatsRing ? subtractIntervals(a, b + 1, rawCovered) : [[a, b + 1]];
    for (const [rw0, rw1] of rWindows) {
      let s0 = ring.lowerBound(rw0);
      let s1 = ring.lowerBound(rw1);
      if (rw0 <= a && s0 > 0 && (s0 >= ring.n || ring.timeAt(s0) > rw0) && !crossesHole(ring.timeAt(s0 - 1), rw0)) s0 -= 1;
      if (rw1 >= b && s1 > s0 && s1 < ring.n && ring.timeAt(s1 - 1) < b && !crossesHole(ring.timeAt(s1 - 1), ring.timeAt(s1))) s1 += 1;
      if (s1 > s0) {
        ringSlices.push([s0, s1]);
        count += s1 - s0;
      }
    }
  }
  const r0 = ringSlices.length ? ringSlices[0][0] : ring ? ring.lowerBound(a) : 0;
  const r1 = ringSlices.length ? ringSlices[ringSlices.length - 1][1] : r0;
  let windows;
  if (rawBeatsRing) {
    windows = [[a, b + 1]];
  } else {
    windows = [[a, Math.min(b + 1, ringStart)]];
    for (const h of o.holes || []) {
      const w0 = Math.max(a, h[0] + 1);
      const w1 = Math.min(b + 1, h[1]);
      if (w1 > w0) windows.push([w0, w1]);
    }
  }
  const segs = [];
  const primaryCovered = [];
  const sliceChunkInto = (c, winList, targetSegs, isFallback = false) => {
    if (!c || !c.n) return;
    const cBucket = c.bucketUs || 0;
    const halfB = c.tier !== "raw" ? cBucket * 0.5 : 0;
    for (const [w0, w1] of winList) {
      if (w1 <= w0) continue;
      if (isFallback && halfB > 0 && !(w0 <= a && w1 >= b)) {
        let i02 = lowerBound(c.t, c.n, w0 - halfB);
        let i12 = lowerBound(c.t, c.n, w1 - halfB);
        while (i02 < i12 && c.t[i02] + halfB < w0) i02++;
        while (i12 > i02 && c.t[i12 - 1] + halfB >= w1) i12--;
        if (i12 > i02) {
          targetSegs.push({ c, i0: i02, i1: i12 });
          count += i12 - i02;
        }
        continue;
      }
      let i0 = lowerBound(c.t, c.n, w0);
      if (i0 > 0 && (w0 <= a || cBucket > 0 && c.t[i0 - 1] + cBucket > w0)) i0 -= 1;
      let i1 = lowerBound(c.t, c.n, w1);
      if (i1 < c.n && w1 >= b && (i1 - i0 < 2 || cBucket > 0)) i1 += 1;
      if (i1 > i0) {
        targetSegs.push({ c, i0, i1 });
        count += i1 - i0;
      }
    }
  };
  for (const c of chunks) {
    if (!c || !c.n) continue;
    sliceChunkInto(c, windows, segs, false);
    for (const [w0, w1] of windows) {
      const cf = Math.max(w0, c.from ?? c.t[0]);
      const ct = Math.min(w1, c.to ?? c.t[c.n - 1] + Math.max(1, c.bucketUs || 0));
      if (ct > cf) primaryCovered.push([cf, ct]);
    }
  }
  if (fallbackChunks.length) {
    const higherCovered = [...primaryCovered];
    if (ring) {
      const ringValid = subtractIntervals(
        Math.max(a, ringStart),
        Math.min(b + 1, ringEnd),
        mergeIntervals(o.holes || [])
      );
      for (const iv of ringValid) higherCovered.push(iv);
    }
    let coveredSoFar = mergeIntervals(higherCovered);
    for (const fc of fallbackChunks) {
      if (!fc || !fc.n) continue;
      const fbFrom = Math.max(a, fc.from ?? fc.t[0]);
      const fbTo = Math.min(b + 1, fc.to ?? fc.t[fc.n - 1] + Math.max(1, fc.bucketUs || 0));
      if (fbTo <= fbFrom) continue;
      const fbWins = subtractIntervals(fbFrom, fbTo, coveredSoFar);
      if (!fbWins.length) continue;
      const beforeSegs = segs.length;
      sliceChunkInto(fc, fbWins, segs, true);
      if (segs.length > beforeSegs) {
        coveredSoFar = mergeIntervals([...coveredSoFar, ...fbWins]);
      }
    }
  }
  const nBuckets = clamp(Math.floor(o.plotPx || 600), 64, 4e3);
  const wantSet = new Set(channels);
  const wantEnergy = wantSet.has(CH_IDX_ENERGY);
  const maxGapSec = Number.isFinite(o.energyMaxGapSec) && o.energyMaxGapSec > 0 ? o.energyMaxGapSec : ENERGY_MAX_GAP_S;
  if (count <= nBuckets * 1.5) {
    return direct(o, segs, ring, ringSlices, r0, r1, count, channels, nCh, vbusIdx, ibusIdx, wantEnergy, maxGapSec);
  }
  const bucketUs = Math.max(1, Math.floor((b - a) / nBuckets));
  const firstB = Math.floor((a - t0Us) / bucketUs);
  const lastB = Math.floor((b - t0Us) / bucketUs);
  const nOut = Math.max(1, lastB - firstB + 1);
  const xs = new Float64Array(nOut);
  for (let k = 0; k < nOut; k++) xs[k] = ((firstB + k) * bucketUs + bucketUs / 2) * 1e-6;
  const w = new Float64Array(nOut);
  const sumChs = [];
  for (const ch of wantSet) {
    if (ch !== CH_IDX_ENERGY) sumChs.push(ch);
  }
  const needPowerSum = wantEnergy && !wantSet.has(CH_IDX_POWER);
  if (needPowerSum) sumChs.push(CH_IDX_POWER);
  const sums = /* @__PURE__ */ new Map();
  const mins = /* @__PURE__ */ new Map();
  const maxs = /* @__PURE__ */ new Map();
  for (const ch of sumChs) {
    sums.set(ch, new Float64Array(nOut));
    mins.set(ch, new Float64Array(nOut).fill(Infinity));
    maxs.set(ch, new Float64Array(nOut).fill(-Infinity));
  }
  const bucketOf = (t) => Math.floor((t - t0Us) / bucketUs) - firstB;
  const eSum = wantEnergy ? new Float64Array(nOut) : null;
  const eW = wantEnergy ? new Float64Array(nOut) : null;
  let hasRecEnergy = false;
  let maxRollupBucketUs = 0;
  const updateMinMax = (ch, k, loVal, hiVal) => {
    const mn = mins.get(ch);
    const mx = maxs.get(ch);
    if (loVal < mn[k]) mn[k] = loVal;
    if (hiVal > mx[k]) mx[k] = hiVal;
  };
  for (const { c, i0, i1 } of segs) {
    const agg = c.tier !== "raw";
    const cols = agg ? c.mean : c.v;
    const minCols = agg ? c.min : null;
    const maxCols = agg ? c.max : null;
    const eCol = wantEnergy ? c.energy : null;
    const cBucket = agg ? c.bucketUs || 0 : 0;
    if (cBucket > maxRollupBucketUs) maxRollupBucketUs = cBucket;
    for (let i = i0; i < i1; i++) {
      const ti = c.t[i];
      let k0;
      let k1;
      if (cBucket > bucketUs) {
        k0 = Math.max(0, bucketOf(ti));
        k1 = Math.min(nOut - 1, bucketOf(ti + cBucket - 1));
      } else {
        const k = bucketOf(ti + cBucket * 0.5);
        k0 = k;
        k1 = k;
      }
      if (k1 < 0 || k0 >= nOut || k1 < k0) continue;
      if (k0 < 0) k0 = 0;
      if (k1 >= nOut) k1 = nOut - 1;
      const spanCells = k1 - k0 + 1;
      const wt = (agg ? c.count?.[i] || 1 : 1) / spanCells;
      for (let k = k0; k <= k1; k++) {
        w[k] += wt;
        for (let ci = 0; ci < sumChs.length; ci++) {
          const ch = sumChs[ci];
          const s = sums.get(ch);
          if (ch === CH_IDX_POWER) {
            if (cols?.[vbusIdx] && cols?.[ibusIdx]) {
              const mv = cols[vbusIdx][i];
              const mi = cols[ibusIdx][i];
              const mp = mv * mi;
              s[k] += mp * wt;
              if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
                const vLo = minCols[vbusIdx][i];
                const vHi = maxCols[vbusIdx][i];
                const iLo = minCols[ibusIdx][i];
                const iHi = maxCols[ibusIdx][i];
                const p1 = vLo * iLo;
                const p2 = vLo * iHi;
                const p3 = vHi * iLo;
                const p4 = vHi * iHi;
                updateMinMax(ch, k, Math.min(mp, p1, p2, p3, p4), Math.max(mp, p1, p2, p3, p4));
              } else {
                updateMinMax(ch, k, mp, mp);
              }
            }
          } else if (cols?.[ch]) {
            const mv = cols[ch][i];
            if (Number.isFinite(mv)) {
              s[k] += mv * wt;
              const loVal = minCols?.[ch] && Number.isFinite(minCols[ch][i]) ? minCols[ch][i] : mv;
              const hiVal = maxCols?.[ch] && Number.isFinite(maxCols[ch][i]) ? maxCols[ch][i] : mv;
              updateMinMax(ch, k, loVal, hiVal);
            }
          }
        }
        if (eCol) {
          const en = eCol[i];
          if (Number.isFinite(en) && en !== 0) {
            eSum[k] += en * wt;
            eW[k] += wt;
            hasRecEnergy = true;
          }
        }
      }
    }
  }
  if (ring) {
    for (const [s0, s1] of ringSlices) {
      for (let i = s0; i < s1; i++) {
        const p = ring.at(i);
        const k = bucketOf(ring.tUs[p]);
        if (k < 0 || k >= nOut) continue;
        w[k] += 1;
        for (let ci = 0; ci < sumChs.length; ci++) {
          const ch = sumChs[ci];
          const val = ring.valueAt(ch, p);
          if (Number.isFinite(val)) {
            sums.get(ch)[k] += val;
            updateMinMax(ch, k, val, val);
          }
        }
        if (wantEnergy) {
          const en = ring.energyNwh[p];
          if (Number.isFinite(en) && en !== 0) {
            eSum[k] += en;
            eW[k] += 1;
            hasRecEnergy = true;
          }
        }
      }
    }
  }
  const broken = new Uint8Array(nOut);
  for (const br of o.breaks || []) {
    if (br.kind === "refining") continue;
    const k0 = Math.ceil((br.from - t0Us) / bucketUs) - firstB;
    const k1 = Math.floor((br.to - t0Us) / bucketUs) - firstB - 1;
    for (let k = Math.max(0, k0); k <= Math.min(nOut - 1, k1); k++) {
      w[k] = 0;
      broken[k] = 1;
    }
  }
  const keptIdx = [];
  const oldToNew = new Int32Array(nOut).fill(-1);
  let sawValid = false;
  let pendingBreakK = -1;
  for (let k = 0; k < nOut; k++) {
    if (w[k] > 0) {
      if (sawValid && pendingBreakK >= 0) {
        keptIdx.push(-1 - pendingBreakK);
        pendingBreakK = -1;
      }
      oldToNew[k] = keptIdx.length;
      keptIdx.push(k);
      sawValid = true;
    } else if (broken[k] && sawValid && pendingBreakK < 0) {
      pendingBreakK = k;
    }
  }
  const nComp = keptIdx.length;
  const xsOut = new Float64Array(nComp);
  for (let j = 0; j < nComp; j++) {
    const srcK = keptIdx[j] >= 0 ? keptIdx[j] : -1 - keptIdx[j];
    xsOut[j] = xs[srcK];
  }
  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = /* @__PURE__ */ new Map();
  const yMinMap = /* @__PURE__ */ new Map();
  const yMaxMap = /* @__PURE__ */ new Map();
  const loMap = /* @__PURE__ */ new Map();
  const hiMap = /* @__PURE__ */ new Map();
  let powerMean = null;
  for (const ch of sumChs) {
    const s = sums.get(ch);
    const mn = mins.get(ch);
    const mx = maxs.get(ch);
    const y = new Float64Array(nComp);
    const yMin = new Float64Array(nComp);
    const yMax = new Float64Array(nComp);
    let clo = Infinity;
    let chi = -Infinity;
    for (let j = 0; j < nComp; j++) {
      const k = keptIdx[j];
      if (k >= 0 && w[k] > 0) {
        const val = s[k] / w[k];
        const loV = Number.isFinite(mn[k]) ? Math.min(val, mn[k]) : val;
        const hiV = Number.isFinite(mx[k]) ? Math.max(val, mx[k]) : val;
        y[j] = val;
        yMin[j] = loV;
        yMax[j] = hiV;
        if (loV < clo) clo = loV;
        if (hiV > chi) chi = hiV;
      } else {
        y[j] = NaN;
        yMin[j] = NaN;
        yMax[j] = NaN;
      }
    }
    if (ch === CH_IDX_POWER) powerMean = y;
    if (wantSet.has(ch)) {
      ysMap.set(ch, y);
      yMinMap.set(ch, yMin);
      yMaxMap.set(ch, yMax);
      loMap.set(ch, clo);
      hiMap.set(ch, chi);
      if (ch >= 0 && ch < nCh) {
        ys[ch] = y;
        lo[ch] = clo;
        hi[ch] = chi;
      }
    }
  }
  const bucketS = bucketUs * 1e-6;
  if (wantEnergy && powerMean) {
    const rollupS = maxRollupBucketUs * 1e-6;
    const recNwh = new Float64Array(nComp);
    for (let j = 0; j < nComp; j++) {
      const k = keptIdx[j];
      recNwh[j] = k >= 0 && eW[k] > 0 ? eSum[k] / eW[k] : NaN;
    }
    const initialWh = !hasRecEnergy && ring && r0 > 0 && !segs.length ? integrateRingPrefixWh(ring, r0, maxGapSec) : 0;
    const ey = integrateEnergySegmented(xsOut, powerMean, recNwh, {
      maxGapSec: Math.max(maxGapSec, bucketS * 1.5, rollupS * 1.5),
      initialWh
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let j = 0; j < nComp; j++) {
      const val = ey[j];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }
  return finalizeDeclarativeSeries(
    { xs: xsOut, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: true, points: count },
    o,
    maxRollupBucketUs,
    bucketS
  );
}
function direct(o, segs, ring, ringSlices, r0, r1, count, channels, nCh, vbusIdx, ibusIdx, wantEnergy, maxGapSec) {
  const { t0Us } = o;
  const wantSet = new Set(channels);
  const directChs = [];
  for (const ch of wantSet) {
    if (ch !== CH_IDX_ENERGY) directChs.push(ch);
  }
  const breaks = (o.breaks || []).filter((br) => br.kind !== "refining");
  const room = count + segs.length + ringSlices.length + 2 + breaks.length;
  const xs = new Float64Array(room);
  const outMap = /* @__PURE__ */ new Map();
  const minOutMap = /* @__PURE__ */ new Map();
  const maxOutMap = /* @__PURE__ */ new Map();
  for (const ch of directChs) {
    outMap.set(ch, new Float64Array(room));
    minOutMap.set(ch, new Float64Array(room));
    maxOutMap.set(ch, new Float64Array(room));
  }
  const pArr = wantEnergy ? new Float64Array(room) : null;
  const recNwh = wantEnergy ? new Float64Array(room) : null;
  let n = 0;
  let prevT = -Infinity;
  let prevBucketUs = 0;
  let prevIsLive = false;
  let gapUs = Infinity;
  let liveCadenceUs = 0;
  let histCadenceUs = 0;
  let maxRollupBucketUs = 0;
  if (count > 1) {
    let firstT = Infinity;
    let lastT = -Infinity;
    let hCount = 0;
    let hFirst = Infinity;
    let hLast = -Infinity;
    for (const s of segs) {
      const bOff = s.c.tier !== "raw" ? (s.c.bucketUs || 0) * 0.5 : 0;
      if (s.c.tier !== "raw" && (s.c.bucketUs || 0) > maxRollupBucketUs) {
        maxRollupBucketUs = s.c.bucketUs || 0;
      }
      const s0T = s.c.t[s.i0] + bOff;
      const s1T = s.c.t[s.i1 - 1] + bOff;
      firstT = Math.min(firstT, s0T);
      lastT = Math.max(lastT, s1T);
      hFirst = Math.min(hFirst, s0T);
      hLast = Math.max(hLast, s1T);
      hCount += s.i1 - s.i0;
    }
    if (hCount > 1 && hLast > hFirst) {
      histCadenceUs = (hLast - hFirst) / (hCount - 1) * 5;
    }
    let lCount = 0;
    let lFirst = Infinity;
    let lLast = -Infinity;
    for (const [s0, s1] of ringSlices) {
      const r0T = ring.timeAt(s0);
      const r1T = ring.timeAt(s1 - 1);
      firstT = Math.min(firstT, r0T);
      lastT = Math.max(lastT, r1T);
      lFirst = Math.min(lFirst, r0T);
      lLast = Math.max(lLast, r1T);
      lCount += s1 - s0;
    }
    if (lCount > 1 && lLast > lFirst) {
      liveCadenceUs = (lLast - lFirst) / (lCount - 1) * 5;
    }
    gapUs = Math.max(1, (lastT - firstT) / (count - 1) * 5);
  } else {
    for (const s of segs) {
      if (s.c.tier !== "raw" && (s.c.bucketUs || 0) > maxRollupBucketUs) {
        maxRollupBucketUs = s.c.bucketUs || 0;
      }
    }
  }
  const across = (p, q) => {
    for (const br of breaks) if (br.from < q && br.to > p) return true;
    return false;
  };
  let hasRecEnergy = false;
  let prevDt = 0;
  const put = (t, curBucketUs, get, getMin, getMax, getEnergy, isLive) => {
    const seamTol = !prevIsLive && isLive ? Math.max(histCadenceUs, liveCadenceUs) : 0;
    const effGapUs = Math.max(2e6, gapUs, prevDt * 6, prevBucketUs * 2.5, curBucketUs * 2.5, seamTol);
    const dt = prevT > -Infinity ? t - prevT : 0;
    if (n > 0 && (dt > effGapUs || across(prevT, t))) {
      xs[n] = ((prevT + t) / 2 - t0Us) * 1e-6;
      for (let ci = 0; ci < directChs.length; ci++) {
        const ch = directChs[ci];
        outMap.get(ch)[n] = NaN;
        minOutMap.get(ch)[n] = NaN;
        maxOutMap.get(ch)[n] = NaN;
      }
      if (pArr) pArr[n] = NaN;
      if (recNwh) recNwh[n] = NaN;
      n++;
    }
    if (dt > 0 && dt <= effGapUs) prevDt = dt;
    xs[n] = (t - t0Us) * 1e-6;
    for (let ci = 0; ci < directChs.length; ci++) {
      const ch = directChs[ci];
      const val = get(ch);
      outMap.get(ch)[n] = val;
      minOutMap.get(ch)[n] = getMin ? getMin(ch, val) : val;
      maxOutMap.get(ch)[n] = getMax ? getMax(ch, val) : val;
    }
    if (pArr) {
      pArr[n] = get(CH_IDX_POWER);
      const en = getEnergy ? getEnergy() : 0;
      if (Number.isFinite(en) && en !== 0) {
        recNwh[n] = en;
        hasRecEnergy = true;
      } else {
        recNwh[n] = NaN;
      }
    }
    n++;
    prevT = t;
    prevBucketUs = curBucketUs;
    prevIsLive = !!isLive;
  };
  const pieces = segs.map(({ c, i0, i1 }) => {
    const agg = c.tier !== "raw";
    const cols = agg ? c.mean : c.v;
    const minCols = agg ? c.min : null;
    const maxCols = agg ? c.max : null;
    const cBucket = agg ? c.bucketUs || 0 : 0;
    const tOff = cBucket * 0.5;
    return {
      t: (i) => c.t[i] + tOff,
      bucketUs: cBucket,
      i: i0,
      end: i1,
      isLive: false,
      get: (i, ch) => {
        if (ch === CH_IDX_POWER) return cols?.[vbusIdx] && cols?.[ibusIdx] ? cols[vbusIdx][i] * cols[ibusIdx][i] : NaN;
        return cols?.[ch] ? cols[ch][i] : NaN;
      },
      getMin: (i, ch, fallbackVal) => {
        if (ch === CH_IDX_POWER) {
          if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
            const vLo = minCols[vbusIdx][i];
            const vHi = maxCols[vbusIdx][i];
            const iLo = minCols[ibusIdx][i];
            const iHi = maxCols[ibusIdx][i];
            return Math.min(fallbackVal, vLo * iLo, vLo * iHi, vHi * iLo, vHi * iHi);
          }
          return fallbackVal;
        }
        return minCols?.[ch] ? Math.min(fallbackVal, minCols[ch][i]) : fallbackVal;
      },
      getMax: (i, ch, fallbackVal) => {
        if (ch === CH_IDX_POWER) {
          if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
            const vLo = minCols[vbusIdx][i];
            const vHi = maxCols[vbusIdx][i];
            const iLo = minCols[ibusIdx][i];
            const iHi = maxCols[ibusIdx][i];
            return Math.max(fallbackVal, vLo * iLo, vLo * iHi, vHi * iLo, vHi * iHi);
          }
          return fallbackVal;
        }
        return maxCols?.[ch] ? Math.max(fallbackVal, maxCols[ch][i]) : fallbackVal;
      },
      getEnergy: (i) => c.energy ? c.energy[i] : 0
    };
  });
  for (const [s0, s1] of ringSlices) {
    pieces.push({
      t: (i) => ring.timeAt(i),
      bucketUs: 0,
      i: s0,
      end: s1,
      isLive: true,
      get: (i, ch) => ring.valueAt(ch, ring.at(i)),
      getMin: null,
      getMax: null,
      getEnergy: (i) => ring.energyNwh[ring.at(i)]
    });
  }
  for (; ; ) {
    let best = null;
    for (const pc of pieces) {
      if (pc.i < pc.end && (!best || pc.t(pc.i) < best.t(best.i))) best = pc;
    }
    if (!best) break;
    const i = best.i++;
    put(
      best.t(i),
      best.bucketUs,
      (ch) => best.get(i, ch),
      best.getMin ? (ch, v) => best.getMin(i, ch, v) : null,
      best.getMax ? (ch, v) => best.getMax(i, ch, v) : null,
      () => best.getEnergy(i),
      best.isLive
    );
  }
  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = /* @__PURE__ */ new Map();
  const yMinMap = /* @__PURE__ */ new Map();
  const yMaxMap = /* @__PURE__ */ new Map();
  const loMap = /* @__PURE__ */ new Map();
  const hiMap = /* @__PURE__ */ new Map();
  for (const ch of directChs) {
    const y = outMap.get(ch).subarray(0, n);
    const yMin = minOutMap.get(ch).subarray(0, n);
    const yMax = maxOutMap.get(ch).subarray(0, n);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < n; k++) {
      const val = y[k];
      const loV = yMin[k];
      const hiV = yMax[k];
      if (val < clo) clo = val;
      if (loV < clo) clo = loV;
      if (val > chi) chi = val;
      if (hiV > chi) chi = hiV;
    }
    ysMap.set(ch, y);
    yMinMap.set(ch, yMin);
    yMaxMap.set(ch, yMax);
    loMap.set(ch, clo);
    hiMap.set(ch, chi);
    if (ch >= 0 && ch < nCh) {
      ys[ch] = y;
      lo[ch] = clo;
      hi[ch] = chi;
    }
  }
  const xsSub = xs.subarray(0, n);
  if (wantEnergy && pArr) {
    const initialWh = !hasRecEnergy && ring && r0 > 0 && !segs.length ? integrateRingPrefixWh(ring, r0, maxGapSec) : 0;
    const rollupS = maxRollupBucketUs * 1e-6;
    const ey = integrateEnergySegmented(xsSub, pArr.subarray(0, n), recNwh.subarray(0, n), {
      maxGapSec: Math.max(maxGapSec, rollupS * 1.5),
      initialWh
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < n; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }
  return finalizeDeclarativeSeries(
    { xs: xsSub, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: false, points: count },
    o,
    maxRollupBucketUs,
    0
  );
}
function energyAt(t, ring, chunks) {
  let bestDist = Infinity;
  let bestVal = NaN;
  if (ring && ring.n && t >= ring.timeAt(0) && t <= ring.timeAt(ring.n - 1) + 2e6) {
    let i = ring.lowerBound(t);
    if (i >= ring.n) i = ring.n - 1;
    else if (i > 0 && Math.abs(ring.timeAt(i - 1) - t) <= Math.abs(ring.timeAt(i) - t)) i -= 1;
    const d = Math.abs(ring.timeAt(i) - t);
    if (d <= 2e6) {
      bestDist = d;
      bestVal = ring.energyNwh[ring.at(i)];
    }
  }
  for (const c of chunks || []) {
    if (!c.energy || !c.n || t < c.t[0] || t > c.t[c.n - 1] + (c.bucketUs || 0)) continue;
    let i = lowerBound(c.t, c.n, t);
    if (i >= c.n) i = c.n - 1;
    else if (i > 0 && Math.abs(c.t[i - 1] - t) <= Math.abs(c.t[i] - t)) i -= 1;
    const d = Math.abs(c.t[i] - t);
    if (d < bestDist && Number.isFinite(c.energy[i]) && c.energy[i] !== 0) {
      bestDist = d;
      bestVal = c.energy[i];
    }
  }
  return bestVal;
}

// web/js/libs/tsgraph/src/log/viewport-loader.js
var NEAR_LIVE_WINDOW_US = 15e6;
var NEAR_LIVE_EMPTY_COOLDOWN_MS = 1500;
function chooseViewportTier(source, spanUs, plotPx, effectiveMask, policy = null) {
  const bias = policy?.tierBias ?? 1.5;
  const opts = {
    targetPts: policy?.targetPts || 260,
    sps: source?.kind === "meter" ? Number(source?.desc?.sps) || 0 : Number(source?.sps) || 0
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
function retainLogPageChunk(source, store, res, {
  fallbackTier = "raw",
  decodeRollup = defaultDecodeRollup,
  decodeSamples = defaultDecodeSamples
} = {}) {
  if (!source || !store || !res || res.__cancelled || res.cancelled === true || res.error) return null;
  if (source.hist && source.hist !== store) return null;
  const channels = source.desc?.channels || source.channels;
  if (res.chunk && res.chunk.n > 0) {
    store.add(res.chunk);
    return res.chunk;
  }
  if (Number(res.fmt) === 4 || res.t && res.mean) {
    const decoded = decodeRollup(res, channels);
    if (!decoded || decoded.n <= 0) return null;
    const effBucket = Math.max(1, decoded.effectiveBucketUs || decoded.bucketUs || 1);
    const dataStart2 = decoded.t[0];
    const dataEnd2 = decoded.t[decoded.n - 1] + effBucket;
    if (!source.captureT0Us && (source.desc?.logTStartUs || decoded.t0Us || dataStart2)) {
      source.captureT0Us = source.desc?.logTStartUs || decoded.t0Us || dataStart2;
      if (!store.t0Us) store.t0Us = source.captureT0Us;
    }
    const chunk2 = chunkFromRollup(decoded, channels, {
      from: dataStart2,
      to: dataEnd2,
      t0Us: source.captureT0Us || decoded.t0Us
    });
    if (chunk2) {
      store.add(chunk2);
      return chunk2;
    }
    return null;
  }
  const batch = decodeSamples(res, channels);
  if (!batch.length) return null;
  const actualTier = res.tier || fallbackTier || "raw";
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
    tier: actualTier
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
      if (typeof fn !== "function") return () => {
      };
      if (sig.cancelled) {
        try {
          fn();
        } catch {
        }
        return () => {
        };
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
        try {
          wake();
        } catch {
        }
      }
      const fns = listeners.splice(0);
      for (const fn of fns) {
        try {
          fn();
        } catch {
        }
      }
    }
  };
  return sig;
}
function makeClientId() {
  return `c${Math.random().toString(36).slice(2, 8)}`;
}
function sessionBoundsFor(source) {
  if (!source) return { startUs: 0, endUs: 0 };
  if (typeof source.getBounds === "function") {
    const b = source.getBounds();
    if (b) return { startUs: Number(b.startUs || 0) || 0, endUs: Number(b.endUs || 0) || 0 };
  }
  if (source.kind === "sd") {
    const startUs2 = Number(source.meta?.t_start_us ?? source.captureT0Us ?? 0) || 0;
    const endUs2 = Number(source.meta?.t_end_us ?? 0) || (startUs2 > 0 && source.meta?.dur_us ? startUs2 + Number(source.meta.dur_us) : 0);
    return { startUs: startUs2, endUs: endUs2 };
  }
  const startUs = Number(source.desc?.logTStartUs || source.captureT0Us || 0) || 0;
  const ringStart = source.ring?.n ? source.ring.timeAt(0) : 0;
  const ringEnd = source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0;
  const endUs = Math.max(
    Number(source.desc?.logTEndUs || 0) || 0,
    Number(source.lastLiveUs || 0) || 0,
    ringStart,
    ringEnd
  );
  return { startUs, endUs };
}
function sourceTiersMask(source) {
  const raw = Number(source?.tiersMask ?? source?.desc?.tiersMask ?? source?.meta?.tiers_mask ?? 0);
  return Number.isFinite(raw) && raw > 0 ? raw & 31 : TIER_BIT.raw;
}
function hasCoarseFallbackCovering(store, targetTier, spans, viewA = -Infinity, viewB = Infinity) {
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
var ViewportLoader = class {
  constructor({
    fetchPage,
    decodeRollup = defaultDecodeRollup,
    decodeSamples = defaultDecodeSamples,
    onUpdate = null,
    onStatus = null,
    onCancel = null,
    getCurrentViewport = null,
    isConnected = null,
    clientId = makeClientId()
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
    this._entries = /* @__PURE__ */ new Map();
    this._lastReqAt = /* @__PURE__ */ new Map();
    this._lastTier = /* @__PURE__ */ new Map();
    this._nearLiveCooldown = /* @__PURE__ */ new Map();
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
    if (!sourceId) {
      this._nearLiveCooldown.clear();
      return;
    }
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
        if (off) {
          off();
          off = null;
        }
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
    const prevTier = this._lastTier.get(sourceId) || "";
    const isBurst = prevAt > 0 && now - prevAt < 180;
    const tierChanged = !!(prevTier && prevTier !== targetTier);
    const transport = String(policy?.transport || "ws").toLowerCase();
    if (transport === "ble") return Math.min(rawMs, isBurst ? 180 : 140);
    if (transport === "serial") return Math.min(rawMs, isBurst ? 140 : 110);
    if (transport === "peer_fwd") {
      if (tierChanged && !isBurst) return Math.min(rawMs, 55);
      return Math.min(rawMs, isBurst ? 95 : 75);
    }
    if (tierChanged && !isBurst) return Math.min(rawMs, 45);
    return Math.min(rawMs, isBurst ? 75 : 60);
  }
  _isEntryRelevant(sourceId, entry) {
    if (!entry || entry.signal.cancelled) return false;
    if (typeof this._getCurrentViewport !== "function") return true;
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
      isRefining: e.isRefining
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
        this._onStatus?.(prev.source, "", { tier: prev.tier, isRefining: false });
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
    if (reqA === 0 && reqB === 0 && source.kind === "sd") {
      return store.chunks.size === 0 ? [[0, 0]] : [];
    }
    const cov = [...store.covered(targetTier)];
    if ((source.kind === "meter" || source.ring) && source.ring?.n > 0 && !(liveIsThrottled && targetTier === "raw")) {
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
    maxPagesOverride = 0
  } = {}) {
    if (!source || !source.hist || typeof this._fetchPage !== "function") {
      return Promise.resolve({ fetched: 0, tier: "raw", cancelled: false, remaining: 0 });
    }
    const sourceId = source.id || String(source.devId ?? "");
    const { startUs, endUs } = sessionBoundsFor(source);
    const sdUnknownBounds = source.kind === "sd" && !(endUs > startUs) && (!(b > a) || source.hist.chunks.size === 0);
    let reqA = 0;
    let reqB = 0;
    if (!sdUnknownBounds) {
      if (!(b > a)) {
        this.cancel(sourceId);
        return Promise.resolve({ fetched: 0, tier: "raw", cancelled: false, remaining: 0 });
      }
      reqA = startUs > 0 ? Math.max(a, startUs) : Math.max(0, a);
      reqB = endUs > 0 ? Math.min(b, endUs) : b;
      if (reqB <= reqA) {
        this.cancel(sourceId);
        return Promise.resolve({ fetched: 0, tier: "raw", cancelled: false, remaining: 0 });
      }
    }
    this.cancel(sourceId);
    const rawAvailMask = sourceTiersMask(source);
    let effectiveMask;
    if (typeof allowedTiersMask === "number" && allowedTiersMask > 0) {
      const masked = rawAvailMask & (allowedTiersMask & 31);
      if (masked > 0) {
        effectiveMask = masked;
      } else {
        let coarsestBit = TIER_BIT.raw;
        for (let i = TIERS.length - 1; i >= 0; i--) {
          if (rawAvailMask & 1 << i) {
            coarsestBit = 1 << i;
            break;
          }
        }
        effectiveMask = coarsestBit;
      }
    } else {
      effectiveMask = applyHighResCap(rawAvailMask, highResEnabled);
    }
    const spanUs = sdUnknownBounds ? 36e8 : Math.max(1, b - a);
    const targetTier = chooseViewportTier(source, spanUs, plotPx, effectiveMask, policy);
    const liveIsThrottled = !!((source.kind === "meter" || source.isLive) && (policy.throttled || policy.fetchOnZoom) && (source.desc?.sps || source.sps || 0) > (policy.maxSps || Infinity));
    const debounceMs = this._computeDebounceMs(sourceId, targetTier, policy, immediate);
    this._lastReqAt.set(sourceId, Date.now());
    this._lastTier.set(sourceId, targetTier);
    const store = source.hist;
    const preMissing = store.diskListed ? this._computeMissing(source, store, targetTier, reqA, reqB, liveIsThrottled) : [[reqA, reqB]];
    if (!preMissing.length) {
      return Promise.resolve({ fetched: 0, tier: targetTier, cancelled: false, remaining: 0 });
    }
    const gen = ++this._gen;
    const signal = makeSignal();
    const isRefiningInit = hasCoarseFallbackCovering(store, targetTier, preMissing, reqA, reqB) || liveIsThrottled && targetTier === "raw" && source.ring?.n > 0;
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
      statusShown: false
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
          maxPagesOverride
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
    maxPagesOverride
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
      const maxFrame = Math.max(512, Number(policy.maxFrame) || 3e3);
      const queryDelayMs = Math.max(0, Number(policy.queryDelayMs) || 0);
      const channels = source.desc?.channels || source.channels;
      let isRefining = hasCoarseFallbackCovering(store, targetTier, missing, reqA, reqB) || liveIsThrottled && targetTier === "raw" && source.ring?.n > 0;
      if (!isRefining && (targetTier === "raw" || targetTier === "t100ms") && reqB > reqA && maxPages > 1) {
        const overviewTier = chooseOverviewTier(reqB - reqA, effectiveMask, targetTier);
        if (overviewTier) {
          const ovMissing = this._computeMissing(source, store, overviewTier, reqA, reqB, false);
          if (ovMissing.length) {
            const [ovFrom, ovTo] = ovMissing[ovMissing.length - 1];
            if (ovTo - ovFrom >= Math.max(5e6, (TIER_BUCKET_US[overviewTier] || 1e6) * 5)) {
              if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
                return { fetched: 0, tier: targetTier, cancelled: true, remaining: 0 };
              }
              entry.isRefining = false;
              entry.statusShown = true;
              this._onStatus?.(source, `Loading ${overviewTier}\u2026`, { tier: overviewTier, isRefining: false });
              this._onUpdate?.(source, overviewTier);
              const ovParams = {
                serial: source.desc?.serial || source.serial || "",
                session_id: source.logSessionId || source.sessionId || "",
                tier: overviewTier,
                t_start_us: Math.floor(ovFrom),
                t_end_us: Math.ceil(ovTo),
                target_points: Math.min(targetPts, 120),
                max_points: Math.min(targetPts, 120),
                ch_mask: chMask,
                max_frame: maxFrame,
                order: "desc",
                supersede: true,
                client_id: this.clientId,
                cursor: 0
              };
              if (source.kind === "sd") ovParams.source = source.meta?.source || "sd";
              const ovRes = await this._fetchPage(source, ovParams, signal);
              if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
                const kept = retainLogPageChunk(source, store, ovRes, {
                  fallbackTier: overviewTier,
                  decodeRollup: this._decodeRollup,
                  decodeSamples: this._decodeSamples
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
              if (ovRes && !ovRes.error && (Number(ovRes.fmt) === 4 || ovRes.t && ovRes.mean)) {
                const ovDec = this._decodeRollup(ovRes, channels);
                if (ovDec && ovDec.n > 0) {
                  const effB = ovDec.effectiveBucketUs || ovDec.bucketUs || 1e6;
                  const ovDataEnd = ovDec.t[ovDec.n - 1] + effB;
                  const ovTailRef = source.kind === "meter" ? Math.max(
                    source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0,
                    source.ring?.n ? source.ring.timeAt(0) : 0,
                    Number(source.lastLiveUs || 0),
                    Number(source.desc?.logTEndUs || 0)
                  ) : 0;
                  const ovNearLiveGap = source.kind === "meter" && ovTailRef > 0 && ovTo >= ovTailRef - NEAR_LIVE_WINDOW_US && ovTo - ovDataEnd > effB;
                  const ovChunk = chunkFromRollup(ovDec, channels, {
                    from: ovRes.done ? Math.min(ovFrom, ovDec.t[0]) : ovDec.t[0],
                    to: !ovNearLiveGap && ovRes.order === "desc" ? Math.max(ovDataEnd, ovTo) : ovDataEnd,
                    t0Us: source.captureT0Us || ovDec.t0Us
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
      const note = isRefining ? `Refining ${targetTier}\u2026` : `Loading ${targetTier}\u2026`;
      this._onStatus?.(source, note, { tier: targetTier, isRefining });
      this._onUpdate?.(source, targetTier);
      const picked = this._pickMissingSpan(sourceId, targetTier, missing);
      const [spanFrom, spanTo] = picked.span;
      const ringStart = source.kind === "meter" && source.ring?.n ? source.ring.timeAt(0) : 0;
      const ringEnd = source.kind === "meter" && source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0;
      const liveTailRef = source.kind === "meter" ? Math.max(ringEnd, ringStart, Number(source.lastLiveUs || 0), Number(source.desc?.logTEndUs || 0)) : 0;
      const isNearLive = source.kind === "meter" && liveTailRef > 0 && spanTo >= liveTailRef - NEAR_LIVE_WINDOW_US;
      const samplePeriodUs = Math.max(1e3, Math.round(1e6 / Math.max(1, Number(source.desc?.sps || source.sps) || 50)));
      const tierBucketUs = TIER_BUCKET_US[targetTier] || 0;
      const seamOverlapUs = source.kind === "meter" && ringStart > 0 && spanTo >= ringStart - NEAR_LIVE_WINDOW_US && spanTo <= ringStart + 1 ? Math.max(tierBucketUs, samplePeriodUs) : 0;
      const wireEndUs = spanTo > 0 ? Math.ceil(spanTo + seamOverlapUs) : 0;
      const seamSlackUs = Math.max(tierBucketUs, 2 * samplePeriodUs);
      let cursor = 0;
      let prevChunkTo = 0;
      let prevChunkFrom = 0;
      let maxDataEnd = 0;
      for (let page = 0; page < maxPages; page++) {
        if (signal.cancelled || !this._isEntryRelevant(sourceId, entry) || this._isConnected && !this._isConnected()) {
          cancelled = true;
          break;
        }
        if (page > 0 && queryDelayMs > 0) {
          await this._sleep(queryDelayMs, signal);
          if (signal.cancelled || !this._isEntryRelevant(sourceId, entry) || this._isConnected && !this._isConnected()) {
            cancelled = true;
            break;
          }
        }
        const params = {
          serial: source.desc?.serial || source.serial || "",
          session_id: source.logSessionId || source.sessionId || "",
          tier: targetTier,
          t_start_us: Math.floor(spanFrom),
          t_end_us: wireEndUs,
          target_points: targetPts,
          max_points: targetPts,
          ch_mask: chMask,
          max_frame: maxFrame,
          order: "desc",
          supersede: true,
          client_id: this.clientId,
          cursor
        };
        if (source.kind === "sd") params.source = source.meta?.source || "sd";
        const res = await this._fetchPage(source, params, signal);
        if (signal.cancelled || !this._isEntryRelevant(sourceId, entry)) {
          const kept = retainLogPageChunk(source, store, res, {
            fallbackTier: targetTier,
            decodeRollup: this._decodeRollup,
            decodeSamples: this._decodeSamples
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
        const isDesc = res.order === "desc";
        const fileTStart = Number(res.file_t_start_us || 0);
        if (res.chunk && res.chunk.n > 0) {
          store.add(res.chunk);
          prevChunkFrom = res.chunk.from;
          prevChunkTo = res.chunk.to;
          totalFetched += res.chunk.n;
        } else if (Number(res.fmt) === 4 || res.t && res.mean) {
          const decoded = this._decodeRollup(res, channels);
          if (decoded && decoded.n > 0) {
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const effBucket = Math.max(1, decoded.effectiveBucketUs || decoded.bucketUs);
            const dataStart = decoded.t[0];
            const dataEnd = decoded.t[decoded.n - 1] + effBucket;
            const nearLiveGap = isNearLive && spanTo - dataEnd > Math.max(seamSlackUs, effBucket);
            const bridgeCap = Math.max(4 * effBucket, 1e7);
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = decoded.tStartUs;
              cTo = decoded.tEndUs;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              const canBridge = prevChunkFrom > dataEnd && prevChunkFrom - dataEnd <= bridgeCap;
              cTo = page === 0 ? !nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd : canBridge ? prevChunkFrom : dataEnd;
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = isLastPage && !nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || fileTStart || decoded.t0Us || dataStart)) {
              source.captureT0Us = source.desc?.logTStartUs || fileTStart || decoded.t0Us || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === "sd" && unknownSpan && source.meta) {
              const trueStart = fileTStart || decoded.t0Us || (isLastPage ? decoded.tStartUs : 0) || dataStart;
              const totalEnd = Number(res.total) > 0 && decoded.bucketUs > 0 ? (decoded.t0Us || 0) + Number(res.total) * decoded.bucketUs : 0;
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
              t0Us: source.captureT0Us || fileTStart || decoded.t0Us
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
            const actualTier = res.tier || "raw";
            const decimate = Math.max(1, Number(res.decimate) || 1);
            const decBucketUs = decimate > 1 ? Math.round(decimate * samplePeriodUs) : 0;
            const unknownSpan = spanFrom === 0 && spanTo === 0;
            const dataStart = batch[0].tUs;
            const dataEnd = batch[batch.length - 1].tUs + Math.max(1, decBucketUs);
            const nearLiveGap = isNearLive && spanTo - dataEnd > Math.max(seamSlackUs, decBucketUs);
            const bridgeCap = Math.max(4 * Math.max(samplePeriodUs, decBucketUs), 1e7);
            let cFrom;
            let cTo;
            if (unknownSpan) {
              cFrom = dataStart;
              cTo = dataEnd;
            } else if (isDesc) {
              cFrom = isLastPage ? Math.min(spanFrom, dataStart) : dataStart;
              const canBridge = prevChunkFrom > dataEnd && prevChunkFrom - dataEnd <= bridgeCap;
              cTo = page === 0 ? !nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd : canBridge ? prevChunkFrom : dataEnd;
            } else {
              cFrom = page === 0 ? spanFrom : Math.min(prevChunkTo || dataStart, dataStart);
              cTo = isLastPage && !nearLiveGap ? Math.max(spanTo, dataEnd) : dataEnd;
            }
            if (!source.captureT0Us && (source.desc?.logTStartUs || fileTStart || dataStart > 0)) {
              source.captureT0Us = source.desc?.logTStartUs || fileTStart || dataStart;
              if (!store.t0Us) store.t0Us = source.captureT0Us;
            }
            if (source.kind === "sd" && unknownSpan && source.meta) {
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
              bucketUs: decBucketUs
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
      if (!hadError && !cancelled && reachedEnd && targetTier !== "raw" && isNearLive && effectiveMask & TIER_BIT.raw && source.kind === "meter" && source.ringHoles?.length > 0 && (totalFetched === 0 || maxDataEnd > 0 && spanTo - maxDataEnd > seamSlackUs)) {
        const ramFrom = Math.max(spanFrom, maxDataEnd > 0 ? maxDataEnd : spanFrom, liveTailRef - NEAR_LIVE_WINDOW_US);
        if (spanTo > ramFrom && (!this._isConnected || this._isConnected())) {
          const ramParams = {
            serial: source.desc?.serial || source.serial || "",
            session_id: source.logSessionId || source.sessionId || "",
            tier: "raw",
            t_start_us: Math.floor(ramFrom),
            t_end_us: wireEndUs,
            target_points: Math.min(targetPts, 160),
            max_points: Math.min(targetPts, 160),
            ch_mask: chMask,
            max_frame: maxFrame,
            order: "desc",
            supersede: false,
            client_id: `${this.clientId}-ram`,
            cursor: 0
          };
          const ramRes = await this._fetchPage(source, ramParams, signal);
          if (ramRes && !ramRes.__cancelled && ramRes.cancelled !== true && !ramRes.error) {
            const kept = retainLogPageChunk(source, store, ramRes, {
              fallbackTier: "raw",
              decodeRollup: this._decodeRollup,
              decodeSamples: this._decodeSamples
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
          this._noteNearLiveEmpty(sourceId, targetTier, spanFrom, spanTo);
        }
      } else if (isNearLive && targetTier !== "raw" && maxDataEnd < spanTo - seamSlackUs) {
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
          this._onStatus?.(source, "", { tier: targetTier, isRefining: false });
        }
        this._onUpdate?.(source, targetTier);
      }
    }
  }
};

// web/js/libs/tsgraph/src/log/export.js
var PART_CHARS = 1 << 16;
var TIMESTAMP_FORMATS = Object.freeze([
  Object.freeze({ id: "utc_ms", label: "UTC ms", header: "t_utc_ms" }),
  Object.freeze({ id: "utc_iso", label: "UTC timestamp (YYYY-MM-DD hh:mm:ss.xxms)", header: "t_utc" }),
  Object.freeze({ id: "rel_ms", label: "ms since started", header: "t_ms" }),
  Object.freeze({ id: "rel_s", label: "sec since started", header: "t_s" }),
  Object.freeze({ id: "rel_hms", label: "timestamp since started (hh:mm:ss.xxms)", header: "t_elapsed" })
]);
var TS_FORMAT_MAP = new Map(TIMESTAMP_FORMATS.map((f) => [f.id, f]));
var DEFAULT_PD_FIELDS = Object.freeze([
  Object.freeze({ key: "kind", label: "Event Type" }),
  Object.freeze({ key: "sop", label: "Frame Type" }),
  Object.freeze({ key: "message", label: "Message" }),
  Object.freeze({ key: "summary", label: "Summary" }),
  Object.freeze({ key: "data", label: "Data" })
]);
function pad2(n) {
  return String(n).padStart(2, "0");
}
function pad3(n) {
  return String(n).padStart(3, "0");
}
function pad4(n) {
  return String(n).padStart(4, "0");
}
function fmt(v, d = 6) {
  return Number.isFinite(v) ? v.toFixed(d) : "";
}
function fmtJsonNum(v, d = 6) {
  return Number.isFinite(v) ? Number(v.toFixed(d)) : null;
}
function escapeCsvCell(value) {
  const s = String(value ?? "");
  if (/[",\n\r]/.test(s)) return `"${s.replace(/"/g, '""')}"`;
  return s;
}
function escapeTsvCell(value) {
  return String(value ?? "").replace(/[\t\r\n]/g, " ");
}
function resolveTsFormat(tsFormat) {
  return TS_FORMAT_MAP.get(tsFormat) || TS_FORMAT_MAP.get("rel_s");
}
function timestampHeader(tsFormat = "rel_s") {
  return resolveTsFormat(tsFormat).header;
}
function formatTimestamp(tUs, t0Us = 0, tsFormat = "rel_s", wallBaseMs = 0) {
  const t = Number(tUs);
  if (!Number.isFinite(t)) return "";
  const base = Number.isFinite(Number(t0Us)) ? Number(t0Us) : 0;
  const relUs = t - base;
  const fmtSpec = resolveTsFormat(tsFormat).id;
  if (fmtSpec === "utc_ms") {
    const wb = Number.isFinite(Number(wallBaseMs)) ? Number(wallBaseMs) : 0;
    return String(Math.round(wb + relUs / 1e3));
  }
  if (fmtSpec === "utc_iso") {
    const wb = Number.isFinite(Number(wallBaseMs)) ? Number(wallBaseMs) : 0;
    const ms = Math.round(wb + relUs / 1e3);
    const d = new Date(ms);
    if (!Number.isFinite(d.getTime())) return "";
    return `${pad4(d.getUTCFullYear())}-${pad2(d.getUTCMonth() + 1)}-${pad2(d.getUTCDate())} ${pad2(d.getUTCHours())}:${pad2(d.getUTCMinutes())}:${pad2(d.getUTCSeconds())}.${pad3(d.getUTCMilliseconds())}`;
  }
  if (fmtSpec === "rel_ms") {
    return (relUs / 1e3).toFixed(3);
  }
  if (fmtSpec === "rel_hms") {
    const totalMs = Math.round(relUs / 1e3);
    const sign = totalMs < 0 ? "-" : "";
    const absMs = Math.abs(totalMs);
    const ms = absMs % 1e3;
    const totalSec = Math.floor(absMs / 1e3);
    const sec = totalSec % 60;
    const totalMin = Math.floor(totalSec / 60);
    const min = totalMin % 60;
    const hrs = Math.floor(totalMin / 60);
    return `${sign}${pad2(hrs)}:${pad2(min)}:${pad2(sec)}.${pad3(ms)}`;
  }
  return (relUs * 1e-6).toFixed(6);
}
function inferWallBaseMs(session, t0Us = 0, nowMs = Date.now()) {
  const now = Number.isFinite(Number(nowMs)) ? Number(nowMs) : Date.now();
  const baseUs = Number.isFinite(Number(t0Us)) ? Number(t0Us) : 0;
  const metaWall = Number(session?.meta?.wall_start_ms);
  if (Number.isFinite(metaWall) && metaWall > 0) return metaWall;
  const directWall = Number(session?.wall_start_ms ?? session?.wallStartMs);
  if (Number.isFinite(directWall) && directWall > 0) return directWall;
  const idCandidates = [
    session?.sessionId,
    session?.logSessionId,
    session?.meta?.session_id,
    session?.desc?.logSessionId
  ];
  for (const cand of idCandidates) {
    if (typeof cand !== "string" || !cand) continue;
    const m = /^s(\d{9,11})_/.exec(cand.trim());
    if (m) {
      const sec = Number(m[1]);
      if (Number.isFinite(sec) && sec > 0) return sec * 1e3;
    }
  }
  if (session?.kind === "meter") {
    const lastLive = Number(session.lastLiveUs);
    if (Number.isFinite(lastLive) && lastLive > baseUs) {
      return now - (lastLive - baseUs) / 1e3;
    }
    const ring = session.ring;
    if (ring && ring.n > 0 && typeof ring.timeAt === "function") {
      const ringEnd = Number(ring.timeAt(ring.n - 1));
      if (Number.isFinite(ringEnd) && ringEnd > baseUs) {
        return now - (ringEnd - baseUs) / 1e3;
      }
    }
  }
  return now;
}
function channelHeaderName(id, unit, explicitHeader = null) {
  if (explicitHeader) return String(explicitHeader);
  const u = unit ? `_${String(unit).toLowerCase().replace(/[^a-z0-9]/g, "")}` : "";
  return `${id}${u}`;
}
function resolveAdcColumns(channels, chMask, includeEnergy, orderedChannels) {
  const chList = Array.isArray(channels) ? channels : [];
  const cols = [];
  if (Array.isArray(orderedChannels)) {
    for (const raw of orderedChannels) {
      if (!raw || typeof raw !== "object") continue;
      const isEnergy = !!raw.isEnergy || raw.id === "energy";
      if (isEnergy) {
        const unit2 = raw.unit ?? "Wh";
        cols.push({
          id: raw.id || "energy",
          chIdx: -1,
          unit: unit2,
          isEnergy: true,
          header: channelHeaderName(raw.id || "energy", unit2, raw.header)
        });
        continue;
      }
      let chIdx = Number.isInteger(raw.chIdx) ? raw.chIdx : -1;
      if (chIdx < 0 && raw.id) {
        chIdx = chList.findIndex((c) => c && c.id === raw.id);
      }
      const ch = chIdx >= 0 ? chList[chIdx] : null;
      const id = raw.id || ch?.id || `ch${chIdx}`;
      const unit = raw.unit !== void 0 ? raw.unit : ch?.unit || "";
      cols.push({
        id,
        chIdx,
        unit,
        isEnergy: false,
        header: channelHeaderName(id, unit, raw.header)
      });
    }
    return cols;
  }
  for (let c = 0; c < chList.length; c++) {
    if (!(chMask & 1 << c)) continue;
    const ch = chList[c];
    cols.push({
      id: ch.id,
      chIdx: c,
      unit: ch.unit || "",
      isEnergy: false,
      header: channelHeaderName(ch.id, ch.unit)
    });
  }
  if (includeEnergy) {
    cols.push({
      id: "energy",
      chIdx: -1,
      unit: "Wh",
      isEnergy: true,
      header: "energy_wh"
    });
  }
  return cols;
}
function normalizePdFields(pdFields) {
  if (!Array.isArray(pdFields) || pdFields.length === 0) {
    return DEFAULT_PD_FIELDS.map((f) => ({ key: f.key, label: f.label }));
  }
  const out = [];
  for (const f of pdFields) {
    if (typeof f === "string" && f) {
      out.push({ key: f, label: f });
    } else if (f && typeof f === "object" && f.key && f.on !== false) {
      out.push({ key: String(f.key), label: String(f.label || f.key) });
    }
  }
  return out.length ? out : DEFAULT_PD_FIELDS.map((f) => ({ key: f.key, label: f.label }));
}
function defaultFormatPdEvent(ev, { t0Us, tsFormat, wallBaseMs }) {
  if (!ev || typeof ev !== "object") return {};
  return {
    t: formatTimestamp(ev.tUs, t0Us, tsFormat, wallBaseMs),
    kind: ev.kind ?? "",
    sop: ev.sop !== void 0 ? String(ev.sop) : "",
    message: ev.message ?? "",
    summary: ev.summary ?? "",
    len: ev.dataLen !== void 0 ? String(ev.dataLen) : "",
    sop_n: ev.sop !== void 0 ? String(ev.sop) : "",
    dev_ms: ev.devMs ? String(ev.devMs) : "",
    t_us: Number.isFinite(Number(ev.tUs)) ? String(Math.round(Number(ev.tUs))) : "",
    data: ev.dataHex ?? ""
  };
}
function csvHeader(channels, chMask, includeEnergy = true) {
  const cols = ["t_s"];
  for (let c = 0; c < channels.length; c++) {
    if (!(chMask & 1 << c)) continue;
    const ch = channels[c];
    const u = ch.unit ? `_${ch.unit.toLowerCase().replace(/[^a-z0-9]/g, "")}` : "";
    cols.push(`${ch.id}${u}`);
  }
  if (includeEnergy) cols.push("energy_wh");
  return `${cols.join(",")}
`;
}
function chunkCsv(chunk, from, to, t0Us, channels, chMask, includeEnergy = true) {
  const i0 = lowerBound(chunk.t, chunk.n, from);
  const i1 = lowerBound(chunk.t, chunk.n, to + 1);
  let s = "";
  for (let i = i0; i < i1; i++) {
    const t = chunk.t[i];
    let row = fmt((t - t0Us) * 1e-6, 6);
    for (let c = 0; c < channels.length; c++) {
      if (!(chMask & 1 << c)) continue;
      const col = chunk.v?.[c];
      row += `,${col ? fmt(col[i], 6) : ""}`;
    }
    if (includeEnergy) row += `,${chunk.energy ? fmt(chunk.energy[i] * 1e-9, 9) : ""}`;
    s += `${row}
`;
  }
  return s;
}
function ringCsv(ring, from, to, t0Us, channels, chMask, includeEnergy = true) {
  const i0 = ring.lowerBound(from);
  const i1 = ring.lowerBound(to + 1);
  let s = "";
  for (let i = i0; i < i1; i++) {
    const p = ring.at(i);
    const t = ring.tUs[p];
    let row = fmt((t - t0Us) * 1e-6, 6);
    for (let c = 0; c < channels.length; c++) {
      if (!(chMask & 1 << c)) continue;
      row += `,${fmt(ring.valueAt(c, p), 6)}`;
    }
    if (includeEnergy) row += `,${fmt(ring.energyNwh[p] * 1e-9, 9)}`;
    s += `${row}
`;
  }
  return s;
}
function exportCsv({ xs, ysById, series, timeHeader = "t_s" } = {}) {
  const list = Array.isArray(series) ? series : [];
  const headers = [timeHeader, ...list.map((s) => {
    const u = s.unit ? `_${String(s.unit).toLowerCase().replace(/[^a-z0-9]/g, "")}` : "";
    return `${s.id}${u}`;
  })];
  const parts = [`${headers.join(",")}
`];
  let buf = "";
  const n = xs?.length || 0;
  for (let i = 0; i < n; i++) {
    let row = fmt(xs[i], 6);
    for (const s of list) {
      const arr = ysById?.get ? ysById.get(s.id) : ysById?.[s.id];
      const v = arr ? arr[i] : NaN;
      row += `,${fmt(v, Math.max(4, s.decimals ?? 4))}`;
    }
    buf += `${row}
`;
    if (buf.length >= PART_CHARS) {
      parts.push(buf);
      buf = "";
    }
  }
  if (buf) parts.push(buf);
  return new Blob(parts, { type: "text/csv;charset=utf-8" });
}
async function runExport(o) {
  const {
    session,
    channels,
    from: rawFrom,
    to: rawTo,
    t0Us: rawT0Us = 0,
    chMask = 0,
    includeEnergy = !!(chMask & CH_ENERGY),
    orderedChannels = null,
    format: rawFormat = "csv",
    tsFormat: rawTsFormat = "rel_s",
    wallBaseMs: rawWallBaseMs = 0,
    interleavePd = false,
    pdFields: rawPdFields = null,
    formatPdEvent = null,
    current = true,
    fetchRange = null,
    fetchPd = null,
    wantPd = false,
    signal = null,
    onProgress = null,
    idb = session?.hist?.idb || idb_exports
  } = o;
  const format = rawFormat === "tsv" ? "tsv" : rawFormat === "json" ? "json" : "csv";
  const ext = format;
  const mime = format === "tsv" ? "text/tab-separated-values;charset=utf-8" : format === "json" ? "application/json;charset=utf-8" : "text/csv;charset=utf-8";
  const tsSpec = resolveTsFormat(rawTsFormat);
  const tsFormat = tsSpec.id;
  const tsHeader = tsSpec.header;
  const isUtc = tsFormat === "utc_ms" || tsFormat === "utc_iso";
  const store = current ? session?.hist : null;
  const ring = current ? session?.ring : null;
  const ringStart = ring && ring.n ? ring.timeAt(0) : Infinity;
  const ringEnd = ring && ring.n ? ring.timeAt(ring.n - 1) : -Infinity;
  const from = rawFrom != null ? rawFrom : ringStart < Infinity ? ringStart : Number(rawT0Us) || 0;
  const to = rawTo != null ? rawTo : ringEnd > -Infinity ? ringEnd : from;
  const t0Us = rawT0Us != null ? Number(rawT0Us) : from;
  const wallBaseMs = Number.isFinite(Number(rawWallBaseMs)) && Number(rawWallBaseMs) > 0 ? Number(rawWallBaseMs) : isUtc ? inferWallBaseMs(session, t0Us) : 0;
  const adcCols = resolveAdcColumns(channels, chMask, includeEnergy, orderedChannels);
  const pdCols = interleavePd ? normalizePdFields(rawPdFields) : [];
  const sep = format === "tsv" ? "	" : ",";
  const cellEsc = format === "tsv" ? escapeTsvCell : escapeCsvCell;
  const check = () => {
    if (signal && signal.cancelled) throw new Error("cancelled");
  };
  const collectPdEvents = async () => {
    let evs = [];
    if (current && session?.pdRing?.n) {
      const pd = session.pdRing;
      for (let i = pd.lowerBound(from); i < pd.n && pd.timeAt(i) <= to; i++) {
        evs.push(pd.get(i));
      }
    }
    if (typeof fetchPd === "function") {
      check();
      const extra = await fetchPd(from, to, signal);
      if (Array.isArray(extra) && extra.length) {
        evs.push(...extra);
      }
    }
    if (evs.length) {
      evs = evs.filter((e) => e && Number.isFinite(Number(e.tUs)) && e.tUs >= from && e.tUs <= to);
      evs.sort((a, b) => a.tUs - b.tUs);
      const seen = /* @__PURE__ */ new Set();
      evs = evs.filter((e) => {
        const k = `${e.tUs}|${e.kind}|${e.sop || 0}|${e.dataHex || ""}|${e.ev || 0}`;
        if (seen.has(k)) return false;
        seen.add(k);
        return true;
      });
    }
    return evs;
  };
  let pdEvents = [];
  if (interleavePd) {
    pdEvents = await collectPdEvents();
  }
  const parts = [];
  let buf = "";
  let rows = 0;
  let jsonStarted = false;
  const totalSpan = Math.max(1, to - from);
  const progress = { done: 0, total: totalSpan, fetched: 0, cached: 0 };
  const flush = (force) => {
    if (buf.length >= PART_CHARS || force && buf) {
      parts.push(buf);
      buf = "";
    }
  };
  const appendRaw = (text) => {
    if (!text) return;
    buf += text;
    flush(false);
  };
  if (format !== "json") {
    const headerCells = interleavePd ? ["type", tsHeader, ...adcCols.map((c) => c.header), ...pdCols.map((f) => f.label)] : [tsHeader, ...adcCols.map((c) => c.header)];
    parts.push(`${headerCells.map(cellEsc).join(sep)}
`);
  }
  const emptyPdSuffix = interleavePd && pdCols.length ? sep + new Array(pdCols.length).fill("").join(sep) : "";
  const emptyAdcCells = interleavePd ? new Array(adcCols.length).fill("") : [];
  const emitJsonObj = (obj) => {
    if (!jsonStarted) {
      appendRaw(`[
${JSON.stringify(obj)}`);
      jsonStarted = true;
    } else {
      appendRaw(`,
${JSON.stringify(obj)}`);
    }
    rows++;
  };
  const emitPdRow = (ev, index) => {
    const tsVal = formatTimestamp(ev.tUs, t0Us, tsFormat, wallBaseMs);
    const pdMap = typeof formatPdEvent === "function" ? formatPdEvent(ev, { index, t0Us, tsFormat, wallBaseMs }) || {} : defaultFormatPdEvent(ev, { t0Us, tsFormat, wallBaseMs });
    if (format === "json") {
      const obj = { type: "pd", [tsHeader]: tsVal };
      for (const f of pdCols) obj[f.key] = pdMap[f.key] ?? "";
      emitJsonObj(obj);
      return;
    }
    const rowCells = ["PD", tsVal, ...emptyAdcCells, ...pdCols.map((f) => pdMap[f.key] ?? "")];
    appendRaw(`${rowCells.map(cellEsc).join(sep)}
`);
    rows++;
  };
  let pdCursor = 0;
  const emitPdBefore = (limitTUs) => {
    if (!interleavePd) return;
    while (pdCursor < pdEvents.length && pdEvents[pdCursor].tUs < limitTUs) {
      emitPdRow(pdEvents[pdCursor], pdCursor);
      pdCursor++;
    }
  };
  const emitAdcSample = (t, readVal, energyNwh) => {
    emitPdBefore(t);
    const tsVal = formatTimestamp(t, t0Us, tsFormat, wallBaseMs);
    if (format === "json") {
      const obj = interleavePd ? { type: "adc", [tsHeader]: tsVal } : { [tsHeader]: tsVal };
      for (let k = 0; k < adcCols.length; k++) {
        const col = adcCols[k];
        if (col.isEnergy) {
          obj[col.header] = Number.isFinite(energyNwh) ? fmtJsonNum(energyNwh * 1e-9, 9) : null;
        } else {
          obj[col.header] = fmtJsonNum(readVal(col.chIdx), 6);
        }
      }
      emitJsonObj(obj);
      return;
    }
    let line = interleavePd ? `ADC${sep}${cellEsc(tsVal)}` : cellEsc(tsVal);
    for (let k = 0; k < adcCols.length; k++) {
      const col = adcCols[k];
      if (col.isEnergy) {
        line += `${sep}${Number.isFinite(energyNwh) ? fmt(energyNwh * 1e-9, 9) : ""}`;
      } else {
        line += `${sep}${fmt(readVal(col.chIdx), 6)}`;
      }
    }
    if (emptyPdSuffix) line += emptyPdSuffix;
    appendRaw(`${line}
`);
    rows++;
  };
  const emitChunkRange = (chunk, lo, hi) => {
    if (!chunk || !chunk.n || lo > hi) return;
    const i0 = lowerBound(chunk.t, chunk.n, lo);
    const i1 = lowerBound(chunk.t, chunk.n, hi + 1);
    for (let i = i0; i < i1; i++) {
      const t = chunk.t[i];
      const eNwh = chunk.energy ? chunk.energy[i] : NaN;
      emitAdcSample(t, (c) => {
        const arr = c >= 0 ? chunk.v?.[c] : null;
        return arr ? arr[i] : NaN;
      }, eNwh);
    }
  };
  const emitRingRange = (r, lo, hi) => {
    if (!r || !r.n || lo > hi) return;
    const i0 = r.lowerBound(lo);
    const i1 = r.lowerBound(hi + 1);
    for (let i = i0; i < i1; i++) {
      const p = r.at(i);
      const t = r.tUs[p];
      const eNwh = r.energyNwh ? r.energyNwh[p] : NaN;
      emitAdcSample(t, (c) => c >= 0 ? r.valueAt(c, p) : NaN, eNwh);
    }
  };
  const pieces = [];
  const ram = store ? store.query("raw", from, to + 1) : [];
  const serial = session?.desc?.serial || session?.serial || "";
  const sessId = session?.logSessionId || session?.sessionId || "";
  let diskRows = [];
  if (current && serial && sessId && idb?.listSession) {
    try {
      const listed = await idb.listSession(serial, sessId);
      diskRows = (Array.isArray(listed) ? listed : []).filter((r) => r.tier === "raw" && r.to > from && r.from <= to);
    } catch {
      diskRows = [];
    }
  }
  for (const c of ram) {
    const pFrom = Math.max(from, c.from);
    const pTo = Math.min(to, c.to);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, Math.max(pFrom + 1, c.to)), chunk: c });
  }
  for (const d of diskRows) {
    if (ram.some((c) => c.from === d.from)) continue;
    const pFrom = Math.max(from, d.from);
    const pTo = Math.min(to, d.to);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, Math.max(pFrom + 1, d.to)), disk: d });
  }
  if (ring && ring.n && ringStart <= to && ringEnd >= from) {
    const pFrom = Math.max(from, ringStart);
    const pTo = Math.min(to, ringEnd);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, pTo + 1), ring: true });
  }
  const have = mergeIntervals(pieces.map((p) => [p.from, p.covTo]));
  if (typeof fetchRange === "function") {
    for (const m of subtractIntervals(from, to + 1, have)) {
      pieces.push({ from: m[0], to: m[1] - 1, covTo: m[1], fetch: true });
    }
  }
  pieces.sort((p, q) => p.from - q.from);
  for (const p of pieces) {
    check();
    if (p.chunk) {
      emitChunkRange(p.chunk, p.from, Math.min(p.to, ringStart - 1));
      progress.cached++;
    } else if (p.disk) {
      const c = await idb.getChunk(p.disk.key);
      if (c) emitChunkRange(c, p.from, Math.min(p.to, ringStart - 1));
      progress.cached++;
    } else if (p.ring) {
      emitRingRange(ring, p.from, p.to);
    } else if (p.fetch && typeof fetchRange === "function") {
      const fetchedChunk = await fetchRange(p.from, p.to, signal);
      if (fetchedChunk && fetchedChunk.n) {
        emitChunkRange(fetchedChunk, p.from, p.to);
      }
      progress.fetched++;
    }
    progress.done = Math.min(progress.total, Math.max(progress.done, p.to - from));
    onProgress?.(progress);
  }
  if (interleavePd) {
    while (pdCursor < pdEvents.length) {
      emitPdRow(pdEvents[pdCursor], pdCursor);
      pdCursor++;
    }
  }
  if (format === "json") {
    appendRaw(jsonStarted ? "\n]\n" : "[]\n");
  }
  flush(true);
  if (!interleavePd && wantPd) {
    pdEvents = await collectPdEvents();
  }
  const blob = new Blob(parts, { type: mime });
  return {
    blob,
    csv: blob,
    rows,
    pdEvents,
    mime,
    ext
  };
}
function downloadBlob(filename, blob) {
  const url = URL.createObjectURL(blob);
  const a = document.createElement("a");
  a.href = url;
  a.download = filename;
  a.hidden = true;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1e3);
}

// web/js/libs/tsgraph/src/datasource.js
import { LiveRingDataSource } from "./tsgraph-lite.js";
function createEmitter() {
  const listeners = /* @__PURE__ */ new Set();
  return {
    on(cb) {
      if (typeof cb !== "function") return () => {
      };
      listeners.add(cb);
      return () => listeners.delete(cb);
    },
    emit(info) {
      for (const cb of [...listeners]) {
        try {
          cb(info);
        } catch {
        }
      }
    }
  };
}
function splitCsvLine(line, delimiter) {
  const out = [];
  let cur = "";
  let inQ = false;
  for (let i = 0; i < line.length; i++) {
    const ch = line[i];
    if (inQ) {
      if (ch === '"' && line[i + 1] === '"') {
        cur += '"';
        i++;
      } else if (ch === '"') {
        inQ = false;
      } else {
        cur += ch;
      }
    } else if (ch === '"') {
      inQ = true;
    } else if (ch === delimiter) {
      out.push(cur.trim());
      cur = "";
    } else {
      cur += ch;
    }
  }
  out.push(cur.trim());
  return out;
}
function inferUnitAndLabel(rawHeader) {
  const h = String(rawHeader || "").trim();
  const paren = /^(.+?)\s*\(([^)]+)\)\s*$/.exec(h);
  if (paren) {
    return { id: paren[1].trim().toLowerCase().replace(/[^a-z0-9]+/g, "_"), label: paren[1].trim(), unit: paren[2].trim() };
  }
  const suffix = /^([a-z0-9_]+?)_(mv|ma|mw|mwh|uv|ua|us|ms|v|a|w|wh|c|k|hz|pct|rpm|bar|psi)$/i.exec(h);
  if (suffix) {
    const rawU = suffix[2];
    const normU = rawU.length <= 2 ? rawU.toUpperCase() : rawU;
    return { id: suffix[1].toLowerCase(), label: suffix[1].toUpperCase(), unit: normU === "C" ? "\xB0C" : normU };
  }
  const id = h.toLowerCase().replace(/[^a-z0-9]+/g, "_").replace(/^_|_$/g, "") || "col";
  return { id, label: h || id, unit: "" };
}
function detectTimeScaleUs(headerName) {
  const h = String(headerName || "").trim().toLowerCase();
  if (h.includes("us") || h.includes("micro")) return 1;
  if (h.includes("ms") || h.includes("milli")) return 1e3;
  if (h.includes("ns") || h.includes("nano")) return 1e-3;
  return 1e6;
}
function parseCsvDataset(text, { delimiter = null, timeColumn = null } = {}) {
  const lines = String(text || "").replace(/\r\n?/g, "\n").split("\n").map((l) => l.trim()).filter((l) => l.length > 0 && !l.startsWith("#"));
  if (lines.length < 2) {
    throw new Error("CSV must contain a header row and at least one data row");
  }
  const headerLine = lines[0];
  const sep = delimiter || (headerLine.includes("	") ? "	" : headerLine.includes(";") && !headerLine.includes(",") ? ";" : ",");
  const headers = splitCsvLine(headerLine, sep);
  if (headers.length < 2) {
    throw new Error("CSV must have at least 2 columns (time + 1 data series)");
  }
  let tColIdx = 0;
  if (timeColumn !== null && timeColumn !== void 0) {
    if (Number.isInteger(timeColumn)) {
      tColIdx = timeColumn;
    } else {
      const idx = headers.findIndex((h) => h.toLowerCase() === String(timeColumn).toLowerCase());
      if (idx >= 0) tColIdx = idx;
    }
  } else {
    const idx = headers.findIndex((h) => /^(t|t_s|t_ms|t_us|time|time_s|ts|ts_us|timestamp|elapsed|seconds|sec)$/i.test(h));
    if (idx >= 0) tColIdx = idx;
  }
  const tScaleUs = detectTimeScaleUs(headers[tColIdx]);
  const valueIndices = [];
  const schema = [];
  const seenIds = /* @__PURE__ */ new Set();
  for (let c = 0; c < headers.length; c++) {
    if (c === tColIdx) continue;
    const meta = inferUnitAndLabel(headers[c]);
    let id = meta.id;
    let k = 2;
    while (seenIds.has(id)) id = `${meta.id}_${k++}`;
    seenIds.add(id);
    valueIndices.push(c);
    schema.push({ id, label: meta.label, unit: meta.unit, colIdx: valueIndices.length - 1 });
  }
  const maxRows = lines.length - 1;
  const tUs = new Float64Array(maxRows);
  const columns = valueIndices.map(() => new Float32Array(maxRows));
  let n = 0;
  let lastT = -Infinity;
  for (let i = 1; i < lines.length; i++) {
    const cells = splitCsvLine(lines[i], sep);
    if (cells.length <= tColIdx) continue;
    const rawT = cells[tColIdx];
    let tVal = Number(rawT);
    if (!Number.isFinite(tVal)) {
      const parsedDate = Date.parse(rawT);
      if (Number.isFinite(parsedDate)) {
        tVal = parsedDate * 1e3;
      } else {
        continue;
      }
    } else {
      tVal *= tScaleUs;
    }
    if (tVal < lastT) continue;
    lastT = tVal;
    tUs[n] = tVal;
    for (let j = 0; j < valueIndices.length; j++) {
      const cell = cells[valueIndices[j]];
      const v = cell === "" || cell === void 0 ? NaN : Number(cell);
      columns[j][n] = Number.isFinite(v) ? v : NaN;
    }
    n++;
  }
  if (n === 0) {
    throw new Error("CSV contained no valid numeric sample rows");
  }
  const tOut = n === maxRows ? tUs : tUs.slice(0, n);
  const colsOut = columns.map((c) => n === maxRows ? c : c.slice(0, n));
  return {
    tUs: tOut,
    columns: colsOut,
    schema,
    t0Us: tOut[0],
    n
  };
}
var OfflineDataSource = class _OfflineDataSource {
  constructor({
    id = "offline",
    tUs,
    columns,
    schema = null,
    t0Us = null,
    markers = null,
    rollupThreshold = 2e3,
    tiers = ["t100ms", "t1s", "t10s", "t1m"]
  } = {}) {
    this.id = id;
    this.kind = "offline";
    const ts = tUs instanceof Float64Array ? tUs : Float64Array.from(tUs || []);
    const n = ts.length;
    const cols = (columns || []).map((c) => c instanceof Float32Array ? c : Float32Array.from(c));
    const nCh = cols.length;
    this.schema = schema || cols.map((_, idx) => ({ id: `ch${idx}`, label: `Ch ${idx + 1}`, unit: "", colIdx: idx }));
    this.t0Us = t0Us !== null && t0Us !== void 0 ? t0Us : n ? ts[0] : 0;
    this.startUs = n ? ts[0] : this.t0Us;
    this.endUs = n ? ts[n - 1] : this.t0Us;
    this.n = n;
    this.nCh = nCh;
    this.hist = new HistStore({ namespace: "offline", session: id, t0Us: this.t0Us });
    this.hist.diskListed = true;
    this.tiersMask = TIER_BIT.raw;
    if (n > 0 && nCh > 0) {
      const rawChunk = {
        tier: "raw",
        ch: (1 << Math.min(30, nCh)) - 1,
        nCh,
        bucketUs: 0,
        t0Us: this.t0Us,
        n,
        t: ts,
        v: cols,
        from: ts[0],
        to: ts[n - 1] + 1
      };
      rawChunk.bytes = chunkBytes(rawChunk);
      this.hist.add(rawChunk);
      const spanUs = this.endUs - this.startUs;
      if (n >= rollupThreshold && spanUs > 0) {
        for (const tier of tiers) {
          const bUs = TIER_BUCKET_US[tier];
          if (!bUs || spanUs / bUs < 4) continue;
          const rc = buildRollupChunkFromRaw(ts, cols, tier, this.t0Us);
          if (rc && rc.n > 0 && rc.n < n * 0.75) {
            this.hist.add(rc);
            this.tiersMask |= TIER_BIT[tier] || 0;
          }
        }
      }
    }
    this._markers = /* @__PURE__ */ new Map();
    if (markers && typeof markers === "object") {
      for (const [k, list] of Object.entries(markers)) {
        this._markers.set(k, Array.isArray(list) ? list : []);
      }
    }
    this._em = createEmitter();
  }
  static fromArrays(opts) {
    return new _OfflineDataSource(opts);
  }
  static fromCsv(text, opts = {}) {
    const parsed = parseCsvDataset(text, opts);
    return new _OfflineDataSource({
      id: opts.id || "csv",
      tUs: parsed.tUs,
      columns: parsed.columns,
      schema: parsed.schema,
      t0Us: parsed.t0Us,
      markers: opts.markers || null,
      rollupThreshold: opts.rollupThreshold
    });
  }
  static fromJson(obj, opts = {}) {
    if (!obj || typeof obj !== "object") throw new Error("Invalid JSON dataset");
    if (Array.isArray(obj.tUs) && Array.isArray(obj.columns)) {
      return new _OfflineDataSource({ ...obj, ...opts });
    }
    if (Array.isArray(obj.samples) && obj.samples.length > 0) {
      const first = obj.samples[0];
      const keys = Object.keys(first).filter((k) => !/^(t|tUs|t_us|t_s|time|timestamp)$/i.test(k));
      const n = obj.samples.length;
      const tUs = new Float64Array(n);
      const columns = keys.map(() => new Float32Array(n));
      for (let i = 0; i < n; i++) {
        const row = obj.samples[i];
        const t = row.tUs ?? row.t_us ?? (row.t_s ?? row.t ?? row.time ?? i) * 1e6;
        tUs[i] = Number(t);
        for (let c = 0; c < keys.length; c++) {
          const v = Number(row[keys[c]]);
          columns[c][i] = Number.isFinite(v) ? v : NaN;
        }
      }
      const schema = keys.map((k, idx) => ({ id: k, label: k, unit: "", colIdx: idx }));
      return new _OfflineDataSource({ id: opts.id || "json", tUs, columns, schema, markers: obj.markers || opts.markers });
    }
    throw new Error("JSON dataset must contain { tUs, columns } or { samples: [...] }");
  }
  getLiveRing() {
    return null;
  }
  getHistStore() {
    return this.hist;
  }
  getT0Us() {
    return this.t0Us;
  }
  getBounds() {
    return { startUs: this.startUs, endUs: this.endUs };
  }
  getMarkers(markerId) {
    return this._markers.get(markerId) || [];
  }
  chooseTierFor(aUs, bUs, plotPx = 600) {
    return chooseTier(Math.max(1, bUs - aUs), plotPx, this.tiersMask, 1.5);
  }
  getChunks(aUs, bUs, plotPx = 600) {
    const tier = this.chooseTierFor(aUs, bUs, plotPx);
    const chunks = this.hist.query(tier, aUs, bUs);
    if (chunks.length) return { chunks, fallbackChunks: [], liveIsThrottled: false, tier };
    const raw = this.hist.query("raw", aUs, bUs);
    return { chunks: raw, fallbackChunks: [], liveIsThrottled: false, tier: "raw" };
  }
  getCoverageBands(aUs, bUs) {
    return coverageBands({
      a: aUs,
      b: bUs,
      t0Us: this.startUs,
      tEndUs: this.endUs,
      logged: false,
      chunks: this.hist.query("raw", aUs, bUs)
    });
  }
  getHoles() {
    return null;
  }
  buildSeries(opts) {
    return buildSeries(opts);
  }
  requestViewport() {
    return Promise.resolve({ fetched: 0, tier: "raw", cancelled: false, remaining: 0 });
  }
  cancelViewport() {
  }
  onUpdate(cb) {
    return this._em.on(cb);
  }
};
var BackendLodDataSource = class {
  constructor(hooks = {}) {
    this._hooks = hooks;
    this._em = createEmitter();
  }
  notify(info) {
    this._em.emit(info);
  }
  getLiveRing() {
    return this._hooks.getLiveRing?.() ?? null;
  }
  getHistStore() {
    return this._hooks.getHistStore?.() ?? null;
  }
  getT0Us() {
    return this._hooks.getT0Us?.() ?? 0;
  }
  getBounds() {
    return this._hooks.getBounds?.() ?? { startUs: 0, endUs: 0 };
  }
  getMarkers(markerId) {
    return this._hooks.getMarkers?.(markerId) ?? [];
  }
  getChunks(aUs, bUs, plotPx) {
    return this._hooks.getChunks?.(aUs, bUs, plotPx) ?? { chunks: [], fallbackChunks: [], liveIsThrottled: false };
  }
  getCoverageBands(aUs, bUs, plotPx) {
    return this._hooks.getCoverageBands?.(aUs, bUs, plotPx) ?? [];
  }
  getHoles() {
    return this._hooks.getHoles?.() ?? null;
  }
  getAnchors() {
    return this._hooks.getAnchors?.() ?? null;
  }
  buildSeries(opts) {
    return this._hooks.buildSeries ? this._hooks.buildSeries(opts) : buildSeries(opts);
  }
  requestViewport(aUs, bUs, opts) {
    return this._hooks.requestViewport?.(aUs, bUs, opts) ?? Promise.resolve({ fetched: 0, tier: "raw", cancelled: false, remaining: 0 });
  }
  cancelViewport() {
    this._hooks.cancelViewport?.();
  }
  onUpdate(cb) {
    const offLocal = this._em.on(cb);
    const offExt = typeof this._hooks.onUpdate === "function" ? this._hooks.onUpdate(cb) : null;
    return () => {
      offLocal();
      offExt?.();
    };
  }
};
export {
  BackendLodDataSource,
  CH_ENERGY,
  CH_IDX_ENERGY,
  CH_IDX_POWER,
  DESKTOP_RAM_LIMIT_BYTES,
  ENERGY_MAX_GAP_S,
  HistBudget,
  HistStore,
  LOADING,
  MOBILE_RAM_LIMIT_BYTES,
  NODATA,
  OfflineDataSource,
  REFINING,
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  TIER_MASK_COARSE,
  TIER_MASK_HIGH_RES,
  TIMESTAMP_FORMATS,
  ViewportLoader,
  applyHighResCap,
  buildRollupChunkFromRaw,
  buildSeries,
  chooseOverviewTier,
  chooseTier,
  chooseViewportTier,
  chunkBytes,
  chunkCsv,
  chunkFromBatch,
  chunkFromRing,
  chunkFromRollup,
  chunkKey,
  clearSerial,
  coverageBands,
  createIdbCache,
  csvHeader,
  defaultRamLimitBytes,
  deriveSeries,
  diskUsage,
  downloadBlob,
  energyAt,
  enforceDiskBudget,
  exportCsv,
  formatTimestamp,
  getChunk,
  hasCoarseFallbackCovering,
  holeUs,
  idbAvailable,
  inferWallBaseMs,
  integrateEnergyWh,
  integrateSeries,
  isCoarsePointerDevice,
  isViewportFetchRelevant,
  listAll,
  listSession,
  lowerBound,
  mergeIntervals,
  nextRequest,
  overlaps,
  parseCsvDataset,
  putChunk,
  requestPersist,
  retainLogPageChunk,
  ringCsv,
  runExport,
  sessKey,
  sessionBoundsFor,
  sourceTiersMask,
  stepUs,
  subtractIntervals,
  tierIndex,
  tiersOfMask,
  timestampHeader,
  totalLength
};
