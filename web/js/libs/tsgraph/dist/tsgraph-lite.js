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
export {
  CanvasPlot,
  DEFAULT_MAX_CAP,
  DEFAULT_PALETTE,
  LiveRingDataSource,
  LockStepChartGroup,
  MAX_SPAN_SECONDS,
  MIN_SPAN_SECONDS,
  MemoryDataSource,
  MemoryDataSource as OfflineDataSource,
  SampleRing,
  TSGRAPH_CSS,
  TSGRAPH_STYLE_ID,
  WINDOW_LABELS,
  WINDOW_OPTIONS,
  acquireTsGraphStyle,
  addPlotToConfig,
  addSeriesToConfig,
  buildLiteSeries,
  clamp,
  classifyTouchGesture,
  computePinchRange,
  detectOffscreenClipping,
  fmtClock,
  fmtWallClock,
  formatElapsedTick,
  formatLinearTick,
  formatSeriesValue,
  formatSpanLabel,
  formatWallClockTick,
  generateLinearTicks,
  generateTimeTicks,
  isCoarsePointerDevice,
  loadPlotRatios,
  lowerBoundX,
  makeSplitter,
  nearestIndex,
  nearestWindowIndex,
  normalizeAxis,
  normalizeConfig,
  normalizeLimit,
  normalizeMarker,
  normalizePlot,
  normalizeSeries,
  persistPlotRatios,
  releaseTsGraphStyle,
  removePlotFromConfig,
  removeSeriesFromConfig,
  resolveAxisYRange,
  ringLowerBound,
  withGaps
};
