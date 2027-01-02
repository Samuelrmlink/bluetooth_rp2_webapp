// Per-Board Hybrid Transport Client for BTGW WireGuard VPN PKJS Relay (Pure ES5).
//
// Transport strategy:
//   - Stateless HTTP POST /api/op (XMLHttpRequest, 4 s timeout) for Home Deck,
//     Root "/", icons, and background boards -> zero persistent HTTP_CONNS usage,
//     survives WireGuard IP roaming seamlessly.
//   - Single on-demand focused WebSocket /ws ONLY while the watch actively views
//     a live screen/graph on this board; torn down with explicit pui.close
//     immediately on unfocus, board switch, idle close, or pause.
//   - Watch Pipe v2 subscription profile: core: [] + explicit pebble_ui topics +
//     burst: 4 (zero sys/pex_meta/raw-telemetry flood).
//   - Offline backoff ladder: 2 s -> 5 s -> 15 s -> 30 s.

var BACKOFF_LADDER = [2000, 5000, 15000, 30000];
var HTTP_TIMEOUT_MS = 4000;
var WATCH_PUI_TOPICS = [
  'pui.patch', 'pui.tree', 'pui.replace', 'pui.modal', 'pui.toast', 'pui.vibe'
];

function normalizeHostInfo(raw) {
  var s = String(raw || '').replace(/^\s+|\s+$/g, '');
  var secure = false;
  if (/^wss:\/\//i.test(s) || /^https:\/\//i.test(s)) {
    secure = true;
    s = s.replace(/^(wss|https):\/\//i, '');
  } else if (/^ws:\/\//i.test(s) || /^http:\/\//i.test(s)) {
    s = s.replace(/^(ws|http):\/\//i, '');
  }
  var sl = s.indexOf('/');
  if (sl >= 0) s = s.slice(0, sl);
  return { host: s, secure: secure };
}

function BoardClient(opts) {
  opts = opts || {};
  var info = normalizeHostInfo(opts.host || opts.wsUrl || '10.255.255.32');
  this.id = opts.id || 'b0';
  this.name = opts.name || info.host;
  this.tag = String(opts.tag || 'B0').toUpperCase().slice(0, 4);
  this.host = info.host;
  this.secure = info.secure;
  this.enabled = (opts.enabled !== false);

  this._XHR = opts.XMLHttpRequest || (typeof XMLHttpRequest !== 'undefined' ? XMLHttpRequest : null);
  this._WS = opts.WebSocket || (typeof WebSocket !== 'undefined' ? WebSocket : null);
  this._setTimeout = opts.setTimeout || function (fn, ms) { return setTimeout(fn, ms); };
  this._clearTimeout = opts.clearTimeout || function (id) { return clearTimeout(id); };
  this._now = opts.now || function () { return Date.now(); };

  this._nextId = 1;
  this._paused = false;

  // Health & offline backoff
  this.online = true;
  this.failCount = 0;
  this.backoffMs = 0;
  this.nextRetryAt = 0;

  // Active HTTP XHR handles & timers
  this._xhrs = [];

  // Focused on-demand WebSocket state
  this.focused = false;
  this.focusPath = '';
  this.minIntervalMs = 1500;
  this._ws = null;
  this._wsOpen = false;
  this._wsReconnTimer = null;
  this._wsPending = {};
  this._onEvent = null;
  this._onFocusState = null;

  // Per-board schema & icon caches
  this.schemaCache = {};
  this.iconCache = {};
  this.rootHash = 0;
  this.rootMenu = null;
}

BoardClient.prototype.httpOpUrl = function () {
  return (this.secure ? 'https://' : 'http://') + this.host + '/api/op';
};

BoardClient.prototype.wsUrl = function () {
  return (this.secure ? 'wss://' : 'ws://') + this.host + '/ws';
};

BoardClient.prototype._allocId = function () {
  var id = this._nextId++;
  if (this._nextId > 0x3FFFFFFF) this._nextId = 1;
  return id;
};

BoardClient.prototype._markOk = function () {
  this.online = true;
  this.failCount = 0;
  this.backoffMs = 0;
  this.nextRetryAt = 0;
};

BoardClient.prototype._markFail = function () {
  this.online = false;
  var idx = this.failCount;
  if (idx >= BACKOFF_LADDER.length) idx = BACKOFF_LADDER.length - 1;
  this.backoffMs = BACKOFF_LADDER[idx];
  this.failCount++;
  this.nextRetryAt = this._now() + this.backoffMs;
  return this.backoffMs;
};

BoardClient.prototype.resetBackoff = function () {
  this.failCount = 0;
  this.backoffMs = 0;
  this.nextRetryAt = 0;
};

BoardClient.prototype.canPollNow = function () {
  if (!this.enabled || this._paused) return false;
  if (this.online) return true;
  return this._now() >= this.nextRetryAt;
};

BoardClient.prototype._removeXhr = function (entry) {
  for (var i = 0; i < this._xhrs.length; i++) {
    if (this._xhrs[i] === entry) {
      this._xhrs.splice(i, 1);
      break;
    }
  }
};

// Stateless HTTP POST /api/op via XMLHttpRequest (4 s timeout)
BoardClient.prototype.callOp = function (op, params, cb) {
  var self = this;
  cb = cb || function () {};
  if (this._paused) {
    cb(new Error('paused'));
    return;
  }
  if (!this._XHR) {
    this._markFail();
    cb(new Error('no_xhr'));
    return;
  }

  var xhr = new this._XHR();
  var finished = false;
  var entry = { xhr: xhr, timer: null };
  this._xhrs.push(entry);

  function finish(err, res, raw) {
    if (finished) return;
    finished = true;
    if (entry.timer) {
      self._clearTimeout(entry.timer);
      entry.timer = null;
    }
    self._removeXhr(entry);
    if (err) {
      self._markFail();
      cb(err);
    } else {
      self._markOk();
      cb(null, res, raw);
    }
  }

  entry.timer = this._setTimeout(function () {
    try { xhr.abort(); } catch (e) {}
    finish(new Error('timeout'));
  }, HTTP_TIMEOUT_MS);

  try {
    xhr.open('POST', this.httpOpUrl(), true);
    if (xhr.setRequestHeader) xhr.setRequestHeader('Content-Type', 'application/json');
    xhr.timeout = HTTP_TIMEOUT_MS;
  } catch (e) {
    finish(e);
    return;
  }

  xhr.onreadystatechange = function () {
    if (xhr.readyState !== 4 || finished) return;
    if (xhr.status >= 200 && xhr.status < 300) {
      var parsed = null;
      try { parsed = JSON.parse(xhr.responseText || '{}'); } catch (e) {
        finish(new Error('bad_json'));
        return;
      }
      if (parsed && parsed.ok === false) {
        var code = (parsed.error && parsed.error.code) ? parsed.error.code : 'rpc_error';
        // Board responded cleanly with a protocol error -> board IS online!
        if (entry.timer) { self._clearTimeout(entry.timer); entry.timer = null; }
        self._removeXhr(entry);
        finished = true;
        self._markOk();
        cb(null, null, parsed, code);
        return;
      }
      finish(null, parsed ? parsed.result : null, parsed);
    } else {
      finish(new Error('http_' + (xhr.status || 0)));
    }
  };
  xhr.onerror = function () {
    finish(new Error('net_err'));
  };
  xhr.ontimeout = function () {
    finish(new Error('timeout'));
  };

  var body = JSON.stringify({ id: this._allocId(), op: op, params: params || {} });
  try {
    xhr.send(body);
  } catch (e) {
    finish(e);
  }
};

// ---- Focused On-Demand WebSocket /ws ----

BoardClient.prototype._sendSubFrame = function () {
  if (!this._ws || !this._wsOpen) return;
  var frame = JSON.stringify({
    id: this._allocId(),
    op: 'sys.sub',
    params: {
      mode: 'replace',
      core: [],
      pex: { pebble_ui: WATCH_PUI_TOPICS },
      min_interval_ms: this.minIntervalMs,
      burst: 4
    }
  });
  try { this._ws.send(frame); } catch (e) {}
};

BoardClient.prototype._rejectWsPending = function (err) {
  var p = this._wsPending;
  this._wsPending = {};
  for (var k in p) {
    if (Object.prototype.hasOwnProperty.call(p, k)) {
      if (p[k].timer) this._clearTimeout(p[k].timer);
      try { p[k].cb(err); } catch (e) {}
    }
  }
};

BoardClient.prototype._openWs = function () {
  var self = this;
  if (this._paused || !this.focused || !this._WS) return;
  if (this._ws) return;
  if (this._wsReconnTimer) {
    this._clearTimeout(this._wsReconnTimer);
    this._wsReconnTimer = null;
  }

  var ws = null;
  try {
    ws = new this._WS(this.wsUrl());
  } catch (e) {
    this._scheduleWsReconnect();
    return;
  }
  this._ws = ws;
  this._wsOpen = false;

  ws.onopen = function () {
    if (self._ws !== ws) return;
    self._wsOpen = true;
    self._markOk();
    self._sendSubFrame();
    if (self.focusPath) {
      // Arm focus lease on the focused board without re-sending schema if cached
      var openP = { path: self.focusPath, stream: true, ttl_s: 60 };
      if (self.schemaCache[self.focusPath] && self.schemaCache[self.focusPath].hash) {
        openP.have = self.schemaCache[self.focusPath].hash;
      }
      try {
        ws.send(JSON.stringify({ id: self._allocId(), op: 'pui.open', params: openP }));
      } catch (e) {}
    }
    if (self._onFocusState) self._onFocusState('open');
  };

  ws.onmessage = function (ev) {
    if (self._ws !== ws) return;
    var txt = (typeof ev.data === 'string') ? ev.data : '';
    if (!txt) return;
    var msg = null;
    try { msg = JSON.parse(txt); } catch (e) { return; }
    if (msg && typeof msg.id === 'number' && self._wsPending[msg.id]) {
      var item = self._wsPending[msg.id];
      delete self._wsPending[msg.id];
      if (item.timer) self._clearTimeout(item.timer);
      if (msg.ok === false) {
        item.cb(null, null, msg, (msg.error && msg.error.code) || 'rpc_error');
      } else {
        item.cb(null, msg.result, msg);
      }
      return;
    }
    if (msg && msg.evt && self._onEvent) {
      self._onEvent(msg);
    }
  };

  ws.onerror = function () {
    // onclose handles teardown & backoff
  };

  ws.onclose = function () {
    if (self._ws !== ws) return;
    self._ws = null;
    self._wsOpen = false;
    self._rejectWsPending(new Error('ws_closed'));
    if (self._onFocusState) self._onFocusState('closed');
    if (self.focused && !self._paused) {
      self._scheduleWsReconnect();
    }
  };
};

BoardClient.prototype._scheduleWsReconnect = function () {
  var self = this;
  if (this._wsReconnTimer || !this.focused || this._paused) return;
  var delay = this._markFail();
  this._wsReconnTimer = this._setTimeout(function () {
    self._wsReconnTimer = null;
    if (self.focused && !self._paused) self._openWs();
  }, delay);
};

BoardClient.prototype.focus = function (path, minIntervalMs, onEvent, onFocusState) {
  var changedRate = (typeof minIntervalMs === 'number' && minIntervalMs !== this.minIntervalMs);
  if (typeof minIntervalMs === 'number') this.minIntervalMs = minIntervalMs;
  this.focused = true;
  this.focusPath = path || '';
  this._onEvent = onEvent || this._onEvent;
  this._onFocusState = onFocusState || this._onFocusState;
  if (this._paused) return;
  if (!this._ws) {
    this._openWs();
  } else if (this._wsOpen && changedRate) {
    this._sendSubFrame();
  }
};

BoardClient.prototype.setRate = function (minIntervalMs) {
  if (typeof minIntervalMs !== 'number') return;
  this.minIntervalMs = minIntervalMs;
  if (this._ws && this._wsOpen) {
    this._sendSubFrame();
  }
};

BoardClient.prototype.sendWsOp = function (op, params, cb) {
  var self = this;
  cb = cb || function () {};
  if (this._ws && this._wsOpen) {
    var id = this._allocId();
    var timer = this._setTimeout(function () {
      if (self._wsPending[id]) {
        delete self._wsPending[id];
        cb(new Error('timeout'));
      }
    }, HTTP_TIMEOUT_MS);
    this._wsPending[id] = { cb: cb, timer: timer };
    try {
      this._ws.send(JSON.stringify({ id: id, op: op, params: params || {} }));
      return;
    } catch (e) {
      delete this._wsPending[id];
      this._clearTimeout(timer);
    }
  }
  this.callOp(op, params, cb);
};

BoardClient.prototype.unfocus = function (sendClose) {
  var wasFocused = this.focused;
  this.focused = false;
  this.focusPath = '';
  if (this._wsReconnTimer) {
    this._clearTimeout(this._wsReconnTimer);
    this._wsReconnTimer = null;
  }
  var ws = this._ws;
  var wasOpen = this._wsOpen;
  if (ws && wasOpen && sendClose !== false) {
    try {
      ws.send(JSON.stringify({ id: this._allocId(), op: 'pui.close', params: {} }));
    } catch (e) {}
  } else if (wasFocused && !wasOpen && sendClose !== false && !this._paused && this._XHR) {
    this.callOp('pui.close', {}, function () {});
  }
  if (ws) {
    this._ws = null;
    this._wsOpen = false;
    try {
      ws.onopen = ws.onmessage = ws.onerror = ws.onclose = null;
      ws.close();
    } catch (e) {}
  }
  this._rejectWsPending(new Error('unfocused'));
};

BoardClient.prototype.pause = function () {
  this._paused = true;
  this.unfocus(true);
  var active = this._xhrs.slice(0);
  this._xhrs = [];
  for (var i = 0; i < active.length; i++) {
    if (active[i].timer) this._clearTimeout(active[i].timer);
    try { active[i].xhr.abort(); } catch (e) {}
  }
};

BoardClient.prototype.resume = function () {
  this._paused = false;
};

BoardClient.prototype.isWsActive = function () {
  return !!(this._ws);
};

BoardClient.prototype.hasTimers = function () {
  return !!(this._wsReconnTimer || this._xhrs.length);
};

module.exports = {
  BoardClient: BoardClient,
  normalizeHostInfo: normalizeHostInfo,
  BACKOFF_LADDER: BACKOFF_LADDER,
  WATCH_PUI_TOPICS: WATCH_PUI_TOPICS
};
