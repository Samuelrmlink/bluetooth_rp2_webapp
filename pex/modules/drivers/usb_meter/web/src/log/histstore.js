// Bounded RAM (LRU) + IndexedDB history chunk store per meter session.
// Ported from km003c_rp2_webapp/web/js/log/histstore.js.

import { mergeIntervals, overlaps } from './intervals.js';
import * as idb from './idb.js';

export class HistBudget {
  constructor() {
    this.limitBytes = 16 * 1024 * 1024;
    this.saveToDisk = false;
    this.diskLimitBytes = 256 * 1024 * 1024;
    this.used = 0;
    this._stores = new Set();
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
}

export class HistStore {
  constructor({ serial = '', session = '', t0Us = 0, budget = null } = {}) {
    this.serial = serial;
    this.session = String(session || '');
    this.t0Us = t0Us;
    this.budget = budget;
    this.chunks = new Map();  // tier -> chunks sorted by from
    this.onDisk = new Map();  // tier -> meta rows { key, tier, from, to, pending }
    this.absent = new Map();  // tier -> [[from, to], ...]
    this.loading = new Set(); // disk keys being read back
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
    const key = idb.chunkKey(this.serial, this.session, chunk.tier, chunk.from);
    const row = { key, tier: chunk.tier, from: chunk.from, to: chunk.to, pending: true };
    disk.push(row);
    idb.putChunk(this.serial, this.session, chunk).then((meta) => {
      row.pending = false;
      if (!meta) {
        const j = disk.indexOf(row);
        if (j >= 0) disk.splice(j, 1);
      } else if (this.budget) {
        idb.enforceDiskBudget(this.budget.diskLimitBytes);
      }
    });
  }

  async listDisk() {
    if (this.diskListed) return;
    this.diskListed = true;
    const rows = await idb.listSession(this.serial, this.session);
    for (const r of rows) {
      this._list(this.onDisk, r.tier).push({
        key: r.key,
        tier: r.tier,
        from: r.from,
        to: r.to,
        pending: false,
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
      const chunk = await idb.getChunk(row.key);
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
}
