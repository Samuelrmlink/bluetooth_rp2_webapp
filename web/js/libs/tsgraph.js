var __defProp = Object.defineProperty;
var __export = (target, all) => {
  for (var name in all)
    __defProp(target, name, { get: all[name], enumerable: true });
};

// web/js/libs/tsgraph/src/canvas-plot.js
var AX = "#9aa4b2";
var MONO = "ui-monospace,SFMono-Regular,Menlo,Consolas,monospace";
var SANS = "system-ui,-apple-system,sans-serif";
var STEPS = [1e-3, 2e-3, 5e-3, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400, 21600, 43200, 86400];
var fin = Number.isFinite;
var cl = (v, lo, hi) => v < lo ? lo : v > hi ? hi : v;
var p2 = (v) => String(v).padStart(2, "0");
var syncs = /* @__PURE__ */ new Map();
var seg = (c, x1, y1, x2, y2) => {
  c.beginPath();
  c.moveTo(x1, y1);
  c.lineTo(x2, y2);
  c.stroke();
};
var dot = (c, x, y, r) => {
  c.beginPath();
  c.arc ? c.arc(x, y, r, 0, Math.PI * 2) : c.rect(x - r, y - r, r * 2, r * 2);
};
var stepTicks = (st, min, max, step) => {
  const eps = step * 1e-6, out = [];
  for (let v = st, g = 0; v <= max + eps && g < 128; v += step, g++) {
    const c = Math.abs(v) < eps ? 0 : +v.toPrecision(12);
    if (c >= min - eps && c <= max + eps) out.push(c);
  }
  return out;
};
var isCoarsePointerDevice = () => {
  try {
    return !!window?.matchMedia?.("(pointer: coarse)").matches;
  } catch {
    return false;
  }
};
var fmtClock = (sec) => {
  if (!fin(sec)) return "--";
  let ms = Math.round(Math.abs(sec) * 1e3), h = Math.floor(ms / 36e5);
  ms %= 36e5;
  return `${sec < 0 ? "\u2212" : ""}${h}:${p2(Math.floor(ms / 6e4))}:${p2(Math.floor(ms % 6e4 / 1e3))}.${String(ms % 1e3).padStart(3, "0")}`;
};
var fmtWallClock = (us) => {
  const d = fin(us) ? new Date(us / 1e3) : null;
  return !d || Number.isNaN(d.getTime()) ? "--" : `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}.${String(d.getMilliseconds()).padStart(3, "0")}`;
};
function lowerBoundX(xs, x) {
  let lo = 0, hi = xs?.length || 0;
  while (lo < hi) {
    const m = lo + hi >> 1;
    xs[m] < x ? lo = m + 1 : hi = m;
  }
  return lo;
}
function nearestIndex(xs, x) {
  const n = xs?.length || 0;
  if (!n || !fin(x)) return -1;
  if (x <= xs[0]) return 0;
  if (x >= xs[n - 1]) return n - 1;
  const hi = lowerBoundX(xs, x);
  return x - xs[hi - 1] <= xs[hi] - x ? hi - 1 : hi;
}
function formatLinearTick(v, dec = 2) {
  if (!fin(v)) return "";
  if (Math.abs(v) < 1e-12) v = 0;
  const a = Math.abs(v), d = cl(dec | 0, 0, 6);
  return a >= 1e6 || a > 0 && a < 1e-4 ? v.toExponential(Math.min(2, d)) : d ? v.toFixed(d).replace(/\.?0+$/, "") : v.toFixed(0);
}
function generateLinearTicks(min, max, maxT = 6) {
  if (!fin(min) || !fin(max)) return { ticks: [], step: 1, decimals: 0 };
  if (max < min) [min, max] = [max, min];
  if (!(max > min)) return { ticks: [min], step: 1, decimals: 2 };
  const raw = (max - min) / Math.max(2, maxT | 0), mag = 10 ** Math.floor(Math.log10(raw)), n = raw / mag;
  const mult = n <= 1 ? 1 : n <= 2 ? 2 : n <= 2.5 ? 2.5 : n <= 5 ? 5 : 10, step = mult * mag;
  return { ticks: stepTicks(Math.ceil((min - step * 1e-6) / step) * step, min, max, step), step, decimals: Math.max(0, -Math.floor(Math.log10(step)) + (mult === 2.5 ? 1 : 0)) };
}
function formatElapsedTick(sec, step = 1) {
  if (!fin(sec)) return "";
  const sign = sec < -1e-9 ? "\u2212" : "", a = Math.abs(sec);
  if (a < 60) return `${sign}${step < 1 ? a.toFixed(step < 0.01 ? 3 : step < 0.1 ? 2 : 1) : Math.round(a)}s`;
  const f = fmtClock(a), b = a < 3600 ? f.slice(2) : f;
  return sign + (step >= 1 ? b.slice(0, -4) : step >= 0.1 ? b.slice(0, -2) : step >= 0.01 ? b.slice(0, -1) : b);
}
var formatWallClockTick = (us, step = 1) => {
  const f = fmtWallClock(us);
  return f === "--" ? "" : step >= 1 ? f.slice(0, 8) : step < 0.1 ? f : f.slice(0, 10);
};
function generateTimeTicks(minS, maxS, wPx = 600, { xMode = "relative", t0Us = 0, minGapPx = 76 } = {}) {
  if (!fin(minS) || !fin(maxS) || !(maxS > minS)) return { ticks: [], labels: [], step: 1 };
  const tgt = (maxS - minS) / Math.max(2, Math.floor(Math.max(80, wPx) / Math.max(36, minGapPx)));
  const step = STEPS.find((s) => s >= tgt) || Math.ceil(tgt / 86400) * 86400, eps = step * 1e-6;
  const st = xMode === "wallClock" ? Math.ceil((t0Us * 1e-6 + minS - eps) / step) * step - t0Us * 1e-6 : Math.ceil((minS - eps) / step) * step;
  const ticks = stepTicks(st, minS, maxS, step);
  return { ticks, labels: ticks.map((c) => xMode === "wallClock" ? formatWallClockTick(t0Us + c * 1e6, step) : formatElapsedTick(c, step)), step };
}
var CanvasPlot = class {
  constructor(opts = {}, data = null, mountEl = null) {
    this._mount = mountEl;
    this.title = opts.title || "";
    this.xMode = opts.xMode || "relative";
    this._getT0Us = opts.getT0Us || (() => 0);
    this._syncKey = opts.cursor?.sync?.key || null;
    this._ptSz = opts.cursor?.points?.size || 5;
    this._showCur = opts.cursor?.show !== false;
    this._gutters = null;
    this.dpr = 1;
    this.series = (opts.series?.length ? opts.series : [{}]).map((s = {}, i) => ({ label: s.label ?? (i ? `S${i}` : "X"), scale: s.scale || (i ? "y" : "x"), stroke: s.stroke || "#4fd07f", width: +s.width > 0 ? +s.width : 1.5, dash: s.dash || null, show: s.show !== false }));
    this.scales = { x: { min: 0, max: 10 } };
    for (const [k, sc = {}] of Object.entries(opts.scales || { x: {}, y: {} })) this.scales[k] = { min: fin(sc.min) ? sc.min : 0, max: fin(sc.max) ? sc.max : k === "x" ? 10 : 1 };
    this.axes = (opts.axes?.length ? opts.axes : [{ scale: "x" }, { scale: "y", side: 3 }]).map((a = {}, i) => ({
      scale: a.scale || (i ? "y" : "x"),
      side: i ? a.side === 1 || a.side === "right" ? 1 : 3 : 2,
      stroke: a.stroke || AX,
      label: a.label || "",
      grid: a.grid === false || a.grid?.show === false ? null : a.grid?.stroke || "rgba(255,255,255,.08)",
      ticks: a.ticks === false || a.ticks?.show === false ? null : a.ticks?.stroke || "rgba(255,255,255,.18)",
      values: typeof a.values === "function" ? a.values : null,
      show: a.show !== false
    }));
    this.hooks = { drawClear: [], drawAxes: [], drawSeries: [], draw: [], setCursor: [] };
    for (const k in this.hooks) if (opts.hooks?.[k]) this.hooks[k] = [...opts.hooks[k]];
    this.data = Array.isArray(data) ? data : this.series.map(() => []);
    this.cursor = { left: -10, top: -10, idx: null };
    this.width = Math.max(1, Math.round(opts.width || mountEl?.clientWidth || 600));
    this.height = Math.max(1, Math.round(opts.height || mountEl?.clientHeight || 180));
    this._cssBbox = { left: 52, top: 22, width: Math.max(1, this.width - 66), height: Math.max(1, this.height - 46) };
    this.bbox = { ...this._cssBbox };
    this._ac = new AbortController();
    this._buildDom();
    if (this._syncKey) (syncs.get(this._syncKey) || syncs.set(this._syncKey, /* @__PURE__ */ new Set()).get(this._syncKey)).add(this);
    this._applySize();
    this.redraw();
  }
  _buildDom() {
    if (typeof document === "undefined") {
      this.root = this.canvas = this.ctx = null;
      this.over = { style: {}, offsetParent: {}, getBoundingClientRect: () => this._cssBbox };
      return;
    }
    const mk = (t, c, s) => {
      const e = Object.assign(document.createElement(t), { className: c });
      if (s) Object.assign(e.style, s);
      return e;
    };
    this.root = mk("div", "tsg-plot", { position: "relative", width: "100%", height: "100%", overflow: "hidden" });
    this.canvas = mk("canvas", "tsg-canvas");
    this.over = mk("div", "tsg-over", { position: "absolute", touchAction: "none", cursor: "crosshair" });
    this.root.append(this.canvas, this.over);
    this._mount?.replaceChildren ? this._mount.replaceChildren(this.root) : this._mount?.appendChild?.(this.root);
    this.ctx = this.canvas.getContext?.("2d") || null;
    const o = { signal: this._ac.signal };
    this.over.addEventListener("pointermove", (e) => {
      if (e.pointerType !== "mouse") return;
      const r = this.over.getBoundingClientRect();
      if (r.width > 0) this.setCursor({ left: cl(e.clientX - r.left, 0, Math.max(0, r.width - 1)), top: cl(e.clientY - r.top, 0, Math.max(0, r.height - 1)) }, true);
    }, o);
    this.over.addEventListener("pointerleave", () => this.setCursor({ left: -10, top: -10 }, true), o);
  }
  addHook(st, fn2) {
    if (!this.hooks[st] || typeof fn2 !== "function") return () => {
    };
    this.hooks[st].push(fn2);
    return () => {
      const i = this.hooks[st].indexOf(fn2);
      if (i >= 0) this.hooks[st].splice(i, 1);
    };
  }
  _yLay(ax, maxY = 5) {
    const sc = this.scales[ax.scale], g = sc?.max > sc?.min ? generateLinearTicks(sc.min, sc.max, maxY) : { ticks: [], decimals: 1 };
    const labels = ax.values ? ax.values(this, g.ticks) : g.ticks.map((t) => formatLinearTick(t, g.decimals));
    return { ax, ticks: g.ticks, labels, w: cl(Math.ceil(Math.max(4, String(ax.label || "").length, ...labels.map((l) => String(l ?? "").length)) * 6.8 + 14), 46, 86) };
  }
  computeRequiredGutters() {
    const lw = [], rw = [];
    for (let i = 1; i < this.axes.length; i++) if (this.axes[i].show) (this.axes[i].side === 1 ? rw : lw).push(this._yLay(this.axes[i], 5).w);
    return { left: lw.reduce((s, w) => s + w, 0) || 14, right: rw.reduce((s, w) => s + w, 0) || 14, leftWidths: lw, rightWidths: rw };
  }
  setGutters(g) {
    this._gutters = g ? { left: g.left, right: g.right } : null;
    this._updateBbox();
  }
  _updateBbox() {
    let { left, right } = this._gutters || this.computeRequiredGutters();
    const top = this.title || this.axes.slice(1).some((a) => a.show && a.label) ? 22 : 8, bot = this.axes[0]?.show === false ? 8 : 24, maxG = Math.max(0, this.width - 40);
    if (left + right > maxG && left + right > 0) {
      const s = maxG / (left + right);
      left = Math.floor(left * s);
      right = Math.floor(right * s);
    }
    const w = Math.max(1, this.width - left - right), h = Math.max(1, this.height - top - bot);
    this._cssBbox = { left, top, width: w, height: h };
    this.bbox = { left: Math.round(left * this.dpr), top: Math.round(top * this.dpr), width: Math.max(1, Math.round(w * this.dpr)), height: Math.max(1, Math.round(h * this.dpr)) };
    if (this.over?.style) Object.assign(this.over.style, { left: `${left}px`, top: `${top}px`, width: `${w}px`, height: `${h}px` });
  }
  _applySize() {
    this.dpr = typeof window !== "undefined" && +window.devicePixelRatio > 0 ? Math.min(3, window.devicePixelRatio) : 1;
    if (this.canvas) {
      this.canvas.width = Math.max(1, Math.round(this.width * this.dpr));
      this.canvas.height = Math.max(1, Math.round(this.height * this.dpr));
      if (this.canvas.style) Object.assign(this.canvas.style, { width: `${this.width}px`, height: `${this.height}px` });
    }
    this._updateBbox();
  }
  setSize({ width, height } = {}) {
    const w = Math.max(1, Math.round(+width || this.width)), h = Math.max(1, Math.round(+height || this.height));
    if (w !== this.width || h !== this.height || this.canvas?.width !== Math.round(w * this.dpr)) {
      this.width = w;
      this.height = h;
      this._applySize();
      this.redraw();
    }
  }
  setData(data, reset = false) {
    this.data = Array.isArray(data) ? data : this.series.map(() => []);
    if (reset && this.data[0]?.length) {
      const xs = this.data[0];
      if (xs[xs.length - 1] > xs[0]) this.scales.x = { min: xs[0], max: xs[xs.length - 1] };
      for (const k in this.scales) if (k !== "x") {
        let lo = Infinity, hi = -Infinity;
        this.series.forEach((s, i) => i && s.show && s.scale === k && this.data[i]?.forEach((v) => {
          if (fin(v)) {
            lo = Math.min(lo, v);
            hi = Math.max(hi, v);
          }
        }));
        if (fin(lo)) {
          const p = (hi - lo) * 0.08 || Math.abs(lo) * 0.05 || 0.5;
          this.scales[k] = { min: lo - p, max: hi + p };
        }
      }
    }
    this.redraw();
  }
  setScale(k, r) {
    if (r && fin(r.min) && fin(r.max)) {
      this.scales[k] = { min: r.min, max: r.max };
      this.redraw();
    }
  }
  setSeries(i, p) {
    if (this.series[i] && p) {
      Object.assign(this.series[i], p);
      this.redraw();
    }
  }
  valToPos(v, k = "x", px = false) {
    const sc = this.scales[k];
    if (!sc || !fin(v) || !fin(sc.min) || !fin(sc.max)) return NaN;
    const f = sc.max !== sc.min ? (v - sc.min) / (sc.max - sc.min) : 0.5;
    return k === "x" ? px ? this.bbox.left + f * this.bbox.width : f * this._cssBbox.width : px ? this.bbox.top + (1 - f) * this.bbox.height : (1 - f) * this._cssBbox.height;
  }
  posToVal(pos2, k = "x") {
    const sc = this.scales[k];
    if (!sc || !fin(pos2) || !fin(sc.min) || !fin(sc.max)) return NaN;
    return k === "x" ? sc.min + pos2 / (this._cssBbox.width || 1) * (sc.max - sc.min) : sc.max - pos2 / (this._cssBbox.height || 1) * (sc.max - sc.min);
  }
  setCursor(pos2, emit = true, _sync = false) {
    const left = pos2?.left ?? -10, top = pos2?.top ?? -10, xs = this.data?.[0];
    let idx = left >= 0 && left <= this._cssBbox.width && xs?.length ? Number.isInteger(pos2?.idx) && pos2.idx >= 0 && pos2.idx < xs.length ? pos2.idx : nearestIndex(xs, this.posToVal(left, "x")) : null;
    if (idx < 0) idx = null;
    if (this.cursor.left !== left || this.cursor.top !== top || this.cursor.idx !== idx) {
      this.cursor = { left, top, idx };
      this.redraw();
    }
    if (!_sync && this._syncKey) {
      for (const p of syncs.get(this._syncKey) || []) if (p !== this) p.setCursor({ left: left < 0 ? -10 : cl(left, 0, Math.max(0, p._cssBbox.width)), top: -10, idx }, false, true);
    }
    if (emit) this._run("setCursor");
  }
  _run(n) {
    for (const fn2 of this.hooks[n]) try {
      fn2(this);
    } catch {
    }
  }
  redraw() {
    const ctx = this.ctx;
    if (!ctx) return;
    this._updateBbox();
    const dpr = this.dpr, cw = this.canvas?.width || Math.round(this.width * dpr), ch = this.canvas?.height || Math.round(this.height * dpr);
    const { left, top, width, height } = this.bbox, right = left + width, bottom = top + height, pxH = (v) => Math.floor(v) + 0.5;
    ctx.clearRect(0, 0, cw, ch);
    this._run("drawClear");
    const xSc = this.scales.x, xAx = this.axes[0], fPx = Math.round(11 * dpr), tLen = Math.round(4 * dpr);
    const xT = xSc?.max > xSc?.min ? generateTimeTicks(xSc.min, xSc.max, this._cssBbox.width, { xMode: this.xMode, t0Us: this._getT0Us() }) : { ticks: [], labels: [] };
    const yLays = this.axes.slice(1).filter((a) => a.show).map((ax) => this._yLay(ax, Math.max(2, Math.floor(this._cssBbox.height / 28))));
    ctx.save();
    ctx.lineWidth = Math.max(1, Math.round(dpr));
    const gridLines = (col, fn2) => {
      if (!col) return;
      ctx.strokeStyle = col;
      ctx.beginPath();
      fn2();
      ctx.stroke();
    };
    gridLines(xAx?.grid, () => xT.ticks.forEach((tx) => {
      const px = pxH(this.valToPos(tx, "x", true));
      if (px >= left - 0.5 && px <= right + 0.5) {
        ctx.moveTo(px, top);
        ctx.lineTo(px, bottom);
      }
    }));
    for (const { ax, ticks } of yLays) gridLines(ax.grid, () => ticks.forEach((ty) => {
      const py = pxH(this.valToPos(ty, ax.scale, true));
      if (py >= top - 0.5 && py <= bottom + 0.5) {
        ctx.moveTo(left, py);
        ctx.lineTo(right, py);
      }
    }));
    ctx.strokeStyle = "rgba(255,255,255,0.12)";
    ctx.beginPath();
    ctx.rect(pxH(left), pxH(top), Math.max(1, Math.round(width)), Math.max(1, Math.round(height)));
    ctx.stroke();
    if (this.title) {
      ctx.font = `600 ${Math.round(11.5 * dpr)}px ${SANS}`;
      ctx.fillStyle = "#d8dee9";
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      ctx.fillText(this.title, left + Math.round(4 * dpr), top / 2);
    }
    if (xAx?.show !== false && xT.ticks.length) {
      ctx.font = `${fPx}px ${MONO}`;
      ctx.fillStyle = xAx.stroke;
      ctx.strokeStyle = xAx.ticks || AX;
      ctx.textAlign = "center";
      ctx.textBaseline = "top";
      let lastR = -Infinity;
      xT.ticks.forEach((tx, i) => {
        const px = this.valToPos(tx, "x", true);
        if (!fin(px) || px < left - 1 || px > right + 1) return;
        const lbl = String(xT.labels[i] ?? ""), half = (ctx.measureText ? ctx.measureText(lbl).width : lbl.length * fPx * 0.6) / 2, cx = cl(px, left + half, right - half);
        if (cx - half < lastR + 6 * dpr) return;
        lastR = cx + half;
        if (xAx.ticks) seg(ctx, pxH(px), bottom, pxH(px), bottom + tLen);
        ctx.fillText(lbl, cx, bottom + tLen + 2 * dpr);
      });
    }
    const minY = Math.round(16 * dpr), multi = yLays.length > 1;
    for (const isR of [false, true]) {
      const lays = yLays.filter((l) => l.ax.side === (isR ? 1 : 3));
      if (!lays.length) continue;
      const sf = Math.min(1.25, (isR ? cw - right : left) / dpr / (lays.reduce((s, l) => s + l.w, 0) || 1));
      let cur = isR ? right : left;
      for (const { ax, ticks, labels, w } of lays) {
        const col = ax.stroke, slot = Math.max(Math.round(36 * dpr), Math.round(w * sf * dpr)), txtX = isR ? cur + tLen + 3 * dpr : cur - tLen - 3 * dpr;
        if (multi) {
          ctx.save();
          ctx.strokeStyle = col;
          ctx.globalAlpha = 0.55;
          ctx.lineWidth = Math.max(1, Math.round(1.25 * dpr));
          seg(ctx, pxH(cur), top, pxH(cur), bottom);
          ctx.restore();
        }
        ctx.font = `${fPx}px ${MONO}`;
        ctx.fillStyle = col;
        ctx.strokeStyle = multi ? col : ax.ticks || AX;
        ctx.textAlign = isR ? "left" : "right";
        ctx.textBaseline = "middle";
        let lastY = Infinity;
        ticks.forEach((ty, i) => {
          const py = this.valToPos(ty, ax.scale, true);
          if (!fin(py) || py < top - 1 || py > bottom + 1 || Math.abs(lastY - py) < minY) return;
          lastY = py;
          if (ax.ticks) seg(ctx, cur, pxH(py), isR ? cur + tLen : cur - tLen, pxH(py));
          ctx.fillText(String(labels[i] ?? ""), txtX, cl(py, top + fPx * 0.45, bottom - fPx * 0.45));
        });
        if (ax.label) {
          ctx.font = `700 ${Math.round(10.5 * dpr)}px ${SANS}`;
          ctx.fillText(ax.label, txtX, top >= 14 * dpr ? top / 2 : top + 8 * dpr);
        }
        cur = isR ? cur + slot : cur - slot;
      }
    }
    ctx.restore();
    this._run("drawAxes");
    this._drawSeries(ctx);
    this._run("drawSeries");
    this._run("draw");
    this._drawCrosshair(ctx);
  }
  _drawSeries(ctx) {
    const xs = this.data?.[0], xSc = this.scales.x, { left, top, width, height } = this.bbox;
    if (!xs?.length || !(xSc?.max > xSc?.min) || width <= 0 || height <= 0) return;
    const i0 = Math.max(0, lowerBoundX(xs, xSc.min) - 1), i1 = Math.min(xs.length, lowerBoundX(xs, xSc.max) + 1);
    if (i1 <= i0) return;
    const dpr = this.dpr, dec = i1 - i0 > width * 2, xS = width / (xSc.max - xSc.min);
    ctx.save();
    ctx.beginPath();
    ctx.rect(left, top, width, height);
    ctx.clip();
    ctx.lineJoin = ctx.lineCap = "round";
    for (let si = 1; si < this.series.length; si++) {
      const s = this.series[si], ys = this.data[si], ySc = this.scales[s.scale];
      if (!s.show || !ys?.length || !(ySc?.max > ySc?.min)) continue;
      const yS = height / (ySc.max - ySc.min), lim = Math.min(i1, ys.length), iso = [];
      ctx.strokeStyle = s.stroke;
      ctx.lineWidth = Math.max(1, s.width * dpr);
      ctx.setLineDash?.(s.dash ? s.dash.map((d) => d * dpr) : []);
      ctx.beginPath();
      let inS = false, col = -1e9, cf = 0, cmn = 0, cmx = 0, clY = 0, cn = 0, sl = 0, px0 = 0, py0 = 0;
      const fl = () => {
        if (!cn) return;
        const x = col + 0.5;
        inS ? ctx.lineTo(x, cf) : (ctx.moveTo(x, cf), inS = true);
        if (cmn !== cf) ctx.lineTo(x, cmn);
        if (cmx !== cmn) ctx.lineTo(x, cmx);
        if (clY !== cmx) ctx.lineTo(x, clY);
        sl += cmn !== cmx ? 2 : 1;
        px0 = x;
        py0 = cf;
        cn = 0;
      };
      for (let i = i0; i < lim; i++) {
        const yv = ys[i], xv = xs[i];
        if (yv == null || !fin(yv) || !fin(xv)) {
          if (dec) {
            fl();
            inS = false;
          }
          if (sl === 1) iso.push([px0, py0]);
          sl = 0;
          continue;
        }
        const px = left + (xv - xSc.min) * xS, py = top + (ySc.max - yv) * yS;
        if (dec) {
          const c = Math.floor(px);
          if (c !== col) {
            fl();
            col = c;
            cf = cmn = cmx = clY = py;
            cn = 1;
          } else {
            if (py < cmn) cmn = py;
            if (py > cmx) cmx = py;
            clY = py;
            cn++;
          }
        } else {
          sl ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
          sl++;
          px0 = px;
          py0 = py;
        }
      }
      if (dec) fl();
      if (sl === 1) iso.push([px0, py0]);
      ctx.stroke();
      if (iso.length) {
        ctx.fillStyle = s.stroke;
        const r = Math.max(2, s.width * dpr * 1.4);
        for (const [px, py] of iso) {
          dot(ctx, px, py, r);
          ctx.fill();
        }
      }
    }
    ctx.restore();
  }
  _drawCrosshair(ctx) {
    if (!this._showCur) return;
    const { left: cL, top: cT, idx } = this.cursor, { left, top, width, height } = this.bbox, dpr = this.dpr, xs = this.data?.[0];
    if (cL < 0 || cL > this._cssBbox.width) return;
    const xPx = idx != null && fin(xs?.[idx]) ? this.valToPos(xs[idx], "x", true) : left + cL * dpr;
    if (!fin(xPx) || xPx < left - 1 || xPx > left + width + 1) return;
    ctx.save();
    ctx.beginPath();
    ctx.rect(left, top, width, height);
    ctx.clip();
    ctx.lineWidth = Math.max(1, Math.round(dpr));
    ctx.setLineDash?.([4 * dpr, 3 * dpr]);
    ctx.strokeStyle = "rgba(226,232,240,.48)";
    seg(ctx, Math.floor(xPx) + 0.5, top, Math.floor(xPx) + 0.5, top + height);
    if (cT >= 0 && cT <= this._cssBbox.height) {
      ctx.strokeStyle = "rgba(226,232,240,.22)";
      seg(ctx, left, Math.floor(top + cT * dpr) + 0.5, left + width, Math.floor(top + cT * dpr) + 0.5);
    }
    if (idx != null && idx < (xs?.length || 0)) {
      ctx.setLineDash?.([]);
      const r = Math.max(2.5, this._ptSz * 0.65 * dpr);
      ctx.strokeStyle = "#111419";
      for (let si = 1; si < this.series.length; si++) {
        const s = this.series[si], v = this.data?.[si]?.[idx];
        if (!s.show || v == null || !fin(v)) continue;
        const py = this.valToPos(v, s.scale, true);
        if (!fin(py) || py < top - r || py > top + height + r) continue;
        ctx.fillStyle = s.stroke;
        dot(ctx, xPx, py, r);
        ctx.fill();
        ctx.stroke();
      }
    }
    ctx.restore();
  }
  destroy() {
    this._ac.abort();
    const s = this._syncKey && syncs.get(this._syncKey);
    if (s) {
      s.delete(this);
      if (!s.size) syncs.delete(this._syncKey);
    }
    this.root?.remove?.();
    this.root = this.canvas = this.ctx = null;
  }
};

// web/js/libs/tsgraph/src/styles.js
var TSGRAPH_STYLE_ID = "tsgraph-style";
var UPLOT_CSS = "";
var refs = 0;
var TSGRAPH_CSS = `.tsg-root,.tsg-plot-area,.tsg-inspect-bar,.tsg-splitter{--tsg-fg:var(--fg,#e6edf3);--tsg-dim:var(--dim,#8b949e);--tsg-border:var(--border,#2b323d);--tsg-accent:var(--green,#4fd07f)}
.tsg-plot-area{display:flex;flex-direction:column;flex:1 1 auto;min-height:0;min-width:0;padding:4px 8px 6px;touch-action:none;overscroll-behavior:contain;overflow:hidden auto;position:relative}
.tsg-plot-area:focus-visible{outline:1px solid var(--tsg-accent);outline-offset:-1px}
.tsg-plot-area[data-graph-active]{outline:2px solid var(--tsg-accent);outline-offset:-2px}
.tsg-ch-picker{min-width:200px;display:flex;flex-direction:column;gap:4px}.tsg-ch-picker-head{display:flex;justify-content:space-between;padding-bottom:4px;border-bottom:1px solid var(--tsg-border);font-weight:600}
.tsg-ch-picker-list{display:flex;flex-direction:column;gap:2px;max-height:240px;overflow-y:auto}.tsg-ch-row{display:flex;align-items:center;gap:6px;padding:4px 6px;border-radius:3px;border:1px solid transparent;background:0 0;color:var(--tsg-fg);font:inherit;cursor:pointer;width:100%}
.tsg-ch-row:hover,.tsg-ch-row:focus-visible{background:#4fd07f1f;border-color:#4fd07f73;outline:0}.tsg-ch-row[aria-checked="false"]{opacity:.58}.tsg-ch-row-k{margin-left:auto;font:10px ui-monospace,monospace;color:var(--tsg-dim)}
.tsg-chart,.tsg-plot{width:100%;overflow:hidden;min-height:0;position:relative;touch-action:none}.tsg-plot,.tsg-canvas{height:100%}.tsg-canvas{display:block;width:100%}.tsg-over{position:absolute;touch-action:none;cursor:crosshair}
[hidden].tsg-chart,[hidden].tsg-splitter,[hidden].tsg-inspect-bar,[hidden].tsg-tooltip{display:none}
.tsg-splitter{--c:var(--tsg-border,#394252);--h:.5px;flex:0 0 12px;width:100%;position:relative;cursor:row-resize;touch-action:none;z-index:4;display:flex;align-items:center;justify-content:center;user-select:none;background:linear-gradient(to bottom,transparent calc(50% - var(--h)),var(--c) calc(50% - var(--h)),var(--c) calc(50% + var(--h)),transparent calc(50% + var(--h)))}
.tsg-splitter::before{content:'';position:absolute;inset:-6px 0}
.tsg-splitter::after{content:'';width:52px;height:4px;border-radius:99px;background:var(--tsg-dim,#8b949e);opacity:.72;transition:.12s}
.tsg-splitter:hover,.tsg-splitter.dragging{--c:var(--tsg-accent,#4fd07f);--h:1px}
.tsg-splitter:hover::after,.tsg-splitter.dragging::after{background:var(--tsg-accent,#4fd07f);width:76px;opacity:1}
@media(pointer:coarse){.tsg-splitter{flex:0 0 16px}.tsg-splitter::before{inset:-10px 0}.tsg-splitter::after{width:60px;opacity:.78}}
.tsg-inspect-bar{display:flex;align-items:center;gap:8px;flex-wrap:wrap;padding:4px 8px;border-bottom:1px solid var(--tsg-border);background:#14181ff5;color:var(--tsg-fg);font:11.5px/1.35 ui-monospace,monospace;flex:0 0 auto}
.tsg-inspect-time,.tsg-inspect-vals,.tsg-inspect-item,.tsg-tooltip{white-space:nowrap}
.tsg-inspect-time{font-weight:700;color:var(--tsg-accent)}.tsg-inspect-vals,.tsg-inspect-item{display:inline-flex;align-items:center;gap:4px 10px}.tsg-inspect-vals{flex-wrap:wrap;flex:1 1 auto}
.tsg-dot{width:8px;height:8px;border-radius:50%;flex:0 0 auto}.tsg-inspect-close{background:0 0;color:var(--tsg-dim);border:1px solid var(--tsg-border);border-radius:3px;padding:0 6px;cursor:pointer;font:inherit}
.tsg-tooltip{position:absolute;z-index:450;pointer-events:none;background:#12151af2;color:#e6edf3;border:1px solid #303846;border-radius:4px;padding:5px 8px;font:12px/1.45 ui-monospace,monospace;box-shadow:0 4px 16px #0008}`;
function acquireTsGraphStyle() {
  refs++;
  if (typeof document !== "undefined" && !document.getElementById(TSGRAPH_STYLE_ID)) document.head.appendChild(Object.assign(document.createElement("style"), { id: TSGRAPH_STYLE_ID, textContent: TSGRAPH_CSS }));
}
function releaseTsGraphStyle() {
  if ((refs = Math.max(0, refs - 1)) === 0 && typeof document !== "undefined") document.getElementById(TSGRAPH_STYLE_ID)?.remove();
}

// web/js/libs/tsgraph/src/splitter.js
var clamp = (v, lo, hi) => Math.max(lo, Math.min(v, hi));
function makeSplitter(handle, { axis = "y", shouldStart, onStart, onDrag, onEnd, onReset } = {}) {
  let id = null, sx = 0, sy = 0, moved = false, tapAt = 0, tapX = 0, tapY = 0;
  const ac = new AbortController(), opt = { signal: ac.signal };
  const setSel = (v) => {
    if (typeof document !== "undefined" && document.body?.style) document.body.style.userSelect = v;
  };
  handle.addEventListener("pointerdown", (e) => {
    if (!e.isPrimary || e.pointerType === "mouse" && e.button !== 0 || e.button > 0 || shouldStart && !shouldStart(e)) return;
    id = e.pointerId;
    sx = e.clientX;
    sy = e.clientY;
    moved = false;
    try {
      handle.setPointerCapture?.(e.pointerId);
    } catch {
    }
    handle.classList?.add("dragging");
    setSel("none");
    onStart?.();
    e.preventDefault();
  }, opt);
  if (typeof window !== "undefined") {
    window.addEventListener("pointermove", (e) => {
      if (e.pointerId !== id) return;
      const dx = e.clientX - sx, dy = e.clientY - sy;
      if (Math.abs(dx) > 4 || Math.abs(dy) > 4) moved = true;
      onDrag?.(axis === "x" ? dx : dy, { dx, dy });
      e.preventDefault();
    }, opt);
    const end = (e) => {
      if (e.pointerId !== id) return;
      id = null;
      try {
        handle.releasePointerCapture?.(e.pointerId);
      } catch {
      }
      handle.classList?.remove("dragging");
      setSel("");
      onEnd?.();
      if (!moved && e.type === "pointerup" && e.pointerType !== "mouse" && onReset) {
        const now = Date.now();
        if (now - tapAt <= 320 && Math.hypot(e.clientX - tapX, e.clientY - tapY) < 28) {
          tapAt = 0;
          onReset();
        } else {
          tapAt = now;
          tapX = e.clientX;
          tapY = e.clientY;
        }
      }
    };
    window.addEventListener("pointerup", end, opt);
    window.addEventListener("pointercancel", end, opt);
  }
  if (onReset) handle.addEventListener("dblclick", (e) => {
    e.preventDefault();
    onReset();
  }, opt);
  if (handle.style) {
    handle.style.cursor = axis === "x" ? "col-resize" : "row-resize";
    handle.style.touchAction = "none";
  }
  return { destroy() {
    if (id !== null) {
      id = null;
      setSel("");
    }
    ac.abort();
  } };
}

// web/js/libs/tsgraph/src/config.js
var WINDOW_OPTIONS = Object.freeze([1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 18e3, 28800, 43200, 86400]);
var MIN_SPAN_SECONDS = 0.05;
var MAX_SPAN_SECONDS = 86400;
var DEFAULT_PALETTE = Object.freeze(["#4fd07f", "#e0625e", "#3f95e0", "#f59e0b", "#c084fc", "#40cce8", "#f472b6", "#a3e635"]);
var fin2 = Number.isFinite;
var num = (v) => v != null && v !== "" && fin2(+v) ? +v : null;
var pos = (v, fb, lo = 0) => fin2(+v) && +v > lo ? +v : fb;
var fn = (v) => typeof v === "function" ? v : null;
var int0 = (v, fb) => Number.isInteger(v) && v >= 0 ? v : fb;
var upsert = (a, x) => a.some((i) => i.id === x.id) ? a.map((i) => i.id === x.id ? x : i) : [...a, x];
var uniq = (list, fnMap) => {
  const s = /* @__PURE__ */ new Set();
  return list.map((x, i) => {
    const n = fnMap(x, i);
    if (s.has(n.id)) n.id += `_${i}`;
    s.add(n.id);
    return n;
  });
};
function formatSpanLabel(sec) {
  const s = +sec;
  if (!fin2(s) || s <= 0) return "--";
  if (s < 1) return `${Math.round(s * 1e3)}ms`;
  const [v, u] = s < 60 ? [s, "s"] : s < 3600 ? [s / 60, "m"] : [s / 3600, "h"];
  return `${Math.abs(v - Math.round(v)) < 0.05 ? Math.round(v) : v.toFixed(1)}${u}`;
}
var WINDOW_LABELS = Object.freeze(WINDOW_OPTIONS.map(formatSpanLabel));
function nearestWindowIndex(spanSec, wins = WINDOW_OPTIONS) {
  const list = wins?.length ? wins : WINDOW_OPTIONS, ls = Math.log(Math.max(1e-6, +spanSec || list[0]));
  let best = 0, bd = Infinity;
  list.forEach((w, i) => {
    const d = Math.abs(ls - Math.log(Math.max(1e-6, w)));
    if (d < bd) {
      bd = d;
      best = i;
    }
  });
  return best;
}
function normalizeLimit(l) {
  const mode = l?.mode === "lock" || l?.mode === "manual" ? l.mode : "auto", min = num(l?.min), max = num(l?.max);
  return mode === "manual" && min !== null && max !== null && max <= min ? { mode: "auto", min: null, max: null } : { mode, min, max };
}
function normalizeAxis(a = {}, fbId, fbLbl = "") {
  const id = String(a?.id || fbId || "y"), unit = String(a?.unit ?? ""), label = String(a?.label ?? (unit || fbLbl || id));
  return {
    id,
    side: a?.side === "right" ? "right" : "left",
    label,
    unit,
    decimals: int0(a?.decimals, 3),
    autoPad: fin2(+a?.autoPad) && +a.autoPad >= 0 ? +a.autoPad : 0.08,
    color: a?.color ? String(a.color) : null,
    lockLabel: String(a?.lockLabel || `Lock ${label || id}`),
    formatValue: fn(a?.formatValue),
    limit: normalizeLimit(a?.limit),
    defaultRange: a?.defaultRange?.length === 2 ? [...a.defaultRange] : null
  };
}
function normalizePlot(p = {}, i = 0) {
  const id = String(p?.id || `plot_${i}`), label = String(p?.label ?? p?.title ?? id), sharedAxis = !!p?.sharedAxis;
  const list = p?.axes?.length && !sharedAxis ? p.axes : [{ ...p, ...p?.axes?.[0] || {}, label: p?.axes?.[0]?.label ?? p?.axisLabel ?? p?.unit ?? "" }];
  return { id, label, heightRatio: pos(p?.heightRatio, 1), minHeightPx: pos(p?.minHeightPx, 84, 47.99), collapsible: p?.collapsible !== false, sharedAxis, axes: uniq(list, (ax, j) => normalizeAxis(ax, j ? `${id}_y${j}` : id, label)), meta: p?.meta ?? null };
}
function normalizeSeries(s = {}, i = 0, pm = /* @__PURE__ */ new Map(), firstId = null) {
  const id = String(s?.id || `series_${i}`), plotId = pm.has(String(s?.plotId)) ? String(s.plotId) : firstId, plot = pm.get(plotId);
  let axisId = s?.axisId != null ? String(s.axisId) : plot?.axes[0]?.id ?? null;
  if (plot && !plot.axes.some((a) => a.id === axisId)) axisId = plot.axes[0]?.id ?? null;
  const ax = plot?.axes.find((a) => a.id === axisId), derive = fn(s?.derive), integrateFrom = s?.integrateFrom ? String(s.integrateFrom) : null;
  const colIdx = Number.isInteger(s?.colIdx) ? s.colIdx : derive || integrateFrom ? null : i;
  return {
    id,
    plotId,
    axisId,
    colIdx,
    chIdx: Number.isInteger(s?.chIdx) ? s.chIdx : colIdx,
    label: String(s?.label ?? id),
    chipLabel: String(s?.chipLabel ?? s?.label ?? id),
    color: String(s?.color || DEFAULT_PALETTE[i % DEFAULT_PALETTE.length]),
    unit: String(s?.unit ?? ax?.unit ?? ""),
    decimals: int0(s?.decimals, ax?.decimals ?? 3),
    defaultOn: s?.defaultOn !== false,
    envelope: s?.envelope !== false,
    width: pos(s?.width, 1.5),
    derive,
    deriveBounds: fn(s?.deriveBounds),
    integrateFrom,
    integrateScale: fin2(+s?.integrateScale) && +s.integrateScale ? +s.integrateScale : 1 / 3600,
    maxGapSec: pos(s?.maxGapSec, 5),
    anchorKey: s?.anchorKey ? String(s.anchorKey) : null,
    formatTooltip: fn(s?.formatTooltip),
    meta: s?.meta ?? null
  };
}
var normalizeMarker = (m = {}, i = 0) => ({
  id: String(m?.id || `marker_${i}`),
  label: String(m?.label ?? m?.id ?? `marker_${i}`),
  defaultOn: m?.defaultOn !== false,
  plotIds: m?.plotIds === "all" || Array.isArray(m?.plotIds) ? m.plotIds : "first",
  colorFor: fn(m?.colorFor) || (() => String(m?.color || "#f2f2f2")),
  selectedColor: String(m?.selectedColor || "#ffd933"),
  labelFor: fn(m?.labelFor),
  formatTooltip: fn(m?.formatTooltip),
  pickable: m?.pickable !== false
});
function normalizeConfig(c = {}) {
  const plots = uniq(c?.plots || [], normalizePlot), rawS = c?.series || [];
  if (!plots.length && rawS.length) plots.push(normalizePlot({ id: "main", label: rawS[0]?.label || "Plot", unit: rawS[0]?.unit || "" }));
  const pm = new Map(plots.map((p) => [p.id, p])), series = uniq(rawS, (s, i) => normalizeSeries(s, i, pm, plots[0]?.id ?? null));
  const tl = c?.timeline || {}, minSpanSec = pos(tl.minSpanSec, MIN_SPAN_SECONDS), maxSpanSec = pos(tl.maxSpanSec, MAX_SPAN_SECONDS, minSpanSec);
  const wins = tl.windows?.length ? tl.windows.map(Number).filter((n) => fin2(n) && n > 0).sort((a, b) => a - b) : [...WINDOW_OPTIONS];
  return {
    plots,
    series,
    markers: (c?.markers || []).map(normalizeMarker),
    timeline: {
      xMode: tl.xMode === "wallClock" || tl.xMode === "elapsed" ? tl.xMode : "relative",
      windows: wins.length ? wins : [...WINDOW_OPTIONS],
      defaultWindowSec: Math.max(minSpanSec, Math.min(maxSpanSec, pos(tl.defaultWindowSec, 10))),
      minSpanSec,
      maxSpanSec,
      liveLock: tl.liveLock !== false,
      allowUnlockOnPan: tl.allowUnlockOnPan !== false,
      persistKey: String(tl.persistKey || "")
    },
    ui: c?.ui && typeof c.ui === "object" ? { ...c.ui } : {},
    formatTooltipFooter: fn(c?.formatTooltipFooter)
  };
}
var addPlotToConfig = (c, s) => {
  const n = normalizeConfig(c);
  return { ...n, plots: upsert(n.plots, normalizePlot(s, n.plots.length)) };
};
var removePlotFromConfig = (c, id) => {
  const n = normalizeConfig(c), k = String(id);
  return { ...n, plots: n.plots.filter((p) => p.id !== k), series: n.series.filter((s) => s.plotId !== k) };
};
var addSeriesToConfig = (c, s) => {
  const n = normalizeConfig(c);
  return { ...n, series: upsert(n.series, normalizeSeries(s, n.series.length, new Map(n.plots.map((p) => [p.id, p])), n.plots[0]?.id ?? null)) };
};
var removeSeriesFromConfig = (c, id) => {
  const n = normalizeConfig(c);
  return { ...n, series: n.series.filter((s) => s.id !== String(id)) };
};

// web/js/libs/tsgraph/src/ring-core.js
var DEFAULT_MAX_CAP = 1728e3;
function ringLowerBound(n, tMin, timeOf) {
  let lo = 0, hi = n;
  while (lo < hi) {
    const mid = lo + (hi - lo >> 1);
    timeOf(mid) < tMin ? lo = mid + 1 : hi = mid;
  }
  return lo;
}
var SampleRing = class {
  constructor(columns = [{ id: "ch0", scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    const list = columns?.length ? columns.map((c, i) => typeof c === "string" ? { id: c, scale: 1 } : { ...c, id: String(c?.id || `ch${i}`), scale: c?.scale ?? 1 }) : [{ id: "ch0", scale: 1 }];
    this.channels = this.columns = list;
    this.nCh = list.length;
    this.cap = Math.max(16, cap | 0);
    this.maxCap = Math.max(this.cap, maxCap | 0);
    const def = opts?.storage || "float64";
    this.tUs = new Float64Array(this.cap);
    this.cols = list.map((c) => {
      const k = c?.storage || (def === "int32" || c?.scaleNum !== void 0 || c?.scale !== void 0 && c.scale !== 1 ? "int32" : def);
      return k === "int32" ? new Int32Array(this.cap) : k === "float32" ? new Float32Array(this.cap) : new Float64Array(this.cap);
    });
    this._int = this.cols.map((a) => a instanceof Int32Array);
    this.head = this.n = 0;
    this._byId = new Map(list.map((c, i) => [c.id.toLowerCase(), i]));
  }
  columnIndex(id) {
    return this._byId.get(String(id || "").toLowerCase()) ?? -1;
  }
  channelIndex(id) {
    return this.columnIndex(id);
  }
  pushSample(tUs, _seq, values) {
    if (this.n + 1 > this.cap && this.cap < this.maxCap) this.grow(Math.min(this.maxCap, this.cap * 2));
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = tUs;
    for (let c = 0; c < this.nCh; c++) {
      const r = values?.[c] ?? 0;
      this.cols[c][idx] = this._int[c] ? r | 0 : +r;
    }
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }
  pushRow(tUs, row, meta = null) {
    if (Array.isArray(row) || ArrayBuffer.isView(row)) return this.pushSample(tUs, meta?.seq ?? 0, row);
    const arr = new Float64Array(this.nCh);
    if (row && typeof row === "object") for (let c = 0; c < this.nCh; c++) {
      const ch = this.channels[c], v = row[ch.id];
      arr[c] = v === void 0 ? NaN : this._int[c] && ch.scale && ch.scale !== 1 ? Math.round(v / ch.scale) : +v;
    }
    this.pushSample(tUs, meta?.seq ?? 0, arr);
  }
  clear() {
    this.head = this.n = 0;
  }
  grow(newCap) {
    if (newCap <= this.cap) return;
    const cp = (src) => {
      const d = new src.constructor(newCap);
      for (let i = 0; i < this.n; i++) d[i] = src[this.at(i)];
      return d;
    };
    this.tUs = cp(this.tUs);
    this.cols = this.cols.map(cp);
    this.head = 0;
    this.cap = newCap;
  }
  at(i) {
    return (this.head + i) % this.cap;
  }
  timeAt(i) {
    return this.tUs[this.at(i)];
  }
  lowerBound(tMin) {
    return ringLowerBound(this.n, tMin, (i) => this.timeAt(i));
  }
  valueAt(c, p) {
    const ch = this.channels[c];
    return !ch ? 0 : (ch.scale ?? 1) === 1 ? this.cols[c][p] : this.cols[c][p] * ch.scale;
  }
  latestPhysIdx() {
    return this.n > 0 ? this.at(this.n - 1) : -1;
  }
};

// web/js/libs/tsgraph/src/ring.js
var SampleRing2 = class extends SampleRing {
  constructor(columns = [{ id: "ch0", scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    super(columns, cap, maxCap, opts);
    this.seq = new Uint32Array(this.cap);
    this.energyNwh = new Float64Array(this.cap);
    this.chargeNah = new Float64Array(this.cap);
    this._vbusIdx = this._byId.get("vbus") ?? this._byId.get("v") ?? this.channels.findIndex((c) => c.axis === 0);
    this._ibusIdx = this._byId.get("ibus") ?? this._byId.get("i") ?? this._byId.get("curr") ?? this.channels.findIndex((c) => c.axis === 1);
  }
  get vbusIdx() {
    return this._vbusIdx;
  }
  get ibusIdx() {
    return this._ibusIdx;
  }
  _ensureRoom(extra = 1) {
    const need = this.n + extra;
    if (need <= this.cap || this.cap >= this.maxCap) return;
    let next = this.cap;
    while (next < need && next < this.maxCap) next = Math.min(this.maxCap, next * 2);
    if (next > this.cap) this.grow(next);
  }
  pushSample(tUs, seq, values, energyNwh = 0, chargeNah = 0) {
    this._ensureRoom(1);
    const idx = (this.head + this.n) % this.cap;
    this.seq[idx] = seq >>> 0;
    this.energyNwh[idx] = energyNwh;
    this.chargeNah[idx] = chargeNah;
    super.pushSample(tUs, seq, values);
  }
  pushRow(tUs, row, meta = null) {
    if (Array.isArray(row) || ArrayBuffer.isView(row)) return this.pushSample(tUs, meta?.seq ?? 0, row, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
    const arr = new Float64Array(this.nCh);
    if (row && typeof row === "object") for (let c = 0; c < this.nCh; c++) {
      const ch = this.channels[c], v = row[ch.id];
      arr[c] = v === void 0 ? NaN : this._int[c] && ch.scale && ch.scale !== 1 ? Math.round(v / ch.scale) : +v;
    }
    this.pushSample(tUs, meta?.seq ?? 0, arr, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
  }
  dropOldest(count) {
    const k = Math.max(0, Math.min(this.n, count | 0));
    if (k) {
      this.head = (this.head + k) % this.cap;
      this.n -= k;
    }
    return k;
  }
  bytesPerSample() {
    return 28 + this.cols.reduce((s, c) => s + c.BYTES_PER_ELEMENT, 0);
  }
  byteSize() {
    return this.cap * this.bytesPerSample();
  }
  grow(newCap) {
    if (newCap <= this.cap) return;
    const cp = (src) => {
      const d = new src.constructor(newCap);
      for (let i = 0; i < this.n; i++) d[i] = src[this.at(i)];
      return d;
    };
    this.seq = cp(this.seq);
    this.energyNwh = cp(this.energyNwh);
    this.chargeNah = cp(this.chargeNah);
    super.grow(newCap);
  }
  valueAt(c, p) {
    if (c === -1) return this._vbusIdx < 0 || this._ibusIdx < 0 ? NaN : super.valueAt(this._vbusIdx, p) * super.valueAt(this._ibusIdx, p);
    return super.valueAt(c, p);
  }
  mergeSortedBatch(samples) {
    if (!samples?.length) return 0;
    if (this.n === 0 || samples[0].tUs > this.timeAt(this.n - 1)) {
      this._ensureRoom(samples.length);
      for (const s of samples) this.pushSample(s.tUs, s.seq ?? 0, s.values, s.energyNwh ?? 0, s.chargeNah ?? 0);
      return samples.length;
    }
    const newCap = Math.max(this.cap, Math.min(this.maxCap, this.n + samples.length));
    const nT = new Float64Array(newCap), nSeq = new Uint32Array(newCap), nE = new Float64Array(newCap), nQ = new Float64Array(newCap);
    const nCols = this.cols.map((a2) => new a2.constructor(newCap));
    let a = 0, b = 0, out = 0, added = 0, lastT = -Infinity;
    const put = (t, seq, e, q, getV, ow, isNew) => {
      if (t === lastT && out > 0) {
        if (ow) for (let c = 0; c < this.nCh; c++) nCols[c][out - 1] = getV(c);
        return;
      }
      nT[out] = t;
      nSeq[out] = seq >>> 0;
      nE[out] = e;
      nQ[out] = q;
      for (let c = 0; c < this.nCh; c++) nCols[c][out] = getV(c);
      lastT = t;
      out++;
      if (isNew) added++;
    };
    while ((a < this.n || b < samples.length) && out < newCap) {
      const ta = a < this.n ? this.timeAt(a) : Infinity, tb = b < samples.length ? samples[b].tUs : Infinity;
      if (ta < tb) {
        const p = this.at(a++);
        put(this.tUs[p], this.seq[p], this.energyNwh[p], this.chargeNah[p], (c) => this.cols[c][p], false, false);
      } else {
        const s = samples[b++], isNew = tb < ta;
        if (!isNew) a++;
        put(s.tUs, s.seq ?? 0, s.energyNwh ?? 0, s.chargeNah ?? 0, (c) => {
          const r = s.values?.[c] ?? 0;
          return this._int[c] ? r | 0 : +r;
        }, !!s.values, isNew);
      }
    }
    this.cap = newCap;
    this.tUs = nT;
    this.seq = nSeq;
    this.energyNwh = nE;
    this.chargeNah = nQ;
    this.cols = nCols;
    this.head = 0;
    this.n = out;
    return added;
  }
};

// web/js/libs/tsgraph/src/datasource-lite.js
var fin3 = Number.isFinite;
function buildLiteSeries({ a, b, t0Us, ring, chunks, seriesSpecs: specs = [], nCh, anchors }) {
  const r = ring?.n ? ring : null, c0 = !r && chunks?.[0]?.t?.length ? chunks[0] : null;
  const cols = /* @__PURE__ */ new Set(), nCols = nCh ?? r?.nCh ?? (c0?.nCh || specs.length || 1);
  for (const s of specs) {
    const k = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx;
    if (k >= 0) cols.add(k);
    if (s.derive) for (let c = 0; c < nCols; c++) cols.add(c);
  }
  const ysMap = /* @__PURE__ */ new Map(), ysById = /* @__PURE__ */ new Map(), loById = /* @__PURE__ */ new Map(), hiById = /* @__PURE__ */ new Map(), empty = /* @__PURE__ */ new Map();
  let xs = new Float64Array(0);
  const srcN = r ? r.n : c0 ? c0.n || c0.t.length : 0;
  if (srcN) {
    const getT = r ? (i) => r.timeAt(i) : (i) => c0.t[i], dc = c0 && (c0.v || c0.mean);
    const getV = r ? (i, c) => r.valueAt(c, r.at(i)) : (i, c) => dc?.[c]?.[i] ?? NaN;
    const lb = (t) => r ? r.lowerBound(t) : ringLowerBound(srcN, t, getT);
    const s0 = Math.max(0, lb(a) - 1), s1 = Math.min(srcN, lb(b + 1) + 1), n = Math.max(0, s1 - s0);
    xs = new Float64Array(n);
    for (const c of cols) ysMap.set(c, new Float64Array(n));
    for (let i = 0; i < n; i++) {
      xs[i] = (getT(s0 + i) - t0Us) * 1e-6;
      for (const c of cols) ysMap.get(c)[i] = getV(s0 + i, c);
    }
  }
  const reg = (id, y) => {
    let lo = Infinity, hi = -Infinity;
    for (const v of y) if (fin3(v)) {
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
    ysById.set(id, y);
    loById.set(id, lo);
    hiById.set(id, hi);
  };
  const p = { tSec: 0, _i: 0, get: (k) => (typeof k === "number" ? ysMap.get(k) : ysById.get(k))?.[p._i] ?? NaN };
  p.getMin = p.getMax = p.get;
  for (const s of specs) {
    const k = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx;
    if (!s.derive && !s.integrateFrom && ysMap.has(k)) reg(s.id, ysMap.get(k));
  }
  for (const s of specs) {
    if (s.derive) {
      const y = new Float64Array(xs.length);
      for (let i = 0; i < xs.length; i++) {
        p._i = i;
        p.tSec = xs[i];
        const v = +s.derive(p, i, { ysMap, t0Us });
        y[i] = fin3(v) ? v : NaN;
      }
      reg(s.id, y);
    } else if (s.integrateFrom && ysById.has(s.integrateFrom)) {
      const src = ysById.get(s.integrateFrom), y = new Float64Array(xs.length), mg = s.maxGapSec || 5, sc = s.integrateScale ?? 1 / 3600;
      let acc = 0, px = NaN, py = NaN, lf = -1;
      for (let i = 0; i < xs.length; i++) {
        const xv = xs[i], yv = src[i];
        if (!fin3(xv) || !fin3(yv)) {
          y[i] = px = py = NaN;
          continue;
        }
        if (fin3(px) && xv > px && xv - px <= mg) acc += 0.5 * (py + yv) * (xv - px) * sc;
        y[i] = acc;
        px = xv;
        py = yv;
        lf = i;
      }
      const av = s.anchorKey ? anchors?.[s.anchorKey] : null, off = fin3(av) && lf >= 0 ? av - y[lf] : 0;
      if (off) {
        for (let i = 0; i < xs.length; i++) if (fin3(y[i])) y[i] += off;
      }
      reg(s.id, y);
    }
  }
  return { xs, ysMap, ysById, yMinById: empty, yMaxById: empty, loById, hiById };
}
var LiteSource = class {
  constructor(id, kind, markers) {
    this.id = id;
    this.kind = kind;
    this._ls = /* @__PURE__ */ new Set();
    this._m = new Map(Object.entries(markers || {}));
  }
  _emit(i) {
    for (const cb of [...this._ls]) try {
      cb(i);
    } catch {
    }
  }
  onUpdate(cb) {
    if (typeof cb !== "function") return () => {
    };
    this._ls.add(cb);
    return () => this._ls.delete(cb);
  }
  getMarkers(id) {
    return this._m.get(id) || [];
  }
};
var LiveRingDataSource = class extends LiteSource {
  constructor({ id = "live", columns = [{ id: "ch0", scale: 1 }], cap = 8192, maxCap = 1728e3, ring = null, t0Us = 0, markers = null } = {}) {
    super(id, "live", markers);
    this.ring = ring || new SampleRing(columns, cap, maxCap);
    this.t0Us = t0Us;
  }
  push(tUs, vals, meta = null) {
    this.pushBatch([{ tUs, values: vals, ...meta }]);
  }
  pushBatch(list) {
    if (!list?.length) return;
    if (!this.t0Us && fin3(list[0].tUs)) this.t0Us = list[0].tUs;
    for (const s of list) this.ring.pushRow(s.tUs, s.values, s);
    this._emit({ reason: "samples" });
  }
  addMarker(id, ev) {
    (this._m.get(id) || this._m.set(id, []).get(id)).push(ev);
    this._emit({ reason: "markers", markerId: id });
  }
  clear() {
    this.ring.clear();
    this.t0Us = 0;
    this._emit({ reason: "clear" });
  }
  getLiveRing() {
    return this.ring;
  }
  getT0Us() {
    return this.t0Us || (this.ring.n ? this.ring.timeAt(0) : 0);
  }
  getBounds() {
    return this.ring.n ? { startUs: this.ring.timeAt(0), endUs: this.ring.timeAt(this.ring.n - 1) } : { startUs: this.t0Us, endUs: this.t0Us };
  }
  getCoverageBands(a, b) {
    const st = this.ring.n ? this.ring.timeAt(0) : 0, t0 = this.getT0Us();
    return this.ring.n && a < st && st > t0 && Math.min(b, st) > Math.max(a, t0) ? [{ from: Math.max(a, t0), to: Math.min(b, st), kind: "nodata" }] : [];
  }
};
var MemoryDataSource = class extends LiteSource {
  constructor({ id = "memory", tUs, columns, schema = null, t0Us = null, markers = null } = {}) {
    super(id, "offline", markers);
    const ts = Float64Array.from(tUs || []), cols = (columns || []).map((c) => ArrayBuffer.isView(c) ? c : Float32Array.from(c));
    this.n = ts.length;
    this.nCh = cols.length;
    this.schema = schema || cols.map((_, i) => ({ id: `ch${i}`, label: `Ch ${i + 1}`, unit: "", colIdx: i }));
    this.t0Us = t0Us ?? (ts[0] || 0);
    this.startUs = ts[0] ?? this.t0Us;
    this.endUs = ts[this.n - 1] ?? this.t0Us;
    this._c = this.n && cols.length ? { tier: "raw", nCh: cols.length, bucketUs: 0, t0Us: this.t0Us, n: this.n, t: ts, v: cols, from: ts[0], to: ts[this.n - 1] + 1 } : null;
  }
  getT0Us() {
    return this.t0Us;
  }
  getBounds() {
    return { startUs: this.startUs, endUs: this.endUs };
  }
  getChunks() {
    return { chunks: this._c ? [this._c] : [], fallbackChunks: [], liveIsThrottled: false, tier: "raw" };
  }
};
MemoryDataSource.fromArrays = (o) => new MemoryDataSource(o);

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
function isCoarsePointerDevice2() {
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
function defaultRamLimitBytes(isMobile = isCoarsePointerDevice2()) {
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
function clamp2(v, lo, hi) {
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
      const cl2 = cps[cps.length - 1];
      for (let k = cl2.idx + 1; k <= segEnd; k++) {
        out[k] = cl2.wh + (raw[k] - raw[cl2.idx]);
      }
      runAcc = out[segEnd];
    } else if (cps.length >= 1) {
      const cl2 = cps[cps.length - 1];
      const off = cl2.wh - raw[cl2.idx];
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
  const nBuckets = clamp2(Math.floor(o.plotPx || 600), 64, 4e3);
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
                const p22 = vLo * iHi;
                const p3 = vHi * iLo;
                const p4 = vHi * iHi;
                updateMinMax(ch, k, Math.min(mp, p1, p22, p3, p4), Math.max(mp, p1, p22, p3, p4));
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
    onCancel(fn2) {
      if (typeof fn2 !== "function") return () => {
      };
      if (sig.cancelled) {
        try {
          fn2();
        } catch {
        }
        return () => {
        };
      }
      listeners.push(fn2);
      return () => {
        const idx = listeners.indexOf(fn2);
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
      for (const fn2 of fns) {
        try {
          fn2();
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

// web/js/libs/tsgraph/src/chart-lite.js
var BANDS = {
  loading: ["rgba(239,68,68,.12)", "rgba(250,204,21,.35)", "#fef08a", "loading\u2026"],
  refining: ["rgba(56,189,248,.06)", "rgba(56,189,248,.2)", "#bae6fd", "refining\u2026"],
  nodata: ["rgba(148,163,184,.07)", "rgba(148,163,184,.28)", "#cbd5e1", "no data"]
};
var fin4 = Number.isFinite;
var limKey = (p, a, m) => m ? `${p}:${a}` : p;
var el = (t, p) => Object.assign(document.createElement(t), p);
var clip = (u, fn2) => {
  const { ctx, bbox: b } = u;
  if (!ctx || b.width <= 0 || b.height <= 0) return;
  ctx.save();
  ctx.beginPath();
  ctx.rect(b.left, b.top, b.width, b.height);
  ctx.clip();
  fn2(ctx, b, u.dpr || 1);
  ctx.restore();
};
var stRef = () => typeof localStorage !== "undefined" ? localStorage : null;
var withGaps = (ys) => ys.some?.(Number.isNaN) ? Array.from(ys, (v) => Number.isNaN(v) ? null : v) : ys;
function formatSeriesValue(s, val, mn = NaN, mx = NaN) {
  if (s?.formatTooltip) return s.formatTooltip(val, mn, mx, s);
  if (!fin4(val)) return "--";
  const d = Number.isInteger(s?.decimals) ? s.decimals : 3, rd = Math.min(3, d);
  return `${val.toFixed(d)}${s?.unit ? ` ${s.unit}` : ""}${fin4(mn) && fin4(mx) && Math.abs(mx - mn) > 1e-6 ? ` (${mn.toFixed(rd)}\u2013${mx.toFixed(rd)})` : ""}`;
}
var classifyTouchGesture = (dx, dy, ptrs = 1, { thresholdPx = 6, canScrollY = false } = {}) => ptrs >= 2 ? "pinch" : Math.hypot(dx, dy) < thresholdPx ? "undecided" : canScrollY && Math.abs(dy) > Math.abs(dx) * 1.25 ? "scroll" : "pan";
function computePinchRange({ xMin, xMax, live = false, prevMidFrac = 0.5, curMidFrac = 0.5, prevDist = 0, curDist = 0, minSpan = MIN_SPAN_SECONDS, maxSpan = MAX_SPAN_SECONDS }) {
  if (!(prevDist >= 8 && curDist >= 8)) return null;
  const cur = Math.max(minSpan, +xMax - +xMin), next = clamp(cur * (prevDist / curDist), minSpan, maxSpan);
  const nx = live ? xMax - next : xMin + prevMidFrac * cur - curMidFrac * next;
  return { xMin: nx, xMax: live ? xMax : nx + next, spanSeconds: next, live: !!live };
}
function resolveAxisYRange(limit, lo, hi, cur = [0, 1], pad = 0.08) {
  const auto = fin4(lo) && fin4(hi) ? ((d) => [lo - d, hi + d])((hi - lo) * pad || Math.abs(lo) * 0.05 || 0.1) : cur?.length === 2 ? [...cur] : [0, 1];
  if (!limit || limit.mode === "auto") return auto;
  if (limit.mode === "lock") return fin4(limit.min) && fin4(limit.max) && limit.max > limit.min ? [limit.min, limit.max] : cur?.length === 2 ? [...cur] : auto;
  const hMn = limit.min != null && fin4(limit.min), hMx = limit.max != null && fin4(limit.max);
  if (hMn && hMx && limit.max > limit.min) return [limit.min, limit.max];
  if (hMn) return [limit.min, auto[1] > limit.min ? auto[1] : limit.min + (Math.abs(limit.min) * 0.1 || 1)];
  if (hMx) return [auto[0] < limit.max ? auto[0] : limit.max - (Math.abs(limit.max) * 0.1 || 1), limit.max];
  return auto;
}
function detectOffscreenClipping(xs, ys, yMin, yMax, { envMin = null, envMax = null } = {}) {
  if (!xs?.length || !ys?.length || !fin4(yMin) || !fin4(yMax)) return { over: null, under: null };
  const ov = { e: -Infinity, x: 0, n: 0, on: 0, s: [] }, un = { e: Infinity, x: 0, n: 0, on: 0, s: [] };
  const hit = (st, v, x, b) => {
    st.n++;
    if (b) {
      st.e = v;
      st.x = x;
    }
    st.on ? st.s[st.s.length - 1][1] = x : (st.s.push([x, x]), st.on = 1);
  };
  for (let i = 0, n = Math.min(xs.length, ys.length); i < n; i++) {
    const v = ys[i], x = xs[i];
    if (v == null || !fin4(v) || !fin4(x)) {
      ov.on = un.on = 0;
      continue;
    }
    const hi = envMax && fin4(envMax[i]) ? Math.max(v, envMax[i]) : v, lo = envMin && fin4(envMin[i]) ? Math.min(v, envMin[i]) : v;
    hi > yMax ? hit(ov, hi, x, hi > ov.e) : ov.on = 0;
    lo < yMin ? hit(un, lo, x, lo < un.e) : un.on = 0;
  }
  return { over: ov.n ? { peak: ov.e, peakX: ov.x, spans: ov.s } : null, under: un.n ? { trough: un.e, troughX: un.x, spans: un.s } : null };
}
var persistPlotRatios = (k, r, st = stRef()) => {
  try {
    if (!k || !st || !r || typeof r !== "object") return false;
    st.setItem(`tsgraph.ratios.${k}`, JSON.stringify(r));
    return true;
  } catch {
    return false;
  }
};
var loadPlotRatios = (k, st = stRef()) => {
  try {
    const p = k && st && JSON.parse(st.getItem(`tsgraph.ratios.${k}`) || "null");
    return p && typeof p === "object" ? p : null;
  } catch {
    return null;
  }
};
var LockStepChartGroup = class {
  constructor(plotAreaEl, opts = {}) {
    this._plotArea = plotAreaEl;
    this._inspectBarEl = opts.inspectBarEl || null;
    this._seriesBuilder = typeof opts.seriesBuilder === "function" ? opts.seriesBuilder : null;
    for (const k of ["onMarkerPick", "onLiveChange", "onViewChange", "onWindowChange", "onRatiosChange", "onInspectChange"]) this[k] = opts[k] || null;
    this.config = normalizeConfig(opts.config || {});
    this.dataSource = opts.dataSource || null;
    this.dirty = true;
    this.live = this.config.timeline.liveLock;
    this.windowSeconds = this.config.timeline.defaultWindowSec;
    this.lastView = null;
    this._visS = /* @__PURE__ */ new Map();
    this._visM = /* @__PURE__ */ new Map();
    this._selM = /* @__PURE__ */ new Map();
    this._yLim = /* @__PURE__ */ new Map();
    this._ratios = /* @__PURE__ */ new Map();
    this._hooks = { drawClear: [], drawAxes: [], drawSeries: [], draw: [] };
    this._subplots = [];
    this._splitters = [];
    this._bands = [];
    this._lastSeries = this._lastPtr = this._pinned = this._ro = null;
    this._t0Us = this._tNow = this._xMin = this._vA = this._vB = this._lastMs = 0;
    this._xMax = this.windowSeconds;
    this._sync = { key: `tsg-${Math.random().toString(36).slice(2)}` };
    this._tip = typeof document !== "undefined" ? document.body?.appendChild?.(el("div", { className: "tsg-tooltip", hidden: true })) : null;
    this._gapAc = new AbortController();
    if (plotAreaEl) {
      this._wireInteraction(plotAreaEl, this._gapAc.signal);
      if (typeof ResizeObserver === "function") (this._ro = new ResizeObserver(() => this._subplots.length && this.resize())).observe(plotAreaEl);
    }
    this._applyConfig(this.config, { force: true });
  }
  get subplots() {
    return this._subplots;
  }
  get xMin() {
    return this._xMin;
  }
  get xMax() {
    return this._xMax;
  }
  get liveLock() {
    return this.live;
  }
  addDrawHook(st, fn2) {
    if (!this._hooks[st] || typeof fn2 !== "function") return () => {
    };
    this._hooks[st].push(fn2);
    const offs = this._subplots.map((sub) => sub.chart.addHook(st, (u) => fn2(u, sub)));
    this.dirty = true;
    return () => {
      const i = this._hooks[st].indexOf(fn2);
      if (i >= 0) this._hooks[st].splice(i, 1);
      offs.forEach((o) => o());
      this.dirty = true;
    };
  }
  setDataSource(ds) {
    this.dataSource = ds || null;
    this.dirty = true;
  }
  setConfig(raw, { force = false } = {}) {
    const chg = this._applyConfig(normalizeConfig(raw || {}), { force });
    this.dirty = true;
    if (chg) {
      this._applyXScales();
      if (this.dataSource && this._subplots.length) this.update({ force: true });
    }
    return chg;
  }
  _applyConfig(next, { force = false } = {}) {
    const sig = JSON.stringify([next.plots.map((p) => [p.id, p.label, p.sharedAxis, p.axes.map((a) => [a.id, a.side, a.label, a.unit, a.color])]), next.series.map((s) => [s.id, s.plotId, s.axisId, s.color, s.width, s.unit])]);
    this.config = next;
    for (const s of next.series) if (!this._visS.has(s.id)) this._visS.set(s.id, s.defaultOn);
    for (const m of next.markers) if (!this._visM.has(m.id)) this._visM.set(m.id, m.defaultOn);
    const saved = next.timeline.persistKey ? loadPlotRatios(next.timeline.persistKey) : null;
    for (const p of next.plots) {
      if (!this._ratios.has(p.id)) this._ratios.set(p.id, +saved?.[p.id] > 0 ? +saved[p.id] : p.heightRatio);
      for (const ax of p.axes) {
        const key = limKey(p.id, ax.id, p.axes.length > 1);
        if (!this._yLim.has(key)) {
          const carry = this._yLim.get(ax.id) || [...this._yLim].find(([k]) => k.endsWith(`:${ax.id}`))?.[1] || (ax.limit?.mode !== "auto" ? ax.limit : null);
          if (carry) this._yLim.set(key, { ...carry });
        }
      }
    }
    if (!force && sig === this._sig && this._subplots.length === next.plots.length) return false;
    this._sig = sig;
    this._rebuildSubplots();
    return true;
  }
  addPlot(s) {
    this.setConfig(addPlotToConfig(this.config, s), { force: true });
  }
  removePlot(id) {
    this._ratios.delete(String(id));
    this.setConfig(removePlotFromConfig(this.config, id), { force: true });
  }
  addSeries(s) {
    this.setConfig(addSeriesToConfig(this.config, s), { force: true });
  }
  removeSeries(id) {
    this._visS.delete(String(id));
    this.setConfig(removeSeriesFromConfig(this.config, id), { force: true });
  }
  isSeriesVisible(id) {
    return this._visS.has(id) ? !!this._visS.get(id) : this.config.series.find((c) => c.id === id)?.defaultOn ?? true;
  }
  setSeriesVisible(id, v) {
    this._visS.set(id, !!v);
    this.dirty = true;
    for (const s of this._subplots) {
      const i = s.series.findIndex((x) => x.id === id);
      if (i >= 0) s.chart.setSeries(i + 1, { show: !!v });
    }
    this._syncHidden();
    this.resize();
  }
  isMarkerVisible(id) {
    return this._visM.has(id) ? !!this._visM.get(id) : !!this.config.markers.find((x) => x.id === id)?.defaultOn;
  }
  setMarkerVisible(id, v) {
    this._visM.set(id, !!v);
    this.dirty = true;
  }
  setMarkerSelection(id, idx) {
    idx == null || idx < 0 ? this._selM.delete(id) : this._selM.set(id, idx);
    this.dirty = true;
  }
  getPlotRatios() {
    return Object.fromEntries(this._subplots.map((s) => [s.plot.id, +s.grow.toFixed(4)]));
  }
  setPlotRatios(ratios, { persist = true } = {}) {
    if (!ratios) return;
    this._subplots.forEach((s, i) => {
      const v = +(Array.isArray(ratios) ? ratios[i] : ratios[s.plot.id]);
      if (fin4(v) && v > 0) {
        s.grow = v;
        this._ratios.set(s.plot.id, v);
        if (s.el?.style) s.el.style.flex = `${v} 1 0`;
      }
    });
    if (persist && this.config.timeline.persistKey) persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
    this.onRatiosChange?.(this.getPlotRatios());
    this.resize();
  }
  resetPlotRatios() {
    this.setPlotRatios(Object.fromEntries(this._subplots.map((s) => [s.plot.id, s.plot.heightRatio || 1])));
  }
  _resolveAxis(key) {
    for (const sub of this._subplots) for (const ax of sub.axes) {
      if (key === ax.limitKey || sub.axes.length === 1 && key === sub.plot.id || key === ax.spec.id) return { key: ax.limitKey, ax };
    }
    return { key, ax: null };
  }
  getAxisLimit(k) {
    const { key, ax } = this._resolveAxis(k), l = this._yLim.get(key) || this._yLim.get(k) || ax && this._yLim.get(ax.spec.id);
    return l ? { ...l } : { mode: "auto", min: null, max: null };
  }
  setAxisLimit(k, spec) {
    if (!k) return false;
    const { key, ax } = this._resolveAxis(k), alt = ax?.spec?.id, pn = (v) => v != null && v !== "" && fin4(+v) ? +v : null;
    const clr = () => {
      this._yLim.delete(key);
      this._yLim.delete(k);
      if (alt) {
        for (const x of [...this._yLim.keys()]) if (x === alt || x.endsWith(`:${alt}`)) this._yLim.delete(x);
      }
      return this.dirty = true;
    };
    const save = (v) => {
      this._yLim.set(key, v);
      if (alt && alt !== key) this._yLim.set(alt, { ...v });
      return this.dirty = true;
    };
    if (!spec || spec.mode === "auto") return clr();
    if (spec.mode === "lock") return save({ mode: "lock", min: pn(spec.min) ?? ax?.yRange?.[0] ?? null, max: pn(spec.max) ?? ax?.yRange?.[1] ?? null });
    const min = pn(spec.min), max = pn(spec.max);
    return min === null && max === null ? clr() : min !== null && max !== null && max <= min ? false : save({ mode: "manual", min, max });
  }
  setAxisLock(k, locked) {
    return this.setAxisLimit(k, locked ? { mode: "lock" } : { mode: "auto" });
  }
  resetAllAxisLimits() {
    this._yLim.clear();
    this.dirty = true;
  }
  hasCustomLimits() {
    return [...this._yLim.values()].some((l) => l?.mode !== "auto");
  }
  isAxisLocked(k) {
    return this.getAxisLimit(k).mode !== "auto";
  }
  setLiveLock(live) {
    const next = !!live;
    this.dirty = true;
    if (!next && this.live && this._subplots.length) {
      const s = this._subplots[0].chart.scales.x;
      if (fin4(s.min) && fin4(s.max)) {
        this._xMin = s.min;
        this._xMax = s.max;
      }
    }
    if (this.live !== next) {
      this.live = next;
      this.onLiveChange?.(next);
    }
    if (!this.live) this._notifyViewChange();
  }
  setLive(live) {
    this.setLiveLock(live);
  }
  setWindowSeconds(s) {
    const c = clamp(+s || 10, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    this.windowSeconds = c;
    if (fin4(this._xMax)) {
      this._xMin = this._xMax - c;
      this._applyXScales();
      this._notifyViewChange();
    }
    this.onWindowChange?.(c);
  }
  setViewRange(xMin, xMax) {
    if (!(xMax > xMin) || !fin4(xMin) || !fin4(xMax)) return;
    const sp = clamp(xMax - xMin, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this._xMin = xMin;
    this._xMax = xMin + sp;
    this.windowSeconds = sp;
    this._applyXScales();
    this.onWindowChange?.(sp);
    this._notifyViewChange();
  }
  showWholeRange(s) {
    this.setViewRange(0, s > 0 ? s : 1);
  }
  _teardownSubplots() {
    this._splitters.forEach((sp) => sp.destroy());
    this._splitters = [];
    this._subplots.forEach((s) => {
      try {
        s.chart?.destroy();
      } catch {
      }
    });
    this._subplots = [];
    this._plotArea?.replaceChildren?.();
  }
  _rebuildSubplots() {
    this._teardownSubplots();
    if (!this._plotArea || !this.config.plots.length) return;
    this.config.plots.forEach((plot, idx) => {
      if (idx) {
        const h = el("div", { className: "tsg-splitter", title: "Drag to resize plots (double-click to reset)" });
        h.dataset.splitter = String(idx - 1);
        this._plotArea.appendChild(h);
        let pair = null, t0 = 0, b0 = 0;
        this._splitters.push(makeSplitter(h, {
          onStart: () => {
            pair = this._adj(idx - 1);
            if (pair) {
              t0 = pair.top.el.clientHeight || 150;
              b0 = pair.bot.el.clientHeight || 150;
            }
          },
          onDrag: (dy) => {
            if (!pair) return;
            const mT = pair.top.plot.minHeightPx || 84, mB = pair.bot.plot.minHeightPx || 84, tot = t0 + b0;
            if (tot <= mT + mB) return;
            const nt = clamp(t0 + dy, mT, tot - mB);
            [[pair.top, nt], [pair.bot, tot - nt]].forEach(([s, v]) => {
              s.grow = v;
              this._ratios.set(s.plot.id, v);
              s.el.style.flex = `${v} 1 0`;
            });
            this.resize();
          },
          onEnd: () => {
            if (this.config.timeline.persistKey) persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
            this.onRatiosChange?.(this.getPlotRatios());
            this.resize();
          },
          onReset: () => this.resetPlotRatios()
        }));
      }
      const box = el("div", { className: "tsg-chart" }), ratio = this._ratios.get(plot.id) || plot.heightRatio || 1;
      box.dataset.plot = plot.id;
      Object.assign(box.style, { flex: `${ratio} 1 0`, minHeight: `${plot.minHeightPx || 84}px` });
      this._plotArea.appendChild(box);
      const pSeries = this.config.series.filter((s) => s.plotId === plot.id);
      const axes = plot.axes.map((ax, ai) => ({ spec: ax, scaleKey: ai ? `y_${ax.id}` : "y", limitKey: limKey(plot.id, ax.id, plot.axes.length > 1), yRange: ax.defaultRange ? [...ax.defaultRange] : [0, 1] }));
      const sub = { plot, el: box, chart: null, series: pSeries, axes, envelopes: [], offscreen: [], grow: ratio };
      const scales = { x: { min: this._xMin, max: this._xMax } }, cAxes = [{}];
      axes.forEach((ax, ai) => {
        scales[ax.scaleKey] = { min: ax.yRange[0], max: ax.yRange[1] };
        cAxes.push({
          scale: ax.scaleKey,
          side: ax.spec.side === "right" ? 1 : 3,
          stroke: ax.spec.color || (axes.length > 1 ? pSeries.find((s) => s.axisId === ax.spec.id)?.color : null),
          label: ax.spec.label || ax.spec.unit || "",
          grid: !ai,
          values: ax.spec.formatValue ? (_u, vs) => vs.map((v) => ax.spec.formatValue(v)) : null
        });
      });
      const hk = (st, base = []) => [...base, ...this._hooks[st].map((fn2) => (u) => fn2(u, sub))];
      sub.chart = new CanvasPlot({
        width: box.clientWidth || 600,
        height: Math.max(64, box.clientHeight || 180),
        title: plot.label,
        xMode: this.config.timeline.xMode,
        getT0Us: () => this._t0Us,
        scales,
        axes: cAxes,
        series: [{}, ...pSeries.map((s) => ({ label: s.label, scale: (plot.sharedAxis ? axes[0] : axes.find((a) => a.spec.id === s.axisId) || axes[0])?.scaleKey || "y", stroke: s.color, width: s.width || 1.5, show: this.isSeriesVisible(s.id) }))],
        cursor: { sync: this._sync },
        hooks: { setCursor: [(u) => this._onSetCursor(u)], drawClear: hk("drawClear", [(u) => this._drawBands(u)]), drawAxes: hk("drawAxes", [(u) => this._drawEnvelopes(u, sub)]), drawSeries: hk("drawSeries"), draw: hk("draw", [(u) => {
          this._drawMarkers(u, sub, idx);
          this._drawOffscreen(u, sub);
        }]) }
      }, [[], ...pSeries.map(() => [])], box);
      this._subplots.push(sub);
    });
    this._syncHidden();
    this.resize();
  }
  _adj(hi) {
    let top = null, bot = null;
    for (let i = hi; i >= 0 && !top; i--) if (!this._subplots[i]?.el.hidden) top = this._subplots[i];
    for (let i = hi + 1; i < this._subplots.length && !bot; i++) if (!this._subplots[i]?.el.hidden) bot = this._subplots[i];
    return top && bot ? { top, bot } : null;
  }
  _syncHidden() {
    for (const s of this._subplots) s.el.hidden = s.plot.collapsible && s.series.length > 0 && !s.series.some((x) => this.isSeriesVisible(x.id));
    const seen = /* @__PURE__ */ new Set();
    (this._plotArea?.querySelectorAll?.(".tsg-splitter") || []).forEach((h, i) => {
      const p = this._adj(i), k = p ? `${p.top.plot.id}->${p.bot.plot.id}` : "";
      h.hidden = !(p && !seen.has(k));
      if (!h.hidden) seen.add(k);
    });
  }
  _eachVis(fn2) {
    for (const s of this._subplots) if (!s.el.hidden) fn2(s);
  }
  _alignGutters() {
    let l = 14, r = 14;
    this._eachVis((s) => {
      const g = s.chart.computeRequiredGutters();
      if (g.left > l) l = g.left;
      if (g.right > r) r = g.right;
    });
    this._eachVis((s) => s.chart.setGutters({ left: l, right: r }));
  }
  resize() {
    this.dirty = true;
    this._alignGutters();
    this._eachVis((s) => {
      if (s.el.clientWidth > 0 && s.el.clientHeight > 0) s.chart.setSize({ width: s.el.clientWidth, height: s.el.clientHeight });
    });
  }
  _shownWidth() {
    for (const s of this._subplots) if (!s.el.hidden && s.chart.over.offsetParent !== null && s.chart.width > 0) return s.chart._cssBbox?.width || s.chart.width;
    return 0;
  }
  _applyXScales() {
    for (const s of this._subplots) s.chart.setScale("x", { min: this._xMin, max: this._xMax });
  }
  update(opts = null) {
    if (!this._subplots.length || !this.dataSource) return false;
    if (this.live && !opts?.force && isCoarsePointerDevice()) {
      const now = Date.now();
      if (now - this._lastMs < 33) return false;
      this._lastMs = now;
    }
    const ds = this.dataSource, ring = ds.getLiveRing?.() ?? null, bnd = ds.getBounds?.() ?? { startUs: 0, endUs: 0 };
    const t0Us = this._t0Us = ds.getT0Us?.() ?? bnd.startUs ?? 0;
    if (ring?.n) this._tNow = ring.tUs[ring.at(ring.n - 1)];
    else if (bnd.endUs > 0) this._tNow = bnd.endUs;
    if (this.live && !this._tNow && !ring?.n && !(bnd.endUs > bnd.startUs)) return false;
    if (this.live) {
      this._xMax = (this._tNow - t0Us) * 1e-6;
      this._xMin = this._xMax - this.windowSeconds;
    }
    const a = this._vA = t0Us + this._xMin * 1e6, b = this._vB = t0Us + this._xMax * 1e6, plotPx = this._shownWidth() || 600;
    this.lastView = { a, b, plotPx };
    const hr = ds.getChunks?.(a, b, plotPx), chunks = Array.isArray(hr) ? hr : hr?.chunks || [], fallbackChunks = Array.isArray(hr) ? [] : hr?.fallbackChunks || [];
    this._bands = ds.getCoverageBands?.(a, b, plotPx) || [];
    const anchors = ds.getAnchors?.() || opts?.anchors, active = [], seen = /* @__PURE__ */ new Set();
    const inc = (s) => {
      if (!s || seen.has(s.id)) return;
      if (s.integrateFrom) inc(this.config.series.find((x) => x.id === s.integrateFrom));
      seen.add(s.id);
      active.push(s);
    };
    for (const s of this.config.series) if (this.isSeriesVisible(s.id)) inc(s);
    const builder = this._seriesBuilder || (ds.buildSeries ? (o) => ds.buildSeries(o) : buildLiteSeries);
    const series = this._lastSeries = builder({
      a,
      b,
      t0Us,
      plotPx,
      seriesSpecs: active,
      nCh: ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || this.config.series.length || 1),
      vbusIdx: ring?.vbusIdx ?? 0,
      ibusIdx: ring?.ibusIdx ?? 1,
      chunks,
      fallbackChunks,
      liveIsThrottled: !!hr?.liveIsThrottled,
      ring,
      breaks: this._bands,
      holes: ds.getHoles?.() ?? null,
      anchors,
      anchorEnergyNwh: opts?.anchorEnergyNwh ?? anchors?.energyNwh
    });
    const blank = new Float64Array(series.xs.length).fill(NaN);
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const data = [series.xs], envs = [], axOf = (s) => sub.plot.sharedAxis ? sub.axes[0] : sub.axes.find((x) => x.spec.id === s.axisId) || sub.axes[0];
      sub.axes.forEach((ax) => {
        ax._lo = Infinity;
        ax._hi = -Infinity;
      });
      for (const s of sub.series) {
        data.push(series.ysById.get(s.id) || blank);
        if (!this.isSeriesVisible(s.id)) continue;
        const ax = axOf(s), clo = series.loById.get(s.id), chi = series.hiById.get(s.id);
        if (clo < ax._lo) ax._lo = clo;
        if (chi > ax._hi) ax._hi = chi;
        const yMn = s.envelope && series.yMinById?.get(s.id), yMx = s.envelope && series.yMaxById?.get(s.id);
        if (yMn && yMx && yMn.some((v, k) => fin4(v) && fin4(yMx[k]) && yMx[k] - v > 1e-6)) envs.push({ s, scaleKey: ax.scaleKey, xs: series.xs, yMin: yMn, yMax: yMx });
      }
      sub.envelopes = envs;
      sub.offscreen = [];
      for (const ax of sub.axes) ax.yRange = resolveAxisYRange(this.getAxisLimit(ax.limitKey), ax._lo, ax._hi, ax.yRange, ax.spec.autoPad);
      sub.series.forEach((s, si) => {
        if (!this.isSeriesVisible(s.id)) return;
        const ax = axOf(s), c = detectOffscreenClipping(series.xs, data[si + 1], ax.yRange[0], ax.yRange[1], { envMin: series.yMinById?.get(s.id), envMax: series.yMaxById?.get(s.id) });
        if (c.over || c.under) sub.offscreen.push({ s, ...c });
      });
      const ch = sub.chart;
      ch.data = data;
      ch.scales.x = { min: this._xMin, max: this._xMax };
      for (const ax of sub.axes) ch.scales[ax.scaleKey] = { min: ax.yRange[0], max: ax.yRange[1] };
      if (sub.el.clientWidth > 0 && sub.el.clientHeight > 0 && (sub.el.clientWidth !== ch.width || sub.el.clientHeight !== ch.height)) {
        ch.width = sub.el.clientWidth;
        ch.height = sub.el.clientHeight;
        ch._applySize();
      }
    }
    this._alignGutters();
    const xs = series.xs, p = this._pinned;
    if (p) {
      const i = nearestIndex(xs, p.tSec), ok = i >= 0 && xs[i] >= this._xMin && xs[i] <= this._xMax && Math.abs(xs[i] - p.tSec) <= Math.max(2, (this._xMax - this._xMin) * 0.05);
      this._eachVis((s) => {
        s.chart.cursor = ok ? { left: s.chart.valToPos(xs[i], "x", false), top: -10, idx: i } : { left: -10, top: -10, idx: null };
      });
      if (ok) {
        p.idx = i;
        this._renderPinned(i);
      }
    } else if (this._tip && !this._tip.hidden) {
      const ref = this._subplots.find((s) => !s.el.hidden && s.chart.cursor.left >= 0);
      if (ref) {
        const i = nearestIndex(xs, ref.chart.posToVal(ref.chart.cursor.left, "x"));
        this._eachVis((s) => {
          s.chart.cursor.idx = i >= 0 ? i : null;
        });
        this._onSetCursor(ref.chart);
      }
    }
    this._eachVis((s) => s.chart.redraw());
    return true;
  }
  _drawBands(u) {
    if (!this._bands?.length) return;
    clip(u, (ctx, b, dpr) => {
      const step = Math.round(12 * dpr);
      for (const band of this._bands) {
        const x0 = Math.max(b.left, u.valToPos((band.from - this._t0Us) * 1e-6, "x", true)), x1 = Math.min(b.left + b.width, u.valToPos((band.to - this._t0Us) * 1e-6, "x", true));
        if (!(x1 - x0 >= 1)) continue;
        const [bg, st, txt, lbl] = BANDS[band.kind] || BANDS.nodata;
        ctx.save();
        ctx.beginPath();
        ctx.rect(x0, b.top, x1 - x0, b.height);
        ctx.clip();
        ctx.fillStyle = bg;
        ctx.fillRect(x0, b.top, x1 - x0, b.height);
        ctx.strokeStyle = st;
        ctx.lineWidth = Math.max(1, (band.kind === "loading" ? 2 : 1) * dpr);
        ctx.beginPath();
        for (let x = x0 - b.height; x < x1; x += step) {
          ctx.moveTo(x, b.top + b.height);
          ctx.lineTo(x + b.height, b.top);
        }
        ctx.stroke();
        if (x1 - x0 > 60 * dpr) {
          ctx.font = `${Math.round(11 * dpr)}px sans-serif`;
          ctx.fillStyle = txt;
          ctx.textAlign = "center";
          ctx.textBaseline = "top";
          ctx.fillText(lbl, (x0 + x1) / 2, b.top + 4 * dpr);
        }
        ctx.restore();
      }
    });
  }
  _drawEnvelopes(u, sub) {
    if (!sub?.envelopes?.length) return;
    clip(u, (ctx, _b, dpr) => {
      for (const { s, scaleKey, xs, yMin, yMax } of sub.envelopes) {
        const n = Math.min(xs.length, yMin.length, yMax.length);
        ctx.fillStyle = s.color;
        ctx.globalAlpha = 0.18;
        for (let i = 0; i < n; ) {
          while (i < n && (!fin4(xs[i]) || !fin4(yMin[i]) || !fin4(yMax[i]))) i++;
          const st = i;
          while (i < n && fin4(xs[i]) && fin4(yMin[i]) && fin4(yMax[i])) i++;
          if (st >= n) break;
          if (i - 1 === st) {
            const px = u.valToPos(xs[st], "x", true), pt = u.valToPos(yMax[st], scaleKey, true), pb = u.valToPos(yMin[st], scaleKey, true);
            ctx.fillRect(px - dpr, Math.min(pt, pb), Math.max(2, 2 * dpr), Math.max(1, Math.abs(pb - pt)));
            continue;
          }
          ctx.beginPath();
          for (let k = st; k < i; k++) k === st ? ctx.moveTo(u.valToPos(xs[k], "x", true), u.valToPos(yMax[k], scaleKey, true)) : ctx.lineTo(u.valToPos(xs[k], "x", true), u.valToPos(yMax[k], scaleKey, true));
          for (let k = i - 1; k >= st; k--) ctx.lineTo(u.valToPos(xs[k], "x", true), u.valToPos(yMin[k], scaleKey, true));
          ctx.closePath();
          ctx.fill();
        }
      }
    });
  }
  _iterMarkers(id, a, b, fn2) {
    const raw = this.dataSource?.getMarkers?.(id);
    if (!raw) return;
    if (Array.isArray(raw)) raw.forEach((e, i) => e?.tUs >= a && e.tUs <= b && fn2(e, i));
    else if (raw.get) for (let i = raw.lowerBound?.(a) ?? 0, e = raw.lowerBound?.(b + 1) ?? raw.n; i < e && i < raw.n; i++) {
      const ev = raw.get(i);
      if (ev?.tUs >= a && ev.tUs <= b) fn2(ev, i);
    }
  }
  _drawMarkers(u, sub, plotIdx) {
    if (!this.config.markers.length || !this.dataSource) return;
    clip(u, (ctx, b, dpr) => {
      const draw = (tUs, col, w, lbl) => {
        const px = u.valToPos((tUs - this._t0Us) * 1e-6, "x", true);
        if (px < b.left || px > b.left + b.width) return;
        ctx.strokeStyle = col;
        ctx.lineWidth = dpr * w;
        ctx.beginPath();
        ctx.moveTo(px, b.top);
        ctx.lineTo(px, b.top + b.height);
        ctx.stroke();
        if (lbl) {
          ctx.font = `600 ${Math.round(10 * dpr)}px sans-serif`;
          ctx.fillStyle = col;
          ctx.textAlign = "left";
          ctx.textBaseline = "top";
          ctx.fillText(lbl, px + 3 * dpr, b.top + 3 * dpr);
        }
      };
      for (const m of this.config.markers) {
        if (!(m.plotIds === "all" || (Array.isArray(m.plotIds) ? m.plotIds.includes(sub.plot.id) : !plotIdx))) continue;
        const vis = this.isMarkerVisible(m.id), sel = this._selM.get(m.id) ?? -1;
        this._iterMarkers(m.id, this._vA, this._vB, (ev, i) => {
          const c = i === sel ? m.selectedColor || "#ffd933" : m.colorFor(ev, { visible: vis });
          if (c) draw(ev.tUs, c, i === sel ? 2 : 1, m.labelFor?.(ev));
        });
      }
    });
  }
  _drawOffscreen(u, sub) {
    if (!sub?.offscreen?.length) return;
    clip(u, (ctx, b, dpr) => {
      const R = b.left + b.width, B = b.top + b.height, bh = Math.max(2, Math.round(2 * dpr)), fs = Math.round(10.5 * dpr), px = Math.round(5 * dpr), g = Math.round(4 * dpr), ph = fs + px;
      ctx.font = `600 ${fs}px monospace`;
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      ctx.lineWidth = Math.max(1, dpr);
      for (const top of [true, false]) {
        const pills = [];
        for (const { s, over, under } of sub.offscreen) {
          const inf = top ? over : under;
          if (!inf) continue;
          ctx.fillStyle = s.color;
          for (const [s0, s1] of inf.spans || []) {
            let p0 = u.valToPos(s0, "x", true), p1 = u.valToPos(s1, "x", true);
            if (!fin4(p0) || !fin4(p1)) continue;
            if (p1 - p0 < 4 * dpr) {
              p0 -= 2 * dpr;
              p1 += 2 * dpr;
            }
            p0 = Math.max(b.left, p0);
            p1 = Math.min(R, p1);
            if (p1 > p0) ctx.fillRect(p0, top ? b.top : B - bh, p1 - p0, bh);
          }
          const t = `${top ? "\u25B2" : "\u25BC"} ${s.label} ${(top ? inf.peak : inf.trough).toFixed(s.decimals)}${s.unit ? ` ${s.unit}` : ""}`;
          const w = Math.ceil((ctx.measureText?.(t).width ?? t.length * fs * 0.62) + px * 2), ax = u.valToPos(top ? inf.peakX : inf.troughX, "x", true);
          pills.push([fin4(ax) ? ax - w / 2 : b.left + g, w, t, s.color]);
        }
        pills.sort((a, z) => a[0] - z[0]);
        let cx = b.left + g;
        const y = top ? b.top + bh + g : B - bh - g - ph;
        for (const [dx, w, t, c] of pills) {
          const x = clamp(dx, cx, Math.max(b.left + g, R - g - w));
          cx = x + w + g;
          ctx.fillStyle = "#14161ae6";
          ctx.strokeStyle = c;
          ctx.beginPath();
          ctx.rect(x, y, w, ph);
          ctx.fill();
          ctx.stroke();
          ctx.fillStyle = "#f1f5f9";
          ctx.fillText(t, x + px, y + ph / 2);
        }
      }
    });
  }
  _handleTapPick(sub, clientX, pType) {
    const r = sub?.chart?.over.getBoundingClientRect();
    if (!r) return;
    const xv = sub.chart.posToVal(clamp(clientX - r.left, 0, Math.max(0, r.width - 1)), "x"), thr = Math.max(Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin) * 0.02, 0.02);
    let best = null;
    for (const m of this.config.markers) if (m.pickable) this._iterMarkers(m.id, this._vA, this._vB, (ev, idx) => {
      const d = Math.abs((ev.tUs - this._t0Us) * 1e-6 - xv);
      if (d < (best ? best.d : thr)) best = { markerId: m.id, idx, event: ev, d };
    });
    if (best) this.onMarkerPick?.({ markerId: best.markerId, idx: best.idx, event: best.event });
    if (pType !== "mouse") this.pinInspectAtClientX(sub, clientX);
  }
  pinInspectAtClientX(sub, clientX) {
    const t = sub || this._subplots.find((s) => !s.el.hidden && s.chart);
    if (!t?.chart) return null;
    const r = t.chart.over.getBoundingClientRect();
    t.chart.setCursor({ left: clamp(clientX - r.left, 0, Math.max(0, r.width - 1)), top: Math.max(1, r.height / 2) });
    const idx = t.chart.cursor?.idx;
    if (idx == null || idx >= (t.chart.data?.[0]?.length || 0)) return null;
    this._pinned = { idx, tSec: t.chart.data[0][idx] };
    this._renderPinned(idx);
    this.onInspectChange?.(this._pinned);
    return this._pinned;
  }
  clearPinnedInspect() {
    this._pinned = null;
    if (this._inspectBarEl) this._inspectBarEl.hidden = true;
    this._clearCursor();
    this.onInspectChange?.(null);
  }
  _inspect(idx) {
    const first = this._subplots.find((s) => !s.el.hidden && s.chart?.data?.[0]?.length > idx), tSec = first?.chart.data[0][idx];
    if (!fin4(tSec)) return null;
    const timeLabel = this.config.timeline.xMode === "wallClock" ? fmtWallClock(this._t0Us + tSec * 1e6) : `${fmtClock(tSec)} (${tSec.toFixed(3)} s)`, items = [];
    for (const sub of this._subplots) if (!sub.el.hidden) sub.series.forEach((s, si) => {
      if (!this.isSeriesVisible(s.id)) return;
      const rv = sub.chart.data[si + 1]?.[idx], val = rv === null ? NaN : rv, mn = this._lastSeries?.yMinById?.get(s.id)?.[idx], mx = this._lastSeries?.yMaxById?.get(s.id)?.[idx];
      items.push({ series: s, val, minVal: mn, maxVal: mx, text: formatSeriesValue(s, val, mn, mx) });
    });
    return { idx, tSec, timeLabel, items };
  }
  _renderPinned(idx) {
    if (!this._inspectBarEl) return;
    const info = this._inspect(idx);
    if (!info) {
      this._inspectBarEl.hidden = true;
      return;
    }
    this._inspectBarEl.hidden = false;
    const vEl = el("span", { className: "tsg-inspect-vals" }), cls = el("button", { type: "button", className: "tsg-inspect-close", ariaLabel: "Close inspection", textContent: "\xD7" });
    for (const it of info.items) {
      const sp = el("span", { className: "tsg-inspect-item" }), d = el("span", { className: "tsg-dot" });
      d.style.background = it.series.color;
      sp.append(d, el("span", { textContent: `${it.series.label}: ${it.text}` }));
      vEl.appendChild(sp);
    }
    cls.onclick = () => this.clearPinnedInspect();
    this._inspectBarEl.replaceChildren(el("span", { className: "tsg-inspect-time", textContent: info.timeLabel }), vEl, cls);
  }
  _clearCursor() {
    this._lastPtr = null;
    for (const s of this._subplots) if (!s.el.hidden && s.chart.over.offsetParent !== null) s.chart.setCursor({ left: -10, top: -10 }, false);
    if (this._tip) this._tip.hidden = true;
  }
  _refSub(t) {
    const c = t?.closest?.(".tsg-chart");
    return c && this._subplots.find((s) => s.el === c && !s.el.hidden && s.chart) || this._subplots.find((s) => !s.el.hidden && s.chart) || null;
  }
  _wireInteraction(area, signal) {
    const ptrs = /* @__PURE__ */ new Map(), o = { signal }, clr = () => {
      if (lp) {
        clearTimeout(lp);
        lp = null;
      }
    };
    let gest = "", sub0 = null, lx = 0, ly = 0, dx0 = 0, dy0 = 0, pd = 0, pm = 0, lp = null;
    if (area?.style) area.style.touchAction = "none";
    const sp = () => {
      const [a, b] = [...ptrs.values()];
      return [Math.hypot(a.x - b.x, a.y - b.y), (a.x + b.x) / 2];
    };
    area.addEventListener("pointermove", (e) => {
      if (e.pointerType === "mouse") this._lastPtr = { x: e.clientX, y: e.clientY };
    }, o);
    area.addEventListener("pointerleave", () => !this._pinned && this._clearCursor(), o);
    area.addEventListener("pointerdown", (e) => {
      if (e.pointerType === "mouse" && e.button !== 0 || e.target?.closest?.(".tsg-splitter")) return;
      const ref = this._refSub(e.target);
      if (!ref) return;
      ptrs.set(e.pointerId, { x: e.clientX, y: e.clientY });
      try {
        area.setPointerCapture?.(e.pointerId);
      } catch {
      }
      if (ptrs.size === 1) {
        gest = "undecided";
        sub0 = ref;
        lx = dx0 = e.clientX;
        ly = dy0 = e.clientY;
        pd = 0;
        if (e.pointerType !== "mouse") {
          clr();
          lp = setTimeout(() => {
            lp = null;
            if (gest === "undecided") this.pinInspectAtClientX(sub0, dx0);
          }, 340);
        }
      } else if (ptrs.size === 2) {
        clr();
        gest = "pinch";
        sub0 = null;
        this._clearCursor();
        [pd, pm] = sp();
      }
      if (e.pointerType === "mouse" || ptrs.size >= 2) e.preventDefault();
    }, o);
    if (typeof window !== "undefined") {
      window.addEventListener("pointermove", (e) => {
        const p = ptrs.get(e.pointerId);
        if (!p) return;
        p.x = e.clientX;
        p.y = e.clientY;
        const ref = this._refSub(null), r = ref?.chart.over.getBoundingClientRect();
        if (!r?.width) return;
        if (ptrs.size >= 2) {
          const [d, m] = sp();
          if (d >= 8 && pd >= 8) this._applyPinch((pm - r.left) / r.width, (m - r.left) / r.width, pd, d);
          if (d >= 8) {
            pd = d;
            pm = m;
          }
          return;
        }
        if (!gest || gest === "pinch") return;
        if (gest === "undecided") {
          gest = classifyTouchGesture(e.clientX - dx0, e.clientY - dy0, 1, { thresholdPx: 5, canScrollY: e.pointerType !== "mouse" && area.scrollHeight > area.clientHeight + 4 });
          if (gest === "undecided") return;
          clr();
        }
        if (gest === "scroll") {
          area.scrollTop -= e.clientY - ly;
          ly = e.clientY;
          return;
        }
        this._panBy(ref.chart.posToVal(lx - r.left, "x") - ref.chart.posToVal(e.clientX - r.left, "x"));
        lx = e.clientX;
        ly = e.clientY;
      }, o);
      const rel = (e) => {
        if (!ptrs.delete(e.pointerId)) return;
        clr();
        if (ptrs.size === 1) {
          const [q] = [...ptrs.values()];
          gest = "pan";
          sub0 = null;
          lx = dx0 = q.x;
          ly = dy0 = q.y;
          pd = 0;
          return;
        }
        if (ptrs.size > 1) return;
        const tap = gest === "undecided" ? sub0 : null;
        gest = "";
        sub0 = null;
        pd = 0;
        if (tap) this._handleTapPick(tap, e.clientX, e.pointerType);
        if (e.pointerType !== "mouse" && !this._pinned) this._clearCursor();
      };
      window.addEventListener("pointerup", rel, o);
      window.addEventListener("pointercancel", rel, o);
    }
    area.addEventListener("wheel", (e) => {
      if (e.target?.closest?.(".tsg-splitter")) return;
      const ref = this._refSub(e.target);
      if (!ref) return;
      e.preventDefault();
      this._zoomAround(ref.chart.posToVal(e.clientX - ref.chart.over.getBoundingClientRect().left, "x"), e.deltaY > 0 ? 1.15 : 1 / 1.15);
    }, { passive: false, signal });
  }
  _panBy(d) {
    if (this.live && !this.config.timeline.allowUnlockOnPan) return;
    this._xMin += d;
    this._xMax += d;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this.dirty = true;
    this._applyXScales();
    this._notifyViewChange();
  }
  _applyPinch(prevMidFrac, curMidFrac, prevDist, curDist) {
    const n = computePinchRange({ xMin: this._xMin, xMax: this._xMax, live: this.live, prevMidFrac, curMidFrac, prevDist, curDist, minSpan: this.config.timeline.minSpanSec, maxSpan: this.config.timeline.maxSpanSec });
    if (!n) return;
    this._xMin = n.xMin;
    this._xMax = n.xMax;
    this.windowSeconds = n.spanSeconds;
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(n.spanSeconds);
    this._notifyViewChange();
  }
  _zoomAround(anchor, factor) {
    const { minSpanSec: mn, maxSpanSec: mx } = this.config.timeline, cur = Math.max(mn, this._xMax - this._xMin), next = clamp(cur * factor, mn, mx);
    if (this.live) this._xMin = this._xMax - next;
    else {
      const m = anchor - (anchor - this._xMin) * (next / cur);
      this._xMin = m;
      this._xMax = m + next;
    }
    this.windowSeconds = next;
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(next);
    this._notifyViewChange();
  }
  _notifyViewChange() {
    const fromUs = Math.max(0, Math.floor(this._t0Us + this._xMin * 1e6)), toUs = Math.max(0, Math.ceil(this._t0Us + this._xMax * 1e6));
    if (toUs > fromUs) this.lastView = { a: fromUs, b: toUs, plotPx: this._shownWidth() || this.lastView?.plotPx || 600 };
    this.onViewChange?.({ xMin: this._xMin, xMax: this._xMax, spanSeconds: Math.max(0, this._xMax - this._xMin), live: this.live, fromUs, toUs });
  }
  _onSetCursor(u) {
    const idx = u.cursor.idx, info = !this._pinned && idx != null && this._lastSeries?.xs?.length ? this._inspect(idx) : null;
    if (!info || !this._tip) {
      if (this._tip) this._tip.hidden = true;
      return;
    }
    const lines = [`Timestamp: ${info.timeLabel}`, ...info.items.map((it) => `${it.series.label}: ${it.text}`)];
    const ex = this.config.formatTooltipFooter?.({ tSec: info.tSec, tUs: this._t0Us + info.tSec * 1e6, items: info.items, dataSource: this.dataSource });
    if (ex) lines.push(...Array.isArray(ex) ? ex.filter(Boolean) : [String(ex)]);
    this._tip.hidden = false;
    this._tip.innerHTML = lines.join("<br>");
    const r = u.over.getBoundingClientRect(), sx = typeof window !== "undefined" ? window.scrollX : 0, sy = typeof window !== "undefined" ? window.scrollY : 0;
    const ax = sx + (this._lastPtr?.x ?? r.left + (u.cursor.left ?? 0)), ay = sy + (this._lastPtr?.y ?? r.top + (u.cursor.top ?? 0));
    const w = this._tip.offsetWidth || 160, h = this._tip.offsetHeight || 60, vr = sx + (document.documentElement?.clientWidth || 1024), vb = sy + (document.documentElement?.clientHeight || 768);
    Object.assign(this._tip.style, { left: `${clamp(ax + 12 + w > vr - 2 ? ax - 12 - w : ax + 12, sx + 2, vr - 2 - w)}px`, top: `${clamp(ay + 12 + h > vb - 2 ? ay - 12 - h : ay + 12, sy + 2, vb - 2 - h)}px` });
  }
  listChannels() {
    return (this.config?.series || []).map((s, i) => ({ id: s.id, label: s.label || s.id, chipLabel: s.chipLabel || s.label || s.id, color: s.color || "#56b4e9", unit: s.unit || "", plotId: s.plotId || "", axisId: s.axisId || s.plotId || "", visible: this.isSeriesVisible(s.id), index: i + 1, shortcut: i < 9 ? String(i + 1) : "" }));
  }
  setChannelVisible(id, v) {
    this.setSeriesVisible(id, !!v);
    return this.isSeriesVisible(id);
  }
  toggleChannel(id) {
    return (this.config?.series || []).some((s) => s.id === id) ? this.setChannelVisible(id, !this.isSeriesVisible(id)) : null;
  }
  getLiveEdgeX() {
    const ds = this.dataSource, ring = ds?.getLiveRing?.(), bnd = ds?.getBounds?.(), t0Us = ds?.getT0Us?.() ?? bnd?.startUs ?? this._t0Us ?? 0;
    const endUs = Math.max(ring?.n ? ring.tUs[ring.at(ring.n - 1)] : 0, bnd?.endUs || 0, this._tNow || 0);
    if (endUs > t0Us || ring?.n) return (endUs - t0Us) * 1e-6;
    const xs = this._lastSeries?.xs, v = xs?.length ? xs[xs.length - 1] : NaN;
    return fin4(v) ? v : fin4(this._xMax) ? this._xMax : this.windowSeconds;
  }
  zoomIn(f = 0.5) {
    this._zoomAround(this.live ? this._xMax : (this._xMin + this._xMax) / 2, fin4(f) && f > 0 ? Math.min(0.95, f) : 0.5);
    return this.windowSeconds;
  }
  zoomOut(f = 2) {
    this._zoomAround(this.live ? this._xMax : (this._xMin + this._xMax) / 2, fin4(f) && f > 1 ? f : 2);
    return this.windowSeconds;
  }
  panFraction(f = 0.25, o = null) {
    if (!fin4(f) || !f) return false;
    const sp = Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin), le = this.getLiveEdgeX();
    if (f > 0 && o?.canFollowLive !== false && o?.reLockAtLiveEdge !== false && fin4(le) && this._xMax + sp * f >= le - 1e-6) return this.followLive();
    if (this.live && o?.unlockLive !== false) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this._panBy(sp * f);
    return true;
  }
  followLive() {
    const r = this.getLiveEdgeX(), sp = Math.max(this.config.timeline.minSpanSec, this.windowSeconds || this._xMax - this._xMin);
    this._xMax = r;
    this._xMin = r - sp;
    if (!this.live) {
      this.live = true;
      this.onLiveChange?.(true);
    }
    this.dirty = true;
    this._applyXScales();
    this._notifyViewChange();
    return true;
  }
  resetYAxes() {
    this.resetAllAxisLimits();
    this.dirty = true;
    return true;
  }
  destroy() {
    this._ro?.disconnect?.();
    this._ro = null;
    this._gapAc?.abort();
    this._teardownSubplots();
    this._tip?.remove?.();
    this._tip = null;
  }
};

// web/js/libs/tsgraph/src/keyboard.js
var DEFAULT_PAN_FRAC = 0.2;
var FAST_PAN_FRAC = 0.5;
var DEFAULT_ZOOM_STEP = 1.4;
function isTextInput(el2) {
  if (!el2) return false;
  if (el2.isContentEditable) return true;
  const tag = String(el2.tagName || "").toUpperCase();
  if (tag === "TEXTAREA") return true;
  if (tag === "INPUT") {
    const t = String(el2.type || "text").toLowerCase();
    return !["checkbox", "radio", "range", "button", "submit", "reset", "color", "file"].includes(t);
  }
  return false;
}
function setAttr(el2, name, val = "") {
  el2?.setAttribute?.(name, val);
}
function delAttr(el2, name) {
  if (!el2) return;
  if (typeof el2.removeAttribute === "function") el2.removeAttribute(name);
  else el2.attributes?.delete?.(name);
}
function digitFromEvent(e) {
  const code = String(e.code || "");
  if (/^Digit[1-9]$/.test(code)) return Number(code.slice(5));
  if (/^Numpad[1-9]$/.test(code)) return Number(code.slice(6));
  const key = String(e.key || "");
  if (/^[1-9]$/.test(key)) return Number(key);
  return 0;
}
function isZoomInKey(e) {
  return e.key === "+" || e.key === "=" || e.code === "Equal" || e.code === "NumpadAdd";
}
function isZoomOutKey(e) {
  return !e.shiftKey && (e.key === "-" || e.code === "Minus") || e.code === "NumpadSubtract";
}
function isPanLeftKey(e) {
  return e.key === "[" || e.code === "BracketLeft";
}
function isPanRightKey(e) {
  return e.key === "]" || e.code === "BracketRight";
}
function isFollowKey(e) {
  if (e.shiftKey) return false;
  return e.key === "f" || e.key === "F" || e.code === "KeyF" || e.key === "End" || e.code === "End";
}
function isResetYKey(e) {
  if (e.shiftKey) return false;
  return e.key === "0" || e.code === "Digit0" || e.code === "Numpad0" || e.key === "r" || e.key === "R" || e.code === "KeyR";
}
function isChannelsKey(e) {
  if (e.shiftKey) return false;
  return e.key === "y" || e.key === "Y" || e.code === "KeyY";
}
function isActivateKey(e) {
  if (e.shiftKey) return false;
  return e.code === "Space" || e.key === " " || e.code === "Enter" || e.code === "NumpadEnter" || e.key === "Enter";
}
function isEscapeKey(e) {
  return e.key === "Escape" || e.code === "Escape";
}
function focusEl(el2) {
  try {
    el2?.focus?.({ preventScroll: true });
  } catch {
    el2?.focus?.();
  }
}
function standardGraphHints({
  active = false,
  hasChannels = true,
  canFollow = true,
  extra = []
} = {}) {
  const tail = Array.isArray(extra) ? extra : [];
  if (active) {
    return [
      { keys: "H/L / \u2190\u2192", label: "pan (Shift: fast)" },
      { keys: "J/K / \u2191\u2193", label: "zoom" },
      ...canFollow ? [{ keys: "f", label: "follow live" }] : [],
      { keys: "0", label: "reset Y" },
      ...hasChannels ? [{ keys: "y / 1\u20139", label: "Y channels" }] : [],
      { keys: "Esc", label: "exit graph" },
      ...tail
    ];
  }
  return [
    { keys: "H/J/K/L", label: "controls" },
    { keys: "Space", label: "activate / plot nav" },
    { keys: "+ / -", label: "zoom" },
    { keys: "[ / ]", label: "pan" },
    ...canFollow ? [{ keys: "f", label: "live" }] : [],
    { keys: "0", label: "reset Y" },
    ...hasChannels ? [{ keys: "y / 1\u20139", label: "Y channels" }] : [],
    ...tail,
    { keys: "Alt+HJKL", label: "focus window" }
  ];
}
function resolveChart(target) {
  if (!target) return null;
  if (typeof target.listChannels === "function" || typeof target.zoomIn === "function") return target;
  if (target.chart) return target.chart;
  return target;
}
function openChannelPicker(target, opts = {}) {
  if (typeof document === "undefined") return null;
  const chart = resolveChart(target);
  const getChannels = () => {
    if (typeof opts.listChannels === "function") return opts.listChannels() || [];
    if (typeof target?.listChannels === "function") return target.listChannels() || [];
    if (typeof chart?.listChannels === "function") return chart.listChannels() || [];
    return [];
  };
  const setVisible = (id, vis) => {
    let res;
    if (typeof opts.setChannelVisible === "function") res = opts.setChannelVisible(id, vis);
    else if (typeof target?.setChannelVisible === "function") res = target.setChannelVisible(id, vis);
    else if (typeof chart?.setChannelVisible === "function") res = chart.setChannelVisible(id, vis);
    else if (typeof target?.setSeriesVisible === "function") {
      target.setSeriesVisible(id, vis);
      res = !!vis;
    } else if (typeof chart?.setSeriesVisible === "function") {
      chart.setSeriesVisible(id, vis);
      res = !!vis;
    }
    opts.onChannelsChange?.({ id, visible: !!vis });
    return res;
  };
  const toggleById = (id) => {
    const ch = getChannels().find((c) => c.id === id);
    if (!ch) return null;
    const next = !ch.visible;
    setVisible(id, next);
    return next;
  };
  const anchor = opts.anchor || opts.plotEl || null;
  const hostContainer = opts.hostEl || opts.scopeEl || document.body;
  const popoverHost = opts.popoverHost || null;
  const paneId = opts.paneId || "tsg-y-channels";
  const prevFocused = document.activeElement && document.activeElement !== document.body ? document.activeElement : null;
  const panel = document.createElement("div");
  panel.className = "tsg-ch-picker";
  panel.setAttribute("role", "menu");
  panel.setAttribute("aria-label", opts.title || "Y-Axis Channels");
  const head = document.createElement("div");
  head.className = "tsg-ch-picker-head";
  const titleEl = document.createElement("span");
  titleEl.className = "tsg-ch-picker-title";
  titleEl.textContent = opts.title || "Y-Axis Channels";
  const hintEl = document.createElement("span");
  hintEl.className = "tsg-ch-picker-hint";
  hintEl.textContent = "j/k move \xB7 Space toggle \xB7 Esc close";
  head.append(titleEl, hintEl);
  const listEl = document.createElement("div");
  listEl.className = "tsg-ch-picker-list";
  panel.append(head, listEl);
  let closed = false;
  let inputs = [];
  const getRows = () => inputs;
  const syncCheckedStates = (focusId = null) => {
    const channels = getChannels();
    const curIds = inputs.map((i) => i.dataset.chId);
    const sameOrder = curIds.length === channels.length && channels.every((c, idx) => curIds[idx] === c.id);
    if (sameOrder) {
      channels.forEach((ch, idx) => {
        const cb = inputs[idx];
        const row = cb.parentNode;
        cb.checked = !!ch.visible;
        row?.setAttribute?.("aria-checked", ch.visible ? "true" : "false");
        row?.classList?.toggle?.("is-on", !!ch.visible);
      });
      if (focusId) {
        const targetCb = inputs.find((i) => i.dataset.chId === focusId);
        if (targetCb) focusEl(targetCb);
      }
      return;
    }
    buildRows(focusId);
  };
  const buildRows = (focusId = null) => {
    const channels = getChannels();
    inputs = [];
    if (!channels.length) {
      const empty = document.createElement("div");
      empty.className = "tsg-ch-picker-empty";
      empty.textContent = "No channels available";
      listEl.replaceChildren(empty);
      return;
    }
    const rows = channels.map((ch, idx) => {
      const row = document.createElement("label");
      row.className = `tsg-ch-row${ch.visible ? " is-on" : ""}`;
      row.setAttribute("role", "menuitemcheckbox");
      row.setAttribute("aria-checked", ch.visible ? "true" : "false");
      row.dataset.chId = ch.id;
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.className = "tsg-ch-cb";
      cb.dataset.chId = ch.id;
      cb.checked = !!ch.visible;
      cb.setAttribute("aria-label", ch.chipLabel || ch.label || ch.id);
      cb.addEventListener("change", () => {
        setVisible(ch.id, cb.checked);
        syncCheckedStates(ch.id);
      });
      const dot2 = document.createElement("span");
      dot2.className = "tsg-dot";
      if (ch.color) dot2.style.background = ch.color;
      const name = document.createElement("span");
      name.className = "tsg-ch-lbl";
      name.textContent = ch.chipLabel || ch.label || ch.id;
      row.append(cb, dot2, name);
      if (ch.unit && !String(name.textContent).includes(ch.unit)) {
        const unit = document.createElement("span");
        unit.className = "tsg-ch-unit";
        unit.textContent = ch.unit;
        row.append(unit);
      }
      if (idx < 9) {
        const kbd = document.createElement("kbd");
        kbd.className = "tsg-ch-key";
        kbd.textContent = String(idx + 1);
        row.append(kbd);
      }
      inputs.push(cb);
      return row;
    });
    listEl.replaceChildren(...rows);
    const targetCb = focusId && inputs.find((i) => i.dataset.chId === focusId) || inputs[0];
    if (targetCb) focusEl(targetCb);
  };
  let ac = new AbortController();
  const restoreFocus = () => {
    const targetFocus = prevFocused && prevFocused.isConnected !== false ? prevFocused : opts.plotEl || anchor;
    if (targetFocus) focusEl(targetFocus);
  };
  const close = ({ restore = true } = {}) => {
    if (closed) return;
    closed = true;
    ac.abort();
    if (popoverHost) {
      if (popoverHost.isOpen && popoverHost.paneId === paneId) {
        popoverHost.close();
      }
    } else {
      panel.remove?.();
    }
    if (restore) restoreFocus();
    opts.onClose?.();
  };
  const moveFocus = (delta) => {
    const list = getRows();
    if (!list.length) return false;
    const cur = list.indexOf(document.activeElement);
    const next = cur < 0 ? delta >= 0 ? 0 : list.length - 1 : (cur + delta + list.length) % list.length;
    focusEl(list[next]);
    return true;
  };
  const handleKey = (e) => {
    if (closed || e.altKey || e.ctrlKey || e.metaKey) return false;
    if (isEscapeKey(e) || isChannelsKey(e)) {
      e.preventDefault?.();
      e.stopPropagation?.();
      close({ restore: true });
      return true;
    }
    const list = getRows();
    if (e.code === "ArrowDown" || e.code === "KeyJ" || e.key === "ArrowDown" || e.key === "j") {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(1);
    }
    if (e.code === "ArrowUp" || e.code === "KeyK" || e.key === "ArrowUp" || e.key === "k") {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(-1);
    }
    if (e.code === "Home" || e.key === "Home") {
      e.preventDefault?.();
      e.stopPropagation?.();
      if (list[0]) focusEl(list[0]);
      return true;
    }
    if (e.code === "End" || e.key === "End") {
      e.preventDefault?.();
      e.stopPropagation?.();
      if (list.length) focusEl(list[list.length - 1]);
      return true;
    }
    if (isActivateKey(e)) {
      e.preventDefault?.();
      e.stopPropagation?.();
      const idx = list.indexOf(document.activeElement);
      const cb = idx >= 0 ? list[idx] : list[0];
      if (cb) {
        const id = cb.dataset.chId;
        toggleById(id);
        syncCheckedStates(id);
      }
      return true;
    }
    const d = !e.shiftKey ? digitFromEvent(e) : 0;
    if (d >= 1 && d <= 9) {
      const channels = getChannels();
      const ch = channels[d - 1];
      if (ch) {
        e.preventDefault?.();
        e.stopPropagation?.();
        toggleById(ch.id);
        syncCheckedStates(ch.id);
        return true;
      }
    }
    return false;
  };
  buildRows();
  if (popoverHost && typeof popoverHost.open === "function") {
    popoverHost.open(anchor || opts.plotEl || hostContainer, panel, paneId, {
      title: opts.title || "Y-Axis Channels",
      onKey: handleKey,
      onClose: () => {
        if (!closed) {
          closed = true;
          ac.abort();
          restoreFocus();
          opts.onClose?.();
        }
      }
    });
    if (inputs[0]) focusEl(inputs[0]);
  } else {
    panel.classList.add("tsg-popover");
    hostContainer?.appendChild?.(panel);
    panel.addEventListener("keydown", (e) => handleKey(e), { signal: ac.signal });
    document.addEventListener("pointerdown", (e) => {
      if (closed) return;
      if (panel.contains?.(e.target)) return;
      if (anchor && anchor.contains?.(e.target)) return;
      close({ restore: false });
    }, { capture: true, signal: ac.signal });
    if (inputs[0]) focusEl(inputs[0]);
  }
  return {
    el: panel,
    get isOpen() {
      return !closed;
    },
    handleKey,
    sync: syncCheckedStates,
    close
  };
}
var GraphKeyboard = class {
  constructor(target, opts = {}) {
    this._target = target;
    this._chart = resolveChart(target);
    this._opts = opts;
    this._scopeEl = opts.scopeEl || opts.plotEl || target?.plotAreaEl || target?._plotArea || null;
    this._plotEl = opts.plotEl || target?.plotAreaEl || target?._plotArea || this._scopeEl;
    this._anchorEl = opts.anchorEl || null;
    this._popoverHost = opts.popoverHost || null;
    this._paneId = opts.paneId || "tsg-y-channels";
    this._panFrac = Number.isFinite(opts.panFraction) ? opts.panFraction : DEFAULT_PAN_FRAC;
    this._fastPanFrac = Number.isFinite(opts.fastPanFraction) ? opts.fastPanFraction : FAST_PAN_FRAC;
    this._zoomStep = Number.isFinite(opts.zoomStep) && opts.zoomStep > 1 ? opts.zoomStep : DEFAULT_ZOOM_STEP;
    this._active = false;
    this._picker = null;
    this._keys = null;
    this._disposed = false;
    this._ac = new AbortController();
    this._setupPlotAttrs();
    this._wireDom();
    if (opts.keys) this.attachKeys(opts.keys);
  }
  get isActive() {
    return this._active;
  }
  get isPickerOpen() {
    return !!this._picker?.isOpen;
  }
  get plotEl() {
    return this._plotEl;
  }
  get scopeEl() {
    return this._scopeEl;
  }
  _setupPlotAttrs() {
    const p = this._plotEl;
    if (!p) return;
    if (!p.getAttribute?.("tabindex")) setAttr(p, "tabindex", "0");
    if (!p.getAttribute?.("role")) setAttr(p, "role", "application");
    if (!p.getAttribute?.("aria-label")) {
      setAttr(p, "aria-label", this._opts.ariaLabel || "Interactive time-series graph. Press Space or Enter to pan and zoom, y for Y-axis channels.");
    }
  }
  _canFollowLive() {
    if (typeof this._opts.canFollowLive === "function") return !!this._opts.canFollowLive();
    return true;
  }
  _setActive(next) {
    const v = !!next;
    if (this._active === v) return;
    this._active = v;
    if (this._plotEl) {
      if (v) {
        setAttr(this._plotEl, "data-graph-active", "");
        if (this._keys) setAttr(this._plotEl, "data-nav-active", "");
      } else {
        delAttr(this._plotEl, "data-graph-active");
        if (this._keys) delAttr(this._plotEl, "data-nav-active");
      }
    }
    this._opts.onActiveChange?.(v);
  }
  enterActive() {
    this._setActive(true);
    return true;
  }
  exitActive() {
    this._setActive(false);
    return true;
  }
  listChannels() {
    if (typeof this._opts.listChannels === "function") return this._opts.listChannels() || [];
    if (typeof this._target?.listChannels === "function") return this._target.listChannels() || [];
    if (typeof this._chart?.listChannels === "function") return this._chart.listChannels() || [];
    return [];
  }
  setChannelVisible(id, visible) {
    let res;
    if (typeof this._opts.setChannelVisible === "function") {
      res = this._opts.setChannelVisible(id, visible);
    } else if (typeof this._target?.setChannelVisible === "function") {
      res = this._target.setChannelVisible(id, visible);
    } else if (typeof this._chart?.setChannelVisible === "function") {
      res = this._chart.setChannelVisible(id, visible);
    } else if (typeof this._target?.setSeriesVisible === "function") {
      this._target.setSeriesVisible(id, visible);
      res = !!visible;
    } else if (typeof this._chart?.setSeriesVisible === "function") {
      this._chart.setSeriesVisible(id, visible);
      res = !!visible;
    }
    this._opts.onChannelsChange?.({ id, visible: !!visible });
    this._picker?.sync?.();
    return res;
  }
  toggleChannel(id) {
    const ch = this.listChannels().find((c) => c.id === id);
    if (!ch) return null;
    const next = !ch.visible;
    this.setChannelVisible(id, next);
    return next;
  }
  toggleChannelByIndex(zeroBasedIdx) {
    const list = this.listChannels();
    const ch = list[zeroBasedIdx];
    if (!ch) return null;
    return this.toggleChannel(ch.id);
  }
  zoomIn() {
    if (typeof this._opts.onZoomIn === "function") {
      this._opts.onZoomIn();
    } else if (typeof this._target?.zoomIn === "function") {
      this._target.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?.zoomIn === "function") {
      this._chart.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?._zoomAround === "function") {
      const anchor = this._chart.live ? this._chart.xMax : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, 1 / this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("zoomIn");
    return true;
  }
  zoomOut() {
    if (typeof this._opts.onZoomOut === "function") {
      this._opts.onZoomOut();
    } else if (typeof this._target?.zoomOut === "function") {
      this._target.zoomOut(this._zoomStep);
    } else if (typeof this._chart?.zoomOut === "function") {
      this._chart.zoomOut(this._zoomStep);
    } else if (typeof this._chart?._zoomAround === "function") {
      const anchor = this._chart.live ? this._chart.xMax : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("zoomOut");
    return true;
  }
  pan(fraction) {
    const canFollowLive = this._canFollowLive();
    if (typeof this._opts.onPan === "function") {
      this._opts.onPan(fraction, { canFollowLive });
    } else if (typeof this._target?.panFraction === "function") {
      this._target.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?.panFraction === "function") {
      this._chart.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?._panBy === "function") {
      const span = Math.max(0.05, this._chart.xMax - this._chart.xMin || this._chart.windowSeconds || 10);
      this._chart._panBy(span * fraction);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.(fraction < 0 ? "panLeft" : "panRight");
    return true;
  }
  followLive() {
    if (!this._canFollowLive()) return false;
    if (typeof this._opts.onFollowLive === "function") {
      this._opts.onFollowLive();
    } else if (typeof this._target?.followLive === "function") {
      this._target.followLive();
    } else if (typeof this._chart?.followLive === "function") {
      this._chart.followLive();
    } else if (typeof this._target?.setLiveLock === "function") {
      this._target.setLiveLock(true);
    } else if (typeof this._chart?.setLiveLock === "function") {
      this._chart.setLiveLock(true);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("followLive");
    return true;
  }
  resetYAxes() {
    if (typeof this._opts.onResetY === "function") {
      this._opts.onResetY();
    } else if (typeof this._target?.resetYAxes === "function") {
      this._target.resetYAxes();
    } else if (typeof this._chart?.resetYAxes === "function") {
      this._chart.resetYAxes();
    } else if (typeof this._target?.resetAllAxisLimits === "function") {
      this._target.resetAllAxisLimits();
    } else if (typeof this._chart?.resetAllAxisLimits === "function") {
      this._chart.resetAllAxisLimits();
    }
    this._target?.render?.({ force: true });
    this._opts.onLimitsReset?.();
    return true;
  }
  openChannelPicker(anchor = null) {
    if (this._picker?.isOpen) {
      this._picker.close({ restore: true });
      this._picker = null;
      return null;
    }
    this._picker = openChannelPicker(this._target, {
      anchor: anchor || this._anchorEl || this._plotEl,
      plotEl: this._plotEl,
      scopeEl: this._scopeEl,
      popoverHost: this._popoverHost,
      paneId: this._paneId,
      listChannels: () => this.listChannels(),
      setChannelVisible: (id, vis) => this.setChannelVisible(id, vis),
      onClose: () => {
        this._picker = null;
      }
    });
    return this._picker;
  }
  closeChannelPicker(opts) {
    if (this._picker?.isOpen) this._picker.close(opts);
    this._picker = null;
  }
  handleKey(e, { fromNavList = false } = {}) {
    if (this._disposed || !e) return false;
    if (e.defaultPrevented || e.isComposing) return false;
    if (e.altKey || e.ctrlKey || e.metaKey) return false;
    if (this._picker?.isOpen) {
      return this._picker.handleKey(e);
    }
    if (this._popoverHost?.isOpen) return false;
    const activeEl = typeof document !== "undefined" ? document.activeElement : null;
    if (isTextInput(activeEl) || isTextInput(e.target)) return false;
    const onPlot = !!(this._plotEl && (activeEl === this._plotEl || e.target === this._plotEl || fromNavList));
    if (onPlot && isActivateKey(e)) {
      if (this._active) this.exitActive();
      else this.enterActive();
      return true;
    }
    if (this._active) {
      if (isEscapeKey(e)) {
        this.exitActive();
        return true;
      }
      const step = e.shiftKey ? this._fastPanFrac : this._panFrac;
      if (e.code === "ArrowLeft" || e.code === "KeyH" || e.key === "ArrowLeft" || e.key === "h" || e.key === "H") {
        return this.pan(-step);
      }
      if (e.code === "ArrowRight" || e.code === "KeyL" || e.key === "ArrowRight" || e.key === "l" || e.key === "L") {
        return this.pan(step);
      }
      if (e.code === "ArrowUp" || e.code === "KeyK" || e.key === "ArrowUp" || e.key === "k" || e.key === "K") {
        return this.zoomIn();
      }
      if (e.code === "ArrowDown" || e.code === "KeyJ" || e.key === "ArrowDown" || e.key === "j" || e.key === "J") {
        return this.zoomOut();
      }
    }
    if (isZoomInKey(e)) return this.zoomIn();
    if (isZoomOutKey(e)) return this.zoomOut();
    if (isPanLeftKey(e)) return this.pan(-(e.shiftKey ? this._fastPanFrac : this._panFrac));
    if (isPanRightKey(e)) return this.pan(e.shiftKey ? this._fastPanFrac : this._panFrac);
    if (isFollowKey(e)) return this.followLive();
    if (isResetYKey(e)) return this.resetYAxes();
    if (isChannelsKey(e)) {
      this.openChannelPicker();
      return true;
    }
    if (!e.shiftKey) {
      const d = digitFromEvent(e);
      if (d >= 1 && d <= 9) {
        const res = this.toggleChannelByIndex(d - 1);
        if (res !== null) return true;
      }
    }
    return false;
  }
  attachKeys(keys) {
    if (!keys?.nav?.registerList || !this._plotEl) return;
    if (this._keys === keys) return;
    this._detachKeys();
    this._keys = keys;
    keys.nav.registerList(this._plotEl, {
      enter: () => this.enterActive(),
      move: (d) => d < 0 ? this.zoomIn() : this.zoomOut(),
      first: () => {
      },
      last: () => this.followLive(),
      count: () => 1,
      activate: () => this.exitActive(),
      key: (e) => this.handleKey(e, { fromNavList: true })
    });
  }
  _detachKeys() {
    if (this._keys && this._plotEl) {
      this._keys.nav?.unregisterList?.(this._plotEl);
    }
    this._keys = null;
  }
  _wireDom() {
    const sig = this._ac.signal;
    if (this._scopeEl) {
      this._scopeEl.addEventListener("keydown", (e) => {
        if (this.handleKey(e)) {
          e.preventDefault?.();
          e.stopPropagation?.();
        }
      }, { signal: sig });
    }
    if (this._plotEl) {
      this._plotEl.addEventListener("focusout", (e) => {
        const rel = e?.relatedTarget;
        if (rel && this._plotEl.contains?.(rel)) return;
        if (this._active) this.exitActive();
      }, { signal: sig });
      this._plotEl.addEventListener("blur", () => {
        if (this._active) this.exitActive();
      }, { signal: sig });
    }
  }
  dispose() {
    this._disposed = true;
    this.closeChannelPicker({ restore: false });
    this._setActive(false);
    this._detachKeys();
    this._ac.abort();
  }
};
function attachGraphKeyboard(target, opts = {}) {
  return new GraphKeyboard(target, opts);
}

// web/js/libs/tsgraph/src/shell.js
function exportSeriesCsvBlob({ xs, ysById, series = [] }) {
  const cols = series.filter((s) => ysById?.has?.(s.id));
  const esc = (v) => {
    const s = String(v ?? "");
    return /[",\r\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
  };
  const header = ["t_s", ...cols.map((s) => s.unit ? `${s.label} (${s.unit})` : s.label)].map(esc).join(",");
  const rows = [header];
  const n = xs?.length || 0;
  for (let i = 0; i < n; i++) {
    const line = [Number.isFinite(xs[i]) ? xs[i].toFixed(6) : ""];
    for (const s of cols) {
      const v = ysById.get(s.id)?.[i];
      line.push(v !== null && v !== void 0 && Number.isFinite(v) ? v.toFixed(s.decimals ?? 4) : "");
    }
    rows.push(line.join(","));
  }
  return new Blob([`${rows.join("\n")}
`], { type: "text/csv;charset=utf-8" });
}
function downloadCsvBlob(filename, blob) {
  if (typeof document === "undefined" || typeof URL === "undefined") return;
  const url = URL.createObjectURL(blob);
  const a = document.createElement("a");
  a.href = url;
  a.download = filename;
  document.body?.appendChild?.(a);
  a.click?.();
  a.remove?.();
  setTimeout(() => URL.revokeObjectURL?.(url), 1e3);
}
var SHELL_STYLE_ID = "tsgraph-shell-style";
var shellStyleRefs = 0;
var TSGRAPH_SHELL_CSS = `
.tsg-root {
  --tsg-bg: var(--bg, #111419);
  --tsg-panel: var(--panel, #181c23);
  --tsg-danger: var(--red, #f87171);
  --tsg-input: #1c1f24;
  display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0;
  overflow: hidden; background: var(--tsg-bg); color: var(--tsg-fg);
  font: 12px/1.4 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  position: relative;
}
@media (prefers-color-scheme: light) {
  .tsg-root[data-theme="auto"] {
    --tsg-bg: var(--bg, #f8fafc); --tsg-panel: var(--panel, #ffffff); --tsg-input: #ffffff;
    --tsg-fg: var(--fg, #0f172a); --tsg-dim: var(--dim, #64748b);
    --tsg-border: var(--border, #cbd5e1); --tsg-accent: var(--green, #16a34a);
  }
}
.tsg-bar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 5px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-bg); flex: 0 0 auto; min-height: 32px;
}
.tsg-bar-slot, .tsg-bar-secondary { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-spacer { flex: 1 1 auto; }
.tsg-btn {
  background: transparent; color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 4px; padding: 3px 8px; font: inherit; cursor: pointer; line-height: 1.3; white-space: nowrap;
}
.tsg-btn:hover { background: rgba(255,255,255,0.06); }
.tsg-btn:disabled { opacity: 0.45; cursor: default; }
.tsg-btn.on, .tsg-btn[aria-pressed="true"] {
  color: var(--tsg-accent); border-color: rgba(79,208,127,0.45); background: rgba(79,208,127,0.12);
}
.tsg-live-btn { font-weight: 600; letter-spacing: 0.04em; }
.tsg-win-lbl { color: var(--tsg-dim); font-variant-numeric: tabular-nums; font-weight: 600; min-width: 2.5em; }
.tsg-status { color: var(--tsg-dim); font-size: 11.5px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 280px; }
.tsg-more-btn { display: none; }
.tsg-root.tsg-mobile .tsg-bar { gap: 4px; padding: 4px 6px; }
.tsg-root.tsg-mobile .tsg-bar-secondary { display: none; }
.tsg-root.tsg-mobile .tsg-more-btn { display: inline-flex; align-items: center; }
.tsg-root.tsg-mobile .tsg-status { max-width: 120px; font-size: 11px; }
.tsg-mobile-drawer {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 6px 8px; border-bottom: 1px solid var(--tsg-border); background: var(--tsg-panel); flex: 0 0 auto;
}
.tsg-mobile-drawer[hidden], .tsg-popover[hidden] { display: none; }
.tsg-popover {
  position: absolute; top: 36px; left: 8px; z-index: 300;
  background: var(--tsg-panel); color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 6px; padding: 10px 12px; box-shadow: 0 10px 28px rgba(0,0,0,0.48);
  display: flex; flex-direction: column; gap: 8px;
  max-width: min(520px, calc(100% - 16px)); max-height: calc(100% - 48px); overflow: auto;
}
.tsg-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 10px; }
.tsg-row label { display: inline-flex; align-items: center; gap: 4px; cursor: pointer; }
.tsg-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.tsg-presets { display: inline-flex; flex-wrap: wrap; gap: 4px; }
.tsg-preset-btn { padding: 1px 6px; font-size: 11px; }
.tsg-lim-row { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-lim-lbl { min-width: 96px; font-weight: 600; white-space: nowrap; }
.tsg-lim-in {
  width: 74px; font: inherit; background: var(--tsg-input); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 3px; padding: 2px 6px;
}
.tsg-lim-in.is-invalid { border-color: var(--tsg-danger); background: rgba(248,113,113,0.14); }
.tsg-lim-foot { display: flex; align-items: center; gap: 8px; padding-top: 4px; border-top: 1px solid var(--tsg-border); }
.tsg-lim-err { color: var(--tsg-danger); font-size: 11px; }
`;
function acquireShellStyle() {
  shellStyleRefs++;
  if (typeof document === "undefined" || document.getElementById(SHELL_STYLE_ID)) return;
  const st = document.createElement("style");
  st.id = SHELL_STYLE_ID;
  st.textContent = TSGRAPH_SHELL_CSS;
  document.head.appendChild(st);
}
function releaseShellStyle() {
  shellStyleRefs = Math.max(0, shellStyleRefs - 1);
  if (shellStyleRefs === 0 && typeof document !== "undefined") document.getElementById(SHELL_STYLE_ID)?.remove();
}
var TimeSeriesGraphView = class {
  constructor(container, config = {}, dataSource = null, opts = {}) {
    if (!container) throw new Error("TimeSeriesGraphView: container element is required");
    acquireTsGraphStyle();
    acquireShellStyle();
    this.container = container;
    this.config = normalizeConfig(config);
    this.config.ui = {
      title: "",
      showToolbar: true,
      showChannels: true,
      showLimits: true,
      showLiveLock: true,
      showWindowSlider: true,
      showWindowPresets: true,
      showTiers: false,
      showExport: false,
      extraActions: [],
      mobileBreakpointPx: 640,
      ...this.config.ui || {}
    };
    this.dataSource = dataSource || null;
    this._popoverHost = opts.popoverHost || null;
    this._onViewChangeCb = opts.onViewChange || null;
    this._onLiveChangeCb = opts.onLiveChange || null;
    this._onMarkerPickCb = opts.onMarkerPick || null;
    this._onWindowChangeCb = opts.onWindowChange || null;
    this._syncingSlider = false;
    this._unsubDs = null;
    this._ro = null;
    this._ac = new AbortController();
    this._buildDom();
    this.chart = new LockStepChartGroup(this._plotArea, {
      config: this.config,
      dataSource: this.dataSource,
      inspectBarEl: this._inspectBar,
      onMarkerPick: (pick) => this._onMarkerPickCb?.(pick),
      onLiveChange: (live) => {
        this._paintLiveBtn(live);
        this._onLiveChangeCb?.(live);
      },
      onWindowChange: (span) => {
        this._syncWindowUi(span);
        this._onWindowChangeCb?.(span);
      },
      onViewChange: (view) => {
        this.dataSource?.requestViewport?.(view.fromUs, view.toUs, {
          plotPx: this.chart.lastView?.plotPx || 600,
          immediate: false
        });
        this._onViewChangeCb?.(view);
      }
    });
    this._wireControls();
    this._wireResponsive();
    this._bindDataSource(this.dataSource);
    this._kbd = attachGraphKeyboard(this.chart, {
      scopeEl: this.container,
      plotEl: this._plotArea,
      anchorEl: this._channelsBtn || this._bar || this._plotArea,
      popoverHost: this._popoverHost || null,
      paneId: `${this.config?.id || "tsgraph"}-chpicker`,
      canFollowLive: () => !!this.config?.ui?.showLiveLock,
      onChannelsChange: () => {
        this._rebuildChannelsPopover();
        this._rebuildLimitsPopover();
      },
      onLimitsReset: () => {
        this._rebuildLimitsPopover();
      },
      onViewAction: () => {
        this._paintLiveBtn(this.chart.live);
        this._syncWindowUi(this.chart.windowSeconds);
      },
      onActiveChange: () => {
        this._onActiveChange?.(!!this._kbd?.isActive);
      }
    });
    this._paintLiveBtn(this.chart.live);
    this._syncWindowUi(this.chart.windowSeconds);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
  }
  get keyboard() {
    return this._kbd;
  }
  listChannels() {
    return this.chart.listChannels();
  }
  setChannelVisible(id, visible) {
    const next = this.chart.setChannelVisible(id, visible);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    return next;
  }
  toggleChannel(id) {
    const next = this.chart.toggleChannel(id);
    if (next !== null) {
      this._rebuildChannelsPopover();
      this._rebuildLimitsPopover();
    }
    return next;
  }
  attachKeys(keys) {
    this._kbd?.attachKeys(keys);
    return this;
  }
  openChannelPicker(anchor = null) {
    return this._kbd?.openChannelPicker(anchor || this._channelsBtn || this._plotArea) || null;
  }
  hints(extra = []) {
    return standardGraphHints({
      active: !!this._kbd?.isActive,
      hasChannels: (this.config?.series?.length || 0) > 0,
      canFollow: !!this.config?.ui?.showLiveLock,
      extra
    });
  }
  _buildDom() {
    const ui = this.config.ui;
    const windows = this.config.timeline.windows;
    const defIdx = nearestWindowIndex(this.config.timeline.defaultWindowSec, windows);
    this.container.innerHTML = `
      <div class="tsg-root" data-theme="dark">
        <div class="tsg-bar"${ui.showToolbar ? "" : " hidden"}>
          <span class="tsg-bar-slot tsg-slot-left"></span>
          <button type="button" class="tsg-btn tsg-live-btn" aria-pressed="${this.config.timeline.liveLock ? "true" : "false"}"${ui.showLiveLock ? "" : " hidden"}>Live</button>
          <span class="tsg-win-lbl">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
          <button type="button" class="tsg-btn tsg-channels-btn"${ui.showChannels ? "" : " hidden"}>Channels \u25BE</button>
          <button type="button" class="tsg-btn tsg-limits-btn"${ui.showLimits ? "" : " hidden"}>Limits \u25BE</button>
          <span class="tsg-bar-secondary">
            <button type="button" class="tsg-btn tsg-export-btn"${ui.showExport ? "" : " hidden"}>Export CSV</button>
            <span class="tsg-extra-actions"></span>
          </span>
          <button type="button" class="tsg-btn tsg-more-btn" aria-expanded="false">More \u25BE</button>
          <span class="tsg-spacer"></span>
          <span class="tsg-bar-slot tsg-slot-right"></span>
          <span class="tsg-status"></span>
        </div>
        <div class="tsg-mobile-drawer" hidden></div>
        <div class="tsg-popover tsg-channels-pop" hidden>
          <div class="tsg-row tsg-pop-chans"></div>
          <div class="tsg-row tsg-pop-win"${ui.showWindowSlider ? "" : " hidden"}>
            <label>Window <input type="range" class="tsg-win-slider" min="0" max="${Math.max(0, windows.length - 1)}" value="${defIdx}"></label>
            <span class="tsg-win-val">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
            <span class="tsg-presets"></span>
          </div>
          <div class="tsg-row tsg-pop-locks"></div>
          <div class="tsg-row tsg-pop-markers"></div>
          <div class="tsg-row tsg-pop-extra"></div>
        </div>
        <div class="tsg-popover tsg-limits-pop" hidden></div>
        <div class="tsg-inspect-bar" hidden></div>
        <div class="tsg-plot-area"></div>
      </div>
    `;
    const q = (s) => this.container.querySelector(s);
    this._root = q(".tsg-root");
    this._bar = q(".tsg-bar");
    this._slotLeft = q(".tsg-slot-left");
    this._slotRight = q(".tsg-slot-right");
    this._liveBtn = q(".tsg-live-btn");
    this._winLbl = q(".tsg-win-lbl");
    this._channelsBtn = q(".tsg-channels-btn");
    this._limitsBtn = q(".tsg-limits-btn");
    this._exportBtn = q(".tsg-export-btn");
    this._extraWrap = q(".tsg-extra-actions");
    this._moreBtn = q(".tsg-more-btn");
    this._mobileDrawer = q(".tsg-mobile-drawer");
    this._statusEl = q(".tsg-status");
    this._channelsPop = q(".tsg-channels-pop");
    this._popChans = q(".tsg-pop-chans");
    this._popWin = q(".tsg-pop-win");
    this._slider = q(".tsg-win-slider");
    this._winVal = q(".tsg-win-val");
    this._presetsEl = q(".tsg-presets");
    this._popLocks = q(".tsg-pop-locks");
    this._popMarkers = q(".tsg-pop-markers");
    this._popExtra = q(".tsg-pop-extra");
    this._limitsPop = q(".tsg-limits-pop");
    this._inspectBar = q(".tsg-inspect-bar");
    this._plotArea = q(".tsg-plot-area");
    this._renderExtraActions();
    this._renderPresets();
  }
  get leftSlot() {
    return this._slotLeft;
  }
  get rightSlot() {
    return this._slotRight;
  }
  get toolbarEl() {
    return this._bar;
  }
  get settingsExtraSlot() {
    return this._popExtra;
  }
  get plotAreaEl() {
    return this._plotArea;
  }
  setStatus(text) {
    if (this._statusEl) this._statusEl.textContent = String(text || "");
  }
  _renderExtraActions() {
    const actions = this.config.ui.extraActions || [];
    const mkButtons = () => actions.map((act) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = `tsg-btn ${act.className || ""}`.trim();
      if (act.id) btn.dataset.action = act.id;
      btn.textContent = act.label || act.id || "Action";
      if (act.title) btn.title = act.title;
      btn.addEventListener("click", () => act.onClick?.(this, btn));
      return btn;
    });
    this._extraWrap?.replaceChildren?.(...mkButtons());
    if (this._mobileDrawer) {
      const drawerBtns = mkButtons();
      if (this.config.ui.showExport) {
        const exp = document.createElement("button");
        exp.type = "button";
        exp.className = "tsg-btn";
        exp.textContent = "Export CSV";
        exp.addEventListener("click", () => this.exportCsv());
        drawerBtns.unshift(exp);
      }
      this._mobileDrawer.replaceChildren(...drawerBtns);
      if (this._moreBtn) this._moreBtn.hidden = drawerBtns.length === 0;
    }
  }
  _renderPresets() {
    if (!this._presetsEl || !this.config.ui.showWindowPresets) return;
    const windows = this.config.timeline.windows;
    const pick = [1, 10, 60, 300, 3600].filter((w) => windows.includes(w));
    const list = pick.length ? pick : windows.slice(0, 5);
    this._presetsEl.replaceChildren(...list.map((sec) => {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "tsg-btn tsg-preset-btn";
      b.textContent = formatSpanLabel(sec);
      b.addEventListener("click", () => this.setWindowSeconds(sec));
      return b;
    }));
  }
  _wireControls() {
    const sig = this._ac.signal;
    this._liveBtn?.addEventListener("click", () => {
      this.setLiveLock(!this.chart.live);
    }, { signal: sig });
    this._channelsBtn?.addEventListener("click", (e) => {
      e.stopPropagation();
      this._togglePopover("channels");
    }, { signal: sig });
    this._limitsBtn?.addEventListener("click", (e) => {
      e.stopPropagation();
      this._togglePopover("limits");
    }, { signal: sig });
    this._exportBtn?.addEventListener("click", () => this.exportCsv(), { signal: sig });
    this._moreBtn?.addEventListener("click", () => {
      const open = this._mobileDrawer.hidden;
      this._mobileDrawer.hidden = !open;
      this._moreBtn.setAttribute("aria-expanded", open ? "true" : "false");
      this.resize();
    }, { signal: sig });
    this._slider?.addEventListener("input", () => {
      if (this._syncingSlider) return;
      const windows = this.config.timeline.windows;
      const idx = Math.max(0, Math.min(windows.length - 1, parseInt(this._slider.value, 10) || 0));
      this.setWindowSeconds(windows[idx]);
    }, { signal: sig });
    if (typeof document !== "undefined") {
      document.addEventListener("click", (e) => {
        if (this._popoverHost) return;
        if (!this._channelsPop.hidden && !this._channelsPop.contains(e.target) && e.target !== this._channelsBtn) {
          this._channelsPop.hidden = true;
        }
        if (!this._limitsPop.hidden && !this._limitsPop.contains(e.target) && e.target !== this._limitsBtn) {
          this._limitsPop.hidden = true;
        }
      }, { signal: sig });
    }
  }
  _wireResponsive() {
    const check = () => {
      const w = this.container?.clientWidth || 0;
      const bp = this.config.ui.mobileBreakpointPx || 640;
      if (w > 0) this._root?.classList?.toggle("tsg-mobile", w < bp);
    };
    check();
    if (typeof ResizeObserver === "function") {
      this._ro = new ResizeObserver(() => {
        check();
        this.chart.resize();
      });
      this._ro.observe(this.container);
    }
  }
  _togglePopover(which) {
    if (which === "channels") {
      this._rebuildChannelsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._channelsBtn, this._channelsPop, "tsg-channels");
        return;
      }
      const next = this._channelsPop.hidden;
      this._limitsPop.hidden = true;
      this._channelsPop.hidden = !next;
    } else if (which === "limits") {
      this._rebuildLimitsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._limitsBtn, this._limitsPop, "tsg-limits");
        return;
      }
      const next = this._limitsPop.hidden;
      this._channelsPop.hidden = true;
      this._limitsPop.hidden = !next;
    }
  }
  _paintLiveBtn(live) {
    if (!this._liveBtn) return;
    this._liveBtn.setAttribute("aria-pressed", live ? "true" : "false");
    this._liveBtn.textContent = live ? "Live Lock" : "Paused";
  }
  _syncWindowUi(spanSeconds) {
    const lbl = formatSpanLabel(spanSeconds);
    if (this._winLbl) this._winLbl.textContent = lbl;
    if (this._winVal) this._winVal.textContent = lbl;
    if (this._slider) {
      const idx = nearestWindowIndex(spanSeconds, this.config.timeline.windows);
      this._syncingSlider = true;
      try {
        this._slider.value = String(idx);
      } finally {
        this._syncingSlider = false;
      }
    }
  }
  _syncLimitsHighlight() {
    this._limitsBtn?.classList?.toggle("on", this.chart.hasCustomLimits());
  }
  _rebuildChannelsPopover() {
    if (!this._popChans) return;
    const chips = [];
    for (const s of this.config.series) {
      const lbl = document.createElement("label");
      lbl.className = "tsg-chip";
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.dataset.series = s.id;
      cb.checked = this.chart.isSeriesVisible(s.id);
      cb.addEventListener("change", () => {
        this.chart.setSeriesVisible(s.id, cb.checked);
        this._rebuildLimitsPopover();
        this.render({ force: true });
      });
      const dot2 = document.createElement("span");
      dot2.className = "tsg-dot";
      dot2.style.background = s.color;
      lbl.append(cb, dot2, document.createTextNode(s.chipLabel || s.label));
      chips.push(lbl);
    }
    this._popChans.replaceChildren(...chips);
    const locks = [];
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const lbl = document.createElement("label");
        const cb = document.createElement("input");
        cb.type = "checkbox";
        cb.dataset.axis = ax.limitKey;
        cb.checked = this.chart.isAxisLocked(ax.limitKey);
        cb.addEventListener("change", () => {
          this.chart.setAxisLock(ax.limitKey, cb.checked);
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        const text = sub.axes.length > 1 ? `Lock ${sub.plot.label} (${ax.spec.label || ax.spec.id})` : ax.spec.lockLabel;
        lbl.append(cb, document.createTextNode(text));
        locks.push(lbl);
      }
    }
    this._popLocks?.replaceChildren?.(...locks);
    const mNodes = [];
    for (const m of this.config.markers) {
      const lbl = document.createElement("label");
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.dataset.marker = m.id;
      cb.checked = this.chart.isMarkerVisible(m.id);
      cb.addEventListener("change", () => {
        this.chart.setMarkerVisible(m.id, cb.checked);
        this.render({ force: true });
      });
      lbl.append(cb, document.createTextNode(m.label));
      mNodes.push(lbl);
    }
    if (this._popMarkers) {
      this._popMarkers.hidden = mNodes.length === 0;
      this._popMarkers.replaceChildren(...mNodes);
    }
    this._syncLimitsHighlight();
  }
  _rebuildLimitsPopover() {
    if (!this._limitsPop) return;
    const rows = [];
    const errEl = document.createElement("span");
    errEl.className = "tsg-lim-err";
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const key = ax.limitKey;
        const lim = this.chart.getAxisLimit(key);
        const row = document.createElement("div");
        row.className = "tsg-lim-row";
        const lbl = document.createElement("span");
        lbl.className = "tsg-lim-lbl";
        const sideTag = sub.axes.length > 1 ? ` [${ax.spec.side === "right" ? "R" : "L"}]` : "";
        const unitTag = ax.spec.unit ? ` (${ax.spec.unit})` : "";
        lbl.textContent = `${sub.plot.label}${sub.axes.length > 1 ? ` \xB7 ${ax.spec.label || ax.spec.id}` : ""}${unitTag}${sideTag}`;
        const minIn = document.createElement("input");
        minIn.type = "number";
        minIn.step = "any";
        minIn.placeholder = "Auto";
        minIn.className = "tsg-lim-in";
        if (lim.mode !== "auto" && lim.min !== null && Number.isFinite(lim.min)) {
          minIn.value = String(Number(lim.min.toFixed(4)));
        }
        const maxIn = document.createElement("input");
        maxIn.type = "number";
        maxIn.step = "any";
        maxIn.placeholder = "Auto";
        maxIn.className = "tsg-lim-in";
        if (lim.mode !== "auto" && lim.max !== null && Number.isFinite(lim.max)) {
          maxIn.value = String(Number(lim.max.toFixed(4)));
        }
        const apply = () => {
          const minStr = minIn.value.trim();
          const maxStr = maxIn.value.trim();
          const minVal = minStr !== "" && Number.isFinite(Number(minStr)) ? Number(minStr) : null;
          const maxVal = maxStr !== "" && Number.isFinite(Number(maxStr)) ? Number(maxStr) : null;
          if (minVal !== null && maxVal !== null && maxVal <= minVal) {
            minIn.classList.add("is-invalid");
            maxIn.classList.add("is-invalid");
            errEl.textContent = `${lbl.textContent}: Max must be > Min`;
            return;
          }
          minIn.classList.remove("is-invalid");
          maxIn.classList.remove("is-invalid");
          errEl.textContent = "";
          this.chart.setAxisLimit(key, minVal === null && maxVal === null ? { mode: "auto" } : { mode: "manual", min: minVal, max: maxVal });
          this._syncLimitsHighlight();
          this.render({ force: true });
        };
        minIn.addEventListener("input", apply);
        maxIn.addEventListener("input", apply);
        const lockBtn = document.createElement("button");
        lockBtn.type = "button";
        lockBtn.className = "tsg-btn";
        lockBtn.textContent = "Lock";
        lockBtn.addEventListener("click", () => {
          const [curMin, curMax] = ax.yRange || [0, 1];
          const rMin = Number(curMin.toFixed(4));
          const rMax = Number(curMax.toFixed(4));
          minIn.value = String(rMin);
          maxIn.value = String(rMax);
          this.chart.setAxisLimit(key, { mode: "manual", min: rMin, max: rMax });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        const autoBtn = document.createElement("button");
        autoBtn.type = "button";
        autoBtn.className = "tsg-btn";
        autoBtn.textContent = "Auto";
        autoBtn.addEventListener("click", () => {
          minIn.value = "";
          maxIn.value = "";
          this.chart.setAxisLimit(key, { mode: "auto" });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        row.append(lbl, minIn, maxIn, lockBtn, autoBtn);
        rows.push(row);
      }
    }
    const foot = document.createElement("div");
    foot.className = "tsg-lim-foot";
    const resetBtn = document.createElement("button");
    resetBtn.type = "button";
    resetBtn.className = "tsg-btn";
    resetBtn.textContent = "Reset all to Auto";
    resetBtn.addEventListener("click", () => {
      this.chart.resetAllAxisLimits();
      this._rebuildLimitsPopover();
      this._syncLimitsHighlight();
      this.render({ force: true });
    });
    foot.append(resetBtn, errEl);
    rows.push(foot);
    this._limitsPop.replaceChildren(...rows);
    this._syncLimitsHighlight();
  }
  _bindDataSource(ds) {
    this._unsubDs?.();
    this._unsubDs = null;
    if (ds && typeof ds.onUpdate === "function") {
      this._unsubDs = ds.onUpdate(() => {
        this.chart.dirty = true;
      });
    }
  }
  // --- Public Imperative API ---
  setConfig(cfg) {
    this.config = normalizeConfig(cfg);
    this.chart.setConfig(this.config, { force: true });
    this._renderExtraActions();
    this._renderPresets();
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setDataSource(ds, { fitRange = false } = {}) {
    this.dataSource = ds || null;
    this.chart.setDataSource(this.dataSource);
    this._bindDataSource(this.dataSource);
    if (fitRange && ds?.getBounds) {
      const b = ds.getBounds();
      if (b.endUs > b.startUs) {
        this.chart.showWholeRange((b.endUs - b.startUs) * 1e-6);
      }
    }
    this.render({ force: true });
  }
  setLiveLock(bool) {
    this.chart.setLiveLock(bool);
    this._paintLiveBtn(this.chart.live);
    this.render({ force: true });
  }
  setWindowSeconds(sec) {
    this.chart.setWindowSeconds(sec);
    this._syncWindowUi(this.chart.windowSeconds);
    this.render({ force: true });
  }
  setViewRange(xMin, xMax) {
    this.chart.setViewRange(xMin, xMax);
    this.render({ force: true });
  }
  addPlot(plotSpec) {
    this.config = addPlotToConfig(this.config, plotSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  removePlot(plotId) {
    this.config = removePlotFromConfig(this.config, plotId);
    this.chart.removePlot(plotId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  addSeries(seriesSpec) {
    this.config = addSeriesToConfig(this.config, seriesSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  removeSeries(seriesId) {
    this.config = removeSeriesFromConfig(this.config, seriesId);
    this.chart.removeSeries(seriesId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setPlotRatios(ratios) {
    this.chart.setPlotRatios(ratios);
  }
  getPlotRatios() {
    return this.chart.getPlotRatios();
  }
  setSeriesVisible(id, vis) {
    this.chart.setSeriesVisible(id, vis);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setMarkerVisible(id, vis) {
    this.chart.setMarkerVisible(id, vis);
    this.render({ force: true });
  }
  setAxisLimit(key, spec) {
    const ok = this.chart.setAxisLimit(key, spec);
    if (ok) {
      this._syncLimitsHighlight();
      this.render({ force: true });
    }
    return ok;
  }
  resetAllAxisLimits() {
    this.chart.resetAllAxisLimits();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  exportCsv(filename = "tsgraph-export.csv") {
    const last = this.chart._lastSeries;
    if (!last || !last.xs?.length) return null;
    const vis = this.config.series.filter((s) => this.chart.isSeriesVisible(s.id));
    const blob = exportSeriesCsvBlob({ xs: last.xs, ysById: last.ysById, series: vis });
    if (typeof document !== "undefined") downloadCsvBlob(filename, blob);
    return blob;
  }
  render(opts = null) {
    if (!opts?.force && !this.chart.dirty) return false;
    this.chart.dirty = false;
    return this.chart.update(opts);
  }
  resize() {
    this.chart.resize();
  }
  saveState() {
    const visibleSeries = {};
    for (const s of this.config.series) visibleSeries[s.id] = this.chart.isSeriesVisible(s.id);
    const limits = {};
    for (const sub of this.chart.subplots) {
      for (const ax of sub.axes) {
        const lim = this.chart.getAxisLimit(ax.limitKey);
        if (lim.mode !== "auto") limits[ax.limitKey] = lim;
      }
    }
    return {
      liveLock: this.chart.live,
      windowSeconds: this.chart.windowSeconds,
      xMin: this.chart.xMin,
      xMax: this.chart.xMax,
      ratios: this.chart.getPlotRatios(),
      visibleSeries,
      limits
    };
  }
  restoreState(st) {
    if (!st || typeof st !== "object") return;
    if (st.visibleSeries && typeof st.visibleSeries === "object") {
      for (const [id, v] of Object.entries(st.visibleSeries)) {
        this.chart.setSeriesVisible(id, !!v);
      }
    }
    if (st.limits && typeof st.limits === "object") {
      for (const [k, lim] of Object.entries(st.limits)) {
        this.chart.setAxisLimit(k, lim);
      }
    }
    if (st.ratios) this.chart.setPlotRatios(st.ratios, { persist: false });
    if (Number.isFinite(st.windowSeconds)) this.chart.setWindowSeconds(st.windowSeconds);
    if (st.liveLock === false && Number.isFinite(st.xMin) && Number.isFinite(st.xMax) && st.xMax > st.xMin) {
      this.chart.setViewRange(st.xMin, st.xMax);
    } else if (typeof st.liveLock === "boolean") {
      this.chart.setLiveLock(st.liveLock);
    }
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  dispose() {
    this._kbd?.dispose?.();
    this._ac.abort();
    this._ro?.disconnect?.();
    this._ro = null;
    this._unsubDs?.();
    this._unsubDs = null;
    this.chart.destroy();
    releaseShellStyle();
    releaseTsGraphStyle();
  }
};
function createTimeSeriesGraph(container, config = {}, dataSource = null, opts = {}) {
  return new TimeSeriesGraphView(container, config, dataSource, opts);
}
export {
  BackendLodDataSource,
  CH_ENERGY,
  CH_IDX_ENERGY,
  CH_IDX_POWER,
  CanvasPlot,
  DEFAULT_MAX_CAP,
  DEFAULT_PALETTE,
  DESKTOP_RAM_LIMIT_BYTES,
  ENERGY_MAX_GAP_S,
  GraphKeyboard,
  HistBudget,
  HistStore,
  LOADING,
  LiveRingDataSource,
  LockStepChartGroup,
  MAX_SPAN_SECONDS,
  MIN_SPAN_SECONDS,
  MOBILE_RAM_LIMIT_BYTES,
  MemoryDataSource,
  NODATA,
  OfflineDataSource,
  REFINING,
  SampleRing2 as SampleRing,
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  TIER_MASK_COARSE,
  TIER_MASK_HIGH_RES,
  TIMESTAMP_FORMATS,
  TSGRAPH_CSS,
  TSGRAPH_STYLE_ID,
  TimeSeriesGraphView,
  UPLOT_CSS,
  ViewportLoader,
  WINDOW_LABELS,
  WINDOW_OPTIONS,
  acquireTsGraphStyle,
  addPlotToConfig,
  addSeriesToConfig,
  applyHighResCap,
  attachGraphKeyboard,
  buildLiteSeries,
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
  clamp,
  classifyTouchGesture,
  clearSerial,
  computePinchRange,
  coverageBands,
  createIdbCache,
  createTimeSeriesGraph,
  csvHeader,
  defaultRamLimitBytes,
  deriveSeries,
  detectOffscreenClipping,
  diskUsage,
  downloadBlob,
  energyAt,
  enforceDiskBudget,
  exportCsv,
  fmtClock,
  fmtWallClock,
  formatElapsedTick,
  formatLinearTick,
  formatSeriesValue,
  formatSpanLabel,
  formatTimestamp,
  formatWallClockTick,
  generateLinearTicks,
  generateTimeTicks,
  getChunk,
  hasCoarseFallbackCovering,
  holeUs,
  idbAvailable,
  inferWallBaseMs,
  integrateEnergyWh,
  integrateSeries,
  isCoarsePointerDevice2 as isCoarsePointerDevice,
  isViewportFetchRelevant,
  listAll,
  listSession,
  loadPlotRatios,
  lowerBound,
  lowerBoundX,
  makeSplitter,
  mergeIntervals,
  nearestIndex,
  nearestWindowIndex,
  nextRequest,
  normalizeAxis,
  normalizeConfig,
  normalizeLimit,
  normalizeMarker,
  normalizePlot,
  normalizeSeries,
  openChannelPicker,
  overlaps,
  parseCsvDataset,
  persistPlotRatios,
  putChunk,
  releaseTsGraphStyle,
  removePlotFromConfig,
  removeSeriesFromConfig,
  requestPersist,
  resolveAxisYRange,
  retainLogPageChunk,
  ringCsv,
  ringLowerBound,
  runExport,
  sessKey,
  sessionBoundsFor,
  sourceTiersMask,
  standardGraphHints,
  stepUs,
  subtractIntervals,
  tierIndex,
  tiersOfMask,
  timestampHeader,
  totalLength,
  withGaps
};
