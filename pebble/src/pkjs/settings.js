// Self-contained settings page (data: URL, no Clay dependency) for BTGW UI.

function esc(s) {
  return String(s || '').replace(/[&<>"]/g, function (c) {
    return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c];
  });
}

module.exports = function (cfg) {
  var html =
    '<!doctype html><html><head><meta charset="utf-8">' +
    '<meta name="viewport" content="width=device-width,initial-scale=1">' +
    '<title>BTGW UI Settings</title><style>' +
    'body{font:16px -apple-system,Roboto,sans-serif;margin:0;padding:16px;background:#f4f4f6;color:#111}' +
    'h1{font-size:22px;margin:0 0 6px}p{color:#555;margin:0 0 16px;font-size:14px}' +
    'label{display:block;font-weight:600;margin:14px 0 6px}' +
    'input{width:100%;box-sizing:border-box;padding:12px;font-size:16px;border:1px solid #ccc;border-radius:8px;background:#fff}' +
    '.chips{display:flex;gap:8px;margin-top:8px;flex-wrap:wrap}' +
    '.chip{padding:6px 10px;border-radius:6px;border:1px solid #aaa;background:#fff;font-size:13px}' +
    'button.primary{width:100%;margin-top:22px;padding:14px;font-size:17px;border:0;border-radius:8px;background:#2a5bd7;color:#fff}' +
    '@media (prefers-color-scheme:dark){body{background:#111;color:#eee}p{color:#aaa}input,.chip{background:#222;color:#eee;border-color:#444}}' +
    '</style></head><body>' +
    '<h1>BTGW UI</h1><p>Configure your BTGW board WebSocket URL for PebbleKit JS relay (Scenario 2A).</p>' +
    '<label for="wsUrl">BTGW WebSocket URL or Host IP</label>' +
    '<input id="wsUrl" type="text" placeholder="ws://10.255.255.32/ws" value="' + esc(cfg.wsUrl) + '">' +
    '<div class="chips">' +
    '<button type="button" class="chip" onclick="setU(\'ws://127.0.0.1:8765/ws\')">Emulator (127.0.0.1:8765)</button>' +
    '<button type="button" class="chip" onclick="setU(\'ws://10.255.255.32/ws\')">Board (10.255.255.32)</button>' +
    '</div>' +
    '<button class="primary" id="save">Save &amp; Reconnect</button>' +
    '<script>' +
    'function setU(u){document.getElementById("wsUrl").value=u;}' +
    'document.getElementById("save").onclick=function(){' +
    'var u=document.getElementById("wsUrl").value.trim();' +
    'location.href="pebblejs://close#"+encodeURIComponent(JSON.stringify({wsUrl:u}));};' +
    '</script></body></html>';
  return 'data:text/html;charset=utf-8,' + encodeURIComponent(html);
};
