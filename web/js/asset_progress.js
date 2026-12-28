/* Unified asset-loading progress tracker for the top toolbar (#feature-progress).
 *
 * DOM-free and unit-tested. Any dynamic board asset load (local PEX UIs,
 * shared libraries like js/libs/tsgraph.js, board extensions, peer assets,
 * USB Serial / BLE NUS / HTTP Range fetches) calls assetProgress.begin(...)
 * and updates byte progress as chunks arrive. App._renderFeatureBar() merges
 * this with initial feature-pack loading so every asset load uses the exact
 * same top progress bar.
 */

let nextId = 1;

export function shortAssetLabel(path, peer = '') {
  const clean = String(path || '').replace(/^\/+/, '').replace(/\.gz$/i, '');
  let base = clean;
  if (clean.startsWith('js/pexui/')) base = clean.slice('js/pexui/'.length);
  else if (clean.startsWith('js/libs/')) base = clean.slice('js/libs/'.length);
  else if (clean.startsWith('js/ext/')) base = clean.slice('js/ext/'.length);
  return peer ? `${base} [${peer}]` : base;
}

export function fmtAssetKb(bytes) {
  const n = Math.max(0, Number(bytes) || 0);
  if (n < 1024) return `${Math.round(n)} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(n >= 100 * 1024 ? 0 : 1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

export class AssetProgressTracker {
  constructor() {
    this._active = new Map(); // id -> { id, label, path, peer, transport, got, total, startedAt }
    this._doneCount = 0;
    this._doneBytes = 0;
    this._listeners = new Set();
  }

  onChange(fn) {
    if (typeof fn !== 'function') return () => {};
    this._listeners.add(fn);
    return () => this._listeners.delete(fn);
  }

  _emit() {
    const snap = this.summary();
    for (const fn of [...this._listeners]) {
      try { fn(snap); } catch { /* ignore listener errors */ }
    }
  }

  begin({ label = '', path = '', peer = '', transport = '', total = 0 } = {}) {
    const id = `asset-${nextId++}`;
    const entry = {
      id,
      label: label || shortAssetLabel(path, peer) || 'asset',
      path: String(path || ''),
      peer: String(peer || ''),
      transport: String(transport || ''),
      got: 0,
      total: Math.max(0, Number(total) || 0),
      startedAt: Date.now(),
    };
    this._active.set(id, entry);
    this._emit();

    let finished = false;
    const finish = (ok) => {
      if (finished) return;
      finished = true;
      const cur = this._active.get(id);
      if (cur) {
        this._active.delete(id);
        if (ok) {
          this._doneCount += 1;
          this._doneBytes += Math.max(cur.got, cur.total);
        }
      }
      if (this._active.size === 0) {
        this._doneCount = 0;
        this._doneBytes = 0;
      }
      this._emit();
    };

    return {
      id,
      update: ({ got, total: nextTotal, label: nextLabel, transport: nextTransport } = {}) => {
        if (finished) return;
        const cur = this._active.get(id);
        if (!cur) return;
        if (got != null && Number.isFinite(Number(got))) cur.got = Math.max(0, Number(got));
        if (nextTotal != null && Number.isFinite(Number(nextTotal)) && Number(nextTotal) > 0) {
          cur.total = Number(nextTotal);
        }
        if (nextLabel) cur.label = String(nextLabel);
        if (nextTransport) cur.transport = String(nextTransport);
        this._emit();
      },
      done: () => finish(true),
      fail: () => finish(false),
    };
  }

  summary() {
    const activeList = [...this._active.values()];
    const active = activeList.length;
    if (active === 0) {
      return {
        active: 0,
        done: 0,
        totalCount: 0,
        got: 0,
        total: 0,
        frac: 0,
        indeterminate: false,
        current: null,
      };
    }

    let got = this._doneBytes;
    let total = this._doneBytes;
    let allKnown = true;
    for (const a of activeList) {
      got += a.got;
      if (a.total > 0) {
        total += Math.max(a.total, a.got);
      } else {
        allKnown = false;
      }
    }

    // Show the most recently updated/active item with known progress (or the first active).
    const cur = activeList.find((a) => a.got > 0 || a.total > 0) || activeList[0];
    const totalCount = this._doneCount + active;
    let frac = 0;
    let indeterminate = false;
    if (allKnown && total > 0) {
      frac = Math.max(0, Math.min(1, got / total));
    } else if (cur.total > 0) {
      const curFrac = Math.max(0, Math.min(1, cur.got / cur.total));
      frac = Math.max(0, Math.min(1, (this._doneCount + curFrac) / totalCount));
    } else {
      indeterminate = true;
      frac = totalCount > 1 ? this._doneCount / totalCount : 0;
    }

    return {
      active,
      done: this._doneCount,
      totalCount,
      got,
      total: allKnown ? total : cur.total,
      frac,
      indeterminate,
      current: {
        id: cur.id,
        label: cur.label,
        path: cur.path,
        peer: cur.peer,
        transport: cur.transport,
        got: cur.got,
        total: cur.total,
        frac: cur.total > 0 ? Math.max(0, Math.min(1, cur.got / cur.total)) : 0,
      },
    };
  }

  clear() {
    this._active.clear();
    this._doneCount = 0;
    this._doneBytes = 0;
    this._emit();
  }
}

export function formatAssetProgress(summary) {
  if (!summary || !summary.active || !summary.current) {
    return { busy: false, text: '', frac: 0, indeterminate: false };
  }
  const c = summary.current;
  const parts = [];
  if (summary.totalCount > 1) {
    parts.push(`${Math.min(summary.done + 1, summary.totalCount)}/${summary.totalCount}`);
  }
  if (c.total > 0) {
    parts.push(`${fmtAssetKb(c.got)} / ${fmtAssetKb(c.total)}`);
  } else if (c.got > 0) {
    parts.push(fmtAssetKb(c.got));
  }
  if (c.transport) {
    parts.push(c.transport);
  }
  const detail = parts.length ? ` (${parts.join(' · ')})` : '…';
  return {
    busy: true,
    text: `Loading ${c.label}${detail}`,
    frac: summary.frac,
    indeterminate: summary.indeterminate,
  };
}

export const assetProgress = new AssetProgressTracker();
