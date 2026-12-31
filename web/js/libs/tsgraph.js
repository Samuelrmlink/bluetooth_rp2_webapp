var __defProp = Object.defineProperty;
var __export = (target, all) => {
  for (var name in all)
    __defProp(target, name, { get: all[name], enumerable: true });
};

// web/js/libs/tsgraph/src/vendor/uplot.js
var uPlot = (function() {
  "use strict";
  const Ie = "u-off", hi = "u-label", zl = "width", Dl = "height", Pl = "top", di = "bottom", tl = "left", mn = "right", gn = "#000", pi = gn + "0", xn = "mousemove", mi = "mousedown", wn = "mouseup", gi = "mouseenter", xi = "mouseleave", wi = "dblclick", bi = "change", Ul = "dppxchange", bn = "--", el = typeof window < "u", _n = el ? document : null, ll = el ? window : null, ds = el ? navigator : null;
  let it, Vl;
  function Jt(t, l) {
    if (l != null) {
      let s = t.classList;
      !s.contains(l) && s.add(l);
    }
  }
  function vn(t, l) {
    let s = t.classList;
    s.contains(l) && s.remove(l);
  }
  function ht(t, l, s) {
    t.style[l] = s + "px";
  }
  function he(t, l, s, n) {
    let r = _n.createElement(t);
    return l != null && Jt(r, l), s != null && s.insertBefore(r, n), r;
  }
  function oe(t, l) {
    return he("div", t, l);
  }
  const _i = /* @__PURE__ */ new WeakMap();
  function we(t, l, s, n, r) {
    let c = "translate(" + l + "px," + s + "px)";
    c != _i.get(t) && (t.style.transform = c, _i.set(t, c), 0 > l || 0 > s || l > n || s > r ? Jt(t, Ie) : vn(t, Ie));
  }
  const vi = /* @__PURE__ */ new WeakMap();
  function ki(t, l, s) {
    let n = l + s;
    n != vi.get(t) && (vi.set(t, n), t.style.background = l, t.style.borderColor = s);
  }
  const yi = /* @__PURE__ */ new WeakMap();
  function Mi(t, l, s, n) {
    let r = l + "" + s;
    r != yi.get(t) && (yi.set(t, r), t.style.height = s + "px", t.style.width = l + "px", t.style.marginLeft = n ? -l / 2 + "px" : 0, t.style.marginTop = n ? -s / 2 + "px" : 0);
  }
  const kn = { passive: true }, ps = { ...kn, capture: true };
  function Le(t, l, s, n) {
    l.addEventListener(t, s, n ? ps : kn);
  }
  function yn(t, l, s) {
    l.removeEventListener(t, s, kn);
  }
  function de(t, l, s, n) {
    let r;
    s = s || 0;
    let c = 2147483647 >= (n = n || l.length - 1);
    for (; n - s > 1; ) r = c ? s + n >> 1 : Qt((s + n) / 2), t > l[r] ? s = r : n = r;
    return t - l[s] > l[n] - t ? n : s;
  }
  function Ti(t) {
    return (l, s, n) => {
      let r = -1, c = -1;
      for (let a = s; n >= a; a++) if (t(l[a])) {
        r = a;
        break;
      }
      for (let a = n; a >= s; a--) if (t(l[a])) {
        c = a;
        break;
      }
      return [r, c];
    };
  }
  el && (function t() {
    let l = devicePixelRatio;
    it != l && (it = l, Vl && yn(bi, Vl, t), Vl = matchMedia(`(min-resolution: ${it - 1e-3}dppx) and (max-resolution: ${it + 1e-3}dppx)`), Le(bi, Vl, t), ll.dispatchEvent(new CustomEvent(Ul)));
  })();
  const Si = (t) => t != null, Ei = (t) => t != null && t > 0, Bl = Ti(Si), ms = Ti(Ei);
  function $l(t, l, s, n) {
    let r = Pi(t), c = Pi(l);
    t == l && (r == -1 ? (t *= s, l /= s) : (t /= s, l *= s));
    let a = s == 10 ? ke : Ai, p = c == 1 ? se : Qt, g = (r == 1 ? Qt : se)(a(zt(t))), m = p(a(zt(l))), w = nl(s, g), h = nl(s, m);
    return s == 10 && (0 > g && (w = at(w, -g)), 0 > m && (h = at(h, -m))), n || s == 2 ? (t = w * r, l = h * c) : (t = Gi(t, w), l = ql(l, h)), [t, l];
  }
  function Mn(t, l, s, n) {
    let r = $l(t, l, s, n);
    return t == 0 && (r[0] = 0), l == 0 && (r[1] = 0), r;
  }
  const Tn = 0.1, zi = { mode: 3, pad: Tn }, Al = { pad: 0, soft: null, mode: 0 }, gs = { min: Al, max: Al };
  function Kl(t, l, s, n) {
    return Jl(s) ? Di(t, l, s) : (Al.pad = s, Al.soft = n ? 0 : null, Al.mode = n ? 3 : 0, Di(t, l, gs));
  }
  function lt(t, l) {
    return t ?? l;
  }
  function Di(t, l, s) {
    let n = s.min, r = s.max, c = lt(n.pad, 0), a = lt(r.pad, 0), p = lt(n.hard, -ut), g = lt(r.hard, ut), m = lt(n.soft, ut), w = lt(r.soft, -ut), h = lt(n.mode, 0), y = lt(r.mode, 0), A = l - t, S = ke(A), P = Bt(zt(t), zt(l)), V = ke(P), G = zt(V - S);
    (1e-24 > A || G > 10) && (A = 0, t != 0 && l != 0 || (A = 1e-24, h == 2 && m != ut && (c = 0), y == 2 && w != -ut && (a = 0)));
    let M = A || P || 1e3, j = ke(M), z = nl(10, Qt(j)), C = at(Gi(t - M * (A == 0 ? t == 0 ? 0.1 : 1 : c), z / 10), 24), E = m > t || h != 1 && (h != 3 || C > m) && (h != 2 || m > C) ? ut : m, $ = Bt(p, E > C && t >= E ? E : pe(E, C)), K = at(ql(l + M * (A == 0 ? l == 0 ? 0.1 : 1 : a), z / 10), 24), q = l > w || y != 1 && (y != 3 || w > K) && (y != 2 || K > w) ? -ut : w, Z = pe(g, K > q && q >= l ? q : Bt(q, K));
    return $ == Z && $ == 0 && (Z = 100), [$, Z];
  }
  const xs = new Intl.NumberFormat(el ? ds.language : "en-US"), Sn = (t) => xs.format(t), Zt = Math, Xl = Zt.PI, zt = Zt.abs, Qt = Zt.floor, Dt = Zt.round, se = Zt.ceil, pe = Zt.min, Bt = Zt.max, nl = Zt.pow, Pi = Zt.sign, ke = Zt.log10, Ai = Zt.log2, En = (t, l = 1) => Zt.asinh(t / l), ut = 1 / 0;
  function Wi(t) {
    return 1 + (0 | ke((t ^ t >> 31) - (t >> 31)));
  }
  function zn(t, l, s) {
    return pe(Bt(t, l), s);
  }
  function Ci(t) {
    return typeof t == "function";
  }
  function tt(t) {
    return Ci(t) ? t : () => t;
  }
  const Yi = (t) => t, Hi = (t, l) => l, ws = () => null, Fi = () => true, Ri = (t, l) => t == l, bs = /\.\d*?(?=9{6,}|0{6,})/gm, Oe = (t) => {
    if (Li(t) || ze.has(t)) return t;
    const l = "" + t, s = l.match(bs);
    if (s == null) return t;
    let n = s[0].length - 1;
    if (l.indexOf("e-") != -1) {
      let [r, c] = l.split("e");
      return +`${Oe(r)}e${c}`;
    }
    return at(t, n);
  };
  function Ne(t, l) {
    return Oe(at(Oe(t / l)) * l);
  }
  function ql(t, l) {
    return Oe(se(Oe(t / l)) * l);
  }
  function Gi(t, l) {
    return Oe(Qt(Oe(t / l)) * l);
  }
  function at(t, l = 0) {
    if (Li(t)) return t;
    let s = 10 ** l;
    return Dt(t * s * (1 + Number.EPSILON)) / s;
  }
  const ze = /* @__PURE__ */ new Map();
  function Ii(t) {
    return (("" + t).split(".")[1] || "").length;
  }
  function Wl(t, l, s, n) {
    let r = [], c = n.map(Ii);
    for (let a = l; s > a; a++) {
      let p = zt(a), g = at(nl(t, a), p);
      for (let m = 0; n.length > m; m++) {
        let w = t == 10 ? +`${n[m]}e${a}` : n[m] * g, h = (0 > a ? p : 0) + (c[m] > a ? c[m] : 0), y = t == 10 ? w : at(w, h);
        r.push(y), ze.set(y, h);
      }
    }
    return r;
  }
  const Cl = {}, Dn = [], il = [null, null], De = Array.isArray, Li = Number.isInteger;
  function Oi(t) {
    return typeof t == "string";
  }
  function Jl(t) {
    let l = false;
    if (t != null) {
      let s = t.constructor;
      l = s == null || s == Object;
    }
    return l;
  }
  function _s(t) {
    return t != null && typeof t == "object";
  }
  const vs = Object.getPrototypeOf(Uint8Array), Ni = "__proto__";
  function ol(t, l = Jl) {
    let s;
    if (De(t)) {
      let n = t.find((r) => r != null);
      if (De(n) || l(n)) {
        s = Array(t.length);
        for (let r = 0; t.length > r; r++) s[r] = ol(t[r], l);
      } else s = t.slice();
    } else if (t instanceof vs) s = t.slice();
    else if (l(t)) {
      s = {};
      for (let n in t) n != Ni && (s[n] = ol(t[n], l));
    } else s = t;
    return s;
  }
  function Tt(t) {
    let l = arguments;
    for (let s = 1; l.length > s; s++) {
      let n = l[s];
      for (let r in n) r != Ni && (Jl(t[r]) ? Tt(t[r], ol(n[r])) : t[r] = ol(n[r]));
    }
    return t;
  }
  function ks(t, l, s) {
    for (let n, r = 0, c = -1; l.length > r; r++) {
      let a = l[r];
      if (a > c) {
        for (n = a - 1; n >= 0 && t[n] == null; ) t[n--] = null;
        for (n = a + 1; s > n && t[n] == null; ) t[c = n++] = null;
      }
    }
  }
  const ys = typeof queueMicrotask > "u" ? (t) => Promise.resolve().then(t) : queueMicrotask, ji = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"], Ui = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];
  function Vi(t) {
    return t.slice(0, 3);
  }
  const Ms = Ui.map(Vi), Ts = ji.map(Vi), Ss = { MMMM: ji, MMM: Ts, WWWW: Ui, WWW: Ms };
  function Yl(t) {
    return (10 > t ? "0" : "") + t;
  }
  const Es = { YYYY: (t) => t.getFullYear(), YY: (t) => (t.getFullYear() + "").slice(2), MMMM: (t, l) => l.MMMM[t.getMonth()], MMM: (t, l) => l.MMM[t.getMonth()], MM: (t) => Yl(t.getMonth() + 1), M: (t) => t.getMonth() + 1, DD: (t) => Yl(t.getDate()), D: (t) => t.getDate(), WWWW: (t, l) => l.WWWW[t.getDay()], WWW: (t, l) => l.WWW[t.getDay()], HH: (t) => Yl(t.getHours()), H: (t) => t.getHours(), h: (t) => {
    let l = t.getHours();
    return l == 0 ? 12 : l > 12 ? l - 12 : l;
  }, AA: (t) => 12 > t.getHours() ? "AM" : "PM", aa: (t) => 12 > t.getHours() ? "am" : "pm", a: (t) => 12 > t.getHours() ? "a" : "p", mm: (t) => Yl(t.getMinutes()), m: (t) => t.getMinutes(), ss: (t) => Yl(t.getSeconds()), s: (t) => t.getSeconds(), fff: (t) => (function(l) {
    return (10 > l ? "00" : 100 > l ? "0" : "") + l;
  })(t.getMilliseconds()) };
  function Pn(t, l) {
    l = l || Ss;
    let s, n = [], r = /\{([a-z]+)\}|[^{]+/gi;
    for (; s = r.exec(t); ) n.push(s[0][0] == "{" ? Es[s[1]] : s[0]);
    return (c) => {
      let a = "";
      for (let p = 0; n.length > p; p++) a += typeof n[p] == "string" ? n[p] : n[p](c, l);
      return a;
    };
  }
  const zs = new Intl.DateTimeFormat().resolvedOptions().timeZone, Bi = (t) => t % 1 == 0, Zl = [1, 2, 2.5, 5], Ds = Wl(10, -32, 0, Zl), $i = Wl(10, 0, 32, Zl), Ps = $i.filter(Bi), je = Ds.concat($i), Ki = "{YYYY}", Xi = `
` + Ki, qi = "{M}/{D}", Hl = `
` + qi, Ql = Hl + "/{YY}", Ji = "{aa}", sl = "{h}:{mm}" + Ji, Zi = `
` + sl, Qi = ":{ss}", st = null;
  function to(t) {
    let l = 1e3 * t, s = 60 * l, n = 60 * s, r = 24 * n, c = 30 * r, a = 365 * r;
    return [(t == 1 ? Wl(10, 0, 3, Zl).filter(Bi) : Wl(10, -3, 0, Zl)).concat([l, 5 * l, 10 * l, 15 * l, 30 * l, s, 5 * s, 10 * s, 15 * s, 30 * s, n, 2 * n, 3 * n, 4 * n, 6 * n, 8 * n, 12 * n, r, 2 * r, 3 * r, 4 * r, 5 * r, 6 * r, 7 * r, 8 * r, 9 * r, 10 * r, 15 * r, c, 2 * c, 3 * c, 4 * c, 6 * c, a, 2 * a, 5 * a, 10 * a, 25 * a, 50 * a, 100 * a]), [[a, Ki, st, st, st, st, st, st, 1], [28 * r, "{MMM}", Xi, st, st, st, st, st, 1], [r, qi, Xi, st, st, st, st, st, 1], [n, "{h}" + Ji, Ql, st, Hl, st, st, st, 1], [s, sl, Ql, st, Hl, st, st, st, 1], [l, Qi, Ql + " " + sl, st, Hl + " " + sl, st, Zi, st, 1], [t, Qi + ".{fff}", Ql + " " + sl, st, Hl + " " + sl, st, Zi, st, 1]], function(p) {
      return (g, m, w, h, y, A) => {
        let S = [], P = y >= a, V = y >= c && a > y, G = p(w), M = at(G * t, 3), j = An(G.getFullYear(), P ? 0 : G.getMonth(), V || P ? 1 : G.getDate()), z = at(j * t, 3);
        if (V || P) {
          let C = V ? y / c : 0, E = P ? y / a : 0, $ = M == z ? M : at(An(j.getFullYear() + E, j.getMonth() + C, 1) * t, 3), K = new Date(Dt($ / t)), q = K.getFullYear(), Z = K.getMonth();
          for (let W = 0; h >= $; W++) {
            let F = An(q + E * W, Z + C * W, 1), O = F - p(at(F * t, 3));
            $ = at((+F + O) * t, 3), $ > h || S.push($);
          }
        } else {
          let C = r > y ? y : r, E = z + (Qt(w) - Qt(M)) + ql(M - z, C);
          S.push(E);
          let $ = p(E), K = $.getHours() + $.getMinutes() / s + $.getSeconds() / n, q = y / n, Z = A / g.axes[m]._space;
          for (; E = at(E + y, t == 1 ? 0 : 3), h >= E; ) if (q > 1) {
            let W = Qt(at(K + q, 6)) % 24, F = p(E).getHours() - W;
            F > 1 && (F = -1), E -= F * n, K = (K + q) % 24, 0.7 > at((E - S[S.length - 1]) / y, 3) * Z || S.push(E);
          } else S.push(E);
        }
        return S;
      };
    }];
  }
  const [As, Ws, Cs] = to(1), [Ys, Hs, Fs] = to(1e-3);
  function eo(t, l) {
    return t.map((s) => s.map((n, r) => r == 0 || r == 8 || n == null ? n : l(r == 1 || s[8] == 0 ? n : s[1] + n)));
  }
  function lo(t, l) {
    return (s, n, r, c, a) => {
      let p, g, m, w, h, y, A = l.find((S) => a >= S[0]) || l[l.length - 1];
      return n.map((S) => {
        let P = t(S), V = P.getFullYear(), G = P.getMonth(), M = P.getDate(), j = P.getHours(), z = P.getMinutes(), C = P.getSeconds(), E = V != p && A[2] || G != g && A[3] || M != m && A[4] || j != w && A[5] || z != h && A[6] || C != y && A[7] || A[1];
        return p = V, g = G, m = M, w = j, h = z, y = C, E(P);
      });
    };
  }
  function An(t, l, s) {
    return new Date(t, l, s);
  }
  function no(t, l) {
    return l(t);
  }
  function io(t, l) {
    return (s, n, r, c) => c == null ? bn : l(t(n));
  }
  Wl(2, -53, 53, [1]);
  const Rs = { show: true, live: true, isolate: false, mount: () => {
  }, markers: { show: true, width: 2, stroke: function(t, l) {
    let s = t.series[l];
    return s.width ? s.stroke(t, l) : s.points.width ? s.points.stroke(t, l) : null;
  }, fill: function(t, l) {
    return t.series[l].fill(t, l);
  }, dash: "solid" }, idx: null, idxs: null, values: [] }, Wn = [0, 0];
  function tn(t, l, s, n = true) {
    return (r) => {
      r.button == 0 && (!n || r.target == l) && s(r);
    };
  }
  function Cn(t, l, s, n = true) {
    return (r) => {
      (!n || r.target == l) && s(r);
    };
  }
  const Gs = { show: true, x: true, y: true, lock: false, move: function(t, l, s) {
    return Wn[0] = l, Wn[1] = s, Wn;
  }, points: { one: false, show: function(t, l) {
    let s = t.cursor.points, n = oe(), r = s.size(t, l);
    ht(n, zl, r), ht(n, Dl, r);
    let c = r / -2;
    ht(n, "marginLeft", c), ht(n, "marginTop", c);
    let a = s.width(t, l, r);
    return a && ht(n, "borderWidth", a), n;
  }, size: function(t, l) {
    return t.series[l].points.size;
  }, width: 0, stroke: function(t, l) {
    let s = t.series[l].points;
    return s._stroke || s._fill;
  }, fill: function(t, l) {
    let s = t.series[l].points;
    return s._fill || s._stroke;
  } }, bind: { mousedown: tn, mouseup: tn, click: tn, dblclick: tn, mousemove: Cn, mouseleave: Cn, mouseenter: Cn }, drag: { setScale: true, x: true, y: false, dist: 0, uni: null, click: (t, l) => {
    l.stopPropagation(), l.stopImmediatePropagation();
  }, _x: false, _y: false }, focus: { dist: (t, l, s, n, r) => n - r, prox: -1, bias: 0 }, hover: { skip: [void 0], prox: null, bias: 0 }, left: -10, top: -10, idx: null, dataIdx: null, idxs: null, event: null }, oo = { show: true, stroke: "rgba(0,0,0,0.07)", width: 2 }, Yn = Tt({}, oo, { filter: Hi }), so = Tt({}, Yn, { size: 10 }), ro = Tt({}, oo, { show: false }), Hn = '12px system-ui, -apple-system, "Segoe UI", Roboto, "Helvetica Neue", Arial, "Noto Sans", sans-serif, "Apple Color Emoji", "Segoe UI Emoji", "Segoe UI Symbol", "Noto Color Emoji"', uo = "bold " + Hn, ao = { show: true, scale: "x", stroke: gn, space: 50, gap: 5, alignTo: 1, size: 50, labelGap: 0, labelSize: 30, labelFont: uo, side: 2, grid: Yn, ticks: so, border: ro, font: Hn, lineGap: 1.5, rotate: 0 }, fo = { show: true, scale: "x", auto: false, sorted: 1, min: ut, max: -ut, idxs: [] };
  function Is(t, l) {
    return l.map((s) => s == null ? "" : Sn(s));
  }
  function Ls(t, l, s, n, r, c, a) {
    let p = [], g = ze.get(r) || 0;
    for (let m = s = a ? s : at(ql(s, r), g); n >= m; m = at(m + r, g)) p.push(Object.is(m, -0) ? 0 : m);
    return p;
  }
  function Fn(t, l, s, n, r) {
    const c = [], a = t.scales[t.axes[l].scale].log, p = Qt((a == 10 ? ke : Ai)(s));
    r = nl(a, p), a == 10 && (r = je[de(r, je)]);
    let g = s, m = r * a;
    a == 10 && (m = je[de(m, je)]);
    do
      c.push(g), g += r, a != 10 || ze.has(g) || (g = at(g, ze.get(r))), m > g || (m = (r = g) * a, a == 10 && (m = je[de(m, je)]));
    while (n >= g);
    return c;
  }
  function Os(t, l, s, n, r) {
    let c = t.scales[t.axes[l].scale].asinh, a = n > c ? Fn(t, l, Bt(c, s), n, r) : [c], p = 0 > n || s > 0 ? [] : [0];
    return (-c > s ? Fn(t, l, Bt(c, -n), -s, r) : [c]).reverse().map((g) => -g).concat(p, a);
  }
  const co = /./, Ns = /[12357]/, js = /[125]/, ho = /1/, Rn = (t, l, s, n) => t.map((r, c) => l == 4 && r == 0 || c % n == 0 && s.test(r.toExponential()[0 > r ? 1 : 0]) ? r : null);
  function Us(t, l, s) {
    let n = t.axes[s], r = n.scale, c = t.scales[r], a = t.valToPos, p = n._space, g = a(10, r), m = a(9, r) - g < p ? a(7, r) - g < p ? a(5, r) - g < p ? ho : js : Ns : co;
    if (m == ho) {
      let w = zt(a(1, r) - g);
      if (p > w) return Rn(l.slice().reverse(), c.distr, m, se(p / w)).reverse();
    }
    return Rn(l, c.distr, m, 1);
  }
  function Vs(t, l, s) {
    let n = t.axes[s], r = n.scale, c = n._space, a = t.valToPos, p = zt(a(1, r) - a(2, r));
    return c > p ? Rn(l.slice().reverse(), 3, co, se(c / p)).reverse() : l;
  }
  function Bs(t, l, s, n) {
    return n == null ? bn : l == null ? "" : Sn(l);
  }
  const po = { show: true, scale: "y", stroke: gn, space: 30, gap: 5, alignTo: 1, size: 50, labelGap: 0, labelSize: 30, labelFont: uo, side: 3, grid: Yn, ticks: so, border: ro, font: Hn, lineGap: 1.5, rotate: 0 }, mo = { scale: null, auto: true, sorted: 0, min: ut, max: -ut }, go = (t, l, s, n, r) => r, xo = { show: true, auto: true, sorted: 0, gaps: go, alpha: 1, facets: [Tt({}, mo, { scale: "x" }), Tt({}, mo, { scale: "y" })] }, wo = { scale: "y", auto: true, sorted: 0, show: true, spanGaps: false, gaps: go, alpha: 1, points: { show: function(t, l) {
    let { scale: s, idxs: n } = t.series[0], r = t._data[0], c = t.valToPos(r[n[0]], s, true), a = t.valToPos(r[n[1]], s, true);
    return zt(a - c) / (t.series[l].points.space * it) >= n[1] - n[0];
  }, filter: null }, values: null, min: ut, max: -ut, idxs: [], path: null, clip: null };
  function $s(t, l, s) {
    return s / 10;
  }
  const bo = { time: true, auto: true, distr: 1, log: 10, asinh: 1, min: null, max: null, dir: 1, ori: 0 }, Ks = Tt({}, bo, { time: false, ori: 1 }), _o = {};
  function vo(t) {
    let l = _o[t];
    return l || (l = { key: t, plots: [], sub(s) {
      l.plots.push(s);
    }, unsub(s) {
      l.plots = l.plots.filter((n) => n != s);
    }, pub(s, n, r, c, a, p, g) {
      for (let m = 0; l.plots.length > m; m++) l.plots[m] != n && l.plots[m].pub(s, n, r, c, a, p, g);
    } }, t != null && (_o[t] = l)), l;
  }
  function Ue(t, l, s) {
    const n = t.mode, r = t.series[l], c = n == 2 ? t._data[l] : t._data, a = t.scales, p = t.bbox;
    let g = c[0], m = n == 2 ? c[1] : c[l], w = n == 2 ? a[r.facets[0].scale] : a[t.series[0].scale], h = n == 2 ? a[r.facets[1].scale] : a[r.scale], y = p.left, A = p.top, S = p.width, P = p.height, V = t.valToPosH, G = t.valToPosV;
    return w.ori == 0 ? s(r, g, m, w, h, V, G, y, A, S, P, ln, rl, on, Mo, So) : s(r, g, m, w, h, G, V, A, y, P, S, nn, ul, Ln, To, Eo);
  }
  function Gn(t, l) {
    let s = 0, n = 0, r = lt(t.bands, Dn);
    for (let c = 0; r.length > c; c++) {
      let a = r[c];
      a.series[0] == l ? s = a.dir : a.series[1] == l && (n |= a.dir == 1 ? 1 : 2);
    }
    return [s, n == 1 ? -1 : n == 2 ? 1 : n == 3 ? 2 : 0];
  }
  function Xs(t, l, s, n, r) {
    let c = t.series[l], a = t.scales[t.mode == 2 ? c.facets[1].scale : c.scale];
    return r == -1 ? a.min : r == 1 ? a.max : a.distr == 3 ? a.dir == 1 ? a.min : a.max : 0;
  }
  function ye(t, l, s, n, r, c) {
    return Ue(t, l, (a, p, g, m, w, h, y, A, S, P, V) => {
      let G = a.pxRound;
      const M = m.ori == 0 ? rl : ul;
      let j, z;
      m.dir * (m.ori == 0 ? 1 : -1) == 1 ? (j = s, z = n) : (j = n, z = s);
      let C = G(h(p[j], m, P, A)), E = G(y(g[j], w, V, S)), $ = G(h(p[z], m, P, A)), K = G(y(c == 1 ? w.max : w.min, w, V, S)), q = new Path2D(r);
      return M(q, $, K), M(q, C, K), M(q, C, E), q;
    });
  }
  function en(t, l, s, n, r, c) {
    let a = null;
    if (t.length > 0) {
      a = new Path2D();
      const p = l == 0 ? on : Ln;
      let g = s;
      for (let h = 0; t.length > h; h++) {
        let y = t[h];
        if (y[1] > y[0]) {
          let A = y[0] - g;
          A > 0 && p(a, g, n, A, n + c), g = y[1];
        }
      }
      let m = s + r - g, w = 10;
      m > 0 && p(a, g, n - w / 2, m, n + c + w);
    }
    return a;
  }
  function In(t, l, s, n, r, c, a) {
    let p = [], g = t.length;
    for (let m = r == 1 ? s : n; m >= s && n >= m; m += r) if (l[m] === null) {
      let w = m, h = m;
      if (r == 1) for (; ++m <= n && l[m] === null; ) h = m;
      else for (; --m >= s && l[m] === null; ) h = m;
      let y = c(t[w]), A = h == w ? y : c(t[h]), S = w - r;
      y = a > 0 || 0 > S || S >= g ? y : c(t[S]);
      let P = h + r;
      A = 0 > a || 0 > P || P >= g ? A : c(t[P]), y > A || p.push([y, A]);
    }
    return p;
  }
  function ko(t) {
    return t == 0 ? Yi : t == 1 ? Dt : (l) => Ne(l, t);
  }
  function yo(t) {
    let l = t == 0 ? ln : nn, s = t == 0 ? (r, c, a, p, g, m) => {
      r.arcTo(c, a, p, g, m);
    } : (r, c, a, p, g, m) => {
      r.arcTo(a, c, g, p, m);
    }, n = t == 0 ? (r, c, a, p, g) => {
      r.rect(c, a, p, g);
    } : (r, c, a, p, g) => {
      r.rect(a, c, g, p);
    };
    return (r, c, a, p, g, m = 0, w = 0) => {
      m == 0 && w == 0 ? n(r, c, a, p, g) : (m = pe(m, p / 2, g / 2), w = pe(w, p / 2, g / 2), l(r, c + m, a), s(r, c + p, a, c + p, a + g, m), s(r, c + p, a + g, c, a + g, w), s(r, c, a + g, c, a, w), s(r, c, a, c + p, a, m), r.closePath());
    };
  }
  const ln = (t, l, s) => {
    t.moveTo(l, s);
  }, nn = (t, l, s) => {
    t.moveTo(s, l);
  }, rl = (t, l, s) => {
    t.lineTo(l, s);
  }, ul = (t, l, s) => {
    t.lineTo(s, l);
  }, on = yo(0), Ln = yo(1), Mo = (t, l, s, n, r, c) => {
    t.arc(l, s, n, r, c);
  }, To = (t, l, s, n, r, c) => {
    t.arc(s, l, n, r, c);
  }, So = (t, l, s, n, r, c, a) => {
    t.bezierCurveTo(l, s, n, r, c, a);
  }, Eo = (t, l, s, n, r, c, a) => {
    t.bezierCurveTo(s, l, r, n, a, c);
  };
  function zo() {
    return (t, l, s, n, r) => Ue(t, l, (c, a, p, g, m, w, h, y, A, S, P) => {
      let V, G, { pxRound: M, points: j } = c;
      g.ori == 0 ? (V = ln, G = Mo) : (V = nn, G = To);
      const z = at(j.width * it, 3);
      let C = (j.size - j.width) / 2 * it, E = at(2 * C, 3), $ = new Path2D(), K = new Path2D(), { left: q, top: Z, width: W, height: F } = t.bbox;
      on(K, q - E, Z - E, W + 2 * E, F + 2 * E);
      const O = (nt) => {
        if (p[nt] != null) {
          let I = M(w(a[nt], g, S, y)), Q = M(h(p[nt], m, P, A));
          V($, I + C, Q), G($, I, Q, C, 0, 2 * Xl);
        }
      };
      if (r) r.forEach(O);
      else for (let nt = s; n >= nt; nt++) O(nt);
      return { stroke: z > 0 ? $ : null, fill: $, clip: K, flags: 3 };
    });
  }
  function Do(t) {
    return (l, s, n, r, c, a) => {
      n != r && (c != n && a != n && t(l, s, n), c != r && a != r && t(l, s, r), t(l, s, a));
    };
  }
  const qs = Do(rl), Js = Do(ul);
  function Po(t) {
    const l = lt(t == null ? void 0 : t.alignGaps, 0);
    return (s, n, r, c) => Ue(s, n, (a, p, g, m, w, h, y, A, S, P, V) => {
      [r, c] = Bl(g, r, c);
      let G, M, j = a.pxRound, z = (F) => j(h(F, m, P, A)), C = (F) => j(y(F, w, V, S));
      m.ori == 0 ? (G = rl, M = qs) : (G = ul, M = Js);
      const E = m.dir * (m.ori == 0 ? 1 : -1), $ = { stroke: new Path2D(), fill: null, clip: null, band: null, gaps: null, flags: 1 }, K = $.stroke;
      let q = false;
      if (c - r < 4 * P) for (let F = E == 1 ? r : c; F >= r && c >= F; F += E) {
        let O = g[F];
        O === null ? q = true : O != null && G(K, z(p[F]), C(O));
      }
      else {
        let F, O, nt, I = (R) => s.posToVal(R, m.key, true), Q = null, xt = null, Pt = z(p[E == 1 ? r : c]), ft = z(p[r]), Ft = z(p[c]), J = I(E == 1 ? ft + 1 : Ft - 1);
        for (let R = E == 1 ? r : c; R >= r && c >= R; R += E) {
          let Y = p[R], wt = (E == 1 ? J > Y : Y > J) ? Pt : z(Y), _t = g[R];
          wt == Pt ? _t != null ? (O = _t, Q == null ? (G(K, wt, C(O)), F = Q = xt = O) : Q > O ? Q = O : O > xt && (xt = O)) : _t === null && (q = true) : (Q != null && M(K, Pt, C(Q), C(xt), C(F), C(O)), _t != null ? (O = _t, G(K, wt, C(O)), Q = xt = F = O) : (Q = xt = null, _t === null && (q = true)), Pt = wt, J = I(Pt + E));
        }
        Q != null && Q != xt && nt != Pt && M(K, Pt, C(Q), C(xt), C(F), C(O));
      }
      let [Z, W] = Gn(s, n);
      if (a.fill != null || Z != 0) {
        let F = $.fill = new Path2D(K), O = C(a.fillTo(s, n, a.min, a.max, Z)), nt = z(p[r]), I = z(p[c]);
        E == -1 && ([I, nt] = [nt, I]), G(F, I, O), G(F, nt, O);
      }
      if (!a.spanGaps) {
        let F = [];
        q && F.push(...In(p, g, r, c, E, z, l)), $.gaps = F = a.gaps(s, n, r, c, F), $.clip = en(F, m.ori, A, S, P, V);
      }
      return W != 0 && ($.band = W == 2 ? [ye(s, n, r, c, K, -1), ye(s, n, r, c, K, 1)] : ye(s, n, r, c, K, W)), $;
    });
  }
  function Ao(t, l, s, n, r, c, a = ut) {
    if (t.length > 1) {
      let p = null;
      for (let g = 0, m = 1 / 0; t.length > g; g++) if (l[g] !== void 0) {
        if (p != null) {
          let w = zt(t[g] - t[p]);
          m > w && (m = w, a = zt(s(t[g], n, r, c) - s(t[p], n, r, c)));
        }
        p = g;
      }
    }
    return a;
  }
  function Zs(t, l, s, n, r) {
    const c = t.length;
    if (2 > c) return null;
    const a = new Path2D();
    if (s(a, t[0], l[0]), c == 2) n(a, t[1], l[1]);
    else {
      let p = Array(c), g = Array(c - 1), m = Array(c - 1), w = Array(c - 1);
      for (let h = 0; c - 1 > h; h++) m[h] = l[h + 1] - l[h], w[h] = t[h + 1] - t[h], g[h] = m[h] / w[h];
      p[0] = g[0];
      for (let h = 1; c - 1 > h; h++) g[h] === 0 || g[h - 1] === 0 || g[h - 1] > 0 != g[h] > 0 ? p[h] = 0 : (p[h] = 3 * (w[h - 1] + w[h]) / ((2 * w[h] + w[h - 1]) / g[h - 1] + (w[h] + 2 * w[h - 1]) / g[h]), isFinite(p[h]) || (p[h] = 0));
      p[c - 1] = g[c - 2];
      for (let h = 0; c - 1 > h; h++) r(a, t[h] + w[h] / 3, l[h] + p[h] * w[h] / 3, t[h + 1] - w[h] / 3, l[h + 1] - p[h + 1] * w[h] / 3, t[h + 1], l[h + 1]);
    }
    return a;
  }
  const On = /* @__PURE__ */ new Set();
  function Wo() {
    for (let t of On) t.syncRect(true);
  }
  el && (Le("resize", ll, Wo), Le("scroll", ll, Wo, true), Le(Ul, ll, () => {
    Ot.pxRatio = it;
  }));
  const Qs = Po(), tr = zo();
  function Co(t, l, s, n) {
    return (n ? [t[0], t[1]].concat(t.slice(2)) : [t[0]].concat(t.slice(1))).map((r, c) => Nn(r, c, l, s));
  }
  function Nn(t, l, s, n) {
    return Tt({}, l == 0 ? s : n, t);
  }
  function Yo(t, l, s) {
    return l == null ? il : [l, s];
  }
  const er = Yo;
  function lr(t, l, s) {
    return l == null ? il : Kl(l, s, Tn, true);
  }
  function Ho(t, l, s, n) {
    return l == null ? il : $l(l, s, t.scales[n].log, false);
  }
  const nr = Ho;
  function Fo(t, l, s, n) {
    return l == null ? il : Mn(l, s, t.scales[n].log, false);
  }
  const ir = Fo;
  function or(t, l, s, n, r) {
    let c = Bt(Wi(t), Wi(l)), a = l - t, p = de(r / n * a, s);
    do {
      let g = s[p], m = n * g / a;
      if (m >= r && 17 >= c + (5 > g ? ze.get(g) : 0)) return [g, m];
    } while (++p < s.length);
    return [0, 0];
  }
  function Ro(t) {
    let l, s;
    return [t = t.replace(/(\d+)px/, (n, r) => (l = Dt((s = +r) * it)) + "px"), l, s];
  }
  function sr(t) {
    t.show && [t.font, t.labelFont].forEach((l) => {
      let s = at(l[2] * it, 1);
      l[0] = l[0].replace(/[0-9.]+px/, s + "px"), l[1] = s;
    });
  }
  function Ot(t, l, s) {
    const n = { mode: lt(t.mode, 1) }, r = n.mode;
    function c(e, i, o, u) {
      let f = i.valToPct(e);
      return u + o * (i.dir == -1 ? 1 - f : f);
    }
    function a(e, i, o, u) {
      let f = i.valToPct(e);
      return u + o * (i.dir == -1 ? f : 1 - f);
    }
    function p(e, i, o, u) {
      return i.ori == 0 ? c(e, i, o, u) : a(e, i, o, u);
    }
    n.valToPosH = c, n.valToPosV = a;
    let g = false;
    n.status = 0;
    const m = n.root = oe("uplot");
    t.id != null && (m.id = t.id), Jt(m, t.class), t.title && (oe("u-title", m).textContent = t.title);
    const w = he("canvas"), h = n.ctx = w.getContext("2d"), y = oe("u-wrap", m);
    Le("click", y, (e) => {
      e.target === S && (dt != kl || bt != yl) && It.click(n, e);
    }, true);
    const A = n.under = oe("u-under", y);
    y.appendChild(w);
    const S = n.over = oe("u-over", y), P = +lt((t = ol(t)).pxAlign, 1), V = ko(P);
    (t.plugins || []).forEach((e) => {
      e.opts && (t = e.opts(n, t) || t);
    });
    const G = t.ms || 1e-3, M = n.series = r == 1 ? Co(t.series || [], fo, wo, false) : (function(e, i) {
      return e.map((o, u) => u == 0 ? {} : Tt({}, i, o));
    })(t.series || [null], xo), j = n.axes = Co(t.axes || [], ao, po, true), z = n.scales = {}, C = n.bands = t.bands || [];
    C.forEach((e) => {
      e.fill = tt(e.fill || null), e.dir = lt(e.dir, -1);
    });
    const E = r == 2 ? M[1].facets[0].scale : M[0].scale, $ = { axes: function() {
      for (let e = 0; j.length > e; e++) {
        let i = j[e];
        if (!i.show || !i._show) continue;
        let o, u, f = i.side, d = f % 2, x = i.stroke(n, e), b = f == 0 || f == 3 ? -1 : 1, [_, v] = i._found;
        if (i.label != null) {
          let gt = Dt((i._lpos + i.labelGap * b) * it);
          Uo(i.labelFont[0], x, "center", f == 2 ? Pl : di), h.save(), d == 1 ? (o = u = 0, h.translate(gt, Dt(Kt + Ke / 2)), h.rotate((f == 3 ? -Xl : Xl) / 2)) : (o = Dt(ue + ge / 2), u = gt);
          let Vt = Ci(i.label) ? i.label(n, e, _, v) : i.label;
          h.fillText(Vt, o, u), h.restore();
        }
        if (v == 0) continue;
        let T = z[i.scale], H = d == 0 ? ge : Ke, et = d == 0 ? ue : Kt, B = i._splits, N = T.distr == 2 ? B.map((gt) => xe[gt]) : B, U = T.distr == 2 ? xe[B[1]] - xe[B[0]] : _, k = i.ticks, L = i.border, ot = k.show ? k.size : 0, Mt = Dt(ot * it), mt = Dt((i.alignTo == 2 ? i._size - ot - i.gap : i.gap) * it), rt = i._rotate * -Xl / 180, Lt = V(i._pos * it), jt = Lt + (Mt + mt) * b;
        u = d == 0 ? jt : 0, o = d == 1 ? jt : 0, Uo(i.font[0], x, i.align == 1 ? tl : i.align == 2 ? mn : rt > 0 ? tl : 0 > rt ? mn : d == 0 ? "center" : f == 3 ? mn : tl, rt || d == 1 ? "middle" : f == 2 ? Pl : di);
        let Ut = i.font[1] * i.lineGap, vt = B.map((gt) => V(p(gt, T, H, et))), ne = i._values;
        for (let gt = 0; ne.length > gt; gt++) {
          let Vt = ne[gt];
          if (Vt != null) {
            d == 0 ? o = vt[gt] : u = vt[gt], Vt = "" + Vt;
            let qt = Vt.indexOf(`
`) == -1 ? [Vt] : Vt.split(/\n/gm);
            for (let ce = 0; qt.length > ce; ce++) {
              let Ee = qt[ce];
              rt ? (h.save(), h.translate(o, u + ce * Ut), h.rotate(rt), h.fillText(Ee, 0, 0), h.restore()) : h.fillText(Ee, o, u + ce * Ut);
            }
          }
        }
        k.show && ei(vt, k.filter(n, N, e, v, U), d, f, Lt, Mt, at(k.width * it, 3), k.stroke(n, e), k.dash, k.cap);
        let Et = i.grid;
        Et.show && ei(vt, Et.filter(n, N, e, v, U), d, d == 0 ? 2 : 1, d == 0 ? Kt : ue, d == 0 ? Ke : ge, at(Et.width * it, 3), Et.stroke(n, e), Et.dash, Et.cap), L.show && ei([Lt], [1], d == 0 ? 1 : 0, d == 0 ? 1 : 2, d == 1 ? Kt : ue, d == 1 ? Ke : ge, at(L.width * it, 3), L.stroke(n, e), L.dash, L.cap);
      }
      Ht("drawAxes");
    }, series: function() {
      if (Gt > 0) {
        let e = M.some((i) => i._focus) && Xt != be.alpha;
        e && (h.globalAlpha = Xt = be.alpha), M.forEach((i, o) => {
          if (o > 0 && i.show && (Bo(o, false), Bo(o, true), i._paths == null)) {
            let u = Xt;
            Xt != i.alpha && (h.globalAlpha = Xt = i.alpha);
            let f = r == 2 ? [0, l[o][0].length - 1] : (function(d) {
              let x = zn(At - 1, 0, Gt - 1), b = zn(Wt + 1, 0, Gt - 1);
              for (; d[x] == null && x > 0; ) x--;
              for (; d[b] == null && Gt - 1 > b; ) b++;
              return [x, b];
            })(l[o]);
            i._paths = i.paths(n, o, f[0], f[1]), Xt != u && (h.globalAlpha = Xt = u);
          }
        }), M.forEach((i, o) => {
          if (o > 0 && i.show) {
            let u = Xt;
            Xt != i.alpha && (h.globalAlpha = Xt = i.alpha), i._paths != null && $o(o, false);
            {
              let f = i._paths != null ? i._paths.gaps : null, d = i.points.show(n, o, At, Wt, f), x = i.points.filter(n, o, d, f);
              (d || x) && (i.points._paths = i.points.paths(n, o, At, Wt, x), $o(o, true));
            }
            Xt != u && (h.globalAlpha = Xt = u), Ht("drawSeries", o);
          }
        }), e && (h.globalAlpha = Xt = 1);
      }
    } }, K = (t.drawOrder || ["axes", "series"]).map((e) => $[e]);
    function q(e) {
      const i = e.distr == 3 ? (o) => ke(o > 0 ? o : e.clamp(n, o, e.min, e.max, e.key)) : e.distr == 4 ? (o) => En(o, e.asinh) : e.distr == 100 ? (o) => e.fwd(o) : (o) => o;
      return (o) => {
        let u = i(o), { _min: f, _max: d } = e;
        return (u - f) / (d - f);
      };
    }
    function Z(e) {
      let i = z[e];
      if (i == null) {
        let o = (t.scales || Cl)[e] || Cl;
        if (o.from != null) {
          Z(o.from);
          let u = Tt({}, z[o.from], o, { key: e });
          u.valToPct = q(u), z[e] = u;
        } else {
          i = z[e] = Tt({}, e == E ? bo : Ks, o), i.key = e;
          let u = i.time, f = i.range, d = De(f);
          if ((e != E || r == 2 && !u) && (!d || f[0] != null && f[1] != null || (f = { min: f[0] == null ? zi : { mode: 1, hard: f[0], soft: f[0] }, max: f[1] == null ? zi : { mode: 1, hard: f[1], soft: f[1] } }, d = false), !d && Jl(f))) {
            let x = f;
            f = (b, _, v) => _ == null ? il : Kl(_, v, x);
          }
          i.range = tt(f || (u ? er : e == E ? i.distr == 3 ? nr : i.distr == 4 ? ir : Yo : i.distr == 3 ? Ho : i.distr == 4 ? Fo : lr)), i.auto = tt(!d && i.auto), i.clamp = tt(i.clamp || $s), i._min = i._max = null, i.valToPct = q(i);
        }
      }
    }
    Z("x"), Z("y"), r == 1 && M.forEach((e) => {
      Z(e.scale);
    }), j.forEach((e) => {
      Z(e.scale);
    });
    for (let e in t.scales) Z(e);
    const W = z[E], F = W.distr;
    let O, nt;
    W.ori == 0 ? (Jt(m, "u-hz"), O = c, nt = a) : (Jt(m, "u-vt"), O = a, nt = c);
    const I = {};
    for (let e in z) {
      let i = z[e];
      i.min == null && i.max == null || (I[e] = { min: i.min, max: i.max }, i.min = i.max = null);
    }
    const Q = t.tzDate || ((e) => new Date(Dt(e / G))), xt = t.fmtDate || Pn, Pt = G == 1 ? Cs(Q) : Fs(Q), ft = lo(Q, eo(G == 1 ? Ws : Hs, xt)), Ft = io(Q, no("{YYYY}-{MM}-{DD} {h}:{mm}{aa}", xt)), J = [], R = n.legend = Tt({}, Rs, t.legend), Y = n.cursor = Tt({}, Gs, { drag: { y: r == 2 } }, t.cursor), wt = R.show, _t = Y.show, kt = R.markers;
    let te, al, ee;
    R.idxs = J, kt.width = tt(kt.width), kt.dash = tt(kt.dash), kt.stroke = tt(kt.stroke), kt.fill = tt(kt.fill);
    let yt, le = [], Pe = [], re = false, Ae = {};
    if (R.live) {
      const e = M[1] ? M[1].values : null;
      re = e != null, yt = re ? e(n, 1, 0) : { _: 0 };
      for (let i in yt) Ae[i] = bn;
    }
    if (wt) if (te = he("table", "u-legend", m), ee = he("tbody", null, te), R.mount(n, te), re) {
      al = he("thead", null, te, ee);
      let e = he("tr", null, al);
      for (var fl in he("th", null, e), yt) he("th", hi, e).textContent = fl;
    } else Jt(te, "u-inline"), R.live && Jt(te, "u-live");
    const cl = { show: true }, Fl = { show: false }, We = /* @__PURE__ */ new Map();
    function $t(e, i, o, u = true) {
      const f = We.get(i) || {}, d = Y.bind[e](n, i, o, u);
      d && (Le(e, i, f[e] = d), We.set(i, f));
    }
    function hl(e, i) {
      const o = We.get(i) || {};
      for (let u in o) e != null && u != e || (yn(u, i, o[u]), delete o[u]);
      e == null && We.delete(i);
    }
    let Me = 0, Ve = 0, X = 0, D = 0, ct = 0, Rt = 0, Be = ct, Te = Rt, $e = X, me = D, ue = 0, Kt = 0, ge = 0, Ke = 0;
    n.bbox = {};
    let jn = false, sn = false, dl = false, Xe = false, rn = false, ae = false;
    function Un(e, i, o) {
      (o || e != n.width || i != n.height) && Go(e, i), bl(false), dl = true, sn = true, Ml();
    }
    function Go(e, i) {
      n.width = Me = X = e, n.height = Ve = D = i, ct = Rt = 0, (function() {
        let u = false, f = false, d = false, x = false;
        j.forEach((b) => {
          if (b.show && b._show) {
            let { side: _, _size: v } = b, T = v + (b.label != null ? b.labelSize : 0);
            T > 0 && (_ % 2 ? (X -= T, _ == 3 ? (ct += T, x = true) : d = true) : (D -= T, _ == 0 ? (Rt += T, u = true) : f = true));
          }
        }), Je[0] = u, Je[1] = d, Je[2] = f, Je[3] = x, X -= Ce[1] + Ce[3], ct += Ce[3], D -= Ce[2] + Ce[0], Rt += Ce[0];
      })(), (function() {
        let u = ct + X, f = Rt + D, d = ct, x = Rt;
        function b(_, v) {
          switch (_) {
            case 1:
              return u += v, u - v;
            case 2:
              return f += v, f - v;
            case 3:
              return d -= v, d + v;
            case 0:
              return x -= v, x + v;
          }
        }
        j.forEach((_) => {
          if (_.show && _._show) {
            let v = _.side;
            _._pos = b(v, _._size), _.label != null && (_._lpos = b(v, _.labelSize));
          }
        });
      })();
      let o = n.bbox;
      ue = o.left = Ne(ct * it, 0.5), Kt = o.top = Ne(Rt * it, 0.5), ge = o.width = Ne(X * it, 0.5), Ke = o.height = Ne(D * it, 0.5);
    }
    const rr = 3;
    if (n.setSize = function({ width: e, height: i }) {
      Un(e, i);
    }, Y.dataIdx == null) {
      let e = Y.hover, i = e.skip = new Set(e.skip ?? []);
      i.add(void 0);
      let o = e.prox = tt(e.prox), u = e.bias ?? (e.bias = 0);
      Y.dataIdx = (f, d, x, b) => {
        if (d == 0) return x;
        let _ = x, v = o(f, d, x, b) ?? ut, T = v >= 0 && ut > v, H = W.ori == 0 ? X : D, et = Y.left, B = l[0], N = l[d];
        if (i.has(N[x])) {
          _ = null;
          let U, k = null, L = null;
          if (u == 0 || u == -1) for (U = x; k == null && U-- > 0; ) i.has(N[U]) || (k = U);
          if (u == 0 || u == 1) for (U = x; L == null && U++ < N.length; ) i.has(N[U]) || (L = U);
          if (k != null || L != null) if (T) {
            let ot = et - (k == null ? -1 / 0 : O(B[k], W, H, 0)), Mt = (L == null ? 1 / 0 : O(B[L], W, H, 0)) - et;
            ot > Mt ? Mt > v || (_ = L) : ot > v || (_ = k);
          } else _ = L == null ? k : k == null || x - k > L - x ? L : k;
        } else T && zt(et - O(B[x], W, H, 0)) > v && (_ = null);
        return _;
      };
    }
    const qe = (e) => {
      Y.event = e;
    };
    Y.idxs = J, Y._lock = false;
    let Nt = Y.points;
    Nt.show = tt(Nt.show), Nt.size = tt(Nt.size), Nt.stroke = tt(Nt.stroke), Nt.width = tt(Nt.width), Nt.fill = tt(Nt.fill);
    const be = n.focus = Tt({}, t.focus || { alpha: 0.3 }, Y.focus), pl = be.prox >= 0, ml = pl && Nt.one;
    let fe = [], gl = [], xl = [];
    function Io(e, i) {
      let o = Nt.show(n, i);
      if (o instanceof HTMLElement) return Jt(o, "u-cursor-pt"), Jt(o, e.class), we(o, -10, -10, X, D), S.insertBefore(o, fe[i]), o;
    }
    function Lo(e, i) {
      if (r == 1 || i > 0) {
        let o = r == 1 && z[e.scale].time, u = e.value;
        e.value = o ? Oi(u) ? io(Q, no(u, xt)) : u || Ft : u || Bs, e.label = e.label || (o ? "Time" : "Value");
      }
      if (ml || i > 0) {
        e.width = e.width == null ? 1 : e.width, e.paths = e.paths || Qs || ws, e.fillTo = tt(e.fillTo || Xs), e.pxAlign = +lt(e.pxAlign, P), e.pxRound = ko(e.pxAlign), e.stroke = tt(e.stroke || null), e.fill = tt(e.fill || null), e._stroke = e._fill = e._paths = e._focus = null;
        let o = (function(f) {
          return at(1 * (3 + 2 * (f || 1)), 3);
        })(Bt(1, e.width)), u = e.points = Tt({}, { size: o, width: Bt(1, 0.2 * o), stroke: e.stroke, space: 2 * o, paths: tr, _stroke: null, _fill: null }, e.points);
        u.show = tt(u.show), u.filter = tt(u.filter), u.fill = tt(u.fill), u.stroke = tt(u.stroke), u.paths = tt(u.paths), u.pxAlign = e.pxAlign;
      }
      if (wt) {
        let o = (function(u, f) {
          if (f == 0 && (re || !R.live || r == 2)) return il;
          let d = [], x = he("tr", "u-series", ee, ee.childNodes[f]);
          Jt(x, u.class), u.show || Jt(x, Ie);
          let b = he("th", null, x);
          if (kt.show) {
            let T = oe("u-marker", b);
            if (f > 0) {
              let H = kt.width(n, f);
              H && (T.style.border = H + "px " + kt.dash(n, f) + " " + kt.stroke(n, f)), T.style.background = kt.fill(n, f);
            }
          }
          let _ = oe(hi, b);
          for (var v in u.label instanceof HTMLElement ? _.appendChild(u.label) : _.textContent = u.label, f > 0 && (kt.show || (_.style.color = u.width > 0 ? kt.stroke(n, f) : kt.fill(n, f)), $t("click", b, (T) => {
            if (Y._lock) return;
            qe(T);
            let H = M.indexOf(u);
            if ((T.ctrlKey || T.metaKey) != R.isolate) {
              let et = M.some((B, N) => N > 0 && N != H && B.show);
              M.forEach((B, N) => {
                N > 0 && _e(N, et ? N == H ? cl : Fl : cl, true, St.setSeries);
              });
            } else _e(H, { show: !u.show }, true, St.setSeries);
          }, false), pl && $t(gi, b, (T) => {
            Y._lock || (qe(T), _e(M.indexOf(u), Sl, true, St.setSeries));
          }, false)), yt) {
            let T = he("td", "u-value", x);
            T.textContent = "--", d.push(T);
          }
          return [x, d];
        })(e, i);
        le.splice(i, 0, o[0]), Pe.splice(i, 0, o[1]), R.values.push(null);
      }
      if (_t) {
        J.splice(i, 0, null);
        let o = null;
        ml ? i == 0 && (o = Io(e, i)) : i > 0 && (o = Io(e, i)), fe.splice(i, 0, o), gl.splice(i, 0, 0), xl.splice(i, 0, 0);
      }
      Ht("addSeries", i);
    }
    n.addSeries = function(e, i) {
      i = i ?? M.length, e = r == 1 ? Nn(e, i, fo, wo) : Nn(e, i, {}, xo), M.splice(i, 0, e), Lo(M[i], i);
    }, n.delSeries = function(e) {
      if (M.splice(e, 1), wt) {
        R.values.splice(e, 1), Pe.splice(e, 1);
        let i = le.splice(e, 1)[0];
        hl(null, i.firstChild), i.remove();
      }
      _t && (J.splice(e, 1), fe.splice(e, 1)[0].remove(), gl.splice(e, 1), xl.splice(e, 1)), Ht("delSeries", e);
    };
    const Je = [false, false, false, false];
    function Rl(e, i, o) {
      let [u, f, d, x] = o, b = i % 2, _ = 0;
      return b == 0 && (x || f) && (_ = i == 0 && !u || i == 2 && !d ? Dt(ao.size / 3) : 0), b == 1 && (u || d) && (_ = i == 1 && !f || i == 3 && !x ? Dt(po.size / 2) : 0), _;
    }
    const Oo = n.padding = (t.padding || [Rl, Rl, Rl, Rl]).map((e) => tt(lt(e, Rl))), Ce = n._padding = Oo.map((e, i) => e(n, i, Je, 0));
    let Gt, At = null, Wt = null;
    const un = r == 1 ? M[0].idxs : null;
    let an, wl, Vn, Bn, $n, Kn, Xn, qn, Jn, Xt, xe = null, Gl = false;
    function No(e, i) {
      if (n.data = n._data = l = e ?? [], r == 2) {
        Gt = 0;
        for (let o = 1; M.length > o; o++) Gt += l[o][0].length;
      } else {
        l.length == 0 && (n.data = n._data = l = [[]]), xe = l[0], Gt = xe.length;
        let o = l;
        if (F == 2) {
          o = l.slice();
          let u = o[0] = Array(Gt);
          for (let f = 0; Gt > f; f++) u[f] = f;
        }
        n._data = l = o;
      }
      if (bl(true), Ht("setData"), F == 2 && (dl = true), i !== false) {
        let o = W;
        o.auto(n, Gl) ? Zn() : He(E, o.min, o.max), Xe = Xe || Y.left >= 0, ae = true, Ml();
      }
    }
    function Zn() {
      let e, i;
      Gl = true, r == 1 && (Gt > 0 ? (At = un[0] = 0, Wt = un[1] = Gt - 1, e = l[0][At], i = l[0][Wt], F == 2 ? (e = At, i = Wt) : e == i && (F == 3 ? [e, i] = $l(e, e, W.log, false) : F == 4 ? [e, i] = Mn(e, e, W.log, false) : W.time ? i = e + Dt(86400 / G) : [e, i] = Kl(e, i, Tn, true))) : (At = un[0] = e = null, Wt = un[1] = i = null)), He(E, e, i);
    }
    function jo(e, i, o, u, f, d) {
      e ?? (e = pi), o ?? (o = Dn), u ?? (u = "butt"), f ?? (f = pi), d ?? (d = "round"), e != an && (h.strokeStyle = an = e), f != wl && (h.fillStyle = wl = f), i != Vn && (h.lineWidth = Vn = i), d != $n && (h.lineJoin = $n = d), u != Kn && (h.lineCap = Kn = u), o != Bn && h.setLineDash(Bn = o);
    }
    function Uo(e, i, o, u) {
      i != wl && (h.fillStyle = wl = i), e != Xn && (h.font = Xn = e), o != qn && (h.textAlign = qn = o), u != Jn && (h.textBaseline = Jn = u);
    }
    function Qn(e, i, o, u, f = 0) {
      if (u.length > 0 && e.auto(n, Gl) && (i == null || i.min == null)) {
        let d = lt(At, 0), x = lt(Wt, u.length - 1), b = o.min == null ? (function(_, v, T, H = 0, et = false) {
          let B = et ? ms : Bl, N = et ? Ei : Si;
          [v, T] = B(_, v, T);
          let U = _[v], k = _[v];
          if (v > -1) if (H == 1) U = _[v], k = _[T];
          else if (H == -1) U = _[T], k = _[v];
          else for (let L = v; T >= L; L++) {
            let ot = _[L];
            N(ot) && (U > ot ? U = ot : ot > k && (k = ot));
          }
          return [U ?? ut, k ?? -ut];
        })(u, d, x, f, e.distr == 3) : [o.min, o.max];
        e.min = pe(e.min, o.min = b[0]), e.max = Bt(e.max, o.max = b[1]);
      }
    }
    n.setData = No;
    const Vo = { min: null, max: null };
    function Bo(e, i) {
      let o = i ? M[e].points : M[e];
      o._stroke = o.stroke(n, e), o._fill = o.fill(n, e);
    }
    function $o(e, i) {
      let o = i ? M[e].points : M[e], { stroke: u, fill: f, clip: d, flags: x, _stroke: b = o._stroke, _fill: _ = o._fill, _width: v = o.width } = o._paths;
      v = at(v * it, 3);
      let T = null, H = v % 2 / 2;
      i && _ == null && (_ = v > 0 ? "#fff" : b);
      let et = o.pxAlign == 1 && H > 0;
      if (et && h.translate(H, H), !i) {
        let B = ue - v / 2, N = Kt - v / 2, U = ge + v, k = Ke + v;
        T = new Path2D(), T.rect(B, N, U, k);
      }
      i ? ti(b, v, o.dash, o.cap, _, u, f, x, d) : (function(B, N, U, k, L, ot, Mt, mt, rt, Lt, jt) {
        let Ut = false;
        rt != 0 && C.forEach((vt, ne) => {
          if (vt.series[0] == B) {
            let Et, gt = M[vt.series[1]], Vt = l[vt.series[1]], qt = (gt._paths || Cl).band;
            De(qt) && (qt = vt.dir == 1 ? qt[0] : qt[1]);
            let ce = null;
            gt.show && qt && (function(Ee, Ge, ie) {
              for (Ge = lt(Ge, 0), ie = lt(ie, Ee.length - 1); ie >= Ge; ) {
                if (Ee[Ge] != null) return true;
                Ge++;
              }
              return false;
            })(Vt, At, Wt) ? (ce = vt.fill(n, ne) || ot, Et = gt._paths.clip) : qt = null, ti(N, U, k, L, ce, Mt, mt, rt, Lt, jt, Et, qt), Ut = true;
          }
        }), Ut || ti(N, U, k, L, ot, Mt, mt, rt, Lt, jt);
      })(e, b, v, o.dash, o.cap, _, u, f, x, T, d), et && h.translate(-H, -H);
    }
    const Ko = 3;
    function ti(e, i, o, u, f, d, x, b, _, v, T, H) {
      jo(e, i, o, u, f), (_ || v || H) && (h.save(), _ && h.clip(_), v && h.clip(v)), H ? (b & Ko) == Ko ? (h.clip(H), T && h.clip(T), cn(f, x), fn(e, d, i)) : 2 & b ? (cn(f, x), h.clip(H), fn(e, d, i)) : 1 & b && (h.save(), h.clip(H), T && h.clip(T), cn(f, x), h.restore(), fn(e, d, i)) : (cn(f, x), fn(e, d, i)), (_ || v || H) && h.restore();
    }
    function fn(e, i, o) {
      o > 0 && (i instanceof Map ? i.forEach((u, f) => {
        h.strokeStyle = an = f, h.stroke(u);
      }) : i != null && e && h.stroke(i));
    }
    function cn(e, i) {
      i instanceof Map ? i.forEach((o, u) => {
        h.fillStyle = wl = u, h.fill(o);
      }) : i != null && e && h.fill(i);
    }
    function ei(e, i, o, u, f, d, x, b, _, v) {
      let T = x % 2 / 2;
      P == 1 && h.translate(T, T), jo(b, x, _, v, b), h.beginPath();
      let H, et, B, N, U = f + (u == 0 || u == 3 ? -d : d);
      o == 0 ? (et = f, N = U) : (H = f, B = U);
      for (let k = 0; e.length > k; k++) i[k] != null && (o == 0 ? H = B = e[k] : et = N = e[k], h.moveTo(H, et), h.lineTo(B, N));
      h.stroke(), P == 1 && h.translate(-T, -T);
    }
    function ur(e) {
      let i = true;
      return j.forEach((o, u) => {
        if (!o.show) return;
        let f = z[o.scale];
        if (f.min == null) return void (o._show && (i = false, o._show = false, bl(false)));
        o._show || (i = false, o._show = true, bl(false));
        let d = o.side, x = d % 2, { min: b, max: _ } = f, [v, T] = (function(k, L, ot, Mt) {
          let mt, rt = j[k];
          if (Mt > 0) {
            let Lt = rt._space = rt.space(n, k, L, ot, Mt);
            mt = or(L, ot, rt._incrs = rt.incrs(n, k, L, ot, Mt, Lt), Mt, Lt);
          } else mt = [0, 0];
          return rt._found = mt;
        })(u, b, _, x == 0 ? X : D);
        if (T == 0) return;
        let H = o._splits = o.splits(n, u, b, _, v, T, f.distr == 2), et = f.distr == 2 ? H.map((k) => xe[k]) : H, B = f.distr == 2 ? xe[H[1]] - xe[H[0]] : v, N = o._values = o.values(n, o.filter(n, et, u, T, B), u, T, B);
        o._rotate = d == 2 ? o.rotate(n, N, u, T) : 0;
        let U = o._size;
        o._size = se(o.size(n, N, u, e)), U != null && o._size != U && (i = false);
      }), i;
    }
    function ar(e) {
      let i = true;
      return Oo.forEach((o, u) => {
        let f = o(n, u, Je, e);
        f != Ce[u] && (i = false), Ce[u] = f;
      }), i;
    }
    function bl(e) {
      M.forEach((i, o) => {
        o > 0 && (i._paths = null, e && (r == 1 ? (i.min = null, i.max = null) : i.facets.forEach((u) => {
          u.min = null, u.max = null;
        })));
      });
    }
    let li, ni, _l, vl, Xo, qo, kl, yl, Jo, Zo, dt, bt, hn = false, ii = false, Il = [];
    function fr() {
      ii = false;
      for (let e = 0; Il.length > e; e++) Ht(...Il[e]);
      Il.length = 0;
    }
    function Ml() {
      hn || (ys(Qo), hn = true);
    }
    function Qo() {
      if (jn && ((function() {
        for (let u in z) {
          let f = z[u];
          I[u] == null && (f.min == null || I[E] != null && f.auto(n, Gl)) && (I[u] = Vo);
        }
        for (let u in z) {
          let f = z[u];
          I[u] == null && f.from != null && I[f.from] != null && (I[u] = Vo);
        }
        I[E] != null && bl(true);
        let e = {};
        for (let u in I) {
          let f = I[u];
          if (f != null) {
            let d = e[u] = ol(z[u], _s);
            if (f.min != null) Tt(d, f);
            else if (u != E || r == 2) if (Gt == 0 && d.from == null) {
              let x = d.range(n, null, null, u);
              d.min = x[0], d.max = x[1];
            } else d.min = ut, d.max = -ut;
          }
        }
        if (Gt > 0) {
          M.forEach((u, f) => {
            if (r == 1) {
              let d = u.scale, x = I[d];
              if (x == null) return;
              let b = e[d];
              if (f == 0) {
                let _ = b.range(n, b.min, b.max, d);
                b.min = _[0], b.max = _[1], At = de(b.min, l[0]), Wt = de(b.max, l[0]), Wt - At > 1 && (b.min > l[0][At] && At++, l[0][Wt] > b.max && Wt--), u.min = xe[At], u.max = xe[Wt];
              } else u.show && u.auto && Qn(b, x, u, l[f], u.sorted);
              u.idxs[0] = At, u.idxs[1] = Wt;
            } else if (f > 0 && u.show && u.auto) {
              let [d, x] = u.facets, b = d.scale, _ = x.scale, [v, T] = l[f], H = e[b], et = e[_];
              H != null && Qn(H, I[b], d, v, d.sorted), et != null && Qn(et, I[_], x, T, x.sorted), u.min = x.min, u.max = x.max;
            }
          });
          for (let u in e) {
            let f = e[u], d = I[u];
            if (f.from == null && (d == null || d.min == null)) {
              let x = f.range(n, f.min == ut ? null : f.min, f.max == -ut ? null : f.max, u);
              f.min = x[0], f.max = x[1];
            }
          }
        }
        for (let u in e) {
          let f = e[u];
          if (f.from != null) {
            let d = e[f.from];
            if (d.min == null) f.min = f.max = null;
            else {
              let x = f.range(n, d.min, d.max, u);
              f.min = x[0], f.max = x[1];
            }
          }
        }
        let i = {}, o = false;
        for (let u in e) {
          let f = e[u], d = z[u];
          if (d.min != f.min || d.max != f.max) {
            d.min = f.min, d.max = f.max;
            let x = d.distr;
            d._min = x == 3 ? ke(d.min) : x == 4 ? En(d.min, d.asinh) : x == 100 ? d.fwd(d.min) : d.min, d._max = x == 3 ? ke(d.max) : x == 4 ? En(d.max, d.asinh) : x == 100 ? d.fwd(d.max) : d.max, i[u] = o = true;
          }
        }
        if (o) {
          M.forEach((u, f) => {
            r == 2 ? f > 0 && i.y && (u._paths = null) : i[u.scale] && (u._paths = null);
          });
          for (let u in i) dl = true, Ht("setScale", u);
          _t && Y.left >= 0 && (Xe = ae = true);
        }
        for (let u in I) I[u] = null;
      })(), jn = false), dl && ((function() {
        let e = false, i = 0;
        for (; !e; ) {
          i++;
          let o = ur(i), u = ar(i);
          e = i == rr || o && u, e || (Go(n.width, n.height), sn = true);
        }
      })(), dl = false), sn) {
        if (ht(A, tl, ct), ht(A, Pl, Rt), ht(A, zl, X), ht(A, Dl, D), ht(S, tl, ct), ht(S, Pl, Rt), ht(S, zl, X), ht(S, Dl, D), ht(y, zl, Me), ht(y, Dl, Ve), w.width = Dt(Me * it), w.height = Dt(Ve * it), j.forEach(({ _el: e, _show: i, _size: o, _pos: u, side: f }) => {
          if (e != null) if (i) {
            let d = f % 2 == 1;
            ht(e, d ? "left" : "top", u - (f === 3 || f === 0 ? o : 0)), ht(e, d ? "width" : "height", o), ht(e, d ? "top" : "left", d ? Rt : ct), ht(e, d ? "height" : "width", d ? D : X), vn(e, Ie);
          } else Jt(e, Ie);
        }), an = wl = Vn = $n = Kn = Xn = qn = Jn = Bn = null, Xt = 1, Nl(true), ct != Be || Rt != Te || X != $e || D != me) {
          bl(false);
          let e = X / $e, i = D / me;
          if (_t && !Xe && Y.left >= 0) {
            Y.left *= e, Y.top *= i, _l && we(_l, Dt(Y.left), 0, X, D), vl && we(vl, 0, Dt(Y.top), X, D);
            for (let o = 0; fe.length > o; o++) {
              let u = fe[o];
              u != null && (gl[o] *= e, xl[o] *= i, we(u, se(gl[o]), se(xl[o]), X, D));
            }
          }
          if (pt.show && !rn && pt.left >= 0 && pt.width > 0) {
            pt.left *= e, pt.width *= e, pt.top *= i, pt.height *= i;
            for (let o in ui) ht(Tl, o, pt[o]);
          }
          Be = ct, Te = Rt, $e = X, me = D;
        }
        Ht("setSize"), sn = false;
      }
      Me > 0 && Ve > 0 && (h.clearRect(0, 0, w.width, w.height), Ht("drawClear"), K.forEach((e) => e()), Ht("draw")), pt.show && rn && (dn(pt), rn = false), _t && Xe && (Qe(null, true, false), Xe = false), R.show && R.live && ae && (si(), ae = false), g || (g = true, n.status = 1, Ht("ready")), Gl = false, hn = false;
    }
    function oi(e, i) {
      let o = z[e];
      if (o.from == null) {
        if (Gt == 0) {
          let u = o.range(n, i.min, i.max, e);
          i.min = u[0], i.max = u[1];
        }
        if (i.min > i.max) {
          let u = i.min;
          i.min = i.max, i.max = u;
        }
        if (Gt > 1 && i.min != null && i.max != null && 1e-16 > i.max - i.min) return;
        e == E && o.distr == 2 && Gt > 0 && (i.min = de(i.min, l[0]), i.max = de(i.max, l[0]), i.min == i.max && i.max++), I[e] = i, jn = true, Ml();
      }
    }
    n.batch = function(e, i = false) {
      hn = true, ii = i, e(n), Qo(), i && Il.length > 0 && queueMicrotask(fr);
    }, n.redraw = (e, i) => {
      dl = i || false, e !== false ? He(E, W.min, W.max) : Ml();
    }, n.setScale = oi;
    let Ye = false;
    const It = Y.drag;
    let Ct = It.x, Yt = It.y;
    _t && (Y.x && (li = oe("u-cursor-x", S)), Y.y && (ni = oe("u-cursor-y", S)), W.ori == 0 ? (_l = li, vl = ni) : (_l = ni, vl = li), dt = Y.left, bt = Y.top);
    const pt = n.select = Tt({ show: true, over: true, left: 0, width: 0, top: 0, height: 0 }, t.select), Tl = pt.show ? oe("u-select", pt.over ? S : A) : null;
    function dn(e, i) {
      if (pt.show) {
        for (let o in e) pt[o] = e[o], o in ui && ht(Tl, o, e[o]);
        i !== false && Ht("setSelect");
      }
    }
    function He(e, i, o) {
      oi(e, { min: i, max: o });
    }
    function _e(e, i, o, u) {
      i.focus != null && (function(f) {
        if (f != Ze) {
          let d = f == null, x = be.alpha != 1;
          M.forEach((b, _) => {
            if (r == 1 || _ > 0) {
              let v = d || _ == 0 || _ == f;
              b._focus = d ? null : v, x && (function(T, H) {
                M[T].alpha = H, _t && fe[T] != null && (fe[T].style.opacity = H), wt && le[T] && (le[T].style.opacity = H);
              })(_, v ? 1 : be.alpha);
            }
          }), Ze = f, x && Ml();
        }
      })(e), i.show != null && M.forEach((f, d) => {
        0 >= d || e != d && e != null || (f.show = i.show, (function(x) {
          if (M[x].show) wt && vn(le[x], Ie);
          else if (wt && Jt(le[x], Ie), _t) {
            let b = ml ? fe[0] : fe[x];
            b != null && we(b, -10, -10, X, D);
          }
        })(d), r == 2 ? (He(f.facets[0].scale, null, null), He(f.facets[1].scale, null, null)) : He(f.scale, null, null), Ml());
      }), o !== false && Ht("setSeries", e, i), u && jl("setSeries", n, e, i);
    }
    let Se, Fe, Ze;
    n.setSelect = dn, n.setSeries = _e, n.addBand = function(e, i) {
      e.fill = tt(e.fill || null), e.dir = lt(e.dir, -1), C.splice(i = i ?? C.length, 0, e);
    }, n.setBand = function(e, i) {
      Tt(C[e], i);
    }, n.delBand = function(e) {
      e == null ? C.length = 0 : C.splice(e, 1);
    };
    const Sl = { focus: true };
    function ve(e, i, o) {
      let u = z[i];
      o && (e = e / it - (u.ori == 1 ? Rt : ct));
      let f = X;
      u.ori == 1 && (f = D, e = f - e), u.dir == -1 && (e = f - e);
      let d = u._min, x = d + e / f * (u._max - d), b = u.distr;
      return b == 3 ? nl(10, x) : b == 4 ? ((_, v = 1) => Zt.sinh(_) * v)(x, u.asinh) : b == 100 ? u.bwd(x) : x;
    }
    function ts(e, i) {
      ht(Tl, tl, pt.left = e), ht(Tl, zl, pt.width = i);
    }
    function es(e, i) {
      ht(Tl, Pl, pt.top = e), ht(Tl, Dl, pt.height = i);
    }
    wt && pl && $t(xi, te, (e) => {
      Y._lock || (qe(e), Ze != null && _e(null, Sl, true, St.setSeries));
    }), n.valToIdx = (e) => de(e, l[0]), n.posToIdx = function(e, i) {
      return de(ve(e, E, i), l[0], At, Wt);
    }, n.posToVal = ve, n.valToPos = (e, i, o) => z[i].ori == 0 ? c(e, z[i], o ? ge : X, o ? ue : 0) : a(e, z[i], o ? Ke : D, o ? Kt : 0), n.setCursor = (e, i, o) => {
      dt = e.left, bt = e.top, Qe(null, i, o);
    };
    let Ll = W.ori == 0 ? ts : es, Ol = W.ori == 1 ? ts : es;
    function si(e, i) {
      if (e != null && (e.idxs ? e.idxs.forEach((o, u) => {
        J[u] = o;
      }) : /* @__PURE__ */ ((o) => o === void 0)(e.idx) || J.fill(e.idx), R.idx = J[0]), wt && R.live) {
        for (let o = 0; M.length > o; o++) (o > 0 || r == 1 && !re) && cr(o, J[o]);
        (function() {
          if (wt && R.live) for (let o = r == 2 ? 1 : 0; M.length > o; o++) {
            if (o == 0 && re) continue;
            let u = R.values[o], f = 0;
            for (let d in u) Pe[o][f++].firstChild.nodeValue = u[d];
          }
        })();
      }
      ae = false, i !== false && Ht("setLegend");
    }
    function cr(e, i) {
      let o, u = M[e], f = e == 0 && F == 2 ? xe : l[e];
      re ? o = u.values(n, e, i) ?? Ae : (o = u.value(n, i == null ? null : f[i], e, i), o = o == null ? Ae : { _: o }), R.values[e] = o;
    }
    function Qe(e, i, o) {
      let u;
      Jo = dt, Zo = bt, [dt, bt] = Y.move(n, dt, bt), Y.left = dt, Y.top = bt, _t && (_l && we(_l, Dt(dt), 0, X, D), vl && we(vl, 0, Dt(bt), X, D)), Se = ut, Fe = null;
      let f = W.ori == 0 ? X : D, d = W.ori == 1 ? X : D;
      if (0 > dt || Gt == 0 || At > Wt) {
        u = Y.idx = null;
        for (let x = 0; M.length > x; x++) {
          let b = fe[x];
          b != null && we(b, -10, -10, X, D);
        }
        pl && _e(null, Sl, true, e == null && St.setSeries), R.live && (J.fill(u), ae = true);
      } else {
        let x, b, _;
        r == 1 && (x = W.ori == 0 ? dt : bt, b = ve(x, E), u = Y.idx = de(b, l[0], At, Wt), _ = O(l[0][u], W, f, 0));
        let v = -10, T = -10, H = 0, et = 0, B = true, N = "", U = "";
        for (let k = r == 2 ? 1 : 0; M.length > k; k++) {
          let L = M[k], ot = J[k], Mt = ot == null ? null : r == 1 ? l[k][ot] : l[k][1][ot], mt = Y.dataIdx(n, k, u, b), rt = mt == null ? null : r == 1 ? l[k][mt] : l[k][1][mt];
          if (ae = ae || rt != Mt || mt != ot, J[k] = mt, k > 0 && L.show) {
            let Lt = mt == null ? -10 : mt == u ? _ : O(r == 1 ? l[0][mt] : l[k][0][mt], W, f, 0), jt = rt == null ? -10 : nt(rt, r == 1 ? z[L.scale] : z[L.facets[1].scale], d, 0);
            if (pl && rt != null) {
              let Ut = W.ori == 1 ? dt : bt, vt = zt(be.dist(n, k, mt, jt, Ut));
              if (Se > vt) {
                let ne = be.bias;
                if (ne != 0) {
                  let Et = ve(Ut, L.scale), gt = 0 > Et ? -1 : 1;
                  gt != (0 > rt ? -1 : 1) || (gt == 1 ? ne == 1 ? Et > rt : rt > Et : ne == 1 ? rt > Et : Et > rt) || (Se = vt, Fe = k);
                } else Se = vt, Fe = k;
              }
            }
            if (ae || ml) {
              let Ut, vt;
              W.ori == 0 ? (Ut = Lt, vt = jt) : (Ut = jt, vt = Lt);
              let ne, Et, gt, Vt, qt, ce, Ee = true, Ge = Nt.bbox;
              if (Ge != null) {
                Ee = false;
                let ie = Ge(n, k);
                gt = ie.left, Vt = ie.top, ne = ie.width, Et = ie.height;
              } else gt = Ut, Vt = vt, ne = Et = Nt.size(n, k);
              if (ce = Nt.fill(n, k), qt = Nt.stroke(n, k), ml) k != Fe || Se > be.prox || (v = gt, T = Vt, H = ne, et = Et, B = Ee, N = ce, U = qt);
              else {
                let ie = fe[k];
                ie != null && (gl[k] = gt, xl[k] = Vt, Mi(ie, ne, Et, Ee), ki(ie, ce, qt), we(ie, se(gt), se(Vt), X, D));
              }
            }
          }
        }
        if (ml) {
          let k = be.prox;
          if (ae || (Ze == null ? k >= Se : Se > k || Fe != Ze)) {
            let L = fe[0];
            L != null && (gl[0] = v, xl[0] = T, Mi(L, H, et, B), ki(L, N, U), we(L, se(v), se(T), X, D));
          }
        }
      }
      if (pt.show && Ye) if (e != null) {
        let [x, b] = St.scales, [_, v] = St.match, [T, H] = e.cursor.sync.scales, et = e.cursor.drag;
        if (Ct = et._x, Yt = et._y, Ct || Yt) {
          let B, N, U, k, L, { left: ot, top: Mt, width: mt, height: rt } = e.select, Lt = e.scales[T].ori, jt = e.posToVal, Ut = x != null && _(x, T), vt = b != null && v(b, H);
          Ut && Ct ? (Lt == 0 ? (B = ot, N = mt) : (B = Mt, N = rt), U = z[x], k = O(jt(B, T), U, f, 0), L = O(jt(B + N, T), U, f, 0), Ll(pe(k, L), zt(L - k))) : Ll(0, f), vt && Yt ? (Lt == 1 ? (B = ot, N = mt) : (B = Mt, N = rt), U = z[b], k = nt(jt(B, H), U, d, 0), L = nt(jt(B + N, H), U, d, 0), Ol(pe(k, L), zt(L - k))) : Ol(0, d);
        } else ai();
      } else {
        let x = zt(Jo - Xo), b = zt(Zo - qo);
        if (W.ori == 1) {
          let H = x;
          x = b, b = H;
        }
        Ct = It.x && x >= It.dist, Yt = It.y && b >= It.dist;
        let _, v, T = It.uni;
        T != null ? Ct && Yt && (Ct = x >= T, Yt = b >= T, Ct || Yt || (b > x ? Yt = true : Ct = true)) : It.x && It.y && (Ct || Yt) && (Ct = Yt = true), Ct && (W.ori == 0 ? (_ = kl, v = dt) : (_ = yl, v = bt), Ll(pe(_, v), zt(v - _)), Yt || Ol(0, d)), Yt && (W.ori == 1 ? (_ = kl, v = dt) : (_ = yl, v = bt), Ol(pe(_, v), zt(v - _)), Ct || Ll(0, f)), Ct || Yt || (Ll(0, 0), Ol(0, 0));
      }
      if (It._x = Ct, It._y = Yt, e == null) {
        if (o) {
          if (hs != null) {
            let [x, b] = St.scales;
            St.values[0] = x != null ? ve(W.ori == 0 ? dt : bt, x) : null, St.values[1] = b != null ? ve(W.ori == 1 ? dt : bt, b) : null;
          }
          jl(xn, n, dt, bt, X, D, u);
        }
        if (pl) {
          let x = o && St.setSeries, b = be.prox;
          Ze == null ? Se > b || _e(Fe, Sl, true, x) : Se > b ? _e(null, Sl, true, x) : Fe != Ze && _e(Fe, Sl, true, x);
        }
      }
      ae && (R.idx = u, si()), i !== false && Ht("setCursor");
    }
    n.setLegend = si;
    let Re = null;
    function Nl(e = false) {
      e ? Re = null : (Re = S.getBoundingClientRect(), Ht("syncRect", Re));
    }
    function ls(e, i, o, u, f, d) {
      Y._lock || Ye && e != null && e.movementX == 0 && e.movementY == 0 || (ri(e, i, o, u, f, d, 0, false, e != null), e != null ? Qe(null, true, true) : Qe(i, true, false));
    }
    function ri(e, i, o, u, f, d, x, b, _) {
      if (Re == null && Nl(false), qe(e), e != null) o = e.clientX - Re.left, u = e.clientY - Re.top;
      else {
        if (0 > o || 0 > u) return dt = -10, void (bt = -10);
        let [v, T] = St.scales, H = i.cursor.sync, [et, B] = H.values, [N, U] = H.scales, [k, L] = St.match, ot = i.axes[0].side % 2 == 1, Mt = W.ori == 0 ? X : D, mt = W.ori == 1 ? X : D, rt = ot ? d : f, Lt = ot ? f : d, jt = ot ? u : o, Ut = ot ? o : u;
        if (o = N != null ? k(v, N) ? p(et, z[v], Mt, 0) : -10 : Mt * (jt / rt), u = U != null ? L(T, U) ? p(B, z[T], mt, 0) : -10 : mt * (Ut / Lt), W.ori == 1) {
          let vt = o;
          o = u, u = vt;
        }
      }
      !_ || i != null && i.cursor.event.type != xn || (o > 1 && X - 1 > o || (o = Ne(o, X)), u > 1 && D - 1 > u || (u = Ne(u, D))), b ? (Xo = o, qo = u, [kl, yl] = Y.move(n, o, u)) : (dt = o, bt = u);
    }
    Object.defineProperty(n, "rect", { get: () => (Re == null && Nl(false), Re) });
    const ui = { width: 0, height: 0, left: 0, top: 0 };
    function ai() {
      dn(ui, false);
    }
    let ns, is, os, ss;
    function rs(e, i, o, u, f, d) {
      Ye = true, Ct = Yt = It._x = It._y = false, ri(e, i, o, u, f, d, 0, true, false), e != null && ($t(wn, _n, us, false), jl(mi, n, kl, yl, X, D, null));
      let { left: x, top: b, width: _, height: v } = pt;
      ns = x, is = b, os = _, ss = v;
    }
    function us(e, i, o, u, f, d) {
      Ye = It._x = It._y = false, ri(e, i, o, u, f, d, 0, false, true);
      let { left: x, top: b, width: _, height: v } = pt, T = _ > 0 || v > 0, H = ns != x || is != b || os != _ || ss != v;
      if (T && H && dn(pt), It.setScale && T && H) {
        let et = x, B = _, N = b, U = v;
        if (W.ori == 1 && (et = b, B = v, N = x, U = _), Ct && He(E, ve(et, E), ve(et + B, E)), Yt) for (let k in z) {
          let L = z[k];
          k != E && L.from == null && L.min != ut && He(k, ve(N + U, k), ve(N, k));
        }
        ai();
      } else Y.lock && (Y._lock = !Y._lock, Qe(i, true, e != null));
      e != null && (hl(wn, _n), jl(wn, n, dt, bt, X, D, null));
    }
    function as(e) {
      Y._lock || (qe(e), Zn(), ai(), e != null && jl(wi, n, dt, bt, X, D, null));
    }
    function fs() {
      j.forEach(sr), Un(n.width, n.height, true);
    }
    Le(Ul, ll, fs);
    const El = {};
    El.mousedown = rs, El.mousemove = ls, El.mouseup = us, El.dblclick = as, El.setSeries = (e, i, o, u) => {
      (o = (0, St.match[2])(n, i, o)) != -1 && _e(o, u, true, false);
    }, _t && ($t(mi, S, rs), $t(xn, S, ls), $t(gi, S, (e) => {
      qe(e), Nl(false);
    }), $t(xi, S, function(e) {
      if (Y._lock) return;
      qe(e);
      let i = Ye;
      if (Ye) {
        let o, u, f = true, d = true, x = 10;
        W.ori == 0 ? (o = Ct, u = Yt) : (o = Yt, u = Ct), o && u && (f = x >= dt || dt >= X - x, d = x >= bt || bt >= D - x), o && f && (dt = kl > dt ? 0 : X), u && d && (bt = yl > bt ? 0 : D), Qe(null, true, true), Ye = false;
      }
      dt = -10, bt = -10, J.fill(null), Qe(null, true, true), i && (Ye = i);
    }), $t(wi, S, as), On.add(n), n.syncRect = Nl);
    const pn = n.hooks = t.hooks || {};
    function Ht(e, i, o) {
      ii ? Il.push([e, i, o]) : e in pn && pn[e].forEach((u) => {
        u.call(null, n, i, o);
      });
    }
    (t.plugins || []).forEach((e) => {
      for (let i in e.hooks) pn[i] = (pn[i] || []).concat(e.hooks[i]);
    });
    const cs = (e, i, o) => o, St = Tt({ key: null, setSeries: false, filters: { pub: Fi, sub: Fi }, scales: [E, M[1] ? M[1].scale : null], match: [Ri, Ri, cs], values: [null, null] }, Y.sync);
    St.match.length == 2 && St.match.push(cs), Y.sync = St;
    const hs = St.key, fi = vo(hs);
    function jl(e, i, o, u, f, d, x) {
      St.filters.pub(e, i, o, u, f, d, x) && fi.pub(e, i, o, u, f, d, x);
    }
    function ci() {
      Ht("init", t, l), No(l || t.data, false), I[E] ? oi(E, I[E]) : Zn(), rn = pt.show && (pt.width > 0 || pt.height > 0), Xe = ae = true, Un(t.width, t.height);
    }
    return fi.sub(n), n.pub = function(e, i, o, u, f, d, x) {
      St.filters.sub(e, i, o, u, f, d, x) && El[e](null, i, o, u, f, d, x);
    }, n.destroy = function() {
      fi.unsub(n), On.delete(n), We.clear(), yn(Ul, ll, fs), m.remove(), te == null || te.remove(), Ht("destroy");
    }, M.forEach(Lo), j.forEach(function(e, i) {
      if (e._show = e.show, e.show) {
        let o = z[e.scale];
        o == null && (e.scale = e.side % 2 ? M[1].scale : E, o = z[e.scale]);
        let u = o.time;
        e.size = tt(e.size), e.space = tt(e.space), e.rotate = tt(e.rotate), De(e.incrs) && e.incrs.forEach((d) => {
          !ze.has(d) && ze.set(d, Ii(d));
        }), e.incrs = tt(e.incrs || (o.distr == 2 ? Ps : u ? G == 1 ? As : Ys : je)), e.splits = tt(e.splits || (u && o.distr == 1 ? Pt : o.distr == 3 ? Fn : o.distr == 4 ? Os : Ls)), e.stroke = tt(e.stroke), e.grid.stroke = tt(e.grid.stroke), e.ticks.stroke = tt(e.ticks.stroke), e.border.stroke = tt(e.border.stroke);
        let f = e.values;
        e.values = De(f) && !De(f[0]) ? tt(f) : u ? De(f) ? lo(Q, eo(f, xt)) : Oi(f) ? (function(d, x) {
          let b = Pn(x);
          return (_, v) => v.map((T) => b(d(T)));
        })(Q, f) : f || ft : f || Is, e.filter = tt(e.filter || (3 > o.distr || o.log != 10 ? o.distr == 3 && o.log == 2 ? Vs : Hi : Us)), e.font = Ro(e.font), e.labelFont = Ro(e.labelFont), e._size = e.size(n, null, i, 0), e._space = e._rotate = e._incrs = e._found = e._splits = e._values = null, e._size > 0 && (Je[i] = true, e._el = oe("u-axis", y));
      }
    }), s ? s instanceof HTMLElement ? (s.appendChild(m), ci()) : s(n, ci) : ci(), n;
  }
  Ot.assign = Tt, Ot.fmtNum = Sn, Ot.rangeNum = Kl, Ot.rangeLog = $l, Ot.rangeAsinh = Mn, Ot.orient = Ue, Ot.pxRatio = it, Ot.join = function(t, l) {
    if ((function(a) {
      let p = a[0][0], g = p.length;
      for (let m = 1; a.length > m; m++) {
        let w = a[m][0];
        if (w.length != g) return false;
        if (w != p) {
          for (let h = 0; g > h; h++) if (w[h] != p[h]) return false;
        }
      }
      return true;
    })(t)) {
      let a = t[0].slice();
      for (let p = 1; t.length > p; p++) a.push(...t[p].slice(1));
      return (function(p, g = 100) {
        const m = p.length;
        if (1 >= m) return true;
        let w = 0, h = m - 1;
        for (; h >= w && p[w] == null; ) w++;
        for (; h >= w && p[h] == null; ) h--;
        if (w >= h) return true;
        const y = Bt(1, Qt((h - w + 1) / g));
        for (let A = p[w], S = w + y; h >= S; S += y) {
          const P = p[S];
          if (P != null) {
            if (A >= P) return false;
            A = P;
          }
        }
        return true;
      })(a[0]) || (a = (function(p) {
        let g = p[0], m = g.length, w = Array(m);
        for (let y = 0; w.length > y; y++) w[y] = y;
        w.sort((y, A) => g[y] - g[A]);
        let h = [];
        for (let y = 0; p.length > y; y++) {
          let A = p[y], S = Array(m);
          for (let P = 0; m > P; P++) S[P] = A[w[P]];
          h.push(S);
        }
        return h;
      })(a)), a;
    }
    let s = /* @__PURE__ */ new Set();
    for (let a = 0; t.length > a; a++) {
      let p = t[a][0], g = p.length;
      for (let m = 0; g > m; m++) s.add(p[m]);
    }
    let n = [Array.from(s).sort((a, p) => a - p)], r = n[0].length, c = /* @__PURE__ */ new Map();
    for (let a = 0; r > a; a++) c.set(n[0][a], a);
    for (let a = 0; t.length > a; a++) {
      let p = t[a], g = p[0];
      for (let m = 1; p.length > m; m++) {
        let w = p[m], h = Array(r).fill(void 0), y = l ? l[a][m] : 1, A = [];
        for (let S = 0; w.length > S; S++) {
          let P = w[S], V = c.get(g[S]);
          P === null ? y != 0 && (h[V] = P, y == 2 && A.push(V)) : h[V] = P;
        }
        ks(h, A, r), n.push(h);
      }
    }
    return n;
  }, Ot.fmtDate = Pn, Ot.tzDate = function(t, l) {
    let s;
    return l == "UTC" || l == "Etc/UTC" ? s = new Date(+t + 6e4 * t.getTimezoneOffset()) : l == zs ? s = t : (s = new Date(t.toLocaleString("en-US", { timeZone: l })), s.setMilliseconds(t.getMilliseconds())), s;
  }, Ot.sync = vo;
  {
    Ot.addGap = function(l, s, n) {
      let r = l[l.length - 1];
      r && r[0] == s ? r[1] = n : l.push([s, n]);
    }, Ot.clipGaps = en;
    let t = Ot.paths = { points: zo };
    t.linear = Po, t.stepped = function(l) {
      const s = lt(l.align, 1), n = lt(l.ascDesc, false), r = lt(l.alignGaps, 0), c = lt(l.extend, false);
      return (a, p, g, m) => Ue(a, p, (w, h, y, A, S, P, V, G, M, j, z) => {
        [g, m] = Bl(y, g, m);
        let C = w.pxRound, { left: E, width: $ } = a.bbox, K = (J) => C(P(J, A, j, G)), q = (J) => C(V(J, S, z, M)), Z = A.ori == 0 ? rl : ul;
        const W = { stroke: new Path2D(), fill: null, clip: null, band: null, gaps: null, flags: 1 }, F = W.stroke, O = A.dir * (A.ori == 0 ? 1 : -1);
        let nt = q(y[O == 1 ? g : m]), I = K(h[O == 1 ? g : m]), Q = I, xt = I;
        c && s == -1 && (xt = E, Z(F, xt, nt)), Z(F, I, nt);
        for (let J = O == 1 ? g : m; J >= g && m >= J; J += O) {
          let R = y[J];
          if (R == null) continue;
          let Y = K(h[J]), wt = q(R);
          s == 1 ? Z(F, Y, nt) : Z(F, Q, wt), Z(F, Y, wt), nt = wt, Q = Y;
        }
        let Pt = Q;
        c && s == 1 && (Pt = E + $, Z(F, Pt, nt));
        let [ft, Ft] = Gn(a, p);
        if (w.fill != null || ft != 0) {
          let J = W.fill = new Path2D(F), R = q(w.fillTo(a, p, w.min, w.max, ft));
          Z(J, Pt, R), Z(J, xt, R);
        }
        if (!w.spanGaps) {
          let J = [];
          J.push(...In(h, y, g, m, O, K, r));
          let R = w.width * it / 2, Y = n || s == 1 ? R : -R, wt = n || s == -1 ? -R : R;
          J.forEach((_t) => {
            _t[0] += Y, _t[1] += wt;
          }), W.gaps = J = w.gaps(a, p, g, m, J), W.clip = en(J, A.ori, G, M, j, z);
        }
        return Ft != 0 && (W.band = Ft == 2 ? [ye(a, p, g, m, F, -1), ye(a, p, g, m, F, 1)] : ye(a, p, g, m, F, Ft)), W;
      });
    }, t.bars = function(l) {
      const s = lt((l = l || Cl).size, [0.6, ut, 1]), n = l.align || 0, r = l.gap || 0;
      let c = l.radius;
      c = c == null ? [0, 0] : typeof c == "number" ? [c, 0] : c;
      const a = tt(c), p = 1 - s[0], g = lt(s[1], ut), m = lt(s[2], 1), w = lt(l.disp, Cl), h = lt(l.each, () => {
      }), { fill: y, stroke: A } = w;
      return (S, P, V, G) => Ue(S, P, (M, j, z, C, E, $, K, q, Z, W, F) => {
        let O, nt, I = M.pxRound, Q = n, xt = r * it, Pt = g * it, ft = m * it;
        C.ori == 0 ? [O, nt] = a(S, P) : [nt, O] = a(S, P);
        const Ft = C.dir * (C.ori == 0 ? 1 : -1);
        let J, R, Y, wt = C.ori == 0 ? on : Ln, _t = C.ori == 0 ? h : (D, ct, Rt, Be, Te, $e, me) => {
          h(D, ct, Rt, Te, Be, me, $e);
        }, kt = lt(S.bands, Dn).find((D) => D.series[0] == P), te = M.fillTo(S, P, M.min, M.max, kt != null ? kt.dir : 0), al = I(K(te, E, F, Z)), ee = W, yt = I(M.width * it), le = false, Pe = null, re = null, Ae = null, fl = null;
        y == null || yt != 0 && A == null || (le = true, Pe = y.values(S, P, V, G), re = /* @__PURE__ */ new Map(), new Set(Pe).forEach((D) => {
          D != null && re.set(D, new Path2D());
        }), yt > 0 && (Ae = A.values(S, P, V, G), fl = /* @__PURE__ */ new Map(), new Set(Ae).forEach((D) => {
          D != null && fl.set(D, new Path2D());
        })));
        let { x0: cl, size: Fl } = w;
        if (cl != null && Fl != null) {
          Q = 1, j = cl.values(S, P, V, G), cl.unit == 2 && (j = j.map((ct) => S.posToVal(q + ct * W, C.key, true)));
          let D = Fl.values(S, P, V, G);
          R = Fl.unit == 2 ? D[0] * W : $(D[0], C, W, q) - $(0, C, W, q), ee = Ao(j, z, $, C, W, q, ee), Y = ee - R + xt;
        } else ee = Ao(j, z, $, C, W, q, ee), Y = ee * p + xt, R = ee - Y;
        1 > Y && (Y = 0), R / 2 > yt || (yt = 0), 5 > Y && (I = Yi);
        let We = Y > 0;
        R = I(zn(ee - Y - (We ? yt : 0), ft, Pt)), J = (Q == 0 ? R / 2 : Q == Ft ? 0 : R) - Q * Ft * ((Q == 0 ? xt / 2 : 0) + (We ? yt / 2 : 0));
        const $t = { stroke: null, fill: null, clip: null, band: null, gaps: null, flags: 0 }, hl = le ? null : new Path2D();
        let Me = null;
        if (kt != null) Me = S.data[kt.series[1]];
        else {
          let { y0: D, y1: ct } = w;
          D != null && ct != null && (z = ct.values(S, P, V, G), Me = D.values(S, P, V, G));
        }
        let Ve = O * R, X = nt * R;
        for (let D = Ft == 1 ? V : G; D >= V && G >= D; D += Ft) {
          let ct = z[D];
          if (ct == null) continue;
          if (Me != null) {
            let Kt = Me[D] ?? 0;
            if (ct - Kt == 0) continue;
            al = K(Kt, E, F, Z);
          }
          let Rt = $(C.distr != 2 || w != null ? j[D] : D, C, W, q), Be = K(lt(ct, te), E, F, Z), Te = I(Rt - J), $e = I(Bt(Be, al)), me = I(pe(Be, al)), ue = $e - me;
          if (ct != null) {
            let Kt = 0 > ct ? X : Ve, ge = 0 > ct ? Ve : X;
            le ? (yt > 0 && Ae[D] != null && wt(fl.get(Ae[D]), Te, me + Qt(yt / 2), R, Bt(0, ue - yt), Kt, ge), Pe[D] != null && wt(re.get(Pe[D]), Te, me + Qt(yt / 2), R, Bt(0, ue - yt), Kt, ge)) : wt(hl, Te, me + Qt(yt / 2), R, Bt(0, ue - yt), Kt, ge), _t(S, P, D, Te - yt / 2, me, R + yt, ue);
          }
        }
        return yt > 0 ? $t.stroke = le ? fl : hl : le || ($t._fill = M.width == 0 ? M._fill : M._stroke ?? M._fill, $t.width = 0), $t.fill = le ? re : hl, $t;
      });
    }, t.spline = function(l) {
      return (function(s, n) {
        const r = lt(n == null ? void 0 : n.alignGaps, 0);
        return (c, a, p, g) => Ue(c, a, (m, w, h, y, A, S, P, V, G, M, j) => {
          [p, g] = Bl(h, p, g);
          let z, C, E, $ = m.pxRound, K = (ft) => $(S(ft, y, M, V)), q = (ft) => $(P(ft, A, j, G));
          y.ori == 0 ? (z = ln, E = rl, C = So) : (z = nn, E = ul, C = Eo);
          const Z = y.dir * (y.ori == 0 ? 1 : -1);
          let W = K(w[Z == 1 ? p : g]), F = W, O = [], nt = [];
          for (let ft = Z == 1 ? p : g; ft >= p && g >= ft; ft += Z) if (h[ft] != null) {
            let Ft = K(w[ft]);
            O.push(F = Ft), nt.push(q(h[ft]));
          }
          const I = { stroke: s(O, nt, z, E, C, $), fill: null, clip: null, band: null, gaps: null, flags: 1 }, Q = I.stroke;
          let [xt, Pt] = Gn(c, a);
          if (m.fill != null || xt != 0) {
            let ft = I.fill = new Path2D(Q), Ft = q(m.fillTo(c, a, m.min, m.max, xt));
            E(ft, F, Ft), E(ft, W, Ft);
          }
          if (!m.spanGaps) {
            let ft = [];
            ft.push(...In(w, h, p, g, Z, K, r)), I.gaps = ft = m.gaps(c, a, p, g, ft), I.clip = en(ft, y.ori, V, G, M, j);
          }
          return Pt != 0 && (I.band = Pt == 2 ? [ye(c, a, p, g, Q, -1), ye(c, a, p, g, Q, 1)] : ye(c, a, p, g, Q, Pt)), I;
        });
      })(Zs, l);
    };
  }
  return Ot;
})();
var uplot_default = uPlot;

// web/js/libs/tsgraph/src/vendor/uplot-css.js
var UPLOT_CSS = `.uplot, .uplot *, .uplot *::before, .uplot *::after {box-sizing: border-box;}.uplot {font-family: system-ui, -apple-system, "Segoe UI", Roboto, "Helvetica Neue", Arial, "Noto Sans", sans-serif, "Apple Color Emoji", "Segoe UI Emoji", "Segoe UI Symbol", "Noto Color Emoji";line-height: 1.5;width: min-content;}.u-title {text-align: center;font-size: 18px;font-weight: bold;}.u-wrap {position: relative;user-select: none;}.u-over, .u-under {position: absolute;}.u-under {overflow: hidden;}.uplot canvas {display: block;position: relative;width: 100%;height: 100%;}.u-axis {position: absolute;}.u-legend {font-size: 14px;margin: auto;text-align: center;}.u-inline {display: block;}.u-inline * {display: inline-block;}.u-inline tr {margin-right: 16px;}.u-legend th {font-weight: 600;}.u-legend th > * {vertical-align: middle;display: inline-block;}.u-legend .u-marker {width: 1em;height: 1em;margin-right: 4px;background-clip: padding-box !important;}.u-inline.u-live th::after {content: ":";vertical-align: middle;}.u-inline:not(.u-live) .u-value {display: none;}.u-series > * {padding: 4px;}.u-series th {cursor: pointer;}.u-legend .u-off > * {opacity: 0.3;}.u-select {background: rgba(0,0,0,0.07);position: absolute;pointer-events: none;}.u-cursor-x, .u-cursor-y {position: absolute;left: 0;top: 0;pointer-events: none;will-change: transform;}.u-hz .u-cursor-x, .u-vt .u-cursor-y {height: 100%;border-right: 1px dashed #607D8B;}.u-hz .u-cursor-y, .u-vt .u-cursor-x {width: 100%;border-bottom: 1px dashed #607D8B;}.u-cursor-pt {position: absolute;top: 0;left: 0;border-radius: 50%;border: 0 solid;pointer-events: none;will-change: transform;background-clip: padding-box !important;}.u-axis.u-off, .u-select.u-off, .u-cursor-x.u-off, .u-cursor-y.u-off, .u-cursor-pt.u-off {display: none;}`;

// web/js/libs/tsgraph/src/styles.js
var TSGRAPH_STYLE_ID = "tsgraph-style";
var refCount = 0;
var TSGRAPH_CSS = `
.tsg-root, .tsg-plot-area, .tsg-inspect-bar {
  --tsg-bg: var(--bg, #111419);
  --tsg-panel: var(--panel, #181c23);
  --tsg-input: #1c1f24;
  --tsg-fg: var(--fg, #e6edf3);
  --tsg-dim: var(--dim, #8b949e);
  --tsg-border: var(--border, #2b323d);
  --tsg-accent: var(--green, #4fd07f);
  --tsg-danger: var(--red, #f87171);
}
.tsg-root {
  display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0;
  overflow: hidden; background: var(--tsg-bg); color: var(--tsg-fg);
  font: 12px/1.4 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  position: relative;
}
@media (prefers-color-scheme: light) {
  .tsg-root[data-theme="auto"] {
    --tsg-bg: var(--bg, #f8fafc);
    --tsg-panel: var(--panel, #ffffff);
    --tsg-input: #ffffff;
    --tsg-fg: var(--fg, #0f172a);
    --tsg-dim: var(--dim, #64748b);
    --tsg-border: var(--border, #cbd5e1);
    --tsg-accent: var(--green, #16a34a);
  }
}
.tsg-bar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 5px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-bg); flex: 0 0 auto; min-height: 32px;
}
.tsg-bar-slot { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-bar-secondary { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-spacer { flex: 1 1 auto; }
.tsg-btn {
  background: transparent; color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 4px; padding: 3px 8px; font: inherit; cursor: pointer;
  line-height: 1.3; white-space: nowrap;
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

/* Responsive compact mobile layout (< 640px) */
.tsg-root.tsg-mobile .tsg-bar { gap: 4px; padding: 4px 6px; }
.tsg-root.tsg-mobile .tsg-bar-secondary { display: none; }
.tsg-root.tsg-mobile .tsg-more-btn { display: inline-flex; align-items: center; }
.tsg-root.tsg-mobile .tsg-status { max-width: 120px; font-size: 11px; }
.tsg-mobile-drawer {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 6px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-panel); flex: 0 0 auto;
}
.tsg-mobile-drawer[hidden] { display: none; }

/* Popovers (standalone fallback when no external popover host is given) */
.tsg-popover {
  position: absolute; top: 36px; left: 8px; z-index: 300;
  background: var(--tsg-panel); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 6px;
  padding: 10px 12px; box-shadow: 0 10px 28px rgba(0,0,0,0.48);
  display: flex; flex-direction: column; gap: 8px;
  max-width: min(520px, calc(100% - 16px)); max-height: calc(100% - 48px);
  overflow: auto;
}
.tsg-popover[hidden] { display: none; }
.tsg-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 10px; }
.tsg-row label { display: inline-flex; align-items: center; gap: 4px; cursor: pointer; }
.tsg-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.tsg-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; flex: 0 0 auto; }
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

/* Mobile pinned inspection strip (never covered by fingertip) */
.tsg-inspect-bar {
  display: flex; align-items: center; gap: 8px; flex-wrap: wrap;
  padding: 4px 8px; border-bottom: 1px solid var(--tsg-border);
  background: rgba(20,24,31,0.96); color: var(--tsg-fg);
  font: 11.5px/1.35 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-variant-numeric: tabular-nums; flex: 0 0 auto;
}
.tsg-inspect-bar[hidden] { display: none; }
.tsg-inspect-time { font-weight: 700; color: var(--tsg-accent); white-space: nowrap; }
.tsg-inspect-vals { display: inline-flex; flex-wrap: wrap; gap: 4px 10px; flex: 1 1 auto; }
.tsg-inspect-item { display: inline-flex; align-items: center; gap: 4px; white-space: nowrap; }
.tsg-inspect-close {
  background: transparent; color: var(--tsg-dim); border: 1px solid var(--tsg-border);
  border-radius: 3px; padding: 0 6px; cursor: pointer; font: inherit; line-height: 1.5;
}

/* Plot stack & touch-friendly draggable dividers */
.tsg-plot-area {
  display: flex; flex-direction: column; flex: 1 1 auto;
  min-height: 0; min-width: 0; padding: 4px 8px 6px;
  touch-action: none; overscroll-behavior: contain; overflow-y: auto; overflow-x: hidden;
  position: relative;
}
.tsg-plot-area:focus-visible, .tsg-plot-area[data-graph-active] {
  outline: 2px solid var(--tsg-accent, var(--green, #4fd07f));
  outline-offset: -2px;
}
.tsg-plot-area[data-graph-active] {
  box-shadow: inset 0 0 0 1px rgba(79,208,127,0.35);
}

/* Standardized keyboard-navigable Y-axis channel picker */
.tsg-ch-picker {
  display: flex; flex-direction: column; gap: 4px; min-width: 220px; max-width: 340px;
}
.tsg-ch-picker-head {
  display: flex; align-items: baseline; justify-content: space-between; gap: 8px;
  padding-bottom: 4px; border-bottom: 1px solid var(--tsg-border, var(--border, #2b323d));
}
.tsg-ch-picker-title { font-weight: 600; font-size: 12px; color: var(--tsg-fg, var(--fg, #e6edf3)); }
.tsg-ch-picker-hint { font-size: 10.5px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-ch-picker-list { display: flex; flex-direction: column; gap: 2px; max-height: 280px; overflow-y: auto; }
.tsg-ch-row {
  display: flex; align-items: center; gap: 7px; padding: 4px 6px; border-radius: 4px;
  cursor: pointer; user-select: none; border: 1px solid transparent;
}
.tsg-ch-row:hover { background: rgba(255,255,255,0.06); }
.tsg-ch-row.is-on { background: rgba(79,208,127,0.08); }
.tsg-ch-row:focus-within {
  outline: 1px solid var(--tsg-accent, var(--green, #4fd07f));
  background: rgba(79,208,127,0.14);
}
.tsg-ch-cb { margin: 0; accent-color: var(--tsg-accent, var(--green, #4fd07f)); cursor: pointer; }
.tsg-ch-lbl { flex: 1 1 auto; font-weight: 500; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.tsg-ch-unit { font-size: 11px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-ch-key {
  font: 600 10px/1.2 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  padding: 1px 4px; border: 1px solid var(--tsg-border, var(--border, #2b323d));
  border-radius: 3px; color: var(--tsg-dim, var(--dim, #8b949e));
}
.tsg-ch-picker-empty { padding: 6px; font-size: 11.5px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-chart {
  width: 100%; overflow: hidden; min-height: 0;
  touch-action: none; overscroll-behavior: contain;
}
.tsg-chart[hidden], .tsg-splitter[hidden] { display: none; }
.tsg-splitter {
  flex: 0 0 12px; position: relative; cursor: row-resize; touch-action: none;
  z-index: 4; display: flex; align-items: center; justify-content: center;
  background: linear-gradient(
    to bottom,
    transparent calc(50% - 0.5px),
    var(--tsg-border, var(--border, #333b48)) calc(50% - 0.5px),
    var(--tsg-border, var(--border, #333b48)) calc(50% + 0.5px),
    transparent calc(50% + 0.5px)
  );
}
.tsg-splitter::before {
  content: ''; position: absolute; left: 0; right: 0; top: -6px; bottom: -6px;
}
.tsg-splitter::after {
  content: ''; width: 48px; height: 4px; border-radius: 999px;
  background: var(--tsg-dim, var(--dim, #8b949e)); opacity: 0.6;
  transition: background 0.12s, width 0.12s, opacity 0.12s;
}
.tsg-splitter:hover, .tsg-splitter.dragging {
  background: linear-gradient(
    to bottom,
    transparent calc(50% - 1px),
    var(--tsg-accent, var(--green, #4fd07f)) calc(50% - 1px),
    var(--tsg-accent, var(--green, #4fd07f)) calc(50% + 1px),
    transparent calc(50% + 1px)
  );
}
.tsg-splitter:hover::after, .tsg-splitter.dragging::after {
  background: var(--tsg-accent, var(--green, #4fd07f)); width: 72px; opacity: 1;
}
@media (pointer: coarse) {
  .tsg-splitter { flex: 0 0 16px; }
  .tsg-splitter::before { top: -10px; bottom: -10px; }
  .tsg-splitter::after { width: 56px; height: 4px; opacity: 0.72; }
}

/* Floating desktop tooltip */
.tsg-tooltip {
  position: absolute; z-index: 450; pointer-events: none;
  background: rgba(18,21,26,0.95); color: #e6edf3; border: 1px solid #303846;
  border-radius: 4px; padding: 5px 8px;
  font: 12px/1.45 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  white-space: nowrap; box-shadow: 0 4px 16px rgba(0,0,0,0.5);
}
.tsg-tooltip[hidden] { display: none; }
`;
function acquireTsGraphStyle() {
  refCount++;
  if (typeof document === "undefined" || document.getElementById(TSGRAPH_STYLE_ID)) return;
  const st = document.createElement("style");
  st.id = TSGRAPH_STYLE_ID;
  st.textContent = `${UPLOT_CSS}
${TSGRAPH_CSS}`;
  document.head.appendChild(st);
}
function releaseTsGraphStyle() {
  refCount = Math.max(0, refCount - 1);
  if (refCount === 0 && typeof document !== "undefined") {
    document.getElementById(TSGRAPH_STYLE_ID)?.remove();
  }
}

// web/js/libs/tsgraph/src/splitter.js
function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(v, hi));
}
function makeSplitter(handle, {
  axis = "y",
  shouldStart,
  onStart,
  onDrag,
  onEnd,
  onReset
} = {}) {
  let activeId = null;
  let startX = 0;
  let startY = 0;
  let moved = false;
  let lastTapAt = 0;
  let lastTapX = 0;
  let lastTapY = 0;
  const ac = new AbortController();
  const opts = { signal: ac.signal };
  handle.addEventListener("pointerdown", (e) => {
    if (!e.isPrimary || e.pointerType === "mouse" && e.button !== 0 || e.button > 0) return;
    if (shouldStart && !shouldStart(e)) return;
    activeId = e.pointerId;
    startX = e.clientX;
    startY = e.clientY;
    moved = false;
    try {
      handle.setPointerCapture?.(e.pointerId);
    } catch {
    }
    handle.classList?.add("dragging");
    if (typeof document !== "undefined" && document.body?.style) {
      document.body.style.userSelect = "none";
    }
    onStart?.();
    e.preventDefault();
  }, opts);
  if (typeof window !== "undefined") {
    window.addEventListener("pointermove", (e) => {
      if (e.pointerId !== activeId) return;
      const dx = e.clientX - startX;
      const dy = e.clientY - startY;
      if (Math.abs(dx) > 4 || Math.abs(dy) > 4) moved = true;
      onDrag?.(axis === "x" ? dx : dy, { dx, dy });
      e.preventDefault();
    }, opts);
    const end = (e) => {
      if (e.pointerId !== activeId) return;
      activeId = null;
      try {
        handle.releasePointerCapture?.(e.pointerId);
      } catch {
      }
      handle.classList?.remove("dragging");
      if (typeof document !== "undefined" && document.body?.style) {
        document.body.style.userSelect = "";
      }
      onEnd?.();
      if (!moved && e.type === "pointerup" && e.pointerType !== "mouse" && typeof onReset === "function") {
        const now = Date.now();
        if (now - lastTapAt <= 320 && Math.hypot(e.clientX - lastTapX, e.clientY - lastTapY) < 28) {
          lastTapAt = 0;
          onReset();
        } else {
          lastTapAt = now;
          lastTapX = e.clientX;
          lastTapY = e.clientY;
        }
      }
    };
    window.addEventListener("pointerup", end, opts);
    window.addEventListener("pointercancel", end, opts);
  }
  if (typeof onReset === "function") {
    handle.addEventListener("dblclick", (e) => {
      e.preventDefault();
      onReset();
    }, opts);
  }
  if (handle.style) {
    handle.style.cursor = axis === "x" ? "col-resize" : "row-resize";
    handle.style.touchAction = "none";
  }
  return {
    destroy() {
      if (activeId !== null) {
        activeId = null;
        if (typeof document !== "undefined" && document.body?.style) {
          document.body.style.userSelect = "";
        }
      }
      ac.abort();
    }
  };
}

// web/js/libs/tsgraph/src/config.js
var WINDOW_OPTIONS = Object.freeze([
  1,
  2,
  5,
  10,
  15,
  30,
  60,
  120,
  300,
  600,
  900,
  1800,
  3600,
  7200,
  10800,
  18e3,
  28800,
  43200,
  86400
]);
var WINDOW_LABELS = Object.freeze([
  "1s",
  "2s",
  "5s",
  "10s",
  "15s",
  "30s",
  "1m",
  "2m",
  "5m",
  "10m",
  "15m",
  "30m",
  "1h",
  "2h",
  "3h",
  "5h",
  "8h",
  "12h",
  "24h"
]);
var MIN_SPAN_SECONDS = 0.05;
var MAX_SPAN_SECONDS = 86400;
var DEFAULT_PALETTE = Object.freeze([
  "#4fd07f",
  "#e0625e",
  "#3f95e0",
  "#f59e0b",
  "#c084fc",
  "#40cce8",
  "#f472b6",
  "#a3e635"
]);
function formatSpanLabel(spanSeconds) {
  const s = Number(spanSeconds);
  if (!Number.isFinite(s) || s <= 0) return "--";
  if (s < 1) return `${Math.round(s * 1e3)}ms`;
  if (s < 60) {
    return Math.abs(s - Math.round(s)) < 0.05 ? `${Math.round(s)}s` : `${s.toFixed(1)}s`;
  }
  if (s < 3600) {
    const m = s / 60;
    return Math.abs(m - Math.round(m)) < 0.05 ? `${Math.round(m)}m` : `${m.toFixed(1)}m`;
  }
  const h = s / 3600;
  return Math.abs(h - Math.round(h)) < 0.05 ? `${Math.round(h)}h` : `${h.toFixed(1)}h`;
}
function nearestWindowIndex(spanSeconds, windows = WINDOW_OPTIONS) {
  const list = Array.isArray(windows) && windows.length ? windows : WINDOW_OPTIONS;
  const s = Math.max(1e-6, Number(spanSeconds) || list[0]);
  const logS = Math.log(s);
  let bestIdx = 0;
  let bestDist = Infinity;
  for (let i = 0; i < list.length; i++) {
    const d = Math.abs(logS - Math.log(Math.max(1e-6, list[i])));
    if (d < bestDist) {
      bestDist = d;
      bestIdx = i;
    }
  }
  return bestIdx;
}
function normalizeLimit(lim) {
  if (!lim || typeof lim !== "object") return { mode: "auto", min: null, max: null };
  const mode = lim.mode === "lock" ? "lock" : lim.mode === "manual" ? "manual" : "auto";
  const min = lim.min !== null && lim.min !== void 0 && lim.min !== "" && Number.isFinite(Number(lim.min)) ? Number(lim.min) : null;
  const max = lim.max !== null && lim.max !== void 0 && lim.max !== "" && Number.isFinite(Number(lim.max)) ? Number(lim.max) : null;
  if (mode === "manual" && min !== null && max !== null && max <= min) {
    return { mode: "auto", min: null, max: null };
  }
  return { mode, min, max };
}
function normalizeAxis(raw, fallbackId, fallbackLabel = "") {
  const ax = raw && typeof raw === "object" ? raw : {};
  const id = String(ax.id || fallbackId || "y");
  const side = ax.side === "right" ? "right" : "left";
  const unit = ax.unit != null ? String(ax.unit) : "";
  const label = ax.label != null ? String(ax.label) : unit || fallbackLabel || id;
  const decimals = Number.isInteger(ax.decimals) && ax.decimals >= 0 ? ax.decimals : 3;
  const autoPad = Number.isFinite(Number(ax.autoPad)) && Number(ax.autoPad) >= 0 ? Number(ax.autoPad) : 0.08;
  return {
    id,
    side,
    label,
    unit,
    decimals,
    autoPad,
    color: ax.color ? String(ax.color) : null,
    lockLabel: ax.lockLabel ? String(ax.lockLabel) : `Lock ${label || id}`,
    formatValue: typeof ax.formatValue === "function" ? ax.formatValue : null,
    limit: normalizeLimit(ax.limit),
    defaultRange: Array.isArray(ax.defaultRange) && ax.defaultRange.length === 2 ? [ax.defaultRange[0], ax.defaultRange[1]] : null
  };
}
function normalizePlot(raw, idx = 0) {
  const p = raw && typeof raw === "object" ? raw : {};
  const id = String(p.id || `plot_${idx}`);
  const label = String(p.label ?? p.title ?? id);
  const heightRatio = Number.isFinite(Number(p.heightRatio)) && Number(p.heightRatio) > 0 ? Number(p.heightRatio) : 1;
  const minHeightPx = Number.isFinite(Number(p.minHeightPx)) && Number(p.minHeightPx) >= 48 ? Number(p.minHeightPx) : 84;
  const collapsible = p.collapsible !== false;
  let axes;
  if (Array.isArray(p.axes) && p.axes.length > 0) {
    const seen = /* @__PURE__ */ new Set();
    axes = [];
    p.axes.forEach((ax, aIdx) => {
      const norm = normalizeAxis(ax, aIdx === 0 ? id : `${id}_y${aIdx}`, label);
      if (seen.has(norm.id)) norm.id = `${norm.id}_${aIdx}`;
      seen.add(norm.id);
      axes.push(norm);
    });
  } else {
    axes = [normalizeAxis({
      id,
      side: p.side || "left",
      label: p.axisLabel ?? p.unit ?? "",
      unit: p.unit ?? "",
      decimals: p.decimals ?? 3,
      autoPad: p.autoPad ?? 0.08,
      lockLabel: p.lockLabel ?? `Lock ${label}`,
      formatValue: p.formatValue,
      limit: p.limit,
      defaultRange: p.defaultRange
    }, id, label)];
  }
  return {
    id,
    label,
    heightRatio,
    minHeightPx,
    collapsible,
    axes,
    meta: p.meta ?? null
  };
}
function normalizeSeries(raw, idx = 0, plotMap = /* @__PURE__ */ new Map(), firstPlotId = null) {
  const s = raw && typeof raw === "object" ? raw : {};
  const id = String(s.id || `series_${idx}`);
  let plotId = s.plotId != null ? String(s.plotId) : firstPlotId;
  if (!plotMap.has(plotId)) {
    plotId = firstPlotId;
  }
  const plot = plotMap.get(plotId);
  let axisId = s.axisId != null ? String(s.axisId) : plot?.axes[0]?.id ?? null;
  if (plot && !plot.axes.some((a) => a.id === axisId)) {
    axisId = plot.axes[0]?.id ?? null;
  }
  const axis = plot?.axes.find((a) => a.id === axisId) || null;
  const derive = typeof s.derive === "function" ? s.derive : null;
  const deriveBounds = typeof s.deriveBounds === "function" ? s.deriveBounds : null;
  const integrateFrom = s.integrateFrom ? String(s.integrateFrom) : null;
  const hasExplicitCol = Number.isInteger(s.colIdx);
  const colIdx = hasExplicitCol ? s.colIdx : derive || integrateFrom ? null : idx;
  return {
    id,
    plotId,
    axisId,
    colIdx,
    chIdx: Number.isInteger(s.chIdx) ? s.chIdx : colIdx,
    label: String(s.label ?? id),
    chipLabel: String(s.chipLabel ?? s.label ?? id),
    color: String(s.color || DEFAULT_PALETTE[idx % DEFAULT_PALETTE.length]),
    unit: s.unit != null ? String(s.unit) : axis?.unit ?? "",
    decimals: Number.isInteger(s.decimals) && s.decimals >= 0 ? s.decimals : axis?.decimals ?? 3,
    defaultOn: s.defaultOn !== void 0 ? !!s.defaultOn : true,
    envelope: s.envelope !== false,
    width: Number.isFinite(Number(s.width)) && Number(s.width) > 0 ? Number(s.width) : 1.25,
    derive,
    deriveBounds,
    integrateFrom,
    integrateScale: Number.isFinite(Number(s.integrateScale)) && Number(s.integrateScale) !== 0 ? Number(s.integrateScale) : 1 / 3600,
    // default seconds -> hours (e.g. W -> Wh)
    maxGapSec: Number.isFinite(Number(s.maxGapSec)) && Number(s.maxGapSec) > 0 ? Number(s.maxGapSec) : 5,
    anchorKey: s.anchorKey ? String(s.anchorKey) : null,
    formatTooltip: typeof s.formatTooltip === "function" ? s.formatTooltip : null,
    meta: s.meta ?? null
  };
}
function normalizeMarker(raw, idx = 0) {
  const m = raw && typeof raw === "object" ? raw : {};
  const id = String(m.id || `marker_${idx}`);
  return {
    id,
    label: String(m.label ?? id),
    defaultOn: m.defaultOn !== void 0 ? !!m.defaultOn : true,
    plotIds: m.plotIds === "all" || Array.isArray(m.plotIds) ? m.plotIds : "first",
    colorFor: typeof m.colorFor === "function" ? m.colorFor : (() => String(m.color || "#f2f2f2")),
    selectedColor: String(m.selectedColor || "#ffd933"),
    labelFor: typeof m.labelFor === "function" ? m.labelFor : null,
    formatTooltip: typeof m.formatTooltip === "function" ? m.formatTooltip : null,
    pickable: m.pickable !== false
  };
}
function normalizeConfig(rawConfig = {}) {
  const cfg = rawConfig && typeof rawConfig === "object" ? rawConfig : {};
  const rawPlots = Array.isArray(cfg.plots) ? cfg.plots : [];
  const plots = [];
  const plotMap = /* @__PURE__ */ new Map();
  rawPlots.forEach((p, idx) => {
    const norm = normalizePlot(p, idx);
    if (plotMap.has(norm.id)) norm.id = `${norm.id}_${idx}`;
    plotMap.set(norm.id, norm);
    plots.push(norm);
  });
  const rawSeries = Array.isArray(cfg.series) ? cfg.series : [];
  if (!plots.length && rawSeries.length) {
    const defPlot = normalizePlot({
      id: "main",
      label: rawSeries[0]?.label || "Plot",
      unit: rawSeries[0]?.unit || ""
    }, 0);
    plotMap.set(defPlot.id, defPlot);
    plots.push(defPlot);
  }
  const firstPlotId = plots[0]?.id ?? null;
  const series = [];
  const seenSeries = /* @__PURE__ */ new Set();
  rawSeries.forEach((s, idx) => {
    const norm = normalizeSeries(s, idx, plotMap, firstPlotId);
    if (seenSeries.has(norm.id)) norm.id = `${norm.id}_${idx}`;
    seenSeries.add(norm.id);
    series.push(norm);
  });
  const markers = Array.isArray(cfg.markers) ? cfg.markers.map((m, idx) => normalizeMarker(m, idx)) : [];
  const tl = cfg.timeline && typeof cfg.timeline === "object" ? cfg.timeline : {};
  const rawWindows = Array.isArray(tl.windows) && tl.windows.length ? tl.windows.map(Number).filter((n) => Number.isFinite(n) && n > 0).sort((a, b) => a - b) : [...WINDOW_OPTIONS];
  const minSpanSec = Number.isFinite(Number(tl.minSpanSec)) && Number(tl.minSpanSec) > 0 ? Number(tl.minSpanSec) : MIN_SPAN_SECONDS;
  const maxSpanSec = Number.isFinite(Number(tl.maxSpanSec)) && Number(tl.maxSpanSec) > minSpanSec ? Number(tl.maxSpanSec) : MAX_SPAN_SECONDS;
  const defaultWindowSec = Number.isFinite(Number(tl.defaultWindowSec)) && Number(tl.defaultWindowSec) > 0 ? Math.max(minSpanSec, Math.min(maxSpanSec, Number(tl.defaultWindowSec))) : 10;
  const xMode = tl.xMode === "wallClock" || tl.xMode === "elapsed" ? tl.xMode : "relative";
  const timeline = {
    xMode,
    windows: rawWindows.length ? rawWindows : [...WINDOW_OPTIONS],
    defaultWindowSec,
    minSpanSec,
    maxSpanSec,
    liveLock: tl.liveLock !== void 0 ? !!tl.liveLock : true,
    allowUnlockOnPan: tl.allowUnlockOnPan !== void 0 ? !!tl.allowUnlockOnPan : true,
    persistKey: tl.persistKey ? String(tl.persistKey) : ""
  };
  const uiRaw = cfg.ui && typeof cfg.ui === "object" ? cfg.ui : {};
  const ui = {
    title: uiRaw.title ? String(uiRaw.title) : "",
    showToolbar: uiRaw.showToolbar !== false,
    showChannels: uiRaw.showChannels !== false,
    showLimits: uiRaw.showLimits !== false,
    showLiveLock: uiRaw.showLiveLock !== false,
    showWindowSlider: uiRaw.showWindowSlider !== false,
    showWindowPresets: uiRaw.showWindowPresets !== false,
    showTiers: !!uiRaw.showTiers,
    showExport: !!uiRaw.showExport,
    extraActions: Array.isArray(uiRaw.extraActions) ? uiRaw.extraActions : [],
    mobileBreakpointPx: Number.isFinite(Number(uiRaw.mobileBreakpointPx)) && Number(uiRaw.mobileBreakpointPx) > 0 ? Number(uiRaw.mobileBreakpointPx) : 640
  };
  return {
    plots,
    series,
    markers,
    timeline,
    ui,
    formatTooltipFooter: typeof cfg.formatTooltipFooter === "function" ? cfg.formatTooltipFooter : null
  };
}
function addPlotToConfig(config, plotSpec) {
  const norm = normalizeConfig(config);
  const next = normalizePlot(plotSpec, norm.plots.length);
  if (norm.plots.some((p) => p.id === next.id)) {
    return {
      ...norm,
      plots: norm.plots.map((p) => p.id === next.id ? next : p)
    };
  }
  return {
    ...norm,
    plots: [...norm.plots, next]
  };
}
function removePlotFromConfig(config, plotId) {
  const norm = normalizeConfig(config);
  const id = String(plotId);
  return {
    ...norm,
    plots: norm.plots.filter((p) => p.id !== id),
    series: norm.series.filter((s) => s.plotId !== id)
  };
}
function addSeriesToConfig(config, seriesSpec) {
  const norm = normalizeConfig(config);
  const plotMap = new Map(norm.plots.map((p) => [p.id, p]));
  const firstPlotId = norm.plots[0]?.id ?? null;
  const next = normalizeSeries(seriesSpec, norm.series.length, plotMap, firstPlotId);
  if (norm.series.some((s) => s.id === next.id)) {
    return {
      ...norm,
      series: norm.series.map((s) => s.id === next.id ? next : s)
    };
  }
  return {
    ...norm,
    series: [...norm.series, next]
  };
}
function removeSeriesFromConfig(config, seriesId) {
  const norm = normalizeConfig(config);
  const id = String(seriesId);
  return {
    ...norm,
    series: norm.series.filter((s) => s.id !== id)
  };
}

// web/js/libs/tsgraph/src/ring.js
var DEFAULT_MAX_CAP = 1728e3;
function ringLowerBound(n, tMin, timeOf) {
  let lo = 0;
  let hi = n;
  while (lo < hi) {
    const mid = lo + (hi - lo >> 1);
    if (timeOf(mid) < tMin) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}
function makeColArray(col, cap, defaultStorage) {
  const kind = col?.storage || (defaultStorage === "int32" ? "int32" : col?.scaleNum !== void 0 || col?.scale !== void 0 && col.scale !== 1 ? "int32" : defaultStorage);
  if (kind === "int32") return new Int32Array(cap);
  if (kind === "float32") return new Float32Array(cap);
  return new Float64Array(cap);
}
var SampleRing = class {
  constructor(columns = [{ id: "ch0", scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    const list = Array.isArray(columns) && columns.length ? columns.map((c, idx) => typeof c === "string" ? { id: c, scale: 1 } : { ...c, id: String(c?.id || `ch${idx}`), scale: c?.scale ?? 1 }) : [{ id: "ch0", scale: 1 }];
    this.channels = list;
    this.columns = list;
    this.nCh = list.length;
    this.cap = Math.max(16, cap | 0);
    this.maxCap = Math.max(this.cap, maxCap | 0);
    this._defaultStorage = opts?.storage || "float64";
    this.tUs = new Float64Array(this.cap);
    this.seq = new Uint32Array(this.cap);
    this.energyNwh = new Float64Array(this.cap);
    this.chargeNah = new Float64Array(this.cap);
    this.cols = list.map((c) => makeColArray(c, this.cap, this._defaultStorage));
    this._isIntCol = this.cols.map((arr) => arr instanceof Int32Array);
    this.head = 0;
    this.n = 0;
    this._byId = new Map(list.map((c, i) => [c.id.toLowerCase(), i]));
    this._vbusIdx = this._findColumn(["vbus", "v"], 0);
    this._ibusIdx = this._findColumn(["ibus", "i", "curr"], 1);
  }
  _findColumn(ids, axisCode) {
    for (const id of ids) {
      if (this._byId.has(id)) return this._byId.get(id);
    }
    if (axisCode !== void 0) {
      return this.channels.findIndex((c) => c.axis === axisCode);
    }
    return -1;
  }
  columnIndex(id) {
    const idx = this._byId.get(String(id || "").toLowerCase());
    return idx === void 0 ? -1 : idx;
  }
  channelIndex(id) {
    return this.columnIndex(id);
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
    this.tUs[idx] = tUs;
    this.seq[idx] = seq >>> 0;
    this.energyNwh[idx] = energyNwh;
    this.chargeNah[idx] = chargeNah;
    for (let c = 0; c < this.nCh; c++) {
      const raw = values && values[c] !== void 0 ? values[c] : 0;
      this.cols[c][idx] = this._isIntCol[c] ? raw | 0 : Number(raw);
    }
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }
  // Generic convenience helper accepting a map or array of physical values.
  pushRow(tUs, rowValues, meta = null) {
    if (Array.isArray(rowValues) || ArrayBuffer.isView(rowValues)) {
      this.pushSample(tUs, meta?.seq ?? 0, rowValues, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
      return;
    }
    const arr = new Float64Array(this.nCh);
    if (rowValues && typeof rowValues === "object") {
      for (let c = 0; c < this.nCh; c++) {
        const ch = this.channels[c];
        const v = rowValues[ch.id];
        if (v !== void 0) {
          arr[c] = this._isIntCol[c] && ch.scale && ch.scale !== 1 ? Math.round(v / ch.scale) : Number(v);
        } else {
          arr[c] = NaN;
        }
      }
    }
    this.pushSample(tUs, meta?.seq ?? 0, arr, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
  }
  mergeSortedBatch(samples) {
    if (!Array.isArray(samples) || samples.length === 0) return 0;
    if (this.n === 0 || samples[0].tUs > this.timeAt(this.n - 1)) {
      this._ensureRoom(samples.length);
      for (let i = 0; i < samples.length; i++) {
        const s = samples[i];
        this.pushSample(s.tUs, s.seq ?? 0, s.values, s.energyNwh ?? 0, s.chargeNah ?? 0);
      }
      return samples.length;
    }
    const totalEst = Math.min(this.maxCap, this.n + samples.length);
    const newCap = Math.max(this.cap, totalEst);
    const nT = new Float64Array(newCap);
    const nSeq = new Uint32Array(newCap);
    const nE = new Float64Array(newCap);
    const nQ = new Float64Array(newCap);
    const nCols = this.cols.map((arr) => new arr.constructor(newCap));
    let a = 0;
    let b = 0;
    let out = 0;
    let added = 0;
    let lastT = -Infinity;
    const writeExisting = (i) => {
      const p = this.at(i);
      const t = this.tUs[p];
      if (t === lastT && out > 0) return;
      nT[out] = t;
      nSeq[out] = this.seq[p];
      nE[out] = this.energyNwh[p];
      nQ[out] = this.chargeNah[p];
      for (let c = 0; c < this.nCh; c++) nCols[c][out] = this.cols[c][p];
      lastT = t;
      out++;
    };
    const writeIncoming = (s, countAsNew = true) => {
      const t = s.tUs;
      if (t === lastT && out > 0) {
        const idx = out - 1;
        if (s.values) {
          for (let c = 0; c < this.nCh; c++) {
            const raw = s.values[c] ?? 0;
            nCols[c][idx] = this._isIntCol[c] ? raw | 0 : Number(raw);
          }
        }
        return;
      }
      nT[out] = t;
      nSeq[out] = (s.seq ?? 0) >>> 0;
      nE[out] = s.energyNwh ?? 0;
      nQ[out] = s.chargeNah ?? 0;
      for (let c = 0; c < this.nCh; c++) {
        const raw = s.values && s.values[c] !== void 0 ? s.values[c] : 0;
        nCols[c][out] = this._isIntCol[c] ? raw | 0 : Number(raw);
      }
      lastT = t;
      out++;
      if (countAsNew) added++;
    };
    while ((a < this.n || b < samples.length) && out < newCap) {
      const ta = a < this.n ? this.timeAt(a) : Infinity;
      const tb = b < samples.length ? samples[b].tUs : Infinity;
      if (tb < ta) {
        writeIncoming(samples[b++], true);
      } else if (ta < tb) {
        writeExisting(a++);
      } else {
        writeIncoming(samples[b++], false);
        a++;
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
  clear() {
    this.head = 0;
    this.n = 0;
  }
  dropOldest(count) {
    const k = Math.max(0, Math.min(this.n, count | 0));
    if (!k) return 0;
    this.head = (this.head + k) % this.cap;
    this.n -= k;
    return k;
  }
  bytesPerSample() {
    let colBytes = 0;
    for (const col of this.cols) colBytes += col.BYTES_PER_ELEMENT;
    return 28 + colBytes;
  }
  byteSize() {
    return this.cap * this.bytesPerSample();
  }
  grow(newCap) {
    if (newCap <= this.cap) return;
    const copyArr = (src) => {
      const dst = new src.constructor(newCap);
      for (let i = 0; i < this.n; i++) dst[i] = src[this.at(i)];
      return dst;
    };
    this.tUs = copyArr(this.tUs);
    this.seq = copyArr(this.seq);
    this.energyNwh = copyArr(this.energyNwh);
    this.chargeNah = copyArr(this.chargeNah);
    this.cols = this.cols.map(copyArr);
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
  valueAt(colIdx, physIdx) {
    if (colIdx === -1) {
      if (this._vbusIdx < 0 || this._ibusIdx < 0) return NaN;
      const v = this.cols[this._vbusIdx][physIdx] * (this.channels[this._vbusIdx].scale ?? 1);
      const a = this.cols[this._ibusIdx][physIdx] * (this.channels[this._ibusIdx].scale ?? 1);
      return v * a;
    }
    const ch = this.channels[colIdx];
    if (!ch) return 0;
    const scale = ch.scale ?? 1;
    return scale === 1 ? this.cols[colIdx][physIdx] : this.cols[colIdx][physIdx] * scale;
  }
  latestPhysIdx() {
    return this.n > 0 ? this.at(this.n - 1) : -1;
  }
};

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
  if (targetTier && active.tier !== targetTier) return false;
  if (active.from === 0 && active.to === 0) return true;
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
    const rWindows = rawBeatsRing ? subtractIntervals(a, b + 1, rawCovered) : [[a, b + 1]];
    for (const [rw0, rw1] of rWindows) {
      const s0 = ring.lowerBound(rw0);
      const s1 = ring.lowerBound(rw1);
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
  let lastNonZeroEnergyK = -1;
  let lastNonZeroEnergyNwh = 0;
  let tailLiveEnergyK = -1;
  let tailLiveEnergyNwh = 0;
  let hasAnyEnergy = Number.isFinite(o.anchorEnergyNwh) && o.anchorEnergyNwh !== 0;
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
            hasAnyEnergy = true;
            if (k >= lastNonZeroEnergyK) {
              lastNonZeroEnergyK = k;
              lastNonZeroEnergyNwh = en;
            }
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
          if (k >= tailLiveEnergyK) {
            tailLiveEnergyK = k;
            tailLiveEnergyNwh = Number.isFinite(en) ? en : 0;
          }
          if (Number.isFinite(en) && en !== 0) {
            hasAnyEnergy = true;
            if (k >= lastNonZeroEnergyK) {
              lastNonZeroEnergyK = k;
              lastNonZeroEnergyNwh = en;
            }
          }
        }
      }
    }
  }
  for (const br of o.breaks || []) {
    if (br.kind === "refining") continue;
    const k0 = Math.ceil((br.from - t0Us) / bucketUs) - firstB;
    const k1 = Math.floor((br.to - t0Us) / bucketUs) - firstB - 1;
    for (let k = Math.max(0, k0); k <= Math.min(nOut - 1, k1); k++) w[k] = 0;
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
    const y = new Float64Array(nOut);
    const yMin = new Float64Array(nOut);
    const yMax = new Float64Array(nOut);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < nOut; k++) {
      if (w[k] > 0) {
        const val = s[k] / w[k];
        const loV = Number.isFinite(mn[k]) ? Math.min(val, mn[k]) : val;
        const hiV = Number.isFinite(mx[k]) ? Math.max(val, mx[k]) : val;
        y[k] = val;
        yMin[k] = loV;
        yMax[k] = hiV;
        if (loV < clo) clo = loV;
        if (hiV > chi) chi = hiV;
      } else {
        y[k] = NaN;
        yMin[k] = NaN;
        yMax[k] = NaN;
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
    const liveTailInView = !!(ring && r1 === ring.n && ring.n > 0);
    let anchorWh = null;
    let anchorIdx = -1;
    if (tailLiveEnergyK >= 0 && tailLiveEnergyNwh !== 0 && w[tailLiveEnergyK] > 0) {
      anchorWh = tailLiveEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyK;
    } else if (hasAnyEnergy && liveTailInView && Number.isFinite(o.anchorEnergyNwh)) {
      anchorWh = o.anchorEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyK >= 0 && w[tailLiveEnergyK] > 0 ? tailLiveEnergyK : -1;
    } else if (lastNonZeroEnergyK >= 0 && w[lastNonZeroEnergyK] > 0) {
      anchorWh = lastNonZeroEnergyNwh * 1e-9;
      anchorIdx = lastNonZeroEnergyK;
    }
    const initialWh = anchorWh === null && ring && r0 > 0 && !segs.length ? integrateRingPrefixWh(ring, r0, maxGapSec) : 0;
    const ey = integrateEnergyWh(xs, powerMean, {
      maxGapSec: Math.max(maxGapSec, bucketS * 1.5, rollupS * 1.5),
      initialWh,
      anchorWh,
      anchorIdx
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < nOut; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }
  return finalizeDeclarativeSeries(
    { xs, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: true, points: count },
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
  let lastNonZeroEnergyIdx = -1;
  let lastNonZeroEnergyNwh = 0;
  let tailLiveEnergyIdx = -1;
  let tailLiveEnergyNwh = 0;
  let hasAnyEnergy = Number.isFinite(o.anchorEnergyNwh) && o.anchorEnergyNwh !== 0;
  const put = (t, curBucketUs, get, getMin, getMax, getEnergy, isLive) => {
    const seamTol = !prevIsLive && isLive ? Math.max(histCadenceUs, liveCadenceUs) : 0;
    const effGapUs = Math.max(gapUs, prevBucketUs * 2.5, curBucketUs * 2.5, seamTol);
    if (n > 0 && (t - prevT > effGapUs || across(prevT, t))) {
      xs[n] = ((prevT + t) / 2 - t0Us) * 1e-6;
      for (let ci = 0; ci < directChs.length; ci++) {
        const ch = directChs[ci];
        outMap.get(ch)[n] = NaN;
        minOutMap.get(ch)[n] = NaN;
        maxOutMap.get(ch)[n] = NaN;
      }
      if (pArr) pArr[n] = NaN;
      n++;
    }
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
      if (isLive) {
        tailLiveEnergyIdx = n;
        tailLiveEnergyNwh = Number.isFinite(en) ? en : 0;
      }
      if (Number.isFinite(en) && en !== 0) {
        hasAnyEnergy = true;
        lastNonZeroEnergyIdx = n;
        lastNonZeroEnergyNwh = en;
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
    const liveTailInView = !!(ring && r1 === ring.n && ring.n > 0);
    let anchorWh = null;
    let anchorIdx = -1;
    if (tailLiveEnergyIdx >= 0 && tailLiveEnergyNwh !== 0) {
      anchorWh = tailLiveEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyIdx;
    } else if (hasAnyEnergy && liveTailInView && Number.isFinite(o.anchorEnergyNwh)) {
      anchorWh = o.anchorEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyIdx;
    } else if (lastNonZeroEnergyIdx >= 0) {
      anchorWh = lastNonZeroEnergyNwh * 1e-9;
      anchorIdx = lastNonZeroEnergyIdx;
    }
    const initialWh = anchorWh === null && ring && r0 > 0 && !segs.length ? integrateRingPrefixWh(ring, r0, maxGapSec) : 0;
    const rollupS = maxRollupBucketUs * 1e-6;
    const ey = integrateEnergyWh(xsSub, pArr.subarray(0, n), {
      maxGapSec: Math.max(maxGapSec, rollupS * 1.5),
      initialWh,
      anchorWh,
      anchorIdx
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
  if (ring && ring.n && t >= ring.timeAt(0)) {
    let i = ring.lowerBound(t);
    if (i >= ring.n) i = ring.n - 1;
    else if (i > 0 && Math.abs(ring.timeAt(i - 1) - t) <= Math.abs(ring.timeAt(i) - t)) i -= 1;
    return ring.energyNwh[ring.at(i)];
  }
  for (const c of chunks || []) {
    if (!c.energy || !c.n || t < c.t[0] || t > c.t[c.n - 1] + (c.bucketUs || 0)) continue;
    let i = lowerBound(c.t, c.n, t);
    if (i >= c.n) i = c.n - 1;
    return c.energy[i];
  }
  return NaN;
}

// web/js/libs/tsgraph/src/log/viewport-loader.js
var NEAR_LIVE_WINDOW_US = 5e6;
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
    this._nearLiveMiss = /* @__PURE__ */ new Map();
    this._lastTier = /* @__PURE__ */ new Map();
    this._gen = 0;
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
    const sdUnknownBounds = source.kind === "sd" && startUs === 0 && endUs === 0 && !(b > a);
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
      const ringStart = source.kind === "meter" && source.ring?.n ? source.ring.timeAt(0) : 0;
      const ringEnd = source.kind === "meter" && source.ring?.n ? source.ring.timeAt(source.ring.n - 1) : 0;
      const liveTailRef = source.kind === "meter" ? Math.max(ringEnd, ringStart, Number(source.lastLiveUs || 0), Number(source.desc?.logTEndUs || 0)) : 0;
      const nlKey = `${sourceId}:${targetTier}`;
      const nlMissedAt = this._nearLiveMiss.get(nlKey) || 0;
      const lastSpan = missing[missing.length - 1];
      const lastIsNearLive = source.kind === "meter" && liveTailRef > 0 && lastSpan[1] >= liveTailRef - NEAR_LIVE_WINDOW_US;
      const pickIdx = missing.length > 1 && lastIsNearLive && Date.now() - nlMissedAt < 2500 ? missing.length - 2 : missing.length - 1;
      const [spanFrom, spanTo] = missing[pickIdx];
      const isNearLive = source.kind === "meter" && liveTailRef > 0 && spanTo >= liveTailRef - NEAR_LIVE_WINDOW_US;
      const samplePeriodUs = Math.max(1e3, Math.round(1e6 / Math.max(1, Number(source.desc?.sps || source.sps) || 50)));
      const tierBucketUs = TIER_BUCKET_US[targetTier] || 0;
      const seamOverlapUs = source.kind === "meter" && ringStart > 0 && spanTo >= ringStart - NEAR_LIVE_WINDOW_US && spanTo <= ringStart + 1 ? Math.max(tierBucketUs, samplePeriodUs) : 0;
      const wireEndUs = spanTo > 0 ? Math.ceil(spanTo + seamOverlapUs) : 0;
      const seamSlackUs = Math.max(tierBucketUs, 2 * samplePeriodUs);
      let cursor = 0;
      let prevChunkTo = 0;
      let prevChunkFrom = 0;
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
              const trueStart = fileTStart || decoded.t0Us || (isLastPage ? decoded.tStartUs : 0);
              if (!source.meta.t_start_us && trueStart) source.meta.t_start_us = trueStart;
              if (!source.meta.t_end_us && decoded.tEndUs) source.meta.t_end_us = decoded.tEndUs;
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
              const trueStart = fileTStart || (isLastPage ? dataStart : 0);
              if (!source.meta.t_start_us && trueStart) source.meta.t_start_us = trueStart;
              if (!source.meta.t_end_us && dataEnd) source.meta.t_end_us = dataEnd;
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
      if (totalFetched === 0 && !hadError && !cancelled && reachedEnd && spanTo > spanFrom) {
        if (isNearLive) {
          this._nearLiveMiss.set(nlKey, Date.now());
        } else {
          store.markAbsent(targetTier, spanFrom, spanTo);
          this._onUpdate?.(source, targetTier);
        }
      } else if (totalFetched > 0 && isNearLive) {
        this._nearLiveMiss.delete(nlKey);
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
function fmt(v, d = 6) {
  return Number.isFinite(v) ? v.toFixed(d) : "";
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
    from,
    to,
    t0Us,
    chMask,
    includeEnergy = !!(chMask & CH_ENERGY),
    current = true,
    fetchRange = null,
    fetchPd = null,
    wantPd = false,
    signal = null,
    onProgress = null,
    idb = session?.hist?.idb || idb_exports
  } = o;
  const parts = [csvHeader(channels, chMask, includeEnergy)];
  let buf = "";
  let rows = 0;
  const totalSpan = Math.max(1, to - from);
  const progress = { done: 0, total: totalSpan, fetched: 0, cached: 0 };
  const flush = (force) => {
    if (buf.length >= PART_CHARS || force && buf) {
      parts.push(buf);
      buf = "";
    }
  };
  const emit = (text) => {
    if (!text) return;
    buf += text;
    for (let i = 0; i < text.length; i++) if (text.charCodeAt(i) === 10) rows++;
    flush(false);
  };
  const check = () => {
    if (signal && signal.cancelled) throw new Error("cancelled");
  };
  const store = current ? session?.hist : null;
  const ring = current ? session?.ring : null;
  const ringStart = ring && ring.n ? ring.timeAt(0) : Infinity;
  const pieces = [];
  const ram = store ? store.query("raw", from, to + 1) : [];
  const serial = session?.desc?.serial || session?.serial || "";
  const sessId = session?.logSessionId || session?.sessionId || "";
  const diskRows = serial && sessId && idb?.listSession ? (await idb.listSession(serial, sessId)).filter((r) => r.tier === "raw" && r.to > from && r.from <= to) : [];
  for (const c of ram) pieces.push({ from: Math.max(from, c.from), to: Math.min(to, c.to), chunk: c });
  for (const d of diskRows) {
    if (ram.some((c) => c.from === d.from)) continue;
    pieces.push({ from: Math.max(from, d.from), to: Math.min(to, d.to), disk: d });
  }
  if (ring && ring.n && ringStart <= to) {
    pieces.push({ from: Math.max(from, ringStart), to: Math.min(to, ring.timeAt(ring.n - 1)), ring: true });
  }
  const have = mergeIntervals(pieces.map((p) => [p.from, p.to]));
  if (typeof fetchRange === "function") {
    for (const m of subtractIntervals(from, to + 1, have)) {
      pieces.push({ from: m[0], to: m[1] - 1, fetch: true });
    }
  }
  pieces.sort((p, q) => p.from - q.from);
  for (const p of pieces) {
    check();
    if (p.chunk) {
      emit(chunkCsv(p.chunk, p.from, Math.min(p.to, ringStart - 1), t0Us, channels, chMask, includeEnergy));
      progress.cached++;
    } else if (p.disk) {
      const c = await idb.getChunk(p.disk.key);
      if (c) emit(chunkCsv(c, p.from, Math.min(p.to, ringStart - 1), t0Us, channels, chMask, includeEnergy));
      progress.cached++;
    } else if (p.ring) {
      emit(ringCsv(ring, p.from, p.to, t0Us, channels, chMask, includeEnergy));
    } else if (p.fetch && typeof fetchRange === "function") {
      const fetchedChunk = await fetchRange(p.from, p.to, signal);
      if (fetchedChunk && fetchedChunk.n) {
        emit(chunkCsv(fetchedChunk, p.from, p.to, t0Us, channels, chMask, includeEnergy));
      }
      progress.fetched++;
    }
    progress.done = Math.min(progress.total, Math.max(progress.done, p.to - from));
    onProgress?.(progress);
  }
  flush(true);
  let pdEvents = [];
  if (wantPd) {
    if (current && session?.pdRing?.n) {
      const pd = session.pdRing;
      for (let i = pd.lowerBound(from); i < pd.n && pd.timeAt(i) <= to; i++) {
        pdEvents.push(pd.get(i));
      }
    }
    if (typeof fetchPd === "function") {
      const extra = await fetchPd(from, to, signal);
      if (Array.isArray(extra) && extra.length) {
        pdEvents.push(...extra);
        pdEvents.sort((a, b) => a.tUs - b.tUs);
        const seen = /* @__PURE__ */ new Set();
        pdEvents = pdEvents.filter((e) => {
          const k = `${e.tUs}|${e.kind}|${e.dataHex}|${e.ev}`;
          if (seen.has(k)) return false;
          seen.add(k);
          return true;
        });
      }
    }
  }
  return {
    csv: new Blob(parts, { type: "text/csv;charset=utf-8" }),
    rows,
    pdEvents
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
var LiveRingDataSource = class {
  constructor({
    id = "live",
    columns = [{ id: "ch0", scale: 1 }],
    cap = 8192,
    maxCap = 1728e3,
    ring = null,
    t0Us = 0,
    markers = null
  } = {}) {
    this.id = id;
    this.kind = "live";
    this.ring = ring || new SampleRing(columns, cap, maxCap);
    this.t0Us = t0Us;
    this._markers = /* @__PURE__ */ new Map();
    if (markers && typeof markers === "object") {
      for (const [k, list] of Object.entries(markers)) {
        this._markers.set(k, Array.isArray(list) ? list : []);
      }
    }
    this._em = createEmitter();
  }
  push(tUs, values, meta = null) {
    if (!this.t0Us && Number.isFinite(tUs)) this.t0Us = tUs;
    this.ring.pushRow(tUs, values, meta);
    this._em.emit({ reason: "samples" });
  }
  pushBatch(samples) {
    if (!Array.isArray(samples) || !samples.length) return;
    if (!this.t0Us && Number.isFinite(samples[0].tUs)) this.t0Us = samples[0].tUs;
    for (const s of samples) {
      this.ring.pushRow(s.tUs, s.values, s);
    }
    this._em.emit({ reason: "samples" });
  }
  addMarker(markerId, ev) {
    let list = this._markers.get(markerId);
    if (!list) {
      list = [];
      this._markers.set(markerId, list);
    }
    list.push(ev);
    this._em.emit({ reason: "markers", markerId });
  }
  clear() {
    this.ring.clear();
    this.t0Us = 0;
    this._em.emit({ reason: "clear" });
  }
  getLiveRing() {
    return this.ring;
  }
  getHistStore() {
    return null;
  }
  getT0Us() {
    return this.t0Us || (this.ring.n ? this.ring.timeAt(0) : 0);
  }
  getBounds() {
    if (!this.ring.n) return { startUs: this.t0Us, endUs: this.t0Us };
    return { startUs: this.ring.timeAt(0), endUs: this.ring.timeAt(this.ring.n - 1) };
  }
  getMarkers(markerId) {
    return this._markers.get(markerId) || [];
  }
  getChunks() {
    return { chunks: [], fallbackChunks: [], liveIsThrottled: false };
  }
  getCoverageBands(aUs, bUs) {
    if (!this.ring.n) return [];
    const startUs = this.ring.timeAt(0);
    return coverageBands({
      a: aUs,
      b: bUs,
      t0Us: this.getT0Us(),
      ringStart: startUs,
      logged: false,
      chunks: []
    });
  }
  getHoles() {
    return null;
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

// web/js/libs/tsgraph/src/chart.js
var AXIS_STROKE = "#b8bcc4";
var GRID_STROKE = "rgba(255,255,255,0.09)";
var TICK_STROKE = "rgba(255,255,255,0.18)";
var TITLE_HEIGHT = 27;
var DRAG_PX_THRESHOLD = 5;
var ZOOM_FACTOR = 1.15;
var MIN_PINCH_DIST_PX = 8;
var MOBILE_LIVE_FRAME_MS = 33;
function withGaps(ys) {
  let i = 0;
  while (i < ys.length && !Number.isNaN(ys[i])) i++;
  if (i === ys.length) return ys;
  const out = Array.from(ys);
  for (; i < out.length; i++) if (Number.isNaN(out[i])) out[i] = null;
  return out;
}
function fmtClock(sec) {
  if (!Number.isFinite(sec)) return "--";
  const neg = sec < 0;
  let ms = Math.round(Math.abs(sec) * 1e3);
  const h = Math.floor(ms / 36e5);
  ms -= h * 36e5;
  const m = Math.floor(ms / 6e4);
  ms -= m * 6e4;
  const s = Math.floor(ms / 1e3);
  ms -= s * 1e3;
  const p2 = (v) => String(v).padStart(2, "0");
  return `${neg ? "\u2212" : ""}${h}:${p2(m)}:${p2(s)}.${String(ms).padStart(3, "0")}`;
}
function fmtWallClock(epochUs) {
  if (!Number.isFinite(epochUs)) return "--";
  const d = new Date(epochUs / 1e3);
  if (Number.isNaN(d.getTime())) return "--";
  const p2 = (v) => String(v).padStart(2, "0");
  const p3 = (v) => String(v).padStart(3, "0");
  return `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}.${p3(d.getMilliseconds())}`;
}
function formatSeriesValue(series, val, minVal = NaN, maxVal = NaN) {
  if (typeof series?.formatTooltip === "function") {
    return series.formatTooltip(val, minVal, maxVal, series);
  }
  if (!Number.isFinite(val)) return "--";
  const dec = Number.isInteger(series?.decimals) ? series.decimals : 3;
  let txt = series?.unit ? `${val.toFixed(dec)} ${series.unit}` : val.toFixed(dec);
  if (Number.isFinite(minVal) && Number.isFinite(maxVal) && Math.abs(maxVal - minVal) > 1e-6) {
    const rDec = dec > 3 ? 3 : dec;
    txt += ` (${minVal.toFixed(rDec)}\u2013${maxVal.toFixed(rDec)})`;
  }
  return txt;
}
function classifyTouchGesture(dx, dy, pointerCount = 1, { thresholdPx = 6, canScrollY = false } = {}) {
  if (pointerCount >= 2) return "pinch";
  const adx = Math.abs(dx);
  const ady = Math.abs(dy);
  if (Math.hypot(adx, ady) < thresholdPx) return "undecided";
  if (canScrollY && ady > adx * 1.25) return "scroll";
  return "pan";
}
function computePinchRange({
  xMin,
  xMax,
  live = false,
  prevMidFrac = 0.5,
  curMidFrac = 0.5,
  prevDist = 0,
  curDist = 0,
  minSpan = MIN_SPAN_SECONDS,
  maxSpan = MAX_SPAN_SECONDS
}) {
  if (!(prevDist >= MIN_PINCH_DIST_PX && curDist >= MIN_PINCH_DIST_PX)) return null;
  const curSpan = Math.max(minSpan, Number(xMax) - Number(xMin));
  const factor = prevDist / curDist;
  const newSpan = clamp(curSpan * factor, minSpan, maxSpan);
  if (live) {
    return {
      xMin: xMax - newSpan,
      xMax,
      spanSeconds: newSpan,
      live: true
    };
  }
  const anchorVal = xMin + prevMidFrac * curSpan;
  const newXMin = anchorVal - curMidFrac * newSpan;
  return {
    xMin: newXMin,
    xMax: newXMin + newSpan,
    spanSeconds: newSpan,
    live: false
  };
}
function axisPad(lo, hi, padFrac = 0.08) {
  if (!Number.isFinite(lo) || !Number.isFinite(hi)) return [0, 1];
  if (lo === hi) {
    const pad2 = Math.abs(lo) * 0.05 || 0.1;
    return [lo - pad2, hi + pad2];
  }
  const pad = (hi - lo) * padFrac;
  return [lo - pad, hi + pad];
}
function resolveAxisYRange(limit, dataLo, dataHi, currentRange = [0, 1], autoPad = 0.08) {
  const autoRange = Number.isFinite(dataLo) && Number.isFinite(dataHi) ? axisPad(dataLo, dataHi, autoPad) : Array.isArray(currentRange) && currentRange.length === 2 ? [currentRange[0], currentRange[1]] : [0, 1];
  if (!limit || limit.mode === "auto") return autoRange;
  if (limit.mode === "lock") {
    if (Number.isFinite(limit.min) && Number.isFinite(limit.max) && limit.max > limit.min) {
      return [limit.min, limit.max];
    }
    return Array.isArray(currentRange) && currentRange.length === 2 ? [currentRange[0], currentRange[1]] : autoRange;
  }
  const hasMin = limit.min !== null && limit.min !== void 0 && Number.isFinite(limit.min);
  const hasMax = limit.max !== null && limit.max !== void 0 && Number.isFinite(limit.max);
  if (hasMin && hasMax && limit.max > limit.min) {
    return [limit.min, limit.max];
  }
  if (hasMin) {
    let hi = autoRange[1];
    if (!Number.isFinite(hi) || hi <= limit.min) {
      hi = limit.min + (Math.abs(limit.min) * 0.1 || 1);
    }
    return [limit.min, hi];
  }
  if (hasMax) {
    let lo = autoRange[0];
    if (!Number.isFinite(lo) || lo >= limit.max) {
      lo = limit.max - (Math.abs(limit.max) * 0.1 || 1);
    }
    return [lo, limit.max];
  }
  return autoRange;
}
function detectOffscreenClipping(xs, ys, yMin, yMax, { envMin = null, envMax = null } = {}) {
  if (!xs || !ys || !xs.length || !Number.isFinite(yMin) || !Number.isFinite(yMax)) {
    return { over: null, under: null };
  }
  const n = Math.min(xs.length, ys.length);
  let overPeak = -Infinity;
  let overPeakX = 0;
  let overCount = 0;
  const overSpans = [];
  let inOver = false;
  let underTrough = Infinity;
  let underTroughX = 0;
  let underCount = 0;
  const underSpans = [];
  let inUnder = false;
  for (let i = 0; i < n; i++) {
    const v = ys[i];
    const x = xs[i];
    if (v === null || v === void 0 || !Number.isFinite(v) || !Number.isFinite(x)) {
      inOver = false;
      inUnder = false;
      continue;
    }
    const hiV = envMax && Number.isFinite(envMax[i]) ? Math.max(v, envMax[i]) : v;
    const loV = envMin && Number.isFinite(envMin[i]) ? Math.min(v, envMin[i]) : v;
    if (hiV > yMax) {
      overCount++;
      if (hiV > overPeak) {
        overPeak = hiV;
        overPeakX = x;
      }
      if (!inOver) {
        overSpans.push([x, x]);
        inOver = true;
      } else {
        overSpans[overSpans.length - 1][1] = x;
      }
    } else {
      inOver = false;
    }
    if (loV < yMin) {
      underCount++;
      if (loV < underTrough) {
        underTrough = loV;
        underTroughX = x;
      }
      if (!inUnder) {
        underSpans.push([x, x]);
        inUnder = true;
      } else {
        underSpans[underSpans.length - 1][1] = x;
      }
    } else {
      inUnder = false;
    }
  }
  return {
    over: overCount > 0 ? { peak: overPeak, peakX: overPeakX, spans: overSpans } : null,
    under: underCount > 0 ? { trough: underTrough, troughX: underTroughX, spans: underSpans } : null
  };
}
function persistPlotRatios(persistKey, ratios, storage = typeof localStorage !== "undefined" ? localStorage : null) {
  if (!persistKey || !storage || !ratios || typeof ratios !== "object") return false;
  try {
    storage.setItem(`tsgraph.ratios.${persistKey}`, JSON.stringify(ratios));
    return true;
  } catch {
    return false;
  }
}
function loadPlotRatios(persistKey, storage = typeof localStorage !== "undefined" ? localStorage : null) {
  if (!persistKey || !storage) return null;
  try {
    const raw = storage.getItem(`tsgraph.ratios.${persistKey}`);
    if (!raw) return null;
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === "object" ? parsed : null;
  } catch {
    return null;
  }
}
function axisStyle(extra) {
  return {
    stroke: AXIS_STROKE,
    grid: { stroke: GRID_STROKE, width: 1 },
    ticks: { stroke: TICK_STROKE, width: 1 },
    ...extra
  };
}
function axisLimitKey(plotId, axisId, multiAxis) {
  return multiAxis ? `${plotId}:${axisId}` : plotId;
}
function scaleKeyForAxis(axis, idx) {
  return idx === 0 ? "y" : `y_${axis.id}`;
}
function pickThreshold(spanSeconds) {
  return Math.max(spanSeconds * 0.02, 0.02);
}
var LockStepChartGroup = class {
  constructor(plotAreaEl, {
    config = null,
    dataSource = null,
    inspectBarEl = null,
    onMarkerPick = null,
    onLiveChange = null,
    onViewChange = null,
    onWindowChange = null,
    onRatiosChange = null,
    onInspectChange = null
  } = {}) {
    this._plotArea = plotAreaEl;
    this._inspectBarEl = inspectBarEl;
    this.onMarkerPick = onMarkerPick;
    this.onLiveChange = onLiveChange;
    this.onViewChange = onViewChange;
    this.onWindowChange = onWindowChange;
    this.onRatiosChange = onRatiosChange;
    this.onInspectChange = onInspectChange;
    this.config = normalizeConfig(config || {});
    this.dataSource = dataSource || null;
    this.dirty = true;
    this.live = this.config.timeline.liveLock;
    this.windowSeconds = this.config.timeline.defaultWindowSec;
    this.lastView = null;
    this._visibleBySeries = /* @__PURE__ */ new Map();
    this._visibleByMarker = /* @__PURE__ */ new Map();
    this._selectedMarkers = /* @__PURE__ */ new Map();
    this._yLimits = /* @__PURE__ */ new Map();
    this._plotRatios = /* @__PURE__ */ new Map();
    this._subplots = [];
    this._splitters = [];
    this._ac = null;
    this._lastSeries = null;
    this._bands = [];
    this._bandPatterns = /* @__PURE__ */ new Map();
    this._captureT0Us = 0;
    this._tNow = 0;
    this._liveEdgeX = null;
    this._xMin = 0;
    this._xMax = this.windowSeconds;
    this._viewA = 0;
    this._viewB = 0;
    this._lastPointer = null;
    this._pinnedInspect = null;
    this._lastLiveDrawMs = 0;
    this._syncKey = `tsg-sync-${Math.random().toString(36).slice(2)}`;
    this._sync = { key: this._syncKey };
    this._tooltipEl = typeof document !== "undefined" ? document.createElement("div") : null;
    if (this._tooltipEl) {
      this._tooltipEl.className = "tsg-tooltip";
      this._tooltipEl.hidden = true;
      document.body?.appendChild?.(this._tooltipEl);
    }
    this._gapAc = new AbortController();
    this._ro = null;
    if (plotAreaEl) {
      if (!plotAreaEl.getAttribute?.("tabindex")) plotAreaEl.setAttribute?.("tabindex", "0");
      if (!plotAreaEl.getAttribute?.("role")) plotAreaEl.setAttribute?.("role", "application");
      if (!plotAreaEl.getAttribute?.("aria-label")) {
        plotAreaEl.setAttribute?.("aria-label", "Interactive time-series graph");
      }
      this._wireGapHover(plotAreaEl, this._gapAc.signal);
      this._wirePlotInteraction(plotAreaEl, this._gapAc.signal);
      if (typeof ResizeObserver === "function") {
        this._ro = new ResizeObserver(() => {
          if (this._subplots.length) this.resize();
        });
        this._ro.observe(plotAreaEl);
      }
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
  setDataSource(ds) {
    this.dataSource = ds || null;
    this.dirty = true;
  }
  setConfig(rawConfig, { force = false } = {}) {
    const next = normalizeConfig(rawConfig || {});
    const changed = this._applyConfig(next, { force });
    this.dirty = true;
    return changed;
  }
  _applyConfig(next, { force = false } = {}) {
    const sig = JSON.stringify({
      plots: next.plots.map((p) => [p.id, p.label, p.axes.map((a) => [a.id, a.side, a.label, a.unit])]),
      series: next.series.map((s) => [s.id, s.plotId, s.axisId, s.color, s.width, s.unit])
    });
    this.config = next;
    for (const s of next.series) {
      if (!this._visibleBySeries.has(s.id)) this._visibleBySeries.set(s.id, s.defaultOn);
    }
    for (const m of next.markers) {
      if (!this._visibleByMarker.has(m.id)) this._visibleByMarker.set(m.id, m.defaultOn);
    }
    for (const p of next.plots) {
      const multi = p.axes.length > 1;
      for (const ax of p.axes) {
        const key = axisLimitKey(p.id, ax.id, multi);
        if (!this._yLimits.has(key) && ax.limit && ax.limit.mode !== "auto") {
          this._yLimits.set(key, { ...ax.limit });
        }
      }
    }
    const savedRatios = next.timeline.persistKey ? loadPlotRatios(next.timeline.persistKey) : null;
    for (const p of next.plots) {
      if (!this._plotRatios.has(p.id)) {
        const r = savedRatios && Number.isFinite(Number(savedRatios[p.id])) && Number(savedRatios[p.id]) > 0 ? Number(savedRatios[p.id]) : p.heightRatio;
        this._plotRatios.set(p.id, r);
      }
    }
    if (!force && sig === this._configSig && this._subplots.length === next.plots.length) {
      return false;
    }
    this._configSig = sig;
    this._rebuildSubplots();
    return true;
  }
  addPlot(plotSpec) {
    this.setConfig(addPlotToConfig(this.config, plotSpec), { force: true });
  }
  removePlot(plotId) {
    this._plotRatios.delete(String(plotId));
    this.setConfig(removePlotFromConfig(this.config, plotId), { force: true });
  }
  addSeries(seriesSpec) {
    this.setConfig(addSeriesToConfig(this.config, seriesSpec), { force: true });
  }
  removeSeries(seriesId) {
    this._visibleBySeries.delete(String(seriesId));
    this.setConfig(removeSeriesFromConfig(this.config, seriesId), { force: true });
  }
  isSeriesVisible(id) {
    if (this._visibleBySeries.has(id)) return !!this._visibleBySeries.get(id);
    const s = this.config.series.find((c) => c.id === id);
    return s ? !!s.defaultOn : true;
  }
  setSeriesVisible(id, visible) {
    const on = !!visible;
    this._visibleBySeries.set(id, on);
    this.dirty = true;
    for (const sub of this._subplots) {
      const sIdx = sub.series.findIndex((s) => s.id === id);
      if (sIdx >= 0) {
        sub.chart.setSeries(sIdx + 1, { show: on });
      }
    }
    this._syncHiddenSubplots();
    this.resize();
  }
  listChannels() {
    return this.config.series.map((s, idx) => ({
      id: s.id,
      label: s.label,
      chipLabel: s.chipLabel || s.label,
      color: s.color,
      unit: s.unit || "",
      plotId: s.plotId,
      axisId: s.axisId,
      visible: this.isSeriesVisible(s.id),
      index: idx + 1,
      shortcut: idx < 9 ? String(idx + 1) : ""
    }));
  }
  setChannelVisible(id, visible) {
    if (!this.config.series.some((s) => s.id === id)) return false;
    this.setSeriesVisible(id, !!visible);
    return this.isSeriesVisible(id);
  }
  toggleChannel(id) {
    if (!this.config.series.some((s) => s.id === id)) return null;
    const next = !this.isSeriesVisible(id);
    this.setSeriesVisible(id, next);
    return next;
  }
  isMarkerVisible(markerId) {
    if (this._visibleByMarker.has(markerId)) return !!this._visibleByMarker.get(markerId);
    const m = this.config.markers.find((x) => x.id === markerId);
    return m ? !!m.defaultOn : false;
  }
  setMarkerVisible(markerId, visible) {
    this._visibleByMarker.set(markerId, !!visible);
    this.dirty = true;
  }
  setMarkerSelection(markerId, idx) {
    if (idx === null || idx === void 0 || idx < 0) this._selectedMarkers.delete(markerId);
    else this._selectedMarkers.set(markerId, idx);
    this.dirty = true;
  }
  getPlotRatios() {
    const out = {};
    for (const sub of this._subplots) {
      out[sub.plot.id] = Number(sub.grow.toFixed(4));
    }
    return out;
  }
  setPlotRatios(ratios, { persist = true } = {}) {
    if (!ratios) return;
    if (Array.isArray(ratios)) {
      this._subplots.forEach((sub, idx) => {
        const val = Number(ratios[idx]);
        if (Number.isFinite(val) && val > 0) {
          sub.grow = val;
          this._plotRatios.set(sub.plot.id, val);
          if (sub.el?.style) sub.el.style.flex = `${val} 1 0`;
        }
      });
    } else if (typeof ratios === "object") {
      for (const sub of this._subplots) {
        const val = Number(ratios[sub.plot.id]);
        if (Number.isFinite(val) && val > 0) {
          sub.grow = val;
          this._plotRatios.set(sub.plot.id, val);
          if (sub.el?.style) sub.el.style.flex = `${val} 1 0`;
        }
      }
    }
    if (persist && this.config.timeline.persistKey) {
      persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
    }
    this.onRatiosChange?.(this.getPlotRatios());
    this.resize();
  }
  resetPlotRatios() {
    const equal = {};
    for (const sub of this._subplots) equal[sub.plot.id] = sub.plot.heightRatio || 1;
    this.setPlotRatios(equal);
  }
  _resolveAxisEntry(key) {
    for (const sub of this._subplots) {
      const multi = sub.axes.length > 1;
      for (const ax of sub.axes) {
        const k = axisLimitKey(sub.plot.id, ax.spec.id, multi);
        if (key === k || !multi && key === sub.plot.id || key === ax.spec.id) {
          return { key: k, sub, ax };
        }
      }
    }
    return { key, sub: null, ax: null };
  }
  getAxisLimit(axisKey) {
    const { key } = this._resolveAxisEntry(axisKey);
    const lim = this._yLimits.get(key) || this._yLimits.get(axisKey);
    if (!lim) return { mode: "auto", min: null, max: null };
    return { mode: lim.mode, min: lim.min, max: lim.max };
  }
  setAxisLimit(axisKey, spec) {
    if (!axisKey) return false;
    const { key, ax } = this._resolveAxisEntry(axisKey);
    if (!spec || spec.mode === "auto") {
      this._yLimits.delete(key);
      this._yLimits.delete(axisKey);
      this.dirty = true;
      return true;
    }
    if (spec.mode === "lock") {
      const min2 = Number.isFinite(Number(spec.min)) && spec.min !== null && spec.min !== "" ? Number(spec.min) : ax?.yRange ? ax.yRange[0] : null;
      const max2 = Number.isFinite(Number(spec.max)) && spec.max !== null && spec.max !== "" ? Number(spec.max) : ax?.yRange ? ax.yRange[1] : null;
      this._yLimits.set(key, { mode: "lock", min: min2, max: max2 });
      this.dirty = true;
      return true;
    }
    const rawMin = spec.min;
    const rawMax = spec.max;
    const min = rawMin !== null && rawMin !== void 0 && rawMin !== "" && Number.isFinite(Number(rawMin)) ? Number(rawMin) : null;
    const max = rawMax !== null && rawMax !== void 0 && rawMax !== "" && Number.isFinite(Number(rawMax)) ? Number(rawMax) : null;
    if (min === null && max === null) {
      this._yLimits.delete(key);
      this.dirty = true;
      return true;
    }
    if (min !== null && max !== null && max <= min) return false;
    this._yLimits.set(key, { mode: "manual", min, max });
    this.dirty = true;
    return true;
  }
  setAxisLock(axisKey, locked) {
    return this.setAxisLimit(axisKey, locked ? { mode: "lock" } : { mode: "auto" });
  }
  resetAllAxisLimits() {
    this._yLimits.clear();
    this.dirty = true;
  }
  hasCustomLimits() {
    for (const lim of this._yLimits.values()) {
      if (lim && lim.mode !== "auto") return true;
    }
    return false;
  }
  isAxisLocked(axisKey) {
    return this.getAxisLimit(axisKey).mode !== "auto";
  }
  setLiveLock(live) {
    const next = !!live;
    this.dirty = true;
    if (!next && this.live && this._subplots.length) {
      const s = this._subplots[0].chart.scales.x;
      if (Number.isFinite(s.min) && Number.isFinite(s.max)) {
        this._xMin = s.min;
        this._xMax = s.max;
      }
    }
    const changed = this.live !== next;
    this.live = next;
    if (changed) this.onLiveChange?.(next);
    if (!this.live) this._notifyViewChange();
  }
  setLive(live) {
    this.setLiveLock(live);
  }
  setWindowSeconds(s) {
    const clamped = clamp(Number(s) || 10, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    this.windowSeconds = clamped;
    if (Number.isFinite(this._xMax)) {
      this._xMin = this._xMax - clamped;
      this._applyXScales();
      this._notifyViewChange();
    }
    this.onWindowChange?.(clamped);
  }
  setViewRange(xMin, xMax) {
    if (!Number.isFinite(xMin) || !Number.isFinite(xMax) || !(xMax > xMin)) return;
    const span = clamp(xMax - xMin, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this._xMin = xMin;
    this._xMax = xMin + span;
    this.windowSeconds = span;
    this._applyXScales();
    this.onWindowChange?.(span);
    this._notifyViewChange();
  }
  showWholeRange(spanSeconds) {
    const span = clamp(spanSeconds > 0 ? spanSeconds : 1, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this.windowSeconds = span;
    this._xMin = 0;
    this._xMax = span;
    this._applyXScales();
    this.onWindowChange?.(span);
    this._notifyViewChange();
  }
  getLiveEdgeX() {
    const ds = this.dataSource;
    const ring = ds?.getLiveRing?.() ?? null;
    const bounds = ds?.getBounds?.() ?? null;
    const ringEnd = ring && ring.n > 0 ? ring.tUs[ring.at(ring.n - 1)] : 0;
    const boundsEnd = Number(bounds?.endUs) || 0;
    const endUs = Math.max(ringEnd || 0, boundsEnd, this._tNow || 0);
    if (endUs > 0) {
      const t0 = this._captureT0Us || ds?.getT0Us?.() || bounds?.startUs || 0;
      return (endUs - t0) * 1e-6;
    }
    return Number.isFinite(this._liveEdgeX) ? this._liveEdgeX : null;
  }
  zoomIn(factor = 1 / 1.4) {
    const f = Number.isFinite(factor) && factor > 0 && factor < 1 ? factor : 1 / 1.4;
    const anchor = this.live ? this._xMax : (this._xMin + this._xMax) / 2;
    this._zoomAround(anchor, f);
  }
  zoomOut(factor = 1.4) {
    const f = Number.isFinite(factor) && factor > 1 ? factor : 1.4;
    const anchor = this.live ? this._xMax : (this._xMin + this._xMax) / 2;
    this._zoomAround(anchor, f);
  }
  panFraction(fraction, { canFollowLive = true } = {}) {
    const frac = Number(fraction);
    if (!Number.isFinite(frac) || frac === 0) return false;
    const span = Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin || this.windowSeconds || 10);
    const delta = span * frac;
    if (this.live) {
      if (delta > 0) return true;
      if (!this.config.timeline.allowUnlockOnPan) return false;
      this._liveEdgeX = this._xMax;
      this._panBy(delta);
      return true;
    }
    if (delta > 0 && canFollowLive) {
      const edge = this.getLiveEdgeX();
      if (edge !== null && this._xMax + delta >= edge - 1e-6) {
        this._xMax = edge;
        this._xMin = edge - span;
        this.setLiveLock(true);
        this._applyXScales();
        this._notifyViewChange();
        return true;
      }
    }
    this._panBy(delta);
    return true;
  }
  followLive() {
    const edge = this.getLiveEdgeX();
    if (edge !== null) {
      const span = Math.max(this.config.timeline.minSpanSec, this.windowSeconds || this._xMax - this._xMin || 10);
      this._xMax = edge;
      this._xMin = edge - span;
    }
    this.setLiveLock(true);
    this._applyXScales();
    this._notifyViewChange();
    return true;
  }
  resetYAxes() {
    this.resetAllAxisLimits();
    return true;
  }
  _teardownSubplots() {
    this._ac?.abort();
    this._ac = null;
    for (const sp of this._splitters) sp.destroy();
    this._splitters = [];
    for (const sub of this._subplots) {
      try {
        sub.chart?.destroy();
      } catch {
      }
    }
    this._subplots = [];
    this._plotArea?.replaceChildren?.();
  }
  _rebuildSubplots() {
    this._teardownSubplots();
    if (!this._plotArea || !this.config.plots.length) return;
    this._ac = new AbortController();
    this.config.plots.forEach((plot, idx) => {
      if (idx > 0) {
        const handle = document.createElement("div");
        handle.className = "tsg-splitter";
        handle.dataset.splitter = String(idx - 1);
        handle.title = "Drag to resize plots (double-click to reset)";
        this._plotArea.appendChild(handle);
        let pair = null;
        let topH0 = 0;
        let botH0 = 0;
        const sp = makeSplitter(handle, {
          axis: "y",
          onStart: () => {
            pair = this._adjacentVisiblePair(idx - 1);
            if (!pair) return;
            topH0 = pair.top.el.clientHeight || 150;
            botH0 = pair.bot.el.clientHeight || 150;
          },
          onDrag: (dy) => {
            if (!pair) return;
            const minTop = pair.top.plot.minHeightPx || 84;
            const minBot = pair.bot.plot.minHeightPx || 84;
            const total = topH0 + botH0;
            if (total <= minTop + minBot) return;
            const nextTop = clamp(topH0 + dy, minTop, total - minBot);
            const nextBot = total - nextTop;
            pair.top.grow = nextTop;
            pair.bot.grow = nextBot;
            this._plotRatios.set(pair.top.plot.id, nextTop);
            this._plotRatios.set(pair.bot.plot.id, nextBot);
            pair.top.el.style.flex = `${nextTop} 1 0`;
            pair.bot.el.style.flex = `${nextBot} 1 0`;
            this.resize();
          },
          onEnd: () => {
            if (this.config.timeline.persistKey) {
              persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
            }
            this.onRatiosChange?.(this.getPlotRatios());
            this.resize();
          },
          onReset: () => this.resetPlotRatios()
        });
        this._splitters.push(sp);
      }
      const el = document.createElement("div");
      el.className = "tsg-chart";
      el.dataset.plot = plot.id;
      const ratio = this._plotRatios.get(plot.id) || plot.heightRatio || 1;
      el.style.flex = `${ratio} 1 0`;
      el.style.minHeight = `${plot.minHeightPx || 84}px`;
      this._plotArea.appendChild(el);
      const plotSeries = this.config.series.filter((s) => s.plotId === plot.id);
      const axesState = plot.axes.map((ax, aIdx) => ({
        spec: ax,
        scaleKey: scaleKeyForAxis(ax, aIdx),
        limitKey: axisLimitKey(plot.id, ax.id, plot.axes.length > 1),
        yRange: ax.defaultRange ? [...ax.defaultRange] : [0, 1]
      }));
      const sub = {
        plot,
        el,
        chart: null,
        series: plotSeries,
        axes: axesState,
        envelopes: [],
        offscreen: [],
        grow: ratio
      };
      const chart = new uplot_default(this._mkOpts(el, sub, idx), this._emptyData(plotSeries.length), el);
      if (chart.over?.style) chart.over.style.touchAction = "none";
      sub.chart = chart;
      this._subplots.push(sub);
    });
    this._syncHiddenSubplots();
    this.resize();
  }
  _adjacentVisiblePair(handleIdx) {
    let top = null;
    for (let i = handleIdx; i >= 0; i--) {
      if (this._subplots[i] && !this._subplots[i].el.hidden) {
        top = this._subplots[i];
        break;
      }
    }
    let bot = null;
    for (let i = handleIdx + 1; i < this._subplots.length; i++) {
      if (this._subplots[i] && !this._subplots[i].el.hidden) {
        bot = this._subplots[i];
        break;
      }
    }
    return top && bot ? { top, bot } : null;
  }
  _emptyData(nSeries) {
    const d = [[]];
    for (let i = 0; i < nSeries; i++) d.push([]);
    return d;
  }
  _mkOpts(el, sub, plotIdx) {
    const axisById = new Map(sub.axes.map((a) => [a.spec.id, a]));
    const firstScale = sub.axes[0]?.scaleKey || "y";
    const series = [{}];
    for (const s of sub.series) {
      const ax = axisById.get(s.axisId) || sub.axes[0];
      series.push({
        label: s.label,
        scale: ax ? ax.scaleKey : firstScale,
        stroke: s.color,
        width: s.width || 1.25,
        points: { show: false },
        show: this.isSeriesVisible(s.id)
      });
    }
    const scales = { x: { time: false } };
    const xAxis = axisStyle({
      values: this.config.timeline.xMode === "wallClock" ? (u, vals) => vals.map((v) => fmtWallClock(this._captureT0Us + v * 1e6).slice(0, 8)) : void 0
    });
    const axes = [xAxis];
    sub.axes.forEach((ax, aIdx) => {
      scales[ax.scaleKey] = {};
      const side = ax.spec.side === "right" ? 1 : 3;
      const stroke = ax.spec.color || (sub.axes.length > 1 ? sub.series.find((s) => s.axisId === ax.spec.id)?.color || AXIS_STROKE : AXIS_STROKE);
      axes.push(axisStyle({
        scale: ax.scaleKey,
        side,
        stroke,
        label: ax.spec.label || ax.spec.unit || "",
        grid: aIdx === 0 ? { stroke: GRID_STROKE, width: 1 } : { show: false },
        values: typeof ax.spec.formatValue === "function" ? (u, vals) => vals.map((v) => ax.spec.formatValue(v)) : void 0
      }));
    });
    const hooks = {
      setCursor: [(u) => this._onSetCursor(u)],
      drawClear: [(u) => this._drawBands(u)],
      drawAxes: [(u) => this._drawEnvelopes(u, sub)],
      draw: [(u) => {
        this._drawMarkers(u, sub, plotIdx);
        this._drawOffscreenIndicators(u, sub);
      }]
    };
    return {
      width: el.clientWidth || 600,
      height: Math.max(60, (el.clientHeight || 200) - TITLE_HEIGHT),
      title: sub.plot.label,
      series,
      scales,
      axes,
      cursor: { sync: this._sync, points: { size: 5 } },
      legend: { show: false },
      hooks
    };
  }
  _syncHiddenSubplots() {
    for (const sub of this._subplots) {
      if (!sub.plot.collapsible) {
        sub.el.hidden = false;
        continue;
      }
      const anyOn = sub.series.length === 0 || sub.series.some((s) => this.isSeriesVisible(s.id));
      sub.el.hidden = !anyOn;
    }
    const handles = this._plotArea?.querySelectorAll?.(".tsg-splitter") || [];
    const visibleIds = /* @__PURE__ */ new Set();
    handles.forEach((h, idx) => {
      const pair = this._adjacentVisiblePair(idx);
      const pairKey = pair ? `${pair.top.plot.id}->${pair.bot.plot.id}` : "";
      if (pair && !visibleIds.has(pairKey)) {
        visibleIds.add(pairKey);
        h.hidden = false;
      } else {
        h.hidden = true;
      }
    });
  }
  resize() {
    this.dirty = true;
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const w = sub.el.clientWidth;
      const h = sub.el.clientHeight - TITLE_HEIGHT;
      if (w > 0 && h > 0) {
        sub.chart.setSize({ width: w, height: h });
        sub.chart.syncRect(true);
      }
    }
  }
  _shownWidth() {
    for (const sub of this._subplots) {
      if (!sub.el.hidden && sub.chart.over.offsetParent !== null && sub.chart.width > 0) {
        return sub.chart.width;
      }
    }
    return 0;
  }
  _applyXScales() {
    for (const sub of this._subplots) {
      sub.chart.setScale("x", { min: this._xMin, max: this._xMax });
    }
  }
  update(opts = null) {
    if (!this._subplots.length || !this.dataSource) return false;
    if (this.live && !opts?.force && isCoarsePointerDevice()) {
      const now = Date.now();
      if (now - this._lastLiveDrawMs < MOBILE_LIVE_FRAME_MS) return false;
      this._lastLiveDrawMs = now;
    }
    const ds = this.dataSource;
    const ring = ds.getLiveRing?.() ?? null;
    const bounds = ds.getBounds?.() ?? { startUs: 0, endUs: 0 };
    const t0Us = ds.getT0Us?.() ?? bounds.startUs ?? 0;
    this._captureT0Us = t0Us;
    if (ring && ring.n > 0) {
      this._tNow = ring.tUs[ring.at(ring.n - 1)];
    } else if (bounds.endUs > 0) {
      this._tNow = bounds.endUs;
    }
    const tNow = this._tNow;
    if (tNow > 0) this._liveEdgeX = (tNow - t0Us) * 1e-6;
    if (this.live && !tNow && !ring?.n && !(bounds.endUs > bounds.startUs)) return false;
    if (this.live) {
      this._xMax = (tNow - t0Us) * 1e-6;
      this._xMin = this._xMax - this.windowSeconds;
    }
    const a = t0Us + this._xMin * 1e6;
    const b = t0Us + this._xMax * 1e6;
    this._viewA = a;
    this._viewB = b;
    const plotWidthPx = this._shownWidth() || 600;
    this.lastView = { a, b, plotPx: plotWidthPx };
    const histRes = ds.getChunks ? ds.getChunks(a, b, plotWidthPx) : { chunks: [], fallbackChunks: [], liveIsThrottled: false };
    const chunks = Array.isArray(histRes) ? histRes : histRes?.chunks || [];
    const fallbackChunks = Array.isArray(histRes) ? [] : histRes?.fallbackChunks || [];
    const liveIsThrottled = Array.isArray(histRes) ? false : !!histRes?.liveIsThrottled;
    this._bands = ds.getCoverageBands ? ds.getCoverageBands(a, b, plotWidthPx) : [];
    const holes = ds.getHoles ? ds.getHoles() : null;
    const anchors = ds.getAnchors ? ds.getAnchors() : opts?.anchors;
    const activeSpecs = [];
    const activeIds = /* @__PURE__ */ new Set();
    const byId = new Map(this.config.series.map((s) => [s.id, s]));
    const includeSpec = (s) => {
      if (!s || activeIds.has(s.id)) return;
      if (s.integrateFrom && byId.has(s.integrateFrom)) includeSpec(byId.get(s.integrateFrom));
      activeIds.add(s.id);
      activeSpecs.push(s);
    };
    for (const s of this.config.series) {
      if (this.isSeriesVisible(s.id)) includeSpec(s);
    }
    const series = buildSeries({
      a,
      b,
      t0Us,
      plotPx: plotWidthPx,
      seriesSpecs: activeSpecs,
      nCh: ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || this.config.series.length || 1),
      vbusIdx: ring?.vbusIdx ?? 0,
      ibusIdx: ring?.ibusIdx ?? 1,
      chunks,
      fallbackChunks,
      liveIsThrottled,
      ring,
      breaks: this._bands,
      holes,
      anchors,
      anchorEnergyNwh: opts?.anchorEnergyNwh ?? anchors?.energyNwh
    });
    this._lastSeries = series;
    let blank = null;
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const data = [series.xs];
      const envelopes = [];
      const axisMinMax = /* @__PURE__ */ new Map();
      for (const ax of sub.axes) axisMinMax.set(ax.spec.id, { lo: Infinity, hi: -Infinity });
      const axisById = new Map(sub.axes.map((a2) => [a2.spec.id, a2]));
      for (const s of sub.series) {
        let ys = series.ysById.get(s.id);
        if (!ys) {
          if (!blank) blank = new Float64Array(series.xs.length).fill(NaN);
          ys = blank;
        } else if (this.isSeriesVisible(s.id)) {
          ys = withGaps(ys);
        }
        data.push(ys);
        if (this.isSeriesVisible(s.id)) {
          const ax = axisById.get(s.axisId) || sub.axes[0];
          const mm = axisMinMax.get(ax.spec.id);
          const clo = series.loById.get(s.id);
          const chi = series.hiById.get(s.id);
          if (clo < mm.lo) mm.lo = clo;
          if (chi > mm.hi) mm.hi = chi;
          if (s.envelope) {
            const yMin = series.yMinById.get(s.id);
            const yMax = series.yMaxById.get(s.id);
            if (yMin && yMax) {
              let hasSpread = false;
              const len = Math.min(series.xs.length, yMin.length, yMax.length);
              for (let k = 0; k < len; k++) {
                if (Number.isFinite(yMin[k]) && Number.isFinite(yMax[k]) && yMax[k] - yMin[k] > 1e-6) {
                  hasSpread = true;
                  break;
                }
              }
              if (hasSpread) envelopes.push({ s, scaleKey: ax.scaleKey, xs: series.xs, yMin, yMax });
            }
          }
        }
      }
      sub.envelopes = envelopes;
      for (const ax of sub.axes) {
        const mm = axisMinMax.get(ax.spec.id);
        ax.yRange = resolveAxisYRange(
          this.getAxisLimit(ax.limitKey),
          mm.lo,
          mm.hi,
          ax.yRange,
          ax.spec.autoPad
        );
      }
      const offscreen = [];
      sub.series.forEach((s, sIdx) => {
        if (!this.isSeriesVisible(s.id)) return;
        const ax = axisById.get(s.axisId) || sub.axes[0];
        const clip = detectOffscreenClipping(series.xs, data[sIdx + 1], ax.yRange[0], ax.yRange[1], {
          envMin: series.yMinById.get(s.id) || null,
          envMax: series.yMaxById.get(s.id) || null
        });
        if (clip.over || clip.under) {
          offscreen.push({ s, over: clip.over, under: clip.under });
        }
      });
      sub.offscreen = offscreen;
      const cw = sub.el.clientWidth;
      const ch = sub.el.clientHeight - TITLE_HEIGHT;
      if (cw > 0 && ch > 0 && (sub.chart.width !== cw || sub.chart.height !== ch)) {
        sub.chart.setSize({ width: cw, height: ch });
        sub.chart.syncRect(true);
      }
      sub.chart.setData(data, false);
      for (const ax of sub.axes) {
        sub.chart.setScale(ax.scaleKey, { min: ax.yRange[0], max: ax.yRange[1] });
      }
    }
    this._applyXScales();
    if (this._pinnedInspect) {
      this._renderPinnedInspect(this._pinnedInspect.idx);
    }
    return true;
  }
  _bandPattern(ctx, kind, dpr) {
    const key = `${kind}@${dpr}`;
    let pat = this._bandPatterns.get(key);
    if (pat) return pat;
    const size = Math.round(14 * dpr);
    const c = document.createElement("canvas");
    c.width = c.height = size;
    const g = c.getContext("2d");
    if (!g || typeof ctx.createPattern !== "function") return "rgba(148,163,184,0.12)";
    const stripe = (color, offset, width) => {
      g.strokeStyle = color;
      g.lineWidth = width;
      for (const k of [-1, 0, 1]) {
        g.beginPath();
        g.moveTo(offset + k * size, size);
        g.lineTo(offset + (k + 1) * size, 0);
        g.stroke();
      }
    };
    if (kind === "loading") {
      stripe("rgba(239, 68, 68, 0.42)", 0, size * 0.16);
      stripe("rgba(250, 204, 21, 0.38)", size / 2, size * 0.16);
    } else if (kind === "refining") {
      g.fillStyle = "rgba(56, 189, 248, 0.05)";
      g.fillRect(0, 0, size, size);
      stripe("rgba(56, 189, 248, 0.18)", 0, Math.max(1, dpr));
    } else {
      g.fillStyle = "rgba(148, 163, 184, 0.07)";
      g.fillRect(0, 0, size, size);
      stripe("rgba(148, 163, 184, 0.32)", 0, Math.max(1, dpr));
    }
    pat = ctx.createPattern(c, "repeat");
    this._bandPatterns.set(key, pat);
    return pat;
  }
  _drawBands(u) {
    const bands = this._bands;
    if (!bands || !bands.length) return;
    const ctx = u.ctx;
    const dpr = typeof window !== "undefined" && window.devicePixelRatio || 1;
    const t0 = this._captureT0Us;
    const left = u.bbox.left;
    const right = u.bbox.left + u.bbox.width;
    const top = u.bbox.top;
    const height = u.bbox.height;
    ctx.save();
    for (const band of bands) {
      let x0 = u.valToPos((band.from - t0) * 1e-6, "x", true);
      let x1 = u.valToPos((band.to - t0) * 1e-6, "x", true);
      if (!Number.isFinite(x0) || !Number.isFinite(x1)) continue;
      x0 = Math.max(left, x0);
      x1 = Math.min(right, x1);
      if (x1 - x0 < 1) continue;
      ctx.fillStyle = this._bandPattern(ctx, band.kind, dpr);
      ctx.fillRect(x0, top, x1 - x0, height);
      const label = band.kind === "loading" ? "loading\u2026" : band.kind === "refining" ? "refining\u2026" : "no data";
      ctx.font = `${Math.round(11 * dpr)}px system-ui, sans-serif`;
      const w = typeof ctx.measureText === "function" ? ctx.measureText(label).width : 48;
      if (x1 - x0 > w + 12 * dpr) {
        ctx.fillStyle = band.kind === "loading" ? "rgba(254, 240, 138, 0.85)" : band.kind === "refining" ? "rgba(186, 230, 253, 0.72)" : "rgba(203, 213, 225, 0.75)";
        ctx.textAlign = "center";
        ctx.textBaseline = "top";
        ctx.fillText(label, (x0 + x1) / 2, top + 4 * dpr);
      }
    }
    ctx.restore();
  }
  _drawEnvelopes(u, sub) {
    const envs = sub?.envelopes;
    if (!envs || !envs.length) return;
    const ctx = u.ctx;
    if (!ctx || typeof ctx.beginPath !== "function" || typeof ctx.fill !== "function") return;
    if (u.bbox.width <= 0 || u.bbox.height <= 0) return;
    const dpr = typeof window !== "undefined" && window.devicePixelRatio || 1;
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    for (const env of envs) {
      const { s, scaleKey, xs, yMin, yMax } = env;
      const n = Math.min(xs.length, yMin.length, yMax.length);
      if (!n) continue;
      ctx.fillStyle = s.color;
      ctx.globalAlpha = 0.18;
      let i = 0;
      while (i < n) {
        while (i < n && (!Number.isFinite(xs[i]) || !Number.isFinite(yMin[i]) || !Number.isFinite(yMax[i]))) i++;
        if (i >= n) break;
        const start = i;
        while (i < n && Number.isFinite(xs[i]) && Number.isFinite(yMin[i]) && Number.isFinite(yMax[i])) i++;
        const end = i - 1;
        if (end === start) {
          const px = u.valToPos(xs[start], "x", true);
          const pyTop = u.valToPos(yMax[start], scaleKey, true);
          const pyBot = u.valToPos(yMin[start], scaleKey, true);
          if (Number.isFinite(px) && Number.isFinite(pyTop) && Number.isFinite(pyBot)) {
            const h = Math.max(1, Math.abs(pyBot - pyTop));
            ctx.fillRect(px - dpr, Math.min(pyTop, pyBot), Math.max(2, 2 * dpr), h);
          }
          continue;
        }
        ctx.beginPath();
        let moved = false;
        for (let k = start; k <= end; k++) {
          const px = u.valToPos(xs[k], "x", true);
          const py = u.valToPos(yMax[k], scaleKey, true);
          if (!Number.isFinite(px) || !Number.isFinite(py)) continue;
          if (!moved) {
            ctx.moveTo(px, py);
            moved = true;
          } else ctx.lineTo(px, py);
        }
        if (!moved) continue;
        for (let k = end; k >= start; k--) {
          const px = u.valToPos(xs[k], "x", true);
          const py = u.valToPos(yMin[k], scaleKey, true);
          if (!Number.isFinite(px) || !Number.isFinite(py)) continue;
          ctx.lineTo(px, py);
        }
        ctx.closePath();
        ctx.fill();
      }
    }
    ctx.restore();
  }
  _iterMarkerEvents(markerId, aUs, bUs, fn) {
    const raw = this.dataSource?.getMarkers?.(markerId);
    if (!raw) return;
    if (Array.isArray(raw)) {
      for (let i = 0; i < raw.length; i++) {
        const e = raw[i];
        if (!e || e.tUs < aUs || e.tUs > bUs) continue;
        fn(e, i);
      }
      return;
    }
    if (typeof raw.n === "number" && typeof raw.get === "function") {
      const start = typeof raw.lowerBound === "function" ? raw.lowerBound(aUs) : 0;
      const end = typeof raw.lowerBound === "function" ? raw.lowerBound(bUs + 1) : raw.n;
      for (let i = start; i < end && i < raw.n; i++) {
        const e = raw.get(i);
        if (e && e.tUs >= aUs && e.tUs <= bUs) fn(e, i);
      }
    }
  }
  _markerAppliesToPlot(marker, plotId, plotIdx) {
    if (marker.plotIds === "all") return true;
    if (Array.isArray(marker.plotIds)) return marker.plotIds.includes(plotId);
    return plotIdx === 0;
  }
  _drawMarkers(u, sub, plotIdx) {
    if (!this.config.markers.length || !this.dataSource) return;
    const ctx = u.ctx;
    const t0 = this._captureT0Us;
    const dpr = typeof window !== "undefined" && window.devicePixelRatio || 1;
    const top = u.bbox.top;
    const bot = u.bbox.top + u.bbox.height;
    const drawLine = (xVal, color, width = 1, label = null) => {
      const px = u.valToPos(xVal, "x", true);
      if (px < u.bbox.left || px > u.bbox.left + u.bbox.width) return;
      ctx.save();
      ctx.strokeStyle = color;
      ctx.lineWidth = dpr * width;
      ctx.beginPath();
      ctx.moveTo(px, top);
      ctx.lineTo(px, bot);
      ctx.stroke();
      if (label) {
        ctx.font = `600 ${Math.round(10 * dpr)}px system-ui, sans-serif`;
        ctx.fillStyle = color;
        ctx.textAlign = "left";
        ctx.textBaseline = "top";
        ctx.fillText(label, px + 3 * dpr, top + 3 * dpr);
      }
      ctx.restore();
    };
    for (const marker of this.config.markers) {
      if (!this._markerAppliesToPlot(marker, sub.plot.id, plotIdx)) continue;
      const visible = this.isMarkerVisible(marker.id);
      const selIdx = this._selectedMarkers.get(marker.id) ?? -1;
      this._iterMarkerEvents(marker.id, this._viewA, this._viewB, (ev, idx) => {
        if (idx === selIdx) return;
        const color = marker.colorFor(ev, { visible });
        if (!color) return;
        const lbl = marker.labelFor ? marker.labelFor(ev) : null;
        drawLine((ev.tUs - t0) * 1e-6, color, 1, lbl);
      });
      if (selIdx >= 0) {
        const raw = this.dataSource?.getMarkers?.(marker.id);
        const ev = Array.isArray(raw) ? raw[selIdx] : raw && typeof raw.get === "function" && selIdx < raw.n ? raw.get(selIdx) : null;
        if (ev) {
          drawLine((ev.tUs - t0) * 1e-6, marker.selectedColor || "#ffd933", 2, marker.labelFor ? marker.labelFor(ev) : null);
        }
      }
    }
  }
  _drawOffscreenIndicators(u, sub) {
    const list = sub?.offscreen;
    if (!list || !list.length) return;
    const ctx = u.ctx;
    if (!ctx || typeof ctx.fillRect !== "function") return;
    const dpr = typeof window !== "undefined" && window.devicePixelRatio || 1;
    const left = u.bbox.left;
    const right = u.bbox.left + u.bbox.width;
    const top = u.bbox.top;
    const bottom = u.bbox.top + u.bbox.height;
    if (u.bbox.width <= 0 || u.bbox.height <= 0) return;
    const barH = Math.max(2, Math.round(2 * dpr));
    const fontSize = Math.round(10.5 * dpr);
    const padX = Math.round(5 * dpr);
    const padY = Math.round(2.5 * dpr);
    const gap = Math.round(4 * dpr);
    const pillH = fontSize + padY * 2;
    const radius = Math.round(3 * dpr);
    ctx.save();
    for (const item of list) {
      ctx.fillStyle = item.s.color;
      for (const [dir, spans, yPos] of [
        ["over", item.over?.spans, top],
        ["under", item.under?.spans, bottom - barH]
      ]) {
        if (!spans) continue;
        for (const [sx0, sx1] of spans) {
          let px0 = u.valToPos(sx0, "x", true);
          let px1 = u.valToPos(sx1, "x", true);
          if (!Number.isFinite(px0) || !Number.isFinite(px1)) continue;
          if (px1 < px0) [px0, px1] = [px1, px0];
          if (px1 - px0 < 4 * dpr) {
            const mid = (px0 + px1) / 2;
            px0 = mid - 2 * dpr;
            px1 = mid + 2 * dpr;
          }
          px0 = Math.max(left, px0);
          px1 = Math.min(right, px1);
          if (px1 > px0) ctx.fillRect(px0, yPos, px1 - px0, barH);
        }
      }
    }
    ctx.font = `600 ${fontSize}px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace`;
    const drawEdgePills = (edge) => {
      const pills = [];
      for (const item of list) {
        const info = edge === "top" ? item.over : item.under;
        if (!info) continue;
        const val = edge === "top" ? info.peak : info.trough;
        const anchorX = u.valToPos(edge === "top" ? info.peakX : info.troughX, "x", true);
        const arrow = edge === "top" ? "\u25B2" : "\u25BC";
        const unitPart = item.s.unit ? ` ${item.s.unit}` : "";
        const text = `${arrow} ${item.s.label} ${val.toFixed(item.s.decimals)}${unitPart}`;
        const tw = typeof ctx.measureText === "function" ? ctx.measureText(text).width : text.length * fontSize * 0.62;
        const w = Math.ceil(tw + padX * 2);
        const desiredX = Number.isFinite(anchorX) ? anchorX - w / 2 : left + gap;
        pills.push({ text, color: item.s.color, w, desiredX });
      }
      if (!pills.length) return;
      pills.sort((a, b) => a.desiredX - b.desiredX);
      const y = edge === "top" ? top + barH + gap : bottom - barH - gap - pillH;
      let cursorX = left + gap;
      for (const p of pills) {
        const maxX = Math.max(left + gap, right - gap - p.w);
        let x = clamp(p.desiredX, cursorX, maxX);
        if (x + p.w > right - gap) x = maxX;
        cursorX = x + p.w + gap;
        ctx.fillStyle = "rgba(20,22,26,0.9)";
        ctx.strokeStyle = p.color;
        ctx.lineWidth = Math.max(1, dpr);
        ctx.beginPath();
        if (typeof ctx.roundRect === "function") ctx.roundRect(x, y, p.w, pillH, radius);
        else ctx.rect(x, y, p.w, pillH);
        ctx.fill();
        ctx.stroke();
        ctx.fillStyle = "#f1f5f9";
        ctx.textAlign = "left";
        ctx.textBaseline = "middle";
        ctx.fillText(p.text, x + padX, y + pillH / 2);
      }
    };
    drawEdgePills("top");
    drawEdgePills("bottom");
    ctx.restore();
  }
  _handleTapPick(sub, clientX, pointerType) {
    const chart = sub?.chart;
    if (!chart) return;
    const rect = chart.over.getBoundingClientRect();
    const relX = clamp(clientX - rect.left, 0, Math.max(0, rect.width - 1));
    const xVal = chart.posToVal(relX, "x");
    const span = Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin);
    const threshold = pickThreshold(span);
    let best = null;
    for (const marker of this.config.markers) {
      if (!marker.pickable) continue;
      this._iterMarkerEvents(marker.id, this._viewA, this._viewB, (ev, idx) => {
        const x = (ev.tUs - this._captureT0Us) * 1e-6;
        const d = Math.abs(x - xVal);
        if (d < (best ? best.d : threshold)) {
          best = { markerId: marker.id, idx, event: ev, d };
        }
      });
    }
    if (best) {
      this.onMarkerPick?.({ markerId: best.markerId, idx: best.idx, event: best.event });
    }
    if (pointerType !== "mouse") {
      this.pinInspectAtClientX(sub, clientX);
    }
  }
  pinInspectAtClientX(sub, clientX) {
    const targetSub = sub || this._subplots.find((s) => !s.el.hidden && s.chart);
    if (!targetSub?.chart) return null;
    const rect = targetSub.chart.over.getBoundingClientRect();
    const left = clamp(clientX - rect.left, 0, Math.max(0, rect.width - 1));
    targetSub.chart.setCursor({ left, top: Math.max(1, rect.height / 2) });
    const idx = targetSub.chart.cursor?.idx;
    if (idx == null || !targetSub.chart.data?.[0] || idx >= targetSub.chart.data[0].length) return null;
    this._pinnedInspect = { idx, tSec: targetSub.chart.data[0][idx] };
    this._renderPinnedInspect(idx);
    this.onInspectChange?.(this._pinnedInspect);
    return this._pinnedInspect;
  }
  clearPinnedInspect() {
    this._pinnedInspect = null;
    if (this._inspectBarEl) this._inspectBarEl.hidden = true;
    this._clearCursor();
    this.onInspectChange?.(null);
  }
  _collectInspection(idx) {
    const firstSub = this._subplots.find((s) => !s.el.hidden && s.chart?.data?.[0]?.length > idx);
    if (!firstSub) return null;
    const tSec = firstSub.chart.data[0][idx];
    if (!Number.isFinite(tSec)) return null;
    const timeLabel = this.config.timeline.xMode === "wallClock" ? fmtWallClock(this._captureT0Us + tSec * 1e6) : `${fmtClock(tSec)} (${tSec.toFixed(3)} s)`;
    const items = [];
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      sub.series.forEach((s, sIdx) => {
        if (!this.isSeriesVisible(s.id)) return;
        const rawVal = sub.chart.data[sIdx + 1]?.[idx];
        const val = rawVal === null ? NaN : rawVal;
        const minVal = this._lastSeries?.yMinById?.get(s.id)?.[idx];
        const maxVal = this._lastSeries?.yMaxById?.get(s.id)?.[idx];
        items.push({
          series: s,
          val,
          minVal,
          maxVal,
          text: formatSeriesValue(s, val, minVal, maxVal)
        });
      });
    }
    return { idx, tSec, timeLabel, items };
  }
  _renderPinnedInspect(idx) {
    if (!this._inspectBarEl) return;
    const info = this._collectInspection(idx);
    if (!info) {
      this._inspectBarEl.hidden = true;
      return;
    }
    this._inspectBarEl.hidden = false;
    const timeEl = document.createElement("span");
    timeEl.className = "tsg-inspect-time";
    timeEl.textContent = info.timeLabel;
    const valsEl = document.createElement("span");
    valsEl.className = "tsg-inspect-vals";
    for (const item of info.items) {
      const sp = document.createElement("span");
      sp.className = "tsg-inspect-item";
      const dot = document.createElement("span");
      dot.className = "tsg-dot";
      dot.style.background = item.series.color;
      sp.append(dot, document.createTextNode(`${item.series.label}: ${item.text}`));
      valsEl.appendChild(sp);
    }
    const closeBtn = document.createElement("button");
    closeBtn.type = "button";
    closeBtn.className = "tsg-inspect-close";
    closeBtn.ariaLabel = "Close inspection";
    closeBtn.textContent = "\xD7";
    closeBtn.addEventListener("click", () => this.clearPinnedInspect());
    this._inspectBarEl.replaceChildren(timeEl, valsEl, closeBtn);
  }
  _wireGapHover(plotAreaEl, signal) {
    plotAreaEl.addEventListener("pointermove", (e) => {
      if (e.pointerType !== "mouse") return;
      this._lastPointer = { x: e.clientX, y: e.clientY };
      if (e.target?.closest?.(".u-over")) return;
      const shown = this._subplots.filter((s) => !s.el.hidden && s.chart.over.offsetParent !== null);
      if (!shown.length) return;
      let best = null;
      let bestDist = Infinity;
      for (const s of shown) {
        const r = s.chart.over.getBoundingClientRect();
        const d = e.clientY < r.top ? r.top - e.clientY : e.clientY > r.bottom ? e.clientY - r.bottom : 0;
        if (d < bestDist) {
          bestDist = d;
          best = { chart: s.chart, rect: r };
        }
      }
      if (!best) return;
      const left = Math.max(0, Math.min(e.clientX - best.rect.left, best.rect.width - 1));
      const top = Math.max(0, Math.min(e.clientY - best.rect.top, best.rect.height - 1));
      best.chart.setCursor({ left, top });
    }, { signal });
    plotAreaEl.addEventListener("pointerleave", () => {
      if (!this._pinnedInspect) this._clearCursor();
    }, { signal });
  }
  _clearCursor() {
    this._lastPointer = null;
    for (const s of this._subplots) {
      if (!s.el.hidden && s.chart.over.offsetParent !== null) {
        s.chart.setCursor({ left: -10, top: -10 });
      }
    }
    if (this._tooltipEl) this._tooltipEl.hidden = true;
  }
  _referenceSubplot(target) {
    const chartEl = target?.closest?.(".tsg-chart");
    if (chartEl) {
      const match = this._subplots.find((s) => s.el === chartEl && !s.el.hidden && s.chart);
      if (match) return match;
    }
    return this._subplots.find((s) => !s.el.hidden && s.chart) || null;
  }
  _wirePlotInteraction(plotAreaEl, signal) {
    const pointers = /* @__PURE__ */ new Map();
    let tracking = false;
    let gesture = "undecided";
    let downSub = null;
    let lastClientX = 0;
    let lastClientY = 0;
    let downClientX = 0;
    let downClientY = 0;
    let prevDist = 0;
    let prevMidX = 0;
    let longPressTimer = null;
    if (plotAreaEl?.style) plotAreaEl.style.touchAction = "none";
    const clearLongPress = () => {
      if (longPressTimer) {
        clearTimeout(longPressTimer);
        longPressTimer = null;
      }
    };
    const spread = () => {
      const [a, b] = [...pointers.values()];
      return {
        dist: Math.hypot(a.x - b.x, a.y - b.y),
        midX: (a.x + b.x) / 2
      };
    };
    plotAreaEl.addEventListener("touchstart", (e) => {
      if (e.target?.closest?.(".tsg-splitter")) return;
      if (e.touches && e.touches.length >= 2) e.preventDefault();
    }, { passive: false, signal });
    plotAreaEl.addEventListener("touchmove", (e) => {
      if (e.target?.closest?.(".tsg-splitter")) return;
      if (gesture === "pan" || gesture === "pinch" || e.touches && e.touches.length >= 2) {
        e.preventDefault();
      }
    }, { passive: false, signal });
    plotAreaEl.addEventListener("pointerdown", (e) => {
      if (e.pointerType === "mouse" && e.button !== 0) return;
      if (e.target?.closest?.(".tsg-splitter")) return;
      const ref = this._referenceSubplot(e.target);
      if (!ref) return;
      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY, type: e.pointerType });
      try {
        plotAreaEl.setPointerCapture?.(e.pointerId);
      } catch {
      }
      if (pointers.size === 1) {
        tracking = true;
        gesture = "undecided";
        downSub = ref;
        lastClientX = e.clientX;
        lastClientY = e.clientY;
        downClientX = e.clientX;
        downClientY = e.clientY;
        prevDist = 0;
        if (e.pointerType !== "mouse") {
          clearLongPress();
          longPressTimer = setTimeout(() => {
            longPressTimer = null;
            if (tracking && gesture === "undecided") {
              this.pinInspectAtClientX(downSub, downClientX);
            }
          }, 340);
        }
      } else if (pointers.size === 2) {
        clearLongPress();
        tracking = false;
        gesture = "pinch";
        downSub = null;
        this._clearCursor();
        const s = spread();
        prevDist = s.dist;
        prevMidX = s.midX;
      }
      if (e.pointerType === "mouse" || pointers.size >= 2) e.preventDefault();
    }, { signal });
    if (typeof window !== "undefined") {
      window.addEventListener("pointermove", (e) => {
        const p = pointers.get(e.pointerId);
        if (!p) return;
        p.x = e.clientX;
        p.y = e.clientY;
        const ref = this._referenceSubplot(null);
        if (!ref) return;
        const chart = ref.chart;
        const rect = chart.over.getBoundingClientRect();
        if (!(rect.width > 0)) return;
        if (pointers.size >= 2) {
          const { dist, midX } = spread();
          if (dist >= MIN_PINCH_DIST_PX && prevDist >= MIN_PINCH_DIST_PX) {
            const prevMidFrac = (prevMidX - rect.left) / rect.width;
            const curMidFrac = (midX - rect.left) / rect.width;
            this._applyPinch(prevMidFrac, curMidFrac, prevDist, dist);
            prevDist = dist;
            prevMidX = midX;
          } else if (prevDist < MIN_PINCH_DIST_PX && dist >= MIN_PINCH_DIST_PX) {
            prevDist = dist;
            prevMidX = midX;
          }
          return;
        }
        if (!tracking) return;
        const dx = e.clientX - downClientX;
        const dy = e.clientY - downClientY;
        if (gesture === "undecided") {
          const canScrollY = e.pointerType !== "mouse" && plotAreaEl.scrollHeight > plotAreaEl.clientHeight + 4;
          gesture = classifyTouchGesture(dx, dy, 1, { thresholdPx: DRAG_PX_THRESHOLD, canScrollY });
          if (gesture === "undecided") return;
          clearLongPress();
        }
        if (gesture === "scroll") {
          plotAreaEl.scrollTop -= e.clientY - lastClientY;
          lastClientY = e.clientY;
          return;
        }
        const curVal = chart.posToVal(e.clientX - rect.left, "x");
        const prevVal = chart.posToVal(lastClientX - rect.left, "x");
        this._panBy(prevVal - curVal);
        lastClientX = e.clientX;
        lastClientY = e.clientY;
      }, { signal });
      const release = (e) => {
        if (!pointers.delete(e.pointerId)) return;
        clearLongPress();
        if (pointers.size === 1) {
          const [rest] = [...pointers.values()];
          tracking = true;
          gesture = "pan";
          downSub = null;
          lastClientX = rest.x;
          lastClientY = rest.y;
          downClientX = rest.x;
          downClientY = rest.y;
          prevDist = 0;
          return;
        }
        if (pointers.size > 1) return;
        const wasTracking = tracking;
        const wasTap = gesture === "undecided";
        const tapSub = downSub;
        tracking = false;
        gesture = "undecided";
        downSub = null;
        prevDist = 0;
        if (wasTracking && wasTap && tapSub) {
          this._handleTapPick(tapSub, e.clientX, e.pointerType);
        }
        if (e.pointerType !== "mouse" && !this._pinnedInspect) this._clearCursor();
      };
      window.addEventListener("pointerup", release, { signal });
      window.addEventListener("pointercancel", release, { signal });
    }
    plotAreaEl.addEventListener("wheel", (e) => {
      if (e.target?.closest?.(".tsg-splitter")) return;
      const ref = this._referenceSubplot(e.target);
      if (!ref) return;
      e.preventDefault();
      const chart = ref.chart;
      const rect = chart.over.getBoundingClientRect();
      const anchor = chart.posToVal(e.clientX - rect.left, "x");
      this._zoomAround(anchor, e.deltaY > 0 ? ZOOM_FACTOR : 1 / ZOOM_FACTOR);
    }, { passive: false, signal });
  }
  _panBy(deltaSeconds) {
    if (this.live && !this.config.timeline.allowUnlockOnPan) return;
    this._xMin += deltaSeconds;
    this._xMax += deltaSeconds;
    this._applyXRange();
  }
  _applyPinch(prevMidFrac, curMidFrac, prevDist, curDist) {
    const next = computePinchRange({
      xMin: this._xMin,
      xMax: this._xMax,
      live: this.live,
      prevMidFrac,
      curMidFrac,
      prevDist,
      curDist,
      minSpan: this.config.timeline.minSpanSec,
      maxSpan: this.config.timeline.maxSpanSec
    });
    if (!next) return;
    this._xMin = next.xMin;
    this._xMax = next.xMax;
    this.windowSeconds = next.spanSeconds;
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(next.spanSeconds);
    this._notifyViewChange();
  }
  _zoomAround(anchor, factor) {
    const minS = this.config.timeline.minSpanSec;
    const maxS = this.config.timeline.maxSpanSec;
    const curSpan = Math.max(minS, this._xMax - this._xMin);
    const newSpan = clamp(curSpan * factor, minS, maxS);
    if (this.live) {
      this.windowSeconds = newSpan;
      this._xMin = this._xMax - newSpan;
    } else {
      const effFactor = newSpan / curSpan;
      const min = anchor - (anchor - this._xMin) * effFactor;
      this._xMin = min;
      this._xMax = min + newSpan;
      this.windowSeconds = newSpan;
    }
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(newSpan);
    this._notifyViewChange();
  }
  _applyXRange() {
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this.dirty = true;
    this._applyXScales();
    this._notifyViewChange();
  }
  _notifyViewChange() {
    const fromUs = Math.max(0, Math.floor(this._captureT0Us + this._xMin * 1e6));
    const toUs = Math.max(0, Math.ceil(this._captureT0Us + this._xMax * 1e6));
    const plotPx = this._shownWidth() || this.lastView?.plotPx || 600;
    if (toUs > fromUs) {
      this.lastView = { a: fromUs, b: toUs, plotPx };
    }
    this.onViewChange?.({
      xMin: this._xMin,
      xMax: this._xMax,
      spanSeconds: Math.max(0, this._xMax - this._xMin),
      live: this.live,
      fromUs,
      toUs
    });
  }
  _onSetCursor(u) {
    const idx = u.cursor.idx;
    if (this._pinnedInspect) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    if (idx == null || !this._lastSeries?.xs?.length) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const info = this._collectInspection(idx);
    if (!info || !this._tooltipEl) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const lines = [`Timestamp: ${info.timeLabel}`];
    for (const item of info.items) {
      lines.push(`${item.series.label}: ${item.text}`);
    }
    if (typeof this.config.formatTooltipFooter === "function") {
      const extra = this.config.formatTooltipFooter({
        tSec: info.tSec,
        tUs: this._captureT0Us + info.tSec * 1e6,
        items: info.items,
        dataSource: this.dataSource
      });
      if (Array.isArray(extra)) lines.push(...extra.filter(Boolean));
      else if (typeof extra === "string" && extra) lines.push(extra);
    }
    this._tooltipEl.hidden = false;
    this._tooltipEl.innerHTML = lines.join("<br>");
    const rect = u.over.getBoundingClientRect();
    const ptr = this._lastPointer;
    const sx = typeof window !== "undefined" ? window.scrollX : 0;
    const sy = typeof window !== "undefined" ? window.scrollY : 0;
    const anchorX = sx + (ptr ? ptr.x : rect.left + (u.cursor.left ?? 0));
    const anchorY = sy + (ptr ? ptr.y : rect.top + (u.cursor.top ?? 0));
    const GAP = 12;
    const MARGIN = 2;
    const w = this._tooltipEl.offsetWidth || 160;
    const h = this._tooltipEl.offsetHeight || 60;
    const viewRight = sx + (document.documentElement?.clientWidth || 1024);
    const viewBottom = sy + (document.documentElement?.clientHeight || 768);
    let x = anchorX + GAP;
    if (x + w > viewRight - MARGIN) x = anchorX - GAP - w;
    x = Math.max(sx + MARGIN, Math.min(x, viewRight - MARGIN - w));
    let y = anchorY + GAP;
    if (y + h > viewBottom - MARGIN) y = anchorY - GAP - h;
    y = Math.max(sy + MARGIN, Math.min(y, viewBottom - MARGIN - h));
    this._tooltipEl.style.left = `${x}px`;
    this._tooltipEl.style.top = `${y}px`;
  }
  destroy() {
    this._ro?.disconnect?.();
    this._ro = null;
    this._gapAc?.abort();
    this._teardownSubplots();
    this._tooltipEl?.remove?.();
    this._tooltipEl = null;
  }
};

// web/js/libs/tsgraph/src/keyboard.js
var DEFAULT_PAN_FRAC = 0.2;
var FAST_PAN_FRAC = 0.5;
var DEFAULT_ZOOM_STEP = 1.4;
function isTextInput(el) {
  if (!el) return false;
  if (el.isContentEditable) return true;
  const tag = String(el.tagName || "").toUpperCase();
  if (tag === "TEXTAREA") return true;
  if (tag === "INPUT") {
    const t = String(el.type || "text").toLowerCase();
    return !["checkbox", "radio", "range", "button", "submit", "reset", "color", "file"].includes(t);
  }
  return false;
}
function setAttr(el, name, val = "") {
  el?.setAttribute?.(name, val);
}
function delAttr(el, name) {
  if (!el) return;
  if (typeof el.removeAttribute === "function") el.removeAttribute(name);
  else el.attributes?.delete?.(name);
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
function focusEl(el) {
  try {
    el?.focus?.({ preventScroll: true });
  } catch {
    el?.focus?.();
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
      const dot = document.createElement("span");
      dot.className = "tsg-dot";
      if (ch.color) dot.style.background = ch.color;
      const name = document.createElement("span");
      name.className = "tsg-ch-lbl";
      name.textContent = ch.chipLabel || ch.label || ch.id;
      row.append(cb, dot, name);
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
var TimeSeriesGraphView = class {
  constructor(container, config = {}, dataSource = null, opts = {}) {
    if (!container) throw new Error("TimeSeriesGraphView: container element is required");
    acquireTsGraphStyle();
    this.container = container;
    this.config = normalizeConfig(config);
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
    this.keyboard = opts.keyboard === false ? null : attachGraphKeyboard(this, {
      scopeEl: this._root,
      plotEl: this._plotArea,
      anchorEl: this._channelsBtn,
      popoverHost: this._popoverHost,
      keys: opts.keys || null,
      canFollowLive: opts.canFollowLive,
      onActiveChange: opts.onActiveChange,
      onChannelsChange: () => {
        this._rebuildChannelsPopover();
        this._rebuildLimitsPopover();
        this.render({ force: true });
      },
      onLimitsReset: () => {
        this._rebuildLimitsPopover();
        this._syncLimitsHighlight();
        this.render({ force: true });
      }
    });
    this._paintLiveBtn(this.chart.live);
    this._syncWindowUi(this.chart.windowSeconds);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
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
      const dot = document.createElement("span");
      dot.className = "tsg-dot";
      dot.style.background = s.color;
      lbl.append(cb, dot, document.createTextNode(s.chipLabel || s.label));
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
  listChannels() {
    return this.chart.listChannels();
  }
  setChannelVisible(id, vis) {
    const res = this.chart.setChannelVisible(id, vis);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
    return res;
  }
  toggleChannel(id) {
    const res = this.chart.toggleChannel(id);
    if (res !== null) {
      this._rebuildChannelsPopover();
      this._rebuildLimitsPopover();
      this.render({ force: true });
    }
    return res;
  }
  openChannelPicker(anchor = null) {
    return this.keyboard?.openChannelPicker(anchor || this._channelsBtn || this._plotArea) || null;
  }
  attachKeys(keys) {
    this.keyboard?.attachKeys(keys);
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
    const blob = exportCsv({ xs: last.xs, ysById: last.ysById, series: vis });
    if (typeof document !== "undefined") downloadBlob(filename, blob);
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
    this.keyboard?.dispose?.();
    this.keyboard = null;
    this._ac.abort();
    this._ro?.disconnect?.();
    this._ro = null;
    this._unsubDs?.();
    this._unsubDs = null;
    this.chart.destroy();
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
  NODATA,
  OfflineDataSource,
  REFINING,
  SampleRing,
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  TIER_MASK_COARSE,
  TIER_MASK_HIGH_RES,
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
  formatSeriesValue,
  formatSpanLabel,
  getChunk,
  hasCoarseFallbackCovering,
  holeUs,
  idbAvailable,
  integrateEnergyWh,
  integrateSeries,
  isCoarsePointerDevice,
  isViewportFetchRelevant,
  listAll,
  listSession,
  loadPlotRatios,
  lowerBound,
  makeSplitter,
  mergeIntervals,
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
  totalLength,
  uplot_default as uPlot,
  withGaps
};
