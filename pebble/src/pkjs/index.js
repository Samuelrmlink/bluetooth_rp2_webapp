// Multi-Board WireGuard VPN PebbleKit JS (PKJS) Relay for BTGW PUI v1 (Pure ES5).
//
// Strict Transport Coexistence & Low-Power Lifecycle:
//   - Starts in STANDBY (0 sockets, 0 timers) until PUI_CTL: "resume" arrives
//     from the watch (with a 1.5 s legacy grace timer if neither pause/resume arrives).
//   - Tears down ALL WebSockets, XHRs, and timers on PUI_CTL: "pause", "bye",
//     or 3 consecutive AppMessage NACKs.
//   - Switches poll & WS rates on PUI_CTL: "idle" (10-15 s) and "wake" (active).
//   - Deduplicates identical outbound pui.patch frames (lastSent) and coalesces
//     in-flight graph-append base64 samples in watchQueue so bursts never stall.
//   - Locally absorbs routine /sys id: 99 diagnostic pings when error counts == 0.

var settingsPage = require('./settings');
var bcMod = require('./board_client');
var aggMod = require('./aggregator');

var DEFAULT_HOST = '10.255.255.32';
var CFG_STORAGE_KEY = 'btgw-pui-cfg';
var LEGACY_GRACE_MS = 1500;
var MAX_WATCH_FRAME_BYTES = 980;
var B64_CHARS = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

function b64DecodeBytes(str) {
  var s = String(str || '').replace(/[^A-Za-z0-9+/=]/g, '');
  var out = [];
  for (var i = 0; i < s.length; i += 4) {
    var c0 = B64_CHARS.indexOf(s.charAt(i));
    var c1 = B64_CHARS.indexOf(s.charAt(i + 1));
    var ch2 = s.charAt(i + 2);
    var ch3 = s.charAt(i + 3);
    var c2 = (ch2 && ch2 !== '=') ? B64_CHARS.indexOf(ch2) : -1;
    var c3 = (ch3 && ch3 !== '=') ? B64_CHARS.indexOf(ch3) : -1;
    if (c0 < 0 || c1 < 0) break;
    out.push(((c0 << 2) | (c1 >> 4)) & 0xFF);
    if (c2 >= 0) out.push((((c1 & 15) << 4) | (c2 >> 2)) & 0xFF);
    if (c3 >= 0) out.push((((c2 & 3) << 6) | c3) & 0xFF);
  }
  return out;
}

function b64EncodeBytes(bytes) {
  var out = '';
  for (var i = 0; i < bytes.length; i += 3) {
    var b0 = bytes[i] & 0xFF;
    var has1 = (i + 1 < bytes.length);
    var has2 = (i + 2 < bytes.length);
    var b1 = has1 ? (bytes[i + 1] & 0xFF) : 0;
    var b2 = has2 ? (bytes[i + 2] & 0xFF) : 0;
    var v = (b0 << 16) | (b1 << 8) | b2;
    out += B64_CHARS.charAt((v >> 18) & 63);
    out += B64_CHARS.charAt((v >> 12) & 63);
    out += has1 ? B64_CHARS.charAt((v >> 6) & 63) : '=';
    out += has2 ? B64_CHARS.charAt(v & 63) : '=';
  }
  return out;
}

function normalizeConfig(raw) {
  var c = raw || {};
  var boards = [];
  var seenIds = {};
  if (c.boards && c.boards.length) {
    for (var i = 0; i < c.boards.length; i++) {
      var b = c.boards[i];
      if (!b || !b.host) continue;
      var info = bcMod.normalizeHostInfo(b.host);
      if (!info.host) continue;
      var bid = String(b.id || ('b' + i));
      if (seenIds[bid]) bid = 'b' + i + '_' + boards.length;
      seenIds[bid] = true;
      boards.push({
        id: bid,
        name: String(b.name || info.host).slice(0, 24),
        tag: String(b.tag || ('B' + boards.length)).toUpperCase().slice(0, 4),
        host: (info.secure ? 'https://' : '') + info.host,
        enabled: b.enabled !== false
      });
    }
  } else if (c.wsUrl || c.host) {
    // Migrate legacy single-board config
    var legacy = bcMod.normalizeHostInfo(c.wsUrl || c.host);
    boards.push({
      id: 'b0',
      name: 'BTGW',
      tag: 'GW',
      host: (legacy.secure ? 'https://' : '') + (legacy.host || DEFAULT_HOST),
      enabled: true
    });
  }
  if (!boards.length) {
    boards.push({ id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: DEFAULT_HOST, enabled: true });
  }
  var mode = (c.mode === 'ble' || c.mode === 'pkjs' || c.mode === 'auto') ? c.mode : 'auto';
  var power = (c.power === 'eco' || c.power === 'live' || c.power === 'balanced') ? c.power : 'balanced';
  return { boards: boards, mode: mode, power: power };
}

function patchTargetKey(data) {
  if (!data || typeof data !== 'object') return null;
  if (data.p) return 'p:' + data.p;
  if (data.w && data.w.length >= 2) return 'w:' + data.w[0] + '/' + data.w[1];
  return null;
}

function hasGraphAppendOps(data) {
  if (!data || !data.g || !data.g.length) return false;
  for (var i = 0; i < data.g.length; i++) {
    var op = data.g[i];
    if (op && op.length === 3 && typeof op[2] === 'string') return true;
  }
  return false;
}

// Merge nextData into prevData when both are graph-append patches for the same target.
function tryCoalesceGraphPatch(prevData, nextData) {
  if (!prevData || !nextData) return null;
  if (!hasGraphAppendOps(prevData) || !hasGraphAppendOps(nextData)) return null;
  // Never coalesce replace ops (length >= 4 with flag 1)
  var i;
  for (i = 0; i < prevData.g.length; i++) {
    if (prevData.g[i].length >= 4 && prevData.g[i][3]) return null;
  }
  for (i = 0; i < nextData.g.length; i++) {
    if (nextData.g[i].length >= 4 && nextData.g[i][3]) return null;
  }

  var merged = JSON.parse(JSON.stringify(prevData));
  // Overwrite scalar / text / bar fields with newest values
  for (var k in nextData) {
    if (Object.prototype.hasOwnProperty.call(nextData, k) && k !== 'g') {
      merged[k] = nextData[k];
    }
  }
  // Concatenate base64 samples per (elemId, seriesIdx)
  for (i = 0; i < nextData.g.length; i++) {
    var nop = nextData.g[i];
    var matched = false;
    for (var j = 0; j < merged.g.length; j++) {
      var pop = merged.g[j];
      if (pop[0] === nop[0] && pop[1] === nop[1]) {
        var combined = b64DecodeBytes(pop[2]).concat(b64DecodeBytes(nop[2]));
        pop[2] = b64EncodeBytes(combined);
        matched = true;
        break;
      }
    }
    if (!matched) {
      merged.g.push(nop.slice(0));
    }
  }
  return merged;
}

// Check if an incoming watch RPC is a routine zero-error /sys diag ping (id: 99)
function isRoutineZeroErrorDiag(req) {
  if (!req || req.op !== 'pui.act' || !req.params) return false;
  var p = req.params;
  var path = String(p.path || '');
  if (path !== '/sys' && !/^\/\d+\/sys$/.test(path)) return false;
  if (Number(p.id) !== 99) return false;
  var ep = Number(p.ep || 0);
  var et = Number(p.et || 0);
  var eto = Number(p.eto || 0);
  var err = p.err ? String(p.err) : '';
  return (ep === 0 && et === 0 && eto === 0 && !err);
}

// ---- WatchBridge (testable in Node & runs directly in Pebble PKJS) ----

function WatchBridge(opts) {
  opts = opts || {};
  this._pebble = opts.Pebble || (typeof Pebble !== 'undefined' ? Pebble : null);
  this._storage = opts.storage || (typeof localStorage !== 'undefined' ? localStorage : null);
  this._setTimeout = opts.setTimeout || function (fn, ms) { return setTimeout(fn, ms); };
  this._clearTimeout = opts.clearTimeout || function (id) { return clearTimeout(id); };
  this._now = opts.now || function () { return Date.now(); };

  this.cfg = this._loadConfig();
  this.standby = true;
  this._blePaused = false;
  this._sawExplicitCtl = false;
  this._graceTimer = null;
  this._nackTimer = null;
  this._nackStreak = 0;

  this.watchQueue = [];
  this.watchSending = false;
  this.lastSent = {};
  this.diagAbsorbedCount = 0;

  var self = this;
  this.agg = new aggMod.PuiAggregator({
    boards: this.cfg.boards,
    power: this.cfg.power,
    storage: this._storage,
    setTimeout: this._setTimeout,
    clearTimeout: this._clearTimeout,
    now: this._now,
    XMLHttpRequest: opts.XMLHttpRequest,
    WebSocket: opts.WebSocket,
    BoardClient: opts.BoardClient,
    sendFrame: function (txt) {
      self.enqueueWatchJson(txt);
    }
  });
}

WatchBridge.prototype._loadConfig = function () {
  var raw = {};
  if (this._storage) {
    try { raw = JSON.parse(this._storage.getItem(CFG_STORAGE_KEY) || '{}'); } catch (e) { raw = {}; }
  }
  return normalizeConfig(raw);
};

WatchBridge.prototype._saveConfig = function () {
  if (!this._storage) return;
  try { this._storage.setItem(CFG_STORAGE_KEY, JSON.stringify(this.cfg)); } catch (e) {}
};

WatchBridge.prototype._cancelGrace = function () {
  if (this._graceTimer) {
    this._clearTimeout(this._graceTimer);
    this._graceTimer = null;
  }
};

WatchBridge.prototype._clearQueue = function () {
  if (this._nackTimer) {
    this._clearTimeout(this._nackTimer);
    this._nackTimer = null;
  }
  this.watchQueue = [];
  this.watchSending = false;
  this.lastSent = {};
};

WatchBridge.prototype.onReady = function () {
  var self = this;
  this.standby = true;
  this._sawExplicitCtl = false;
  this._cancelGrace();
  if (typeof console !== 'undefined' && console.log) {
    var hs = [];
    for (var i = 0; i < this.agg.boards.length; i++) hs.push(this.agg.boards[i].host);
    console.log('[PUI] ready mode=' + this.cfg.mode + ' boards=' + hs.join(','));
  }
  // 1.5 s legacy grace timer if watch never sends PUI_CTL pause/resume
  this._graceTimer = this._setTimeout(function () {
    self._graceTimer = null;
    if (!self._sawExplicitCtl && self.cfg.mode !== 'ble') {
      self.activate();
    }
  }, LEGACY_GRACE_MS);
};

WatchBridge.prototype.activate = function () {
  this._cancelGrace();
  this.standby = false;
  this._blePaused = false;
  this._nackStreak = 0;
  this.agg.resume();
  this.sendToWatch({ PUI_STATE: 'connected' });
};

WatchBridge.prototype.pauseAll = function (blePaused) {
  this._cancelGrace();
  this.standby = true;
  if (blePaused !== undefined) this._blePaused = !!blePaused;
  this.agg.pause();
  this._clearQueue();
};

WatchBridge.prototype.enqueueWatchJson = function (txt) {
  if (this.standby || !txt) return false;
  if (txt.length > MAX_WATCH_FRAME_BYTES) return false;

  var parsed = null;
  try { parsed = JSON.parse(txt); } catch (e) { parsed = null; }

  // Dedup & graph-append coalescing for outbound pui.patch events
  if (parsed && parsed.evt === 'pui.patch' && parsed.data) {
    var tkey = patchTargetKey(parsed.data);
    var isAppend = hasGraphAppendOps(parsed.data);

    // 1. Exact dedup against last sent frame for non-append patches
    if (tkey && !isAppend && this.lastSent[tkey] === txt) {
      return false;
    }

    // 2. Coalesce with any pending (not yet in-flight) queued pui.patch for same target
    if (tkey) {
      var startIdx = this.watchSending ? 1 : 0;
      for (var i = this.watchQueue.length - 1; i >= startIdx; i--) {
        var q = this.watchQueue[i];
        if (!q || !q._patchKey || q._patchKey !== tkey) continue;
        if (isAppend && q._patchData) {
          var merged = tryCoalesceGraphPatch(q._patchData, parsed.data);
          if (merged) {
            var mergedTxt = JSON.stringify({ evt: 'pui.patch', data: merged });
            if (mergedTxt.length <= MAX_WATCH_FRAME_BYTES) {
              q.PUI_MSG = mergedTxt;
              q._patchData = merged;
              return true;
            }
          }
        } else if (!isAppend && !hasGraphAppendOps(q._patchData)) {
          // Replace stale pending non-append patch in place
          q.PUI_MSG = txt;
          q._patchData = parsed.data;
          return true;
        }
      }
    }

    if (tkey && !isAppend) this.lastSent[tkey] = txt;
    this.sendToWatch({ PUI_MSG: txt, _patchKey: tkey, _patchData: parsed.data });
    return true;
  }

  // Clear lastSent on full screen/home reply so next patch always passes
  if (parsed && parsed.ok === true && parsed.result) {
    this.lastSent = {};
  }

  this.sendToWatch({ PUI_MSG: txt });
  return true;
};

WatchBridge.prototype.sendToWatch = function (payload) {
  if (!this._pebble) return;
  if (payload.PUI_STATE && !payload.PUI_MSG) {
    var head = this.watchSending && this.watchQueue.length ? [this.watchQueue[0]] : [];
    var tail = this.watchSending ? this.watchQueue.slice(1) : this.watchQueue;
    var filtered = [];
    for (var i = 0; i < tail.length; i++) {
      if (!(tail[i].PUI_STATE && !tail[i].PUI_MSG)) filtered.push(tail[i]);
    }
    this.watchQueue = head.concat(filtered);
  }
  if (this.watchQueue.length >= 12) {
    this.watchQueue.splice(this.watchSending ? 1 : 0, 1);
  }
  this.watchQueue.push(payload);
  this._pumpWatch();
};

WatchBridge.prototype._pumpWatch = function () {
  var self = this;
  if (this.watchSending || !this.watchQueue.length || !this._pebble) return;
  this.watchSending = true;
  var msg = this.watchQueue[0];

  // Strip internal metadata before sending to Pebble AppMessage
  var wire = {};
  if (msg.PUI_MSG !== undefined) wire.PUI_MSG = msg.PUI_MSG;
  if (msg.PUI_STATE !== undefined) wire.PUI_STATE = msg.PUI_STATE;
  if (msg.PUI_CFG_MODE !== undefined) wire.PUI_CFG_MODE = msg.PUI_CFG_MODE;

  this._pebble.sendAppMessage(wire, function () {
    self._nackStreak = 0;
    if (self.watchQueue.length && self.watchQueue[0] === msg) self.watchQueue.shift();
    self.watchSending = false;
    self._pumpWatch();
  }, function () {
    self.watchSending = false;
    self._nackStreak++;
    if (typeof console !== 'undefined' && console.log) {
      console.log('[PUI] tx nack #' + self._nackStreak);
    }
    if (self._nackStreak >= 3) {
      // 3 consecutive NACKs -> watch closed/unreachable; pause all polling & sockets!
      self.pauseAll();
      return;
    }
    msg._tries = (msg._tries || 0) + 1;
    if (msg._tries > 2 && self.watchQueue.length && self.watchQueue[0] === msg) {
      self.watchQueue.shift();
    }
    self._nackTimer = self._setTimeout(function () {
      self._nackTimer = null;
      self._pumpWatch();
    }, 250);
  });
};

WatchBridge.prototype.onAppMessage = function (payload) {
  var self = this;
  var p = payload || {};

  if (p.PUI_CTL) {
    var cmd = String(p.PUI_CTL);
    this._sawExplicitCtl = true;
    this._cancelGrace();
    if (typeof console !== 'undefined' && console.log) {
      console.log('[PUI] ctl=' + cmd + ' boards=' + this.agg.boards.length);
    }
    if (cmd === 'pause' || cmd === 'bye') {
      this.pauseAll(cmd === 'pause');
      return;
    }
    if (cmd === 'resume') {
      this.activate();
      return;
    }
    if (cmd === 'idle') {
      this.agg.setIdle(true);
      return;
    }
    if (cmd === 'wake') {
      this.agg.setIdle(false);
      return;
    }
    if (cmd === 'retry') {
      if (this.standby) this.activate();
      else this.agg.retry();
      return;
    }
  }

  if (p.PUI_CFG_HOST) {
    var info = bcMod.normalizeHostInfo(p.PUI_CFG_HOST);
    if (info.host) {
      this.cfg.boards[0] = {
        id: 'b0',
        name: this.cfg.boards[0] ? this.cfg.boards[0].name : 'BTGW',
        tag: this.cfg.boards[0] ? this.cfg.boards[0].tag : 'GW',
        host: (info.secure ? 'https://' : '') + info.host,
        enabled: true
      };
      this._saveConfig();
      this.agg.configure(this.cfg.boards, this.cfg.power);
      if (!this.standby) this.agg.resume();
    }
  }

  if (p.PUI_MSG) {
    var req = null;
    try { req = JSON.parse(String(p.PUI_MSG)); } catch (e) { return; }
    if (!req || !req.op) return;

    // If watch explicitly sends an RPC over AppMessage while in standby (e.g.
    // initial boot or after 3-NACK sleep), wake PKJS unless paused for BLE mode.
    if (this.standby && !this._blePaused) {
      this._sawExplicitCtl = true;
      this.activate();
    }
    if (this.standby) return;

    if (typeof console !== 'undefined' && console.log && req.op !== 'pui.act') {
      console.log('[PUI] rx op=' + req.op + ' id=' + (req.id || 0) + ' boards=' + this.agg.boards.length);
    }

    // Locally absorb routine zero-error /sys id=99 diag pings (zero VPN traffic!)
    if (isRoutineZeroErrorDiag(req)) {
      this.diagAbsorbedCount++;
      this.enqueueWatchJson(JSON.stringify({ id: req.id || 0, ok: true, result: { ok: true } }));
      return;
    }

    this.agg.handleWatchRpc(req, function (replyObj) {
      if (typeof console !== 'undefined' && console.log && req.op === 'pui.home') {
        var r = replyObj || {};
        console.log('[PUI] home reply ok=' + r.ok + ' items=' + (r.result && r.result.items ? r.result.items.length : 0) +
          (r.error ? (' err=' + (r.error.code || '') + ':' + (r.error.message || '')) : ''));
      }
      self.enqueueWatchJson(JSON.stringify(replyObj));
    });
  }
};

WatchBridge.prototype.onWebviewClosed = function (responseStr) {
  if (!responseStr) return;
  try {
    var got = JSON.parse(decodeURIComponent(responseStr));
    if (!got) return;
    this.cfg = normalizeConfig(got);
    this._saveConfig();
    this.lastSent = {};
    this.agg.configure(this.cfg.boards, this.cfg.power);
    if (this.cfg.mode === 'ble') {
      this.pauseAll(true);
    } else if (!this.standby) {
      this.agg.resume();
      this.enqueueWatchJson(JSON.stringify({ evt: 'pui.tree', data: { rev: this.agg.treeRev } }));
    }
    // Always push transport mode preference to watch (even if PKJS is about to pause)
    this.sendToWatch({ PUI_CFG_MODE: this.cfg.mode });
  } catch (e) {}
};

// ---- Register Pebble PKJS Listeners When Running Inside Pebble App ----
if (typeof Pebble !== 'undefined' && Pebble && Pebble.addEventListener) {
  var bridge = new WatchBridge({ Pebble: Pebble });

  Pebble.addEventListener('ready', function () {
    bridge.onReady();
  });

  Pebble.addEventListener('appmessage', function (e) {
    bridge.onAppMessage(e && e.payload ? e.payload : {});
  });

  Pebble.addEventListener('showConfiguration', function () {
    Pebble.openURL(settingsPage(bridge.cfg));
  });

  Pebble.addEventListener('webviewclosed', function (e) {
    bridge.onWebviewClosed(e && e.response ? e.response : '');
  });
}

module.exports = {
  WatchBridge: WatchBridge,
  normalizeConfig: normalizeConfig,
  b64DecodeBytes: b64DecodeBytes,
  b64EncodeBytes: b64EncodeBytes,
  tryCoalesceGraphPatch: tryCoalesceGraphPatch,
  isRoutineZeroErrorDiag: isRoutineZeroErrorDiag
};
