// PebbleKit JS WebSocket Relay for BTGW Dynamic Pebble UI Protocol (PUI v1).
// Transparently bridges identical PUI v1 JSON messages between AppMessage
// (MESSAGE_KEY_PUI_MSG) and BTGW's Pipe Protocol v2 WebSocket endpoint (/ws).
//
// Defaults to ws://127.0.0.1:8765/ws for immediate PC Pebble QEMU emulator
// testing, and is configurable via watchapp settings (e.g. ws://10.255.255.32/ws).

var settingsPage = require('./settings');

var DEFAULT_WS_URL = 'ws://100.113.205.17:8795/ws';
var cfg = loadConfig();

var ws = null;
var wsConnected = false;
var reconnectTimer = null;
var reconnectDelayMs = 1000;

var watchQueue = [];
var watchSending = false;
var wsOutbox = [];

function normalizeWsUrl(raw) {
  var s = String(raw || '').trim();
  if (!s) return DEFAULT_WS_URL;
  if (/^wss?:\/\//i.test(s)) {
    if (s.indexOf('/', s.indexOf('://') + 3) < 0) return s + '/ws';
    return s;
  }
  if (/^https?:\/\//i.test(s)) {
    s = s.replace(/^http/i, 'ws');
    if (s.indexOf('/', s.indexOf('://') + 3) < 0) return s + '/ws';
    return s;
  }
  // Bare host or host:port (e.g. "10.255.255.32" or "127.0.0.1:8765")
  if (s.indexOf('/') < 0) return 'ws://' + s + '/ws';
  return 'ws://' + s;
}

function loadConfig() {
  var c = {};
  try { c = JSON.parse(localStorage.getItem('btgw-pui-cfg') || '{}'); } catch (e) { c = {}; }
  c.wsUrl = normalizeWsUrl(c.wsUrl || c.host || DEFAULT_WS_URL);
  return c;
}

function saveConfig() {
  try { localStorage.setItem('btgw-pui-cfg', JSON.stringify(cfg)); } catch (e) {}
}

// ---- Watch AppMessage Queue ----
function sendToWatch(payload) {
  // Collapse duplicate PUI_STATE updates, preserving watchQueue[0] if currently in flight!
  if (payload.PUI_STATE && !payload.PUI_MSG) {
    var head = watchSending && watchQueue.length ? [watchQueue[0]] : [];
    var tail = watchSending ? watchQueue.slice(1) : watchQueue;
    tail = tail.filter(function (m) { return !(m.PUI_STATE && !m.PUI_MSG); });
    watchQueue = head.concat(tail);
  }
  // Cap queue so bursts never stall the watch (keep index 0 if in flight)
  if (watchQueue.length >= 12) {
    watchQueue.splice(watchSending ? 1 : 0, 1);
  }
  watchQueue.push(payload);
  pumpWatch();
}

function pumpWatch() {
  if (watchSending || !watchQueue.length) return;
  watchSending = true;
  var msg = watchQueue[0];
  Pebble.sendAppMessage(msg, function () {
    watchQueue.shift();
    watchSending = false;
    pumpWatch();
  }, function (e) {
    console.log('[BTGW PUI] sendAppMessage NACK: ' + JSON.stringify(e));
    watchSending = false;
    msg._tries = (msg._tries || 0) + 1;
    if (msg._tries > 3) watchQueue.shift();
    setTimeout(pumpWatch, 250);
  });
}

// ---- BTGW WebSocket Relay ----
function scheduleReconnect() {
  if (reconnectTimer) return;
  reconnectTimer = setTimeout(function () {
    reconnectTimer = null;
    connectWs();
  }, reconnectDelayMs);
  reconnectDelayMs = Math.min(reconnectDelayMs * 2, 8000);
}

function closeWs() {
  if (reconnectTimer) {
    clearTimeout(reconnectTimer);
    reconnectTimer = null;
  }
  if (ws) {
    try { ws.onopen = ws.onmessage = ws.onerror = ws.onclose = null; ws.close(); } catch (e) {}
    ws = null;
  }
  wsConnected = false;
}

function flushWsOutbox() {
  if (!ws || !wsConnected) return;
  while (wsOutbox.length) {
    var msg = wsOutbox.shift();
    try { ws.send(msg); } catch (e) { break; }
  }
}

function connectWs() {
  closeWs();
  var url = cfg.wsUrl;
  console.log('[BTGW PUI] Connecting WS: ' + url);
  sendToWatch({ PUI_STATE: 'WS connecting...' });

  try {
    ws = new WebSocket(url);
  } catch (e) {
    console.log('[BTGW PUI] WebSocket ctor failed: ' + e);
    sendToWatch({ PUI_STATE: 'WS error' });
    scheduleReconnect();
    return;
  }

  ws.onopen = function () {
    console.log('[BTGW PUI] WS open: ' + url);
    wsConnected = true;
    reconnectDelayMs = 1000;
    flushWsOutbox();
    sendToWatch({ PUI_STATE: 'connected' });
  };

  ws.onmessage = function (ev) {
    var txt = (typeof ev.data === 'string') ? ev.data : '';
    if (!txt) return;
    // Relay PUI JSON directly to watch (clip safety if oversized for AppMessage)
    if (txt.length > 980) {
      console.log('[BTGW PUI] Dropping oversized WS frame (' + txt.length + ' B)');
      return;
    }
    sendToWatch({ PUI_MSG: txt });
  };

  ws.onerror = function () {
    console.log('[BTGW PUI] WS error');
  };

  ws.onclose = function () {
    console.log('[BTGW PUI] WS closed');
    wsConnected = false;
    ws = null;
    sendToWatch({ PUI_STATE: 'disconnected' });
    scheduleReconnect();
  };
}

// ---- Pebble Lifecycle ----
Pebble.addEventListener('ready', function () {
  console.log('[BTGW PUI] PKJS ready, target=' + cfg.wsUrl);
  connectWs();
});

Pebble.addEventListener('appmessage', function (e) {
  var p = e && e.payload ? e.payload : {};
  if (p.PUI_CFG_HOST) {
    cfg.wsUrl = normalizeWsUrl(p.PUI_CFG_HOST);
    saveConfig();
    connectWs();
  }
  if (p.PUI_MSG) {
    var msg = String(p.PUI_MSG);
    if (ws && wsConnected) {
      try { ws.send(msg); } catch (err) { wsOutbox.push(msg); }
    } else {
      if (wsOutbox.length >= 8) wsOutbox.shift();
      wsOutbox.push(msg);
      if (!ws) connectWs();
    }
  }
});

Pebble.addEventListener('showConfiguration', function () {
  Pebble.openURL(settingsPage(cfg));
});

Pebble.addEventListener('webviewclosed', function (e) {
  if (!e || !e.response) return;
  try {
    var got = JSON.parse(decodeURIComponent(e.response));
    if (got && got.wsUrl !== undefined) {
      cfg.wsUrl = normalizeWsUrl(got.wsUrl);
      saveConfig();
      reconnectDelayMs = 1000;
      connectWs();
    }
  } catch (err) {
    console.log('[BTGW PUI] Bad config response: ' + err);
  }
});
