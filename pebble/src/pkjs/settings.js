// Self-contained Multi-Board WireGuard VPN settings page (data: URL, no Clay)
// Pure ES5 compatible with Core Devices Pebble app PKJS runtime and mobile WebViews.

function escJsonForScript(obj) {
  return JSON.stringify(obj).replace(/</g, '\\u003c').replace(/>/g, '\\u003e').replace(/&/g, '\\u0026');
}

module.exports = function (cfg) {
  var initCfg = {
    boards: (cfg && cfg.boards && cfg.boards.length) ? cfg.boards : [
      { id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true }
    ],
    mode: (cfg && cfg.mode) ? cfg.mode : 'auto',
    power: (cfg && cfg.power) ? cfg.power : 'balanced'
  };

  var html =
    '<!doctype html><html><head><meta charset="utf-8">' +
    '<meta name="viewport" content="width=device-width,initial-scale=1">' +
    '<title>BTGW UI Settings</title><style>' +
    'body{font:15px -apple-system,Roboto,sans-serif;margin:0;padding:14px;background:#f4f4f6;color:#111}' +
    'h1{font-size:21px;margin:0 0 4px}h2{font-size:15px;margin:18px 0 8px;color:#333}' +
    'p.sub{color:#555;margin:0 0 12px;font-size:13px}' +
    '.card{background:#fff;border:1px solid #d5d7dc;border-radius:10px;padding:10px;margin-bottom:10px}' +
    '.row{display:flex;gap:8px;align-items:center;margin-bottom:8px}' +
    '.row:last-child{margin-bottom:0}' +
    '.idx{font-size:12px;font-weight:600;color:#666;min-width:22px}' +
    'input[type=text]{width:100%;box-sizing:border-box;padding:9px;font-size:14px;border:1px solid #ccc;border-radius:7px;background:#fff;color:#111}' +
    'input.tag{width:72px;flex:0 0 72px;text-transform:uppercase}' +
    'select{width:100%;padding:10px;font-size:15px;border:1px solid #ccc;border-radius:8px;background:#fff;color:#111}' +
    '.btn{padding:7px 10px;border-radius:7px;border:1px solid #bbb;background:#fff;font-size:13px;color:#111}' +
    '.btn.danger{color:#c62828;border-color:#e5a0a0}' +
    '.btn.test{color:#1565c0;border-color:#90caf9}' +
    '.chips{display:flex;gap:6px;flex-wrap:wrap;margin:8px 0 12px}' +
    '.chip{padding:6px 9px;border-radius:6px;border:1px solid #aaa;background:#fff;font-size:12px;color:#111}' +
    '.ping{font-size:12px;color:#555;min-height:16px;margin-top:4px}' +
    '.ping.ok{color:#2e7d32}.ping.err{color:#c62828}' +
    '.hdrRow{display:flex;justify-content:space-between;align-items:center;margin:18px 0 8px}' +
    '.hdrRow h2{margin:0}' +
    'button.primary{width:100%;margin-top:16px;padding:13px;font-size:16px;font-weight:600;border:0;border-radius:9px;background:#2a5bd7;color:#fff}' +
    '@media (prefers-color-scheme:dark){' +
    'body{background:#111;color:#eee}h2{color:#ccc}p.sub,.ping,.idx{color:#aaa}' +
    '.card{background:#1c1c1e;border-color:#333}' +
    'input[type=text],select,.btn,.chip{background:#262629;color:#eee;border-color:#444}' +
    '.btn.test{color:#64b5f6;border-color:#1e4a7a}.btn.danger{color:#ef9a9a;border-color:#6b2b2b}' +
    '}' +
    '</style></head><body>' +
    '<h1>BTGW Multi-Board UI</h1>' +
    '<p class="sub" id="summary">Configure 1..N BTGW boards over your WireGuard VPN (10.255.255.0/24) or LAN.</p>' +
    '<div class="hdrRow"><h2>BTGW Boards</h2><button type="button" class="btn test" onclick="pingAll()">Test All</button></div>' +
    '<div id="boards"></div>' +
    '<div class="chips">' +
    '<button type="button" class="chip" onclick="addPreset(\'Fruit Jam\',\'FJ\',\'10.255.255.32\')">+ .32 (FJ)</button>' +
    '<button type="button" class="chip" onclick="addPreset(\'RP2 Webapp\',\'RP2\',\'10.255.255.23\')">+ .23 (RP2)</button>' +
    '<button type="button" class="chip" onclick="addPreset(\'Lab C5\',\'C5\',\'10.255.255.33\')">+ .33 (C5)</button>' +
    '<button type="button" class="chip" onclick="addPreset(\'Desk C6\',\'C6\',\'10.255.255.34\')">+ .34 (C6)</button>' +
    '<button type="button" class="chip" onclick="addPreset(\'Emulator\',\'EMU\',\'127.0.0.1:8765\')">+ Emulator</button>' +
    '<button type="button" class="btn" onclick="addBlank()">+ Custom Board</button>' +
    '</div>' +
    '<h2>Transport Mode</h2>' +
    '<select id="mode">' +
    '<option value="auto">Auto (Fast 4s BLE -&gt; VPN failover)</option>' +
    '<option value="pkjs">PKJS / VPN Only (Skip BLE)</option>' +
    '<option value="ble">Direct BLE Only (PKJS paused)</option>' +
    '</select>' +
    '<h2>Power Profile</h2>' +
    '<select id="power">' +
    '<option value="eco">Eco (6s Home poll, 2s Graph, 15s Idle)</option>' +
    '<option value="balanced">Balanced (4s Home poll, 1.5s Graph, 12s Idle)</option>' +
    '<option value="live">Live (2s Home poll, 1s Graph, 10s Idle)</option>' +
    '</select>' +
    '<button type="button" class="primary" id="save">Save &amp; Apply</button>' +
    '<script>' +
    'var state=' + escJsonForScript(initCfg) + ';' +
    'var seq=0;' +
    'document.getElementById("mode").value=state.mode||"auto";' +
    'document.getElementById("power").value=state.power||"balanced";' +
    'function esc(s){return String(s||"").replace(/[&<>"]/g,function(c){return{"&":"&amp;","<":"&lt;",">":"&gt;","\\"":"&quot;"}[c];});}' +
    'function parseHost(raw){var s=String(raw||"").replace(/^\\s+|\\s+$/g,"");var sec=/^(wss|https):\\/\\//i.test(s);s=s.replace(/^(wss?|https?):\\/\\//i,"");var sl=s.indexOf("/");if(sl>=0)s=s.slice(0,sl);return{host:s,secure:sec};}' +
    'function normHost(raw){var p=parseHost(raw);return p.host?((p.secure?"https://":"")+p.host):"";}' +
    'function updateSummary(){var en=0;for(var i=0;i<state.boards.length;i++){if(state.boards[i].enabled!==false&&parseHost(state.boards[i].host).host)en++;}' +
    'var el=document.getElementById("summary");if(el)el.textContent=en+" enabled board"+(en===1?" (single-board pass-through)":"s (multi-board aggregation)")+" over VPN or LAN.";}' +
    'function render(){' +
    'var el=document.getElementById("boards");var h="";' +
    'for(var i=0;i<state.boards.length;i++){var b=state.boards[i];' +
    'h+="<div class=\\"card\\">";' +
    'h+="<div class=\\"row\\"><span class=\\"idx\\">#"+i+"</span><input type=\\"checkbox\\" "+(b.enabled!==false?"checked ":"")+"onchange=\\"setF("+i+",\'enabled\',this.checked)\\">";' +
    'h+="<input type=\\"text\\" placeholder=\\"Board Name\\" value=\\""+esc(b.name)+"\\" oninput=\\"setF("+i+",\'name\',this.value)\\">";' +
    'h+="<input type=\\"text\\" class=\\"tag\\" maxlength=\\"4\\" placeholder=\\"TAG\\" value=\\""+esc(b.tag)+"\\" oninput=\\"setF("+i+",\'tag\',this.value.toUpperCase().slice(0,4))\\"></div>";' +
    'h+="<div class=\\"row\\"><input type=\\"text\\" placeholder=\\"10.255.255.32\\" value=\\""+esc(b.host)+"\\" oninput=\\"setF("+i+",\'host\',this.value)\\">";' +
    'h+="<button type=\\"button\\" class=\\"btn test\\" onclick=\\"pingB("+i+")\\">Test</button></div>";' +
    'h+="<div class=\\"row\\"><button type=\\"button\\" class=\\"btn\\" onclick=\\"moveB("+i+",-1)\\">Up</button>";' +
    'h+="<button type=\\"button\\" class=\\"btn\\" onclick=\\"moveB("+i+",1)\\">Down</button>";' +
    'h+="<button type=\\"button\\" class=\\"btn danger\\" onclick=\\"delB("+i+")\\">Remove</button></div>";' +
    'h+="<div class=\\"ping\\" id=\\"ping_"+i+"\\"></div></div>";}' +
    'el.innerHTML=h;updateSummary();}' +
    'function setF(i,k,v){if(state.boards[i]){state.boards[i][k]=v;if(k==="enabled"||k==="host")updateSummary();}}' +
    'function moveB(i,d){var j=i+d;if(j<0||j>=state.boards.length)return;var t=state.boards[i];state.boards[i]=state.boards[j];state.boards[j]=t;render();}' +
    'function delB(i){if(state.boards.length<=1){alert("Keep at least 1 board");return;}state.boards.splice(i,1);render();}' +
    'function addPreset(n,t,h){var nh=normHost(h);for(var i=0;i<state.boards.length;i++){if(normHost(state.boards[i].host)===nh){state.boards[i].enabled=true;render();var p=document.getElementById("ping_"+i);if(p){p.className="ping ok";p.textContent="Already in list (enabled)";}return;}}' +
    'state.boards.push({id:"b"+Date.now()+"_"+(++seq),name:n,tag:t,host:h,enabled:true});render();}' +
    'function addBlank(){state.boards.push({id:"b"+Date.now()+"_"+(++seq),name:"Board "+(state.boards.length+1),tag:"B"+(state.boards.length+1),host:"10.255.255.",enabled:true});render();}' +
    'function pingAll(){for(var i=0;i<state.boards.length;i++){if(state.boards[i].enabled!==false)pingB(i);}}' +
    'function pingB(i){' +
    'var b=state.boards[i];var out=document.getElementById("ping_"+i);if(!b||!out)return;' +
    'var info=parseHost(b.host);if(!info.host){out.className="ping err";out.textContent="Enter a host/IP first";return;}' +
    'var url=(info.secure?"https://":"http://")+info.host+"/api/op";' +
    'out.className="ping";out.textContent="Pinging "+url+" ...";' +
    'var xhr=new XMLHttpRequest();var t0=Date.now();var done=false;' +
    'var tm=setTimeout(function(){if(done)return;done=true;try{xhr.abort();}catch(e){}out.className="ping err";out.textContent="Timeout (4s)";},4000);' +
    'xhr.open("POST",url,true);xhr.setRequestHeader("Content-Type","application/json");' +
    'xhr.onreadystatechange=function(){if(xhr.readyState!==4||done)return;done=true;clearTimeout(tm);' +
    'var ms=Date.now()-t0;if(xhr.status>=200&&xhr.status<300){' +
    'var okPui=false;var puiMsg="Online ("+ms+" ms)";' +
    'try{var j=JSON.parse(xhr.responseText||"{}");if(j.ok===true&&j.result&&j.result.s){okPui=true;var n=(j.result.s.rows&&j.result.s.rows.length)?j.result.s.rows.length:0;puiMsg="Online ("+ms+" ms, PUI "+n+" rows)";}' +
    'else if(j.error&&j.error.code==="unknown_op"){puiMsg="Online ("+ms+" ms) - pebble_ui PEX not running!";}}' +
    'catch(e){}' +
    'out.className=okPui?"ping ok":"ping err";out.textContent=puiMsg;}' +
    'else{out.className="ping err";out.textContent="HTTP "+(xhr.status||"unreachable");}};' +
    'xhr.onerror=function(){if(done)return;done=true;clearTimeout(tm);out.className="ping err";out.textContent="Network error";};' +
    'try{xhr.send(JSON.stringify({id:1,op:"pui.open",params:{path:"/"}}));}catch(e){done=true;clearTimeout(tm);out.className="ping err";out.textContent="Send failed";}}' +
    'function getReturnTo(){var m=/[?&]return_to=([^&]+)/.exec(location.search||"");return m?decodeURIComponent(m[1]):"pebblejs://close#";}' +
    'document.getElementById("save").onclick=function(){' +
    'var cleaned=[];var en=0;for(var i=0;i<state.boards.length;i++){var b=state.boards[i];var h=normHost(b.host);if(!h)continue;' +
    'var isEn=(b.enabled!==false);if(isEn)en++;' +
    'cleaned.push({id:b.id||("b"+i),name:String(b.name||h).slice(0,24),tag:String(b.tag||("B"+i)).toUpperCase().slice(0,4),host:h,enabled:isEn});}' +
    'if(!cleaned.length){alert("Enter at least 1 valid board host");return;}' +
    'if(!en){alert("Enable at least 1 board");return;}' +
    'var out={boards:cleaned,mode:document.getElementById("mode").value,power:document.getElementById("power").value};' +
    'location.href=getReturnTo()+encodeURIComponent(JSON.stringify(out));};' +
    'render();' +
    '</script></body></html>';

  return 'data:text/html;charset=utf-8,' + encodeURIComponent(html);
};
