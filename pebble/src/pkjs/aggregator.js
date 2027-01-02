// Multi-Board PUI v1 Virtual Gateway / Aggregator for WireGuard VPN PKJS Relay (Pure ES5).
//
// Features:
//   - Single-board (N === 1) zero-prefix pass-through (100% byte-identical paths & mod IDs).
//   - Multi-board (N >= 2) namespacing: /<idx><path> for screens, <idx>:<mod> for widgets.
//   - Merged Root "/" (flat <= 8 mounts with board tags; grouped > 8 mounts with /<idx> submenus).
//   - Merged Home Deck with PKJS-persisted cross-board pin order & 3-pass < 948 B wire budgeter.
//   - Cross-board content-addressed pui.icons hash router & RAM cache.
//   - Stateless HTTP POST /api/op polling for Home Deck (diff-suppressed), 0 B/s on static menus,
//     and single on-demand focused WebSocket /ws ONLY for the actively viewed live screen/graph.

var bcMod = require('./board_client');
var BoardClient = bcMod.BoardClient;

var DECK_STORAGE_KEY = 'btgw-pui-deck';
var HOME_SOFT_CAP = 920;
var HOME_HARD_CAP = 948;
var MULTI_GRACE_MS = 650;

var POWER_PROFILES = {
  eco:      { homeMs: 6000, graphMs: 2000, idleMs: 15000 },
  balanced: { homeMs: 4000, graphMs: 1500, idleMs: 12000 },
  live:     { homeMs: 2000, graphMs: 1000, idleMs: 10000 }
};

function fnv1a(str) {
  var h = 2166136261;
  for (var i = 0; i < str.length; i++) {
    h ^= (str.charCodeAt(i) & 0xFF);
    h = (h + ((h << 1) + (h << 4) + (h << 7) + (h << 8) + (h << 24))) >>> 0;
  }
  return h >= 256 ? h : (h + 256);
}

function cloneJson(obj) {
  if (!obj || typeof obj !== 'object') return obj;
  return JSON.parse(JSON.stringify(obj));
}

function isStaticMenuPath(localPath) {
  if (!localPath || localPath === '/') return true;
  if (/\/sessions(\/p\d+)?$/.test(localPath)) return true;
  if (/\/menu$/.test(localPath)) return true;
  return false;
}

function PuiAggregator(opts) {
  opts = opts || {};
  this._sendFrame = opts.sendFrame || function () {};
  this._onState = opts.onState || function () {};
  this._storage = opts.storage || (typeof localStorage !== 'undefined' ? localStorage : null);
  this._setTimeout = opts.setTimeout || function (fn, ms) { return setTimeout(fn, ms); };
  this._clearTimeout = opts.clearTimeout || function (id) { return clearTimeout(id); };
  this._now = opts.now || function () { return Date.now(); };
  this._ClientCtor = opts.BoardClient || BoardClient;
  this._netOpts = {
    XMLHttpRequest: opts.XMLHttpRequest,
    WebSocket: opts.WebSocket,
    setTimeout: this._setTimeout,
    clearTimeout: this._clearTimeout,
    now: this._now
  };

  this.power = POWER_PROFILES[opts.power] ? opts.power : 'balanced';
  this.paused = true;
  this.idle = false;
  this.viewMode = 'none'; // 'none' | 'home' | 'static_menu' | 'live'
  this.focusedBoardIdx = -1;
  this.focusedVirtualPath = '';
  this.treeRev = 1;

  this._homeTimer = null;
  this._homeGraceTimer = null;
  this._rootGraceTimer = null;
  this._lastWidgetVals = {}; // key: "mod/wid" -> JSON string of v
  this._iconOwner = {};      // hash -> boardIdx
  this._iconCache = {};      // hash -> { h, w, h_px, fmt, d }

  this.boards = [];
  this.customDeck = this._loadDeck();
  this.configure(opts.boards || [], this.power);
}

PuiAggregator.prototype._loadDeck = function () {
  if (!this._storage) return [];
  try {
    var raw = this._storage.getItem(DECK_STORAGE_KEY);
    var arr = raw ? JSON.parse(raw) : [];
    return (arr && arr.length) ? arr : [];
  } catch (e) {
    return [];
  }
};

PuiAggregator.prototype._saveDeck = function (deck) {
  this.customDeck = (deck && deck.length) ? deck : [];
  if (!this._storage) return;
  try {
    this._storage.setItem(DECK_STORAGE_KEY, JSON.stringify(this.customDeck));
  } catch (e) {}
};

PuiAggregator.prototype.configure = function (boardCfgs, power) {
  var wasPaused = this.paused;
  this.pause();
  if (power && POWER_PROFILES[power]) this.power = power;
  this.boards = [];
  this._lastWidgetVals = {};
  this._iconOwner = {};
  this.treeRev++;
  for (var i = 0; i < boardCfgs.length; i++) {
    var c = boardCfgs[i];
    if (!c || c.enabled === false || !c.host) continue;
    var client = new this._ClientCtor({
      id: c.id || ('b' + i),
      name: c.name || c.host,
      tag: c.tag || ('B' + i),
      host: c.host,
      enabled: true,
      XMLHttpRequest: this._netOpts.XMLHttpRequest,
      WebSocket: this._netOpts.WebSocket,
      setTimeout: this._netOpts.setTimeout,
      clearTimeout: this._netOpts.clearTimeout,
      now: this._netOpts.now
    });
    if (wasPaused) client.pause();
    this.boards.push(client);
  }
  this.paused = wasPaused;
};

PuiAggregator.prototype._errorReply = function (reqId, raw, fallbackCode) {
  if (raw && typeof raw === 'object' && raw.ok === false) {
    var out = cloneJson(raw);
    out.id = reqId;
    if (out.error && !out.error.message) {
      if (out.error.code === 'unknown_op') out.error.message = 'No pebble_ui';
      else if (out.error.code === 'offline') out.error.message = this.isMulti() ? 'Boards offline' : 'Board offline';
    }
    return out;
  }
  var code = fallbackCode || 'offline';
  var msg = (code === 'offline') ? (this.isMulti() ? 'Boards offline' : 'Board offline')
    : (code === 'unknown_op' ? 'No pebble_ui' : code);
  return { id: reqId, ok: false, error: { code: code, message: msg } };
};

PuiAggregator.prototype.isMulti = function () {
  return this.boards.length >= 2;
};

PuiAggregator.prototype._profile = function () {
  return POWER_PROFILES[this.power] || POWER_PROFILES.balanced;
};

PuiAggregator.prototype.currentHomePollMs = function () {
  var p = this._profile();
  return this.idle ? p.idleMs : p.homeMs;
};

PuiAggregator.prototype.currentGraphRateMs = function () {
  var p = this._profile();
  return this.idle ? p.idleMs : p.graphMs;
};

// ---- Path & Widget Namespacing ----

PuiAggregator.prototype.prefixPath = function (idx, localPath) {
  if (!localPath) return localPath;
  if (!this.isMulti()) return localPath;
  if (localPath === '/') return '/' + idx;
  if (localPath.charAt(0) !== '/') return '/' + idx + '/' + localPath;
  // Avoid double-prefixing if already prefixed with /<idx>/
  if (localPath.indexOf('/' + idx + '/') === 0 || localPath === '/' + idx) return localPath;
  return '/' + idx + localPath;
};

PuiAggregator.prototype.prefixMod = function (idx, localMod) {
  if (!localMod) return localMod;
  if (!this.isMulti()) return localMod;
  if (localMod.indexOf(idx + ':') === 0) return localMod;
  return idx + ':' + localMod;
};

PuiAggregator.prototype.parseVirtualPath = function (vpath) {
  var p = String(vpath || '/');
  if (!this.isMulti()) {
    return { isRoot: (p === '/'), isBoardMenu: false, boardIdx: 0, localPath: p };
  }
  if (p === '/') {
    return { isRoot: true, isBoardMenu: false, boardIdx: -1, localPath: '/' };
  }
  var mBoard = /^\/(\d+)$/.exec(p);
  if (mBoard) {
    var bi = parseInt(mBoard[1], 10);
    return { isRoot: false, isBoardMenu: true, boardIdx: bi, localPath: '/' };
  }
  var mSub = /^\/(\d+)(\/.*)$/.exec(p);
  if (mSub) {
    return {
      isRoot: false,
      isBoardMenu: false,
      boardIdx: parseInt(mSub[1], 10),
      localPath: mSub[2]
    };
  }
  // Fallback for unprefixed paths (e.g. /sys diagnostics) -> board 0
  return { isRoot: false, isBoardMenu: false, boardIdx: 0, localPath: p };
};

PuiAggregator.prototype.parseVirtualMod = function (vmod) {
  var m = String(vmod || '');
  if (!this.isMulti()) return { boardIdx: 0, localMod: m };
  var match = /^(\d+):(.*)$/.exec(m);
  if (match) {
    return { boardIdx: parseInt(match[1], 10), localMod: match[2] };
  }
  return { boardIdx: 0, localMod: m };
};

PuiAggregator.prototype._noteIcon = function (idx, iconVal) {
  if (typeof iconVal === 'number' && iconVal >= 256) {
    this._iconOwner[iconVal] = idx;
  }
};

PuiAggregator.prototype._rewriteNavTarget = function (idx, val) {
  if (typeof val === 'string' && val.length > 0 && val.charAt(0) === '/') {
    // Keep "/" pointing to merged root when navigating to root!
    if (val === '/') return '/';
    return this.prefixPath(idx, val);
  }
  return val;
};

PuiAggregator.prototype.rewriteSchema = function (idx, schema) {
  if (!schema || typeof schema !== 'object') return schema;
  var s = cloneJson(schema);
  var i;
  if (s.btn && typeof s.btn === 'object') {
    var bk = ['sel', 'up', 'dn', 'lsel'];
    for (i = 0; i < bk.length; i++) {
      if (s.btn[bk[i]] !== undefined) s.btn[bk[i]] = this._rewriteNavTarget(idx, s.btn[bk[i]]);
    }
  }
  if (s.rows && s.rows.length) {
    for (i = 0; i < s.rows.length; i++) {
      var r = s.rows[i];
      if (!r) continue;
      this._noteIcon(idx, r.icon);
      this._noteIcon(idx, r.ih);
      if (r.open) r.open = this._rewriteNavTarget(idx, r.open);
      if (r.to) r.to = this._rewriteNavTarget(idx, r.to);
      if (r.lo) r.lo = this._rewriteNavTarget(idx, r.lo);
      if (r.lopen) r.lopen = this._rewriteNavTarget(idx, r.lopen);
    }
  }
  var els = s.el || s.els;
  if (els && els.length) {
    for (i = 0; i < els.length; i++) {
      var e = els[i];
      if (!e) continue;
      this._noteIcon(idx, e.icon);
      this._noteIcon(idx, e.ih);
      if (e.to) e.to = this._rewriteNavTarget(idx, e.to);
      if (e.opt) e.opt = this._rewriteNavTarget(idx, e.opt);
    }
  }
  return s;
};

PuiAggregator.prototype.rewriteModal = function (idx, modal) {
  if (!modal || typeof modal !== 'object') return modal;
  var m = cloneJson(modal);
  if (m.path) m.path = this._rewriteNavTarget(idx, m.path);
  if (m.gpath) m.gpath = this._rewriteNavTarget(idx, m.gpath);
  return m;
};

PuiAggregator.prototype.rewritePatch = function (idx, patch) {
  if (!patch || typeof patch !== 'object') return patch;
  var p = cloneJson(patch);
  if (p.p) p.p = this._rewriteNavTarget(idx, p.p);
  if (p.path) p.path = this._rewriteNavTarget(idx, p.path);
  if (p.w && p.w.length >= 2) {
    p.w = [this.prefixMod(idx, p.w[0]), p.w[1]];
  }
  return p;
};

PuiAggregator.prototype.rewriteOpenResult = function (idx, res) {
  if (!res || typeof res !== 'object') return res;
  var out = cloneJson(res);
  if (out.path) out.path = this.prefixPath(idx, out.path);
  if (out.s) out.s = this.rewriteSchema(idx, out.s);
  return out;
};

PuiAggregator.prototype.rewriteActResult = function (idx, res) {
  if (!res || typeof res !== 'object') return res;
  var out = cloneJson(res);
  if (out.open) out.open = this._rewriteNavTarget(idx, out.open);
  if (out.patch) out.patch = this.rewritePatch(idx, out.patch);
  if (out.modal) out.modal = this.rewriteModal(idx, out.modal);
  if (out.s) out.s = this.rewriteSchema(idx, out.s);
  if (out.path && out.kind) out.path = this.prefixPath(idx, out.path);
  return out;
};

PuiAggregator.prototype._tagTitle = function (idx, title) {
  if (!this.isMulti()) return title;
  var tag = this.boards[idx] ? this.boards[idx].tag : ('B' + idx);
  if (!tag) return title;
  if (title.indexOf(tag + ' ') === 0) return title;
  return (tag + ' ' + title).slice(0, 22);
};

// ---- Focus & Timer Control ----

PuiAggregator.prototype._stopHomePoll = function () {
  if (this._homeTimer) {
    this._clearTimeout(this._homeTimer);
    this._homeTimer = null;
  }
  if (this._homeGraceTimer) {
    this._clearTimeout(this._homeGraceTimer);
    this._homeGraceTimer = null;
  }
};

PuiAggregator.prototype._clearRootGrace = function () {
  if (this._rootGraceTimer) {
    this._clearTimeout(this._rootGraceTimer);
    this._rootGraceTimer = null;
  }
};

PuiAggregator.prototype._scheduleHomePoll = function () {
  var self = this;
  this._stopHomePoll();
  if (this.paused || this.viewMode !== 'home' || !this.boards.length) return;
  this._homeTimer = this._setTimeout(function () {
    self._homeTimer = null;
    if (self.paused || self.viewMode !== 'home') return;
    self._pollHomeDiff();
  }, this.currentHomePollMs());
};

PuiAggregator.prototype.unfocusAll = function (sendClose) {
  for (var i = 0; i < this.boards.length; i++) {
    if (this.boards[i].focused || this.boards[i].isWsActive()) {
      this.boards[i].unfocus(sendClose);
    }
  }
  this.focusedBoardIdx = -1;
  this.focusedVirtualPath = '';
};

PuiAggregator.prototype.pause = function () {
  this.paused = true;
  this._stopHomePoll();
  this._clearRootGrace();
  for (var i = 0; i < this.boards.length; i++) {
    this.boards[i].pause();
  }
  this.focusedBoardIdx = -1;
  this.focusedVirtualPath = '';
};

PuiAggregator.prototype.resume = function () {
  this.paused = false;
  for (var i = 0; i < this.boards.length; i++) {
    this.boards[i].resume();
  }
  if (this.viewMode === 'home') {
    this._scheduleHomePoll();
  }
};

PuiAggregator.prototype.setIdle = function (isIdle) {
  var next = !!isIdle;
  var wasIdle = this.idle;
  this.idle = next;
  if (this.paused) return;

  if (!next && wasIdle) {
    // Wake: reset offline backoffs so boards reconnect snappily
    for (var i = 0; i < this.boards.length; i++) {
      this.boards[i].resetBackoff();
    }
  }

  if (this.viewMode === 'home') {
    if (!next && wasIdle) {
      this._stopHomePoll();
      this._pollHomeDiff();
    } else {
      this._scheduleHomePoll();
    }
  } else if (this.viewMode === 'live' && this.focusedBoardIdx >= 0 && this.boards[this.focusedBoardIdx]) {
    this.boards[this.focusedBoardIdx].setRate(this.currentGraphRateMs());
  }
};

PuiAggregator.prototype.retry = function () {
  for (var i = 0; i < this.boards.length; i++) {
    this.boards[i].resetBackoff();
  }
  if (this.paused) return;
  if (this.viewMode === 'home') {
    this._stopHomePoll();
    this._pollHomeDiff();
  } else if (this.viewMode === 'live' && this.focusedBoardIdx >= 0 && this.boards[this.focusedBoardIdx]) {
    var b = this.boards[this.focusedBoardIdx];
    var parsed = this.parseVirtualPath(this.focusedVirtualPath);
    b.focus(parsed.localPath, this.currentGraphRateMs());
  }
};

PuiAggregator.prototype.hasAnySocket = function () {
  for (var i = 0; i < this.boards.length; i++) {
    if (this.boards[i].isWsActive()) return true;
  }
  return false;
};

PuiAggregator.prototype.hasAnyTimer = function () {
  if (this._homeTimer || this._homeGraceTimer || this._rootGraceTimer) return true;
  for (var i = 0; i < this.boards.length; i++) {
    if (this.boards[i].hasTimers()) return true;
  }
  return false;
};

// ---- Merged Home Deck & 3-Pass < 948 B Budgeter ----

function stripWidgetGraphValsObj(v) {
  if (!v || typeof v !== 'object') return {};
  var out = {};
  for (var k in v) {
    if (Object.prototype.hasOwnProperty.call(v, k) && k !== 'g') {
      out[k] = v[k];
    }
  }
  return out;
}

PuiAggregator.prototype._buildBudgetedHome = function (orderedItems, haveMap) {
  var self = this;

  function makeItem(it, hit, stripG, omitS) {
    var obj = {
      mod: it.mod,
      wid: it.wid,
      title: it.title,
      target: it.target,
      icon: it.icon || 0
    };
    if (hit) {
      obj.hit = true;
      obj.hash = it.hash;
    } else if (!omitS) {
      if (it.hash) obj.hash = it.hash;
      if (it.s) obj.s = it.s;
    }
    obj.v = stripG ? stripWidgetGraphValsObj(it.v) : (it.v || {});
    return obj;
  }

  function tryPass(stripG, enforceBudget, limit) {
    var deck = [];
    var items = [];
    for (var i = 0; i < orderedItems.length; i++) {
      deck.push([orderedItems[i].mod, orderedItems[i].wid]);
    }
    var payload = { deck: deck, items: items };
    for (var j = 0; j < orderedItems.length; j++) {
      var it = orderedItems[j];
      var key = it.mod + '/' + it.wid;
      var hit = !!(haveMap[key] && it.hash && haveMap[key] === it.hash);
      var entry = makeItem(it, hit, stripG, false);
      if (enforceBudget) {
        items.push(entry);
        var rem = (orderedItems.length - 1 - j) * 110;
        if (!hit && JSON.stringify(payload).length + rem > limit) {
          items[items.length - 1] = makeItem(it, false, true, true);
        }
        if (JSON.stringify(payload).length > limit) {
          items.pop();
          break;
        }
      } else {
        items.push(entry);
      }
    }
    // Keep deck aligned if Pass 3 had to drop overflow items
    if (enforceBudget && items.length < deck.length) {
      payload.deck = deck.slice(0, items.length);
    }
    return payload;
  }

  // Pass 1: full schemas + sparklines <= 920 B
  var p1 = tryPass(false, false, HOME_SOFT_CAP);
  if (JSON.stringify(p1).length <= HOME_SOFT_CAP) return p1;

  // Pass 2: strip sparklines from cold-boot vals <= 948 B
  var p2 = tryPass(true, false, HOME_HARD_CAP);
  if (JSON.stringify(p2).length <= HOME_HARD_CAP) return p2;

  // Pass 3: hard-budgeted compact fallback (strictly < 948 B, always valid JSON)
  return tryPass(true, true, HOME_HARD_CAP - 1);
};

PuiAggregator.prototype._parseHaveWidgets = function (params) {
  var map = {};
  var perBoard = {};
  var have = (params && params.have && params.have.length) ? params.have : [];
  for (var i = 0; i < have.length; i++) {
    var tup = have[i];
    if (!tup || tup.length < 3) continue;
    var vmod = String(tup[0]);
    var wid = String(tup[1]);
    var h = Number(tup[2]) || 0;
    map[vmod + '/' + wid] = h;
    var pm = this.parseVirtualMod(vmod);
    if (!perBoard[pm.boardIdx]) perBoard[pm.boardIdx] = [];
    perBoard[pm.boardIdx].push([pm.localMod, wid, h]);
  }
  return { map: map, perBoard: perBoard };
};

PuiAggregator.prototype._fetchAllHomes = function (havePerBoard, cb, opts) {
  var self = this;
  var n = this.boards.length;
  if (n === 0) {
    cb([]);
    return;
  }
  opts = opts || {};
  var done = 0;
  var settled = false;
  var results = new Array(n);

  function clearGrace() {
    if (self._homeGraceTimer) {
      self._clearTimeout(self._homeGraceTimer);
      self._homeGraceTimer = null;
    }
  }

  function finishNow() {
    if (settled) return;
    settled = true;
    clearGrace();
    cb(results);
  }

  function onOne(idx, res) {
    results[idx] = res;
    done++;
    if (done === n) {
      if (!settled) {
        finishNow();
      } else if (res && opts.onLate) {
        opts.onLate(idx, res, results);
      }
      return;
    }
    if (!settled && res && opts.graceMs > 0 && !self._homeGraceTimer) {
      self._homeGraceTimer = self._setTimeout(function () {
        self._homeGraceTimer = null;
        if (!self.paused) finishNow();
      }, opts.graceMs);
    }
  }

  for (var i = 0; i < n; i++) {
    (function (idx) {
      var b = self.boards[idx];
      if (!b.canPollNow()) {
        onOne(idx, null);
        return;
      }
      var p = { stream: false };
      if (havePerBoard && havePerBoard[idx] && havePerBoard[idx].length) {
        p.have = havePerBoard[idx];
      }
      b.callOp('pui.home', p, function (err, res) {
        if (err || !res) {
          onOne(idx, null);
          return;
        }
        onOne(idx, res);
      });
    })(i);
  }
};

PuiAggregator.prototype._collectHomeItems = function (boardHomes) {
  var byKey = {};
  var autoDevices = [];
  var fallbackSys = null;

  for (var idx = 0; idx < boardHomes.length; idx++) {
    var res = boardHomes[idx];
    if (!res || !res.items) continue;
    for (var j = 0; j < res.items.length; j++) {
      var raw = res.items[j];
      if (!raw || !raw.mod || !raw.wid) continue;
      this._noteIcon(idx, raw.icon);
      var vmod = this.prefixMod(idx, raw.mod);
      var item = {
        boardIdx: idx,
        mod: vmod,
        wid: raw.wid,
        title: this._tagTitle(idx, raw.title || raw.wid),
        target: this.prefixPath(idx, raw.target || ('/' + raw.mod)),
        icon: raw.icon || 0,
        hash: raw.hash || 0,
        s: raw.s ? this.rewriteSchema(idx, raw.s) : null,
        v: raw.v ? cloneJson(raw.v) : {}
      };
      // Cache widget schema per board so subsequent hit:true polls still know schema if needed
      var skey = 'w:' + raw.mod + '/' + raw.wid;
      if (item.s) {
        this.boards[idx].schemaCache[skey] = { hash: item.hash, s: item.s };
      } else if (this.boards[idx].schemaCache[skey]) {
        item.s = this.boards[idx].schemaCache[skey].s;
        if (!item.hash) item.hash = this.boards[idx].schemaCache[skey].hash;
      }

      var key = vmod + '/' + raw.wid;
      byKey[key] = item;
      if (raw.mod === 'sys' && raw.wid === 'status') {
        if (!fallbackSys) fallbackSys = item;
      } else {
        autoDevices.push(item);
      }
    }
  }

  var ordered = [];
  if (this.customDeck && this.customDeck.length) {
    for (var d = 0; d < this.customDeck.length && ordered.length < 8; d++) {
      var tup = this.customDeck[d];
      if (!tup || tup.length < 2) continue;
      var k = tup[0] + '/' + tup[1];
      if (byKey[k]) ordered.push(byKey[k]);
    }
  }
  if (!ordered.length) {
    ordered = autoDevices.length ? autoDevices.slice(0, 8) : (fallbackSys ? [fallbackSys] : []);
  }
  return ordered;
};

PuiAggregator.prototype._pollHomeDiff = function () {
  var self = this;
  this._fetchAllHomes(null, function (boardHomes) {
    if (self.paused || self.viewMode !== 'home') return;
    var items = self._collectHomeItems(boardHomes);
    var newKeySeen = false;
    for (var i = 0; i < items.length; i++) {
      var it = items[i];
      var key = it.mod + '/' + it.wid;
      var vStr = JSON.stringify(it.v || {});
      if (!Object.prototype.hasOwnProperty.call(self._lastWidgetVals, key)) {
        newKeySeen = true;
      }
      if (self._lastWidgetVals[key] === vStr) continue;
      self._lastWidgetVals[key] = vStr;
      var patch = cloneJson(it.v || {});
      patch.w = [it.mod, it.wid];
      self._sendFrame(JSON.stringify({ evt: 'pui.patch', data: patch }));
    }
    if (newKeySeen) {
      self.treeRev++;
      self._sendFrame(JSON.stringify({ evt: 'pui.tree', data: { rev: self.treeRev } }));
    }
    self._scheduleHomePoll();
  });
};

// ---- Merged Root "/" (Flat <= 8, Grouped > 8) ----

PuiAggregator.prototype._handleOpenMergedRoot = function (reqId, haveHash, replyCb) {
  var self = this;
  var n = this.boards.length;
  var done = 0;
  var settled = false;
  var boardRows = new Array(n);
  this._clearRootGrace();

  function finish() {
    if (settled) return;
    settled = true;
    self._clearRootGrace();
    var totalRows = 0;
    var i, j;
    for (i = 0; i < n; i++) {
      if (boardRows[i] && boardRows[i].rows) totalRows += boardRows[i].rows.length;
    }

    var mergedRows = [];
    if (totalRows <= 8) {
      // Flat merged menu across all boards with board tag badges/prefixes
      var rid = 0;
      for (i = 0; i < n; i++) {
        var b = self.boards[i];
        var br = boardRows[i];
        if (!br || !br.rows) {
          mergedRows.push({
            id: rid++,
            title: b.name,
            sub: 'Offline',
            icon: 0,
            open: '/' + i,
            badge: b.tag || 'OFF',
            bc: 240
          });
          continue;
        }
        for (j = 0; j < br.rows.length; j++) {
          var row = cloneJson(br.rows[j]);
          row.id = rid++;
          self._noteIcon(i, row.icon);
          self._noteIcon(i, row.ih);
          if (row.open) {
            row.open = self.prefixPath(i, row.open);
          } else if (row.to) {
            row.to = self.prefixPath(i, row.to);
          } else {
            row.open = self.prefixPath(i, '/sys');
          }
          if (row.lo) row.lo = self._rewriteNavTarget(i, row.lo);
          if (row.lopen) row.lopen = self._rewriteNavTarget(i, row.lopen);
          if (b.tag) {
            if (!row.badge) {
              row.badge = b.tag;
              row.bc = row.bc || 207;
            } else if (row.sub) {
              row.sub = (b.tag + ' ' + row.sub).slice(0, 24);
            } else {
              row.sub = b.tag;
            }
          }
          mergedRows.push(row);
        }
      }
    } else {
      // Grouped menu: 1 row per board -> opens /<idx>
      for (i = 0; i < n; i++) {
        var gb = self.boards[i];
        var gbr = boardRows[i];
        var cnt = (gbr && gbr.rows) ? gbr.rows.length : 0;
        mergedRows.push({
          id: i,
          title: gb.name,
          sub: gbr ? (cnt + ' items') : 'Offline',
          icon: 0,
          open: '/' + i,
          badge: gbr ? (gb.tag || ('B' + i)) : 'OFF',
          bc: gbr ? 204 : 240
        });
      }
    }

    var schema = {
      kind: 'menu',
      title: 'BTGW Root',
      icon_mode: 'left',
      rows: mergedRows
    };
    var hash = fnv1a(JSON.stringify(schema));
    if (haveHash && haveHash === hash) {
      replyCb({ id: reqId, ok: true, result: { hit: true, path: '/', hash: hash, v: {} } });
    } else {
      replyCb({ id: reqId, ok: true, result: { hit: false, path: '/', hash: hash, s: schema, v: {} } });
    }
  }

  function onRootOne(idx, menu) {
    boardRows[idx] = menu;
    done++;
    if (done === n) {
      if (!settled) finish();
      return;
    }
    if (!settled && menu && !self._rootGraceTimer) {
      self._rootGraceTimer = self._setTimeout(function () {
        self._rootGraceTimer = null;
        if (!self.paused) finish();
      }, MULTI_GRACE_MS);
    }
  }

  for (var i = 0; i < n; i++) {
    (function (idx) {
      var b = self.boards[idx];
      if (!b.canPollNow()) {
        onRootOne(idx, b.online ? b.rootMenu : null);
        return;
      }
      b.callOp('pui.open', { path: '/', have: b.rootHash || 0, stream: false }, function (err, res) {
        if (!err && res) {
          if (res.s && res.s.rows) {
            b.rootHash = res.hash || 0;
            b.rootMenu = res.s;
          }
          onRootOne(idx, b.rootMenu);
        } else {
          onRootOne(idx, null);
        }
      });
    })(i);
  }
};

// ---- Cross-Board pui.icons Router & RAM Cache ----

PuiAggregator.prototype._handleIcons = function (reqId, hashes, replyCb) {
  var self = this;
  hashes = (hashes && hashes.length) ? hashes : [];
  var found = [];
  var missingByBoard = {};
  var unknownHashes = [];
  var i;

  for (i = 0; i < hashes.length; i++) {
    var h = Number(hashes[i]);
    if (!h) continue;
    if (this._iconCache[h]) {
      found.push(this._iconCache[h]);
    } else if (this._iconOwner[h] !== undefined && this.boards[this._iconOwner[h]]) {
      var bi = this._iconOwner[h];
      if (!missingByBoard[bi]) missingByBoard[bi] = [];
      missingByBoard[bi].push(h);
    } else {
      unknownHashes.push(h);
    }
  }

  if (unknownHashes.length) {
    for (i = 0; i < this.boards.length; i++) {
      if (!missingByBoard[i]) missingByBoard[i] = [];
      for (var u = 0; u < unknownHashes.length; u++) {
        missingByBoard[i].push(unknownHashes[u]);
      }
    }
  }

  var boardKeys = [];
  for (var k in missingByBoard) {
    if (Object.prototype.hasOwnProperty.call(missingByBoard, k) && missingByBoard[k].length) {
      boardKeys.push(parseInt(k, 10));
    }
  }

  if (!boardKeys.length) {
    replyCb({ id: reqId, ok: true, result: { icons: found } });
    return;
  }

  var pending = boardKeys.length;
  var seen = {};
  for (i = 0; i < found.length; i++) seen[found[i].h] = true;

  for (i = 0; i < boardKeys.length; i++) {
    (function (idx, reqHashes) {
      self.boards[idx].callOp('pui.icons', { hashes: reqHashes }, function (err, res) {
        if (!err && res && res.icons && res.icons.length) {
          for (var j = 0; j < res.icons.length; j++) {
            var ic = res.icons[j];
            if (ic && ic.h) {
              self._iconCache[ic.h] = ic;
              self._iconOwner[ic.h] = idx;
              if (!seen[ic.h]) {
                seen[ic.h] = true;
                found.push(ic);
              }
            }
          }
        }
        pending--;
        if (pending === 0) {
          replyCb({ id: reqId, ok: true, result: { icons: found } });
        }
      });
    })(boardKeys[i], missingByBoard[boardKeys[i]]);
  }
};

// ---- Main Watch JSON-RPC Dispatcher ----

PuiAggregator.prototype.handleWatchRpc = function (req, replyCb) {
  var self = this;
  var id = req.id || 0;
  var op = req.op || '';
  var params = req.params || {};
  replyCb = replyCb || function (obj) { self._sendFrame(JSON.stringify(obj)); };

  if (op === 'sys.sub') {
    replyCb({ id: id, ok: true, result: { proto: 2, pui: true, boards: this.boards.length } });
    return;
  }
  if (op === 'sys.ping') {
    replyCb({ id: id, ok: true, result: { rev: this.treeRev, boards: this.boards.length } });
    return;
  }
  if (!this.boards.length) {
    replyCb({ id: id, ok: false, error: { code: 'no_boards' } });
    return;
  }

  if (op === 'pui.home') {
    this.unfocusAll(true);
    this._stopHomePoll();
    this.viewMode = 'home';
    var parsedHave = this._parseHaveWidgets(params);
    // If every board is currently in backoff, reset backoffs so an explicit pui.home probes fresh
    var anyReady = false;
    for (var bi0 = 0; bi0 < this.boards.length; bi0++) {
      if (this.boards[bi0].canPollNow()) { anyReady = true; break; }
    }
    if (!anyReady) {
      for (var bi1 = 0; bi1 < this.boards.length; bi1++) this.boards[bi1].resetBackoff();
    }

    if (!this.isMulti()) {
      // Single-board pass-through over stateless HTTP POST /api/op (stream: false)
      var sp = cloneJson(params);
      sp.stream = false;
      this.boards[0].callOp('pui.home', sp, function (err, res, raw) {
        if (err || !res) {
          self._lastWidgetVals = {};
          replyCb(self._errorReply(id, raw, 'offline'));
          self._scheduleHomePoll();
          return;
        }
        if (res.items) {
          self._lastWidgetVals = {};
          for (var i = 0; i < res.items.length; i++) {
            var it = res.items[i];
            self._noteIcon(0, it.icon);
            self._lastWidgetVals[it.mod + '/' + it.wid] = JSON.stringify(it.v || {});
          }
        }
        replyCb({ id: id, ok: true, result: res });
        self._scheduleHomePoll();
      });
      return;
    }

    this._fetchAllHomes(parsedHave.perBoard, function (boardHomes) {
      var anyOk = false;
      for (var bi = 0; bi < boardHomes.length; bi++) {
        if (boardHomes[bi]) { anyOk = true; break; }
      }
      if (!anyOk) {
        self._lastWidgetVals = {};
        replyCb(self._errorReply(id, null, 'offline'));
        self._scheduleHomePoll();
        return;
      }
      var ordered = self._collectHomeItems(boardHomes);
      self._lastWidgetVals = {};
      for (var i = 0; i < ordered.length; i++) {
        self._lastWidgetVals[ordered[i].mod + '/' + ordered[i].wid] = JSON.stringify(ordered[i].v || {});
      }
      var result = self._buildBudgetedHome(ordered, parsedHave.map);
      replyCb({ id: id, ok: true, result: result });
      self._scheduleHomePoll();
    }, {
      graceMs: MULTI_GRACE_MS,
      onLate: function () {
        if (self.paused || self.viewMode !== 'home') return;
        self.treeRev++;
        self._sendFrame(JSON.stringify({ evt: 'pui.tree', data: { rev: self.treeRev } }));
      }
    });
    return;
  }

  if (op === 'pui.home_set') {
    var deck = (params && params.deck && params.deck.length !== undefined) ? params.deck : [];
    this._saveDeck(deck);
    if (!this.isMulti()) {
      this.boards[0].callOp('pui.home_set', params, function (err, res) {
        replyCb({ id: id, ok: true, result: res || { ok: true, deck: deck } });
      });
    } else {
      this.treeRev++;
      replyCb({ id: id, ok: true, result: { ok: true, deck: deck } });
    }
    return;
  }

  if (op === 'pui.widgets') {
    var n = this.boards.length;
    var done = 0;
    var merged = [];
    for (var wi = 0; wi < n; wi++) {
      (function (idx) {
        self.boards[idx].callOp('pui.widgets', {}, function (err, res) {
          if (!err && res && res.widgets) {
            for (var j = 0; j < res.widgets.length; j++) {
              var w = cloneJson(res.widgets[j]);
              self._noteIcon(idx, w.icon);
              w.mod = self.prefixMod(idx, w.mod);
              w.title = self._tagTitle(idx, w.title || w.wid);
              w.target = self.prefixPath(idx, w.target || ('/' + res.widgets[j].mod));
              merged.push(w);
            }
          }
          done++;
          if (done === n) {
            replyCb({ id: id, ok: true, result: { widgets: merged } });
          }
        });
      })(wi);
    }
    return;
  }

  if (op === 'pui.icons') {
    this._handleIcons(id, params.hashes || [], replyCb);
    return;
  }

  if (op === 'pui.close') {
    this._stopHomePoll();
    this.unfocusAll(true);
    this.viewMode = 'none';
    replyCb({ id: id, ok: true, result: { closed: true } });
    return;
  }

  if (op === 'pui.open') {
    var vpath = params.path || '/';
    var parsed = this.parseVirtualPath(vpath);
    this._stopHomePoll();

    if (parsed.isRoot && this.isMulti()) {
      this.unfocusAll(true);
      this.viewMode = 'static_menu';
      this._handleOpenMergedRoot(id, Number(params.have) || 0, replyCb);
      return;
    }

    var bidx = parsed.boardIdx;
    if (bidx < 0 || bidx >= this.boards.length) {
      replyCb({ id: id, ok: false, error: { code: 'not_found' } });
      return;
    }

    var board = this.boards[bidx];
    var localParams = cloneJson(params);
    localParams.path = parsed.localPath;

    if (parsed.isBoardMenu || isStaticMenuPath(parsed.localPath)) {
      // Static menu -> 0 B/s polling, zero persistent WebSocket
      this.unfocusAll(true);
      this.viewMode = 'static_menu';
      localParams.stream = false;
      board.callOp('pui.open', localParams, function (err, res, raw) {
        if (err || !res) {
          replyCb(self._errorReply(id, raw, 'offline'));
          return;
        }
        var rewritten = self.rewriteOpenResult(bidx, res);
        if (parsed.isBoardMenu) {
          rewritten.path = '/' + bidx;
          if (rewritten.s && board.name) rewritten.s.title = board.name;
        }
        replyCb({ id: id, ok: true, result: rewritten });
      });
      return;
    }

    // Live device / graph / detail screen -> switch focused WebSocket ONLY to this board!
    if (this.focusedBoardIdx !== bidx) {
      this.unfocusAll(true);
    }
    this.viewMode = 'live';
    this.focusedBoardIdx = bidx;
    this.focusedVirtualPath = vpath;
    localParams.stream = true;
    localParams.ttl_s = 60;

    board.focus(parsed.localPath, this.currentGraphRateMs(), function (evtMsg) {
      if (self.paused || self.focusedBoardIdx !== bidx) return;
      var outEvt = cloneJson(evtMsg);
      if (outEvt.evt === 'pui.patch' && outEvt.data) {
        outEvt.data = self.rewritePatch(bidx, outEvt.data);
      } else if (outEvt.evt === 'pui.replace' && outEvt.data) {
        outEvt.data = self.rewriteOpenResult(bidx, outEvt.data);
      } else if (outEvt.evt === 'pui.modal' && outEvt.data) {
        outEvt.data = self.rewriteModal(bidx, outEvt.data);
      } else if (outEvt.evt === 'pui.tree') {
        board.rootHash = 0;
        board.rootMenu = null;
        if (self.isMulti()) {
          self.treeRev++;
          outEvt.data = { rev: self.treeRev };
        }
      }
      self._sendFrame(JSON.stringify(outEvt));
    });

    board.sendWsOp('pui.open', localParams, function (err, res, raw) {
      if (err || !res) {
        replyCb(self._errorReply(id, raw, 'offline'));
        return;
      }
      if (res.hash) {
        board.schemaCache[parsed.localPath] = { hash: res.hash, s: res.s || null };
      }
      var rewritten = self.rewriteOpenResult(bidx, res);
      replyCb({ id: id, ok: true, result: rewritten });
    });
    return;
  }

  if (op === 'pui.act') {
    var ap = this.parseVirtualPath(params.path || '/sys');
    if (this.isMulti() && !ap.isRoot && (ap.boardIdx < 0 || ap.boardIdx >= this.boards.length)) {
      replyCb(self._errorReply(id, null, 'not_found'));
      return;
    }
    var abidx = (ap.boardIdx >= 0 && ap.boardIdx < this.boards.length) ? ap.boardIdx : 0;
    var actParams = cloneJson(params);
    actParams.path = ap.localPath;
    if (actParams.gpath) {
      var agp = this.parseVirtualPath(actParams.gpath);
      actParams.gpath = agp.localPath;
    }
    var actBoard = this.boards[abidx];
    actBoard.sendWsOp('pui.act', actParams, function (err, res, raw) {
      if (err || !res) {
        replyCb(self._errorReply(id, raw, 'offline'));
        return;
      }
      replyCb({ id: id, ok: true, result: self.rewriteActResult(abidx, res) });
    });
    return;
  }

  // Generic pass-through (e.g. graph.*, usb_meter.*, anker.*) routed by path/mod/board or focused board
  var targetIdx = (this.focusedBoardIdx >= 0 && this.focusedBoardIdx < this.boards.length)
      ? this.focusedBoardIdx : 0;
  var fwdParams = cloneJson(params);
  if (this.isMulti()) {
    if (typeof fwdParams.board === 'number') {
      if (fwdParams.board < 0 || fwdParams.board >= this.boards.length) {
        replyCb(self._errorReply(id, null, 'not_found'));
        return;
      }
      targetIdx = fwdParams.board;
    } else if (typeof fwdParams.path === 'string' && /^\/\d+(\/|$)/.test(fwdParams.path)) {
      var gp = this.parseVirtualPath(fwdParams.path);
      if (gp.boardIdx < 0 || gp.boardIdx >= this.boards.length) {
        replyCb(self._errorReply(id, null, 'not_found'));
        return;
      }
      targetIdx = gp.boardIdx;
      fwdParams.path = gp.localPath;
    } else if (typeof fwdParams.mod === 'string' && /^\d+:/.test(fwdParams.mod)) {
      var gm = this.parseVirtualMod(fwdParams.mod);
      if (gm.boardIdx < 0 || gm.boardIdx >= this.boards.length) {
        replyCb(self._errorReply(id, null, 'not_found'));
        return;
      }
      targetIdx = gm.boardIdx;
      fwdParams.mod = gm.localMod;
    }
  }
  this.boards[targetIdx].sendWsOp(op, fwdParams, function (err, res, raw) {
    if (err || !res) {
      replyCb(self._errorReply(id, raw, 'offline'));
      return;
    }
    replyCb({ id: id, ok: true, result: res });
  });
};

module.exports = {
  PuiAggregator: PuiAggregator,
  POWER_PROFILES: POWER_PROFILES,
  fnv1a: fnv1a,
  isStaticMenuPath: isStaticMenuPath
};
