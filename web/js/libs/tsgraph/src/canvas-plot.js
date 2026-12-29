// Zero-dependency HiDPI Canvas2D time-series plot renderer (`CanvasPlot`).
const AX = '#9aa4b2', MONO = 'ui-monospace,SFMono-Regular,Menlo,Consolas,monospace', SANS = 'system-ui,-apple-system,sans-serif';
const STEPS = [1e-3, 2e-3, 5e-3, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400, 21600, 43200, 86400];
const fin = Number.isFinite, cl = (v, lo, hi) => (v < lo ? lo : v > hi ? hi : v), p2 = (v) => String(v).padStart(2, '0'), syncs = new Map();
const seg = (c, x1, y1, x2, y2) => { c.beginPath(); c.moveTo(x1, y1); c.lineTo(x2, y2); c.stroke(); };
const dot = (c, x, y, r) => { c.beginPath(); c.arc ? c.arc(x, y, r, 0, Math.PI * 2) : c.rect(x - r, y - r, r * 2, r * 2); };
const stepTicks = (st, min, max, step) => {
  const eps = step * 1e-6, out = [];
  for (let v = st, g = 0; v <= max + eps && g < 128; v += step, g++) { const c = Math.abs(v) < eps ? 0 : +v.toPrecision(12); if (c >= min - eps && c <= max + eps) out.push(c); }
  return out;
};

export const isCoarsePointerDevice = () => { try { return !!window?.matchMedia?.('(pointer: coarse)').matches; } catch { return false; } };

export const fmtClock = (sec) => {
  if (!fin(sec)) return '--';
  let ms = Math.round(Math.abs(sec) * 1000), h = Math.floor(ms / 3600000); ms %= 3600000;
  return `${sec < 0 ? '−' : ''}${h}:${p2(Math.floor(ms / 60000))}:${p2(Math.floor((ms % 60000) / 1000))}.${String(ms % 1000).padStart(3, '0')}`;
};

export const fmtWallClock = (us) => {
  const d = fin(us) ? new Date(us / 1000) : null;
  return !d || Number.isNaN(d.getTime()) ? '--' : `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}.${String(d.getMilliseconds()).padStart(3, '0')}`;
};

export function lowerBoundX(xs, x) {
  let lo = 0, hi = xs?.length || 0;
  while (lo < hi) { const m = (lo + hi) >> 1; xs[m] < x ? (lo = m + 1) : (hi = m); }
  return lo;
}

export function nearestIndex(xs, x) {
  const n = xs?.length || 0;
  if (!n || !fin(x)) return -1;
  if (x <= xs[0]) return 0;
  if (x >= xs[n - 1]) return n - 1;
  const hi = lowerBoundX(xs, x);
  return x - xs[hi - 1] <= xs[hi] - x ? hi - 1 : hi;
}

export function formatLinearTick(v, dec = 2) {
  if (!fin(v)) return '';
  if (Math.abs(v) < 1e-12) v = 0;
  const a = Math.abs(v), d = cl(dec | 0, 0, 6);
  return a >= 1e6 || (a > 0 && a < 1e-4) ? v.toExponential(Math.min(2, d)) : d ? v.toFixed(d).replace(/\.?0+$/, '') : v.toFixed(0);
}

export function generateLinearTicks(min, max, maxT = 6) {
  if (!fin(min) || !fin(max)) return { ticks: [], step: 1, decimals: 0 };
  if (max < min) [min, max] = [max, min];
  if (!(max > min)) return { ticks: [min], step: 1, decimals: 2 };
  const raw = (max - min) / Math.max(2, maxT | 0), mag = 10 ** Math.floor(Math.log10(raw)), n = raw / mag;
  const mult = n <= 1 ? 1 : n <= 2 ? 2 : n <= 2.5 ? 2.5 : n <= 5 ? 5 : 10, step = mult * mag;
  return { ticks: stepTicks(Math.ceil((min - step * 1e-6) / step) * step, min, max, step), step, decimals: Math.max(0, -Math.floor(Math.log10(step)) + (mult === 2.5 ? 1 : 0)) };
}

export function formatElapsedTick(sec, step = 1) {
  if (!fin(sec)) return '';
  const sign = sec < -1e-9 ? '−' : '', a = Math.abs(sec);
  if (a < 60) return `${sign}${step < 1 ? a.toFixed(step < 0.01 ? 3 : step < 0.1 ? 2 : 1) : Math.round(a)}s`;
  const f = fmtClock(a), b = a < 3600 ? f.slice(2) : f;
  return sign + (step >= 1 ? b.slice(0, -4) : step >= 0.1 ? b.slice(0, -2) : step >= 0.01 ? b.slice(0, -1) : b);
}

export const formatWallClockTick = (us, step = 1) => { const f = fmtWallClock(us); return f === '--' ? '' : step >= 1 ? f.slice(0, 8) : step < 0.1 ? f : f.slice(0, 10); };

export function generateTimeTicks(minS, maxS, wPx = 600, { xMode = 'relative', t0Us = 0, minGapPx = 76 } = {}) {
  if (!fin(minS) || !fin(maxS) || !(maxS > minS)) return { ticks: [], labels: [], step: 1 };
  const tgt = (maxS - minS) / Math.max(2, Math.floor(Math.max(80, wPx) / Math.max(36, minGapPx)));
  const step = STEPS.find((s) => s >= tgt) || Math.ceil(tgt / 86400) * 86400, eps = step * 1e-6;
  const st = xMode === 'wallClock' ? Math.ceil((t0Us * 1e-6 + minS - eps) / step) * step - t0Us * 1e-6 : Math.ceil((minS - eps) / step) * step;
  const ticks = stepTicks(st, minS, maxS, step);
  return { ticks, labels: ticks.map((c) => (xMode === 'wallClock' ? formatWallClockTick(t0Us + c * 1e6, step) : formatElapsedTick(c, step))), step };
}

export class CanvasPlot {
  constructor(opts = {}, data = null, mountEl = null) {
    this._mount = mountEl; this.title = opts.title || ''; this.xMode = opts.xMode || 'relative';
    this._getT0Us = opts.getT0Us || (() => 0); this._syncKey = opts.cursor?.sync?.key || null;
    this._ptSz = opts.cursor?.points?.size || 5; this._showCur = opts.cursor?.show !== false;
    this._gutters = null; this.dpr = 1;
    this.series = (opts.series?.length ? opts.series : [{}]).map((s = {}, i) => ({ label: s.label ?? (i ? `S${i}` : 'X'), scale: s.scale || (i ? 'y' : 'x'), stroke: s.stroke || '#4fd07f', width: +s.width > 0 ? +s.width : 1.5, dash: s.dash || null, show: s.show !== false }));
    this.scales = { x: { min: 0, max: 10 } };
    for (const [k, sc = {}] of Object.entries(opts.scales || { x: {}, y: {} })) this.scales[k] = { min: fin(sc.min) ? sc.min : 0, max: fin(sc.max) ? sc.max : (k === 'x' ? 10 : 1) };
    this.axes = (opts.axes?.length ? opts.axes : [{ scale: 'x' }, { scale: 'y', side: 3 }]).map((a = {}, i) => ({
      scale: a.scale || (i ? 'y' : 'x'), side: i ? (a.side === 1 || a.side === 'right' ? 1 : 3) : 2, stroke: a.stroke || AX, label: a.label || '',
      grid: a.grid === false || a.grid?.show === false ? null : (a.grid?.stroke || 'rgba(255,255,255,.08)'),
      ticks: a.ticks === false || a.ticks?.show === false ? null : (a.ticks?.stroke || 'rgba(255,255,255,.18)'),
      values: typeof a.values === 'function' ? a.values : null, show: a.show !== false,
    }));
    this.hooks = { drawClear: [], drawAxes: [], drawSeries: [], draw: [], setCursor: [] };
    for (const k in this.hooks) if (opts.hooks?.[k]) this.hooks[k] = [...opts.hooks[k]];
    this.data = Array.isArray(data) ? data : this.series.map(() => []);
    this.cursor = { left: -10, top: -10, idx: null };
    this.width = Math.max(1, Math.round(opts.width || mountEl?.clientWidth || 600));
    this.height = Math.max(1, Math.round(opts.height || mountEl?.clientHeight || 180));
    this._cssBbox = { left: 52, top: 22, width: Math.max(1, this.width - 66), height: Math.max(1, this.height - 46) };
    this.bbox = { ...this._cssBbox }; this._ac = new AbortController();
    this._buildDom();
    if (this._syncKey) (syncs.get(this._syncKey) || syncs.set(this._syncKey, new Set()).get(this._syncKey)).add(this);
    this._applySize(); this.redraw();
  }

  _buildDom() {
    if (typeof document === 'undefined') { this.root = this.canvas = this.ctx = null; this.over = { style: {}, offsetParent: {}, getBoundingClientRect: () => this._cssBbox }; return; }
    const mk = (t, c, s) => { const e = Object.assign(document.createElement(t), { className: c }); if (s) Object.assign(e.style, s); return e; };
    this.root = mk('div', 'tsg-plot', { position: 'relative', width: '100%', height: '100%', overflow: 'hidden' });
    this.canvas = mk('canvas', 'tsg-canvas'); this.over = mk('div', 'tsg-over', { position: 'absolute', touchAction: 'none', cursor: 'crosshair' });
    this.root.append(this.canvas, this.over);
    this._mount?.replaceChildren ? this._mount.replaceChildren(this.root) : this._mount?.appendChild?.(this.root);
    this.ctx = this.canvas.getContext?.('2d') || null;
    const o = { signal: this._ac.signal };
    this.over.addEventListener('pointermove', (e) => {
      if (e.pointerType !== 'mouse') return;
      const r = this.over.getBoundingClientRect();
      if (r.width > 0) this.setCursor({ left: cl(e.clientX - r.left, 0, Math.max(0, r.width - 1)), top: cl(e.clientY - r.top, 0, Math.max(0, r.height - 1)) }, true);
    }, o);
    this.over.addEventListener('pointerleave', () => this.setCursor({ left: -10, top: -10 }, true), o);
  }

  addHook(st, fn) { if (!this.hooks[st] || typeof fn !== 'function') return () => {}; this.hooks[st].push(fn); return () => { const i = this.hooks[st].indexOf(fn); if (i >= 0) this.hooks[st].splice(i, 1); }; }

  _yLay(ax, maxY = 5) {
    const sc = this.scales[ax.scale], g = sc?.max > sc?.min ? generateLinearTicks(sc.min, sc.max, maxY) : { ticks: [], decimals: 1 };
    const labels = ax.values ? ax.values(this, g.ticks) : g.ticks.map((t) => formatLinearTick(t, g.decimals));
    return { ax, ticks: g.ticks, labels, w: cl(Math.ceil(Math.max(4, String(ax.label || '').length, ...labels.map((l) => String(l ?? '').length)) * 6.8 + 14), 46, 86) };
  }

  computeRequiredGutters() {
    const lw = [], rw = [];
    for (let i = 1; i < this.axes.length; i++) if (this.axes[i].show) (this.axes[i].side === 1 ? rw : lw).push(this._yLay(this.axes[i], 5).w);
    return { left: lw.reduce((s, w) => s + w, 0) || 14, right: rw.reduce((s, w) => s + w, 0) || 14, leftWidths: lw, rightWidths: rw };
  }

  setGutters(g) { this._gutters = g ? { left: g.left, right: g.right } : null; this._updateBbox(); }

  _updateBbox() {
    let { left, right } = this._gutters || this.computeRequiredGutters();
    const top = this.title || this.axes.slice(1).some((a) => a.show && a.label) ? 22 : 8, bot = this.axes[0]?.show === false ? 8 : 24, maxG = Math.max(0, this.width - 40);
    if (left + right > maxG && left + right > 0) { const s = maxG / (left + right); left = Math.floor(left * s); right = Math.floor(right * s); }
    const w = Math.max(1, this.width - left - right), h = Math.max(1, this.height - top - bot);
    this._cssBbox = { left, top, width: w, height: h };
    this.bbox = { left: Math.round(left * this.dpr), top: Math.round(top * this.dpr), width: Math.max(1, Math.round(w * this.dpr)), height: Math.max(1, Math.round(h * this.dpr)) };
    if (this.over?.style) Object.assign(this.over.style, { left: `${left}px`, top: `${top}px`, width: `${w}px`, height: `${h}px` });
  }

  _applySize() {
    this.dpr = (typeof window !== 'undefined' && +window.devicePixelRatio > 0) ? Math.min(3, window.devicePixelRatio) : 1;
    if (this.canvas) {
      this.canvas.width = Math.max(1, Math.round(this.width * this.dpr)); this.canvas.height = Math.max(1, Math.round(this.height * this.dpr));
      if (this.canvas.style) Object.assign(this.canvas.style, { width: `${this.width}px`, height: `${this.height}px` });
    }
    this._updateBbox();
  }

  setSize({ width, height } = {}) {
    const w = Math.max(1, Math.round(+width || this.width)), h = Math.max(1, Math.round(+height || this.height));
    if (w !== this.width || h !== this.height || this.canvas?.width !== Math.round(w * this.dpr)) { this.width = w; this.height = h; this._applySize(); this.redraw(); }
  }

  setData(data, reset = false) {
    this.data = Array.isArray(data) ? data : this.series.map(() => []);
    if (reset && this.data[0]?.length) {
      const xs = this.data[0];
      if (xs[xs.length - 1] > xs[0]) this.scales.x = { min: xs[0], max: xs[xs.length - 1] };
      for (const k in this.scales) if (k !== 'x') {
        let lo = Infinity, hi = -Infinity;
        this.series.forEach((s, i) => i && s.show && s.scale === k && this.data[i]?.forEach((v) => { if (fin(v)) { lo = Math.min(lo, v); hi = Math.max(hi, v); } }));
        if (fin(lo)) { const p = (hi - lo) * 0.08 || Math.abs(lo) * 0.05 || 0.5; this.scales[k] = { min: lo - p, max: hi + p }; }
      }
    }
    this.redraw();
  }

  setScale(k, r) { if (r && fin(r.min) && fin(r.max)) { this.scales[k] = { min: r.min, max: r.max }; this.redraw(); } }
  setSeries(i, p) { if (this.series[i] && p) { Object.assign(this.series[i], p); this.redraw(); } }

  valToPos(v, k = 'x', px = false) {
    const sc = this.scales[k]; if (!sc || !fin(v) || !fin(sc.min) || !fin(sc.max)) return NaN;
    const f = sc.max !== sc.min ? (v - sc.min) / (sc.max - sc.min) : 0.5;
    return k === 'x' ? (px ? this.bbox.left + f * this.bbox.width : f * this._cssBbox.width) : (px ? this.bbox.top + (1 - f) * this.bbox.height : (1 - f) * this._cssBbox.height);
  }

  posToVal(pos, k = 'x') {
    const sc = this.scales[k]; if (!sc || !fin(pos) || !fin(sc.min) || !fin(sc.max)) return NaN;
    return k === 'x' ? sc.min + (pos / (this._cssBbox.width || 1)) * (sc.max - sc.min) : sc.max - (pos / (this._cssBbox.height || 1)) * (sc.max - sc.min);
  }

  setCursor(pos, emit = true, _sync = false) {
    const left = pos?.left ?? -10, top = pos?.top ?? -10, xs = this.data?.[0];
    let idx = left >= 0 && left <= this._cssBbox.width && xs?.length ? (Number.isInteger(pos?.idx) && pos.idx >= 0 && pos.idx < xs.length ? pos.idx : nearestIndex(xs, this.posToVal(left, 'x'))) : null;
    if (idx < 0) idx = null;
    if (this.cursor.left !== left || this.cursor.top !== top || this.cursor.idx !== idx) { this.cursor = { left, top, idx }; this.redraw(); }
    if (!_sync && this._syncKey) for (const p of syncs.get(this._syncKey) || []) if (p !== this) p.setCursor({ left: left < 0 ? -10 : cl(left, 0, Math.max(0, p._cssBbox.width)), top: -10, idx }, false, true);
    if (emit) this._run('setCursor');
  }

  _run(n) { for (const fn of this.hooks[n]) try { fn(this); } catch {} }

  redraw() {
    const ctx = this.ctx; if (!ctx) return;
    this._updateBbox();
    const dpr = this.dpr, cw = this.canvas?.width || Math.round(this.width * dpr), ch = this.canvas?.height || Math.round(this.height * dpr);
    const { left, top, width, height } = this.bbox, right = left + width, bottom = top + height, pxH = (v) => Math.floor(v) + 0.5;
    ctx.clearRect(0, 0, cw, ch); this._run('drawClear');

    const xSc = this.scales.x, xAx = this.axes[0], fPx = Math.round(11 * dpr), tLen = Math.round(4 * dpr);
    const xT = xSc?.max > xSc?.min ? generateTimeTicks(xSc.min, xSc.max, this._cssBbox.width, { xMode: this.xMode, t0Us: this._getT0Us() }) : { ticks: [], labels: [] };
    const yLays = this.axes.slice(1).filter((a) => a.show).map((ax) => this._yLay(ax, Math.max(2, Math.floor(this._cssBbox.height / 28))));

    ctx.save(); ctx.lineWidth = Math.max(1, Math.round(dpr));
    const gridLines = (col, fn) => { if (!col) return; ctx.strokeStyle = col; ctx.beginPath(); fn(); ctx.stroke(); };
    gridLines(xAx?.grid, () => xT.ticks.forEach((tx) => { const px = pxH(this.valToPos(tx, 'x', true)); if (px >= left - 0.5 && px <= right + 0.5) { ctx.moveTo(px, top); ctx.lineTo(px, bottom); } }));
    for (const { ax, ticks } of yLays) gridLines(ax.grid, () => ticks.forEach((ty) => { const py = pxH(this.valToPos(ty, ax.scale, true)); if (py >= top - 0.5 && py <= bottom + 0.5) { ctx.moveTo(left, py); ctx.lineTo(right, py); } }));
    ctx.strokeStyle = 'rgba(255,255,255,0.12)'; ctx.beginPath(); ctx.rect(pxH(left), pxH(top), Math.max(1, Math.round(width)), Math.max(1, Math.round(height))); ctx.stroke();

    if (this.title) { ctx.font = `600 ${Math.round(11.5 * dpr)}px ${SANS}`; ctx.fillStyle = '#d8dee9'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle'; ctx.fillText(this.title, left + Math.round(4 * dpr), top / 2); }
    if (xAx?.show !== false && xT.ticks.length) {
      ctx.font = `${fPx}px ${MONO}`; ctx.fillStyle = xAx.stroke; ctx.strokeStyle = xAx.ticks || AX; ctx.textAlign = 'center'; ctx.textBaseline = 'top';
      let lastR = -Infinity;
      xT.ticks.forEach((tx, i) => {
        const px = this.valToPos(tx, 'x', true); if (!fin(px) || px < left - 1 || px > right + 1) return;
        const lbl = String(xT.labels[i] ?? ''), half = (ctx.measureText ? ctx.measureText(lbl).width : lbl.length * fPx * 0.6) / 2, cx = cl(px, left + half, right - half);
        if (cx - half < lastR + 6 * dpr) return;
        lastR = cx + half;
        if (xAx.ticks) seg(ctx, pxH(px), bottom, pxH(px), bottom + tLen);
        ctx.fillText(lbl, cx, bottom + tLen + 2 * dpr);
      });
    }

    const minY = Math.round(16 * dpr), multi = yLays.length > 1;
    for (const isR of [false, true]) {
      const lays = yLays.filter((l) => l.ax.side === (isR ? 1 : 3)); if (!lays.length) continue;
      const sf = Math.min(1.25, ((isR ? cw - right : left) / dpr) / (lays.reduce((s, l) => s + l.w, 0) || 1));
      let cur = isR ? right : left;
      for (const { ax, ticks, labels, w } of lays) {
        const col = ax.stroke, slot = Math.max(Math.round(36 * dpr), Math.round(w * sf * dpr)), txtX = isR ? cur + tLen + 3 * dpr : cur - tLen - 3 * dpr;
        if (multi) { ctx.save(); ctx.strokeStyle = col; ctx.globalAlpha = 0.55; ctx.lineWidth = Math.max(1, Math.round(1.25 * dpr)); seg(ctx, pxH(cur), top, pxH(cur), bottom); ctx.restore(); }
        ctx.font = `${fPx}px ${MONO}`; ctx.fillStyle = col; ctx.strokeStyle = multi ? col : (ax.ticks || AX); ctx.textAlign = isR ? 'left' : 'right'; ctx.textBaseline = 'middle';
        let lastY = Infinity;
        ticks.forEach((ty, i) => {
          const py = this.valToPos(ty, ax.scale, true); if (!fin(py) || py < top - 1 || py > bottom + 1 || Math.abs(lastY - py) < minY) return;
          lastY = py;
          if (ax.ticks) seg(ctx, cur, pxH(py), isR ? cur + tLen : cur - tLen, pxH(py));
          ctx.fillText(String(labels[i] ?? ''), txtX, cl(py, top + fPx * 0.45, bottom - fPx * 0.45));
        });
        if (ax.label) { ctx.font = `700 ${Math.round(10.5 * dpr)}px ${SANS}`; ctx.fillText(ax.label, txtX, top >= 14 * dpr ? top / 2 : top + 8 * dpr); }
        cur = isR ? cur + slot : cur - slot;
      }
    }
    ctx.restore();

    this._run('drawAxes'); this._drawSeries(ctx); this._run('drawSeries'); this._run('draw'); this._drawCrosshair(ctx);
  }

  _drawSeries(ctx) {
    const xs = this.data?.[0], xSc = this.scales.x, { left, top, width, height } = this.bbox;
    if (!xs?.length || !(xSc?.max > xSc?.min) || width <= 0 || height <= 0) return;
    const i0 = Math.max(0, lowerBoundX(xs, xSc.min) - 1), i1 = Math.min(xs.length, lowerBoundX(xs, xSc.max) + 1);
    if (i1 <= i0) return;
    const dpr = this.dpr, dec = (i1 - i0) > width * 2, xS = width / (xSc.max - xSc.min);
    ctx.save(); ctx.beginPath(); ctx.rect(left, top, width, height); ctx.clip(); ctx.lineJoin = ctx.lineCap = 'round';
    for (let si = 1; si < this.series.length; si++) {
      const s = this.series[si], ys = this.data[si], ySc = this.scales[s.scale];
      if (!s.show || !ys?.length || !(ySc?.max > ySc?.min)) continue;
      const yS = height / (ySc.max - ySc.min), lim = Math.min(i1, ys.length), iso = [];
      ctx.strokeStyle = s.stroke; ctx.lineWidth = Math.max(1, s.width * dpr); ctx.setLineDash?.(s.dash ? s.dash.map((d) => d * dpr) : []); ctx.beginPath();
      let inS = false, col = -1e9, cf = 0, cmn = 0, cmx = 0, clY = 0, cn = 0, sl = 0, px0 = 0, py0 = 0;
      const fl = () => { if (!cn) return; const x = col + 0.5; inS ? ctx.lineTo(x, cf) : (ctx.moveTo(x, cf), inS = true); if (cmn !== cf) ctx.lineTo(x, cmn); if (cmx !== cmn) ctx.lineTo(x, cmx); if (clY !== cmx) ctx.lineTo(x, clY); sl += cmn !== cmx ? 2 : 1; px0 = x; py0 = cf; cn = 0; };
      for (let i = i0; i < lim; i++) {
        const yv = ys[i], xv = xs[i];
        if (yv == null || !fin(yv) || !fin(xv)) { if (dec) { fl(); inS = false; } if (sl === 1) iso.push([px0, py0]); sl = 0; continue; }
        const px = left + (xv - xSc.min) * xS, py = top + (ySc.max - yv) * yS;
        if (dec) { const c = Math.floor(px); if (c !== col) { fl(); col = c; cf = cmn = cmx = clY = py; cn = 1; } else { if (py < cmn) cmn = py; if (py > cmx) cmx = py; clY = py; cn++; } }
        else { sl ? ctx.lineTo(px, py) : ctx.moveTo(px, py); sl++; px0 = px; py0 = py; }
      }
      if (dec) fl();
      if (sl === 1) iso.push([px0, py0]);
      ctx.stroke();
      if (iso.length) { ctx.fillStyle = s.stroke; const r = Math.max(2, s.width * dpr * 1.4); for (const [px, py] of iso) { dot(ctx, px, py, r); ctx.fill(); } }
    }
    ctx.restore();
  }

  _drawCrosshair(ctx) {
    if (!this._showCur) return;
    const { left: cL, top: cT, idx } = this.cursor, { left, top, width, height } = this.bbox, dpr = this.dpr, xs = this.data?.[0];
    if (cL < 0 || cL > this._cssBbox.width) return;
    const xPx = idx != null && fin(xs?.[idx]) ? this.valToPos(xs[idx], 'x', true) : left + cL * dpr;
    if (!fin(xPx) || xPx < left - 1 || xPx > left + width + 1) return;
    ctx.save(); ctx.beginPath(); ctx.rect(left, top, width, height); ctx.clip();
    ctx.lineWidth = Math.max(1, Math.round(dpr)); ctx.setLineDash?.([4 * dpr, 3 * dpr]);
    ctx.strokeStyle = 'rgba(226,232,240,.48)'; seg(ctx, Math.floor(xPx) + 0.5, top, Math.floor(xPx) + 0.5, top + height);
    if (cT >= 0 && cT <= this._cssBbox.height) { ctx.strokeStyle = 'rgba(226,232,240,.22)'; seg(ctx, left, Math.floor(top + cT * dpr) + 0.5, left + width, Math.floor(top + cT * dpr) + 0.5); }
    if (idx != null && idx < (xs?.length || 0)) {
      ctx.setLineDash?.([]); const r = Math.max(2.5, this._ptSz * 0.65 * dpr); ctx.strokeStyle = '#111419';
      for (let si = 1; si < this.series.length; si++) {
        const s = this.series[si], v = this.data?.[si]?.[idx]; if (!s.show || v == null || !fin(v)) continue;
        const py = this.valToPos(v, s.scale, true); if (!fin(py) || py < top - r || py > top + height + r) continue;
        ctx.fillStyle = s.stroke; dot(ctx, xPx, py, r); ctx.fill(); ctx.stroke();
      }
    }
    ctx.restore();
  }

  destroy() {
    this._ac.abort();
    const s = this._syncKey && syncs.get(this._syncKey);
    if (s) { s.delete(this); if (!s.size) syncs.delete(this._syncKey); }
    this.root?.remove?.(); this.root = this.canvas = this.ctx = null;
  }
}
