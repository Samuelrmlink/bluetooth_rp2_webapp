// BLE MCUmgr SMP OTA Flasher — PEX UI module.
// Loaded on demand by uihost.js when mcumgr_ble calls pex_ui_register.
// Adds "MCUmgr BLE Flasher…" under the Editor's PEX dropdown and opens it
// as a virtual tab ("pex://mcumgr-ble") inside the Editor window.

const TAB_PATH = 'pex://mcumgr-ble';
const STYLE_ID = 'mcumgr-ble-style';
const CHUNK_BYTES = 600; // fits inside BTGW's 1024 B WS_RX_MAX after base64 + JSON envelope

function ensureStyle() {
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.mble { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; }
.mble-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); }
.mble-bar input, .mble-bar select { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mble-body { flex: 1 1 auto; overflow: auto; padding: 8px; display: flex; flex-direction: column; gap: 8px; }
.mble-sec { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; }
.mble-sec h4 { margin: 0; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; color: var(--dim); }
.mble-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.mble-row label { display: inline-flex; align-items: center; gap: 4px; color: var(--dim); }
.mble-row input[type="text"], .mble-row input[type="number"] { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mble-list { max-height: 125px; overflow: auto; border: 1px solid var(--border); border-radius: 3px; display: flex; flex-direction: column; }
.mble-item { text-align: left; background: none; border: 0; border-bottom: 1px solid var(--border); padding: 4px 8px; color: var(--fg); cursor: pointer; font: 11.5px ui-monospace, monospace; display: flex; justify-content: space-between; gap: 8px; }
.mble-item:hover, .mble-item.sel { background: rgba(126,182,255,0.14); }
.mble-slot { border: 1px solid var(--border); border-radius: 3px; padding: 6px 8px; display: flex; flex-wrap: wrap; align-items: center; gap: 8px; font: 11.5px ui-monospace, monospace; }
.mble-badge { font-size: 10px; padding: 1px 5px; border: 1px solid var(--border); border-radius: 3px; text-transform: uppercase; }
.mble-badge.ok { color: var(--green); border-color: var(--green); }
.mble-badge.warn { color: #e0b45c; border-color: #e0b45c; }
.mble-prog { height: 6px; background: var(--border); border-radius: 3px; overflow: hidden; }
.mble-prog > div { height: 100%; width: 0%; background: var(--green); transition: width 0.1s linear; }
.mble-log { margin: 0; flex: 1 1 120px; min-height: 100px; overflow: auto; background: #0c0e12; color: #d8dee9; border: 1px solid var(--border); border-radius: 3px; padding: 6px 8px; font: 11.5px/1.4 ui-monospace, monospace; white-space: pre-wrap; word-break: break-word; }
`;
  document.head.appendChild(st);
}

function fmtBytes(n) {
  const v = Number(n) || 0;
  if (v >= 1048576) return `${(v / 1048576).toFixed(2)} MiB`;
  if (v >= 1024) return `${(v / 1024).toFixed(1)} KiB`;
  return `${v} B`;
}

function bytesToBase64(bytes) {
  let bin = '';
  for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
  return btoa(bin);
}

async function sha256Hex(bytes) {
  if (globalThis.crypto?.subtle) {
    const dig = await crypto.subtle.digest('SHA-256', bytes);
    return [...new Uint8Array(dig)].map((b) => b.toString(16).padStart(2, '0')).join('');
  }
  return '';
}

async function listBinFiles(prefix, apiRoot, out, depth = 0) {
  if (depth > 2) return;
  let r;
  try {
    const res = await fetch(apiRoot, { cache: 'no-store' });
    if (!res.ok) return;
    r = await res.json();
  } catch { return; }
  for (const f of r?.files || []) {
    if (!f?.name) continue;
    if (f.dir) {
      if (depth < 2 && !['js', 'css', 'p', 'cfg', 'var'].includes(f.name)) {
        await listBinFiles(`${prefix}${f.name}/`, `${apiRoot}${encodeURIComponent(f.name)}/`, out, depth + 1);
      }
    } else if (/\.bin$/i.test(f.name)) {
      out.push({ path: `${prefix}${f.name}`, size: Number(f.size) || 0 });
    }
  }
}

class McumgrBleTab {
  constructor(el, ctx) {
    ensureStyle();
    this.ws = ctx.ws;
    this.bus = ctx.bus;
    this.el = el;
    this._localBytes = null;
    this._localName = '';
    this._streaming = false;
    this._abortStream = false;
    this._waiters = [];

    el.innerHTML = `
      <div class="mble">
        <div class="mble-bar">
          <button type="button" class="pane-btn b-scan">Scan BLE</button>
          <input class="b-target" type="text" placeholder="MAC (88:0F:62:...) or name (Xiao)" style="width:210px">
          <button type="button" class="pane-btn b-conn">Connect</button>
          <button type="button" class="pane-btn b-disc">Disconnect</button>
          <span class="b-status dim">Disconnected</span>
        </div>
        <div class="mble-body">
          <div class="mble-sec">
            <h4>Discovered BLE Devices</h4>
            <div class="mble-list b-devs"><div class="dim" style="padding:6px 8px">Click Scan BLE to discover peripherals.</div></div>
          </div>

          <div class="mble-sec">
            <h4>MCUboot Image Slots &amp; SMP Commands</h4>
            <div class="mble-row">
              <button type="button" class="pane-btn b-echo">Echo</button>
              <button type="button" class="pane-btn b-params">SMP Params</button>
              <button type="button" class="pane-btn b-list">List Slots</button>
              <button type="button" class="pane-btn b-reset">OS Reset</button>
            </div>
            <div class="b-slots" style="display:flex;flex-direction:column;gap:4px"></div>
          </div>

          <div class="mble-sec">
            <h4>BLE OTA Flash (.bin from SD / LittleFS or Local Computer)</h4>
            <div class="mble-row">
              <button type="button" class="pane-btn b-scan-files">Scan SD &amp; LittleFS</button>
              <label class="pane-btn" style="cursor:pointer">Choose local .bin… <input class="b-local" type="file" accept=".bin" hidden></label>
              <span class="dim b-local-note"></span>
            </div>
            <div class="mble-list b-files"></div>
            <div class="mble-row">
              <label>Device Path <input class="b-path" type="text" placeholder="sd:/zephyr.signed.bin or lfs:/..." style="width:250px"></label>
              <label>Image <input class="b-img" type="number" value="0" min="0" max="3" style="width:48px"></label>
              <label><input class="b-test" type="checkbox" checked> Test</label>
              <label><input class="b-confirm" type="checkbox"> Confirm</label>
              <label><input class="b-rst" type="checkbox" checked> Reset</label>
              <button type="button" class="pane-btn b-go-dev">Flash from SD/LFS</button>
              <button type="button" class="pane-btn b-go-local">Stream Local .bin</button>
              <button type="button" class="pane-btn b-abort">Abort</button>
            </div>
            <div class="mble-prog"><div class="b-bar"></div></div>
            <pre class="mble-log b-log">Ready.</pre>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._target = q('.b-target');
    this._status = q('.b-status');
    this._devs = q('.b-devs');
    this._slots = q('.b-slots');
    this._files = q('.b-files');
    this._path = q('.b-path');
    this._localNote = q('.b-local-note');
    this._bar = q('.b-bar');
    this._log = q('.b-log');

    q('.b-scan').addEventListener('click', () => this.scanBle());
    q('.b-conn').addEventListener('click', () => this.connect());
    q('.b-disc').addEventListener('click', () => this.disconnect());
    q('.b-echo').addEventListener('click', () => this.sendCmd({ op: 'echo', data: 'btgw' }));
    q('.b-params').addEventListener('click', () => this.sendCmd({ op: 'params' }));
    q('.b-list').addEventListener('click', () => this.sendCmd({ op: 'list' }));
    q('.b-reset').addEventListener('click', () => this.sendCmd({ op: 'reset' }));
    q('.b-scan-files').addEventListener('click', () => this.scanFiles());
    q('.b-go-dev').addEventListener('click', () => this.flashFromDevice());
    q('.b-go-local').addEventListener('click', () => this.streamLocalFile());
    q('.b-abort').addEventListener('click', () => this.abortUpload());
    q('.b-local').addEventListener('change', async (e) => {
      const f = e.target.files?.[0];
      if (!f) return;
      this._localBytes = new Uint8Array(await f.arrayBuffer());
      this._localName = f.name;
      this._localNote.textContent = `Local: ${f.name} (${fmtBytes(this._localBytes.length)})`;
      this.log(`Loaded local image ${f.name} (${this._localBytes.length} B)`);
    });

    for (const topic of ['mcumgr.ready', 'mcumgr.down', 'mcumgr.rsp', 'mcumgr.progress', 'mcumgr.done', 'mcumgr.chunk.done']) {
      this.bus.on(topic, (d) => this._onEvt(topic, d));
    }
  }

  onShow() { this.refreshStatus(); this.scanFiles(); }
  dispose() { this._abortStream = true; this.bus?.dispose?.(); }

  log(line) {
    this._log.textContent = `${this._log.textContent}\n${line}`.slice(-16000);
    this._log.scrollTop = this._log.scrollHeight;
  }

  _onEvt(topic, d) {
    for (let i = this._waiters.length - 1; i >= 0; i--) {
      const w = this._waiters[i];
      if (w.topics.includes(topic)) {
        this._waiters.splice(i, 1);
        clearTimeout(w.timer);
        w.resolve({ topic, data: d });
      }
    }
    if (topic === 'mcumgr.ready') {
      this._status.textContent = `Connected ${d.addr} · MTU=${d.mtu} · max_gatt=${d.max_gatt} · chr=${d.chr}`;
      this.log(`BLE ready: ${JSON.stringify(d)}`);
      this.sendCmd({ op: 'list' });
    } else if (topic === 'mcumgr.down') {
      this._status.textContent = `Disconnected (${d.reason || 'link down'})`;
      this.log(`BLE down: ${JSON.stringify(d)}`);
    } else if (topic === 'mcumgr.progress') {
      this._bar.style.width = `${Math.min(100, Number(d.pct) || 0)}%`;
    } else if (topic === 'mcumgr.done') {
      this._bar.style.width = d.rc === 0 ? '100%' : '0%';
      this.log(`Autonomous OTA done: ${JSON.stringify(d)}`);
    } else if (topic === 'mcumgr.rsp') {
      this.log(`SMP ${d.op}: ${JSON.stringify(d)}`);
      if (Array.isArray(d.images)) this._renderSlots(d.images);
    }
  }

  _waitEvt(topics, timeoutMs = 25000) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        const ix = this._waiters.indexOf(entry);
        if (ix >= 0) this._waiters.splice(ix, 1);
        reject(new Error(`timeout waiting for ${topics.join('/')}`));
      }, timeoutMs);
      const entry = { topics, resolve, timer };
      this._waiters.push(entry);
    });
  }

  async refreshStatus() {
    if (!this.ws.connected) return;
    try {
      const st = await this.ws.call('mcumgr.ctl', { action: 'status' });
      this._status.textContent = st.ready
        ? `Connected ${st.addr} · MTU=${st.mtu} · chr=${st.chr}`
        : (st.connecting ? 'Connecting…' : 'Disconnected');
    } catch (e) { this._status.textContent = `mcumgr_ble: ${e.message}`; }
  }

  async scanBle() {
    this._devs.innerHTML = '<div class="dim" style="padding:6px 8px">Scanning BLE for 4 s…</div>';
    try {
      await this.ws.call('mcumgr.scan', { action: 'start', duration_ms: 4000 });
      await new Promise((r) => setTimeout(r, 4300));
      const smp = (await this.ws.call('mcumgr.scan', { action: 'list', smp_only: true }))?.devices || [];
      const all = [];
      let off = 0;
      for (let guard = 0; guard < 12; guard++) {
        const page = await this.ws.call('scan.list', { offset: off });
        for (const d of page?.devices || []) all.push(d);
        if (!page?.devices?.length || page.next == null || page.next <= off || page.next >= (page.total || 0)) break;
        off = page.next;
      }
      const smpAddrs = new Set(smp.map((d) => d.addr));
      const merged = [
        ...smp.map((d) => ({ ...d, smp: true })),
        ...all.filter((d) => !smpAddrs.has(d.addr) && d.connectable && d.name).sort((a, b) => (b.rssi || -99) - (a.rssi || -99)),
      ];
      this._devs.replaceChildren();
      if (!merged.length) {
        this._devs.innerHTML = '<div class="dim" style="padding:6px 8px">No named connectable BLE devices found.</div>';
        return;
      }
      for (const d of merged) {
        const b = document.createElement('button');
        b.type = 'button';
        b.className = 'mble-item';
        b.innerHTML = `<span>${d.name || '(unnamed)'}${d.smp ? ' [SMP]' : ''}</span><span class="dim">${d.addr} · ${d.rssi} dBm</span>`;
        b.addEventListener('click', () => {
          this._target.value = d.addr;
          for (const x of this._devs.querySelectorAll('.mble-item')) x.classList.toggle('sel', x === b);
        });
        this._devs.appendChild(b);
      }
      this.log(`BLE scan complete: ${smp.length} SMP + ${merged.length - smp.length} named connectable`);
    } catch (e) { this.log(`BLE scan error: ${e.message}`); }
  }

  async connect() {
    const v = this._target.value.trim();
    const params = { action: 'connect' };
    if (/^[0-9a-f]{2}(:[0-9a-f]{2}){5}$/i.test(v)) params.addr = v;
    else params.name = v;
    try {
      this._status.textContent = 'Connecting…';
      await this.ws.call('mcumgr.ctl', params);
    } catch (e) {
      this._status.textContent = `Connect failed: ${e.message}`;
      this.log(`Connect error: ${e.message}`);
    }
  }

  async disconnect() {
    try { await this.ws.call('mcumgr.ctl', { action: 'disconnect' }); this._status.textContent = 'Disconnected'; }
    catch (e) { this.log(`Disconnect error: ${e.message}`); }
  }

  async sendCmd(params) {
    try { await this.ws.call('mcumgr.cmd', params); }
    catch (e) { this.log(`SMP ${params.op} error: ${e.message}`); }
  }

  _renderSlots(images) {
    this._slots.replaceChildren();
    for (const sl of images) {
      const row = document.createElement('div');
      row.className = 'mble-slot';
      const flags = [
        sl.active ? '<span class="mble-badge ok">active</span>' : '',
        sl.confirmed ? '<span class="mble-badge ok">confirmed</span>' : '',
        sl.pending ? '<span class="mble-badge warn">pending</span>' : '',
        sl.bootable ? '<span class="mble-badge">bootable</span>' : '',
      ].join('');
      row.innerHTML = `<span>img${sl.image ?? 0}/slot${sl.slot} <b>v${sl.version || '?'}</b></span>`
        + `<span class="dim">${(sl.hash || '').slice(0, 16)}…</span>${flags}`;
      if (sl.hash) {
        if (!sl.active && !sl.pending) {
          const bt = document.createElement('button');
          bt.type = 'button'; bt.className = 'pane-btn'; bt.textContent = 'Mark Test';
          bt.addEventListener('click', () => this.sendCmd({ op: 'test', hash: sl.hash }));
          row.appendChild(bt);
        }
        if (!sl.confirmed) {
          const bc = document.createElement('button');
          bc.type = 'button'; bc.className = 'pane-btn'; bc.textContent = 'Confirm';
          bc.addEventListener('click', () => this.sendCmd({ op: 'confirm', hash: sl.hash }));
          row.appendChild(bc);
        }
      }
      this._slots.appendChild(row);
    }
  }

  async scanFiles() {
    const found = [];
    await listBinFiles('sd:/', '/api/sd/files/', found);
    await listBinFiles('lfs:/', '/api/fs/', found);
    this._files.replaceChildren();
    if (!found.length) {
      this._files.innerHTML = '<div class="dim" style="padding:6px 8px">No .bin files on SD or LittleFS (or pick a local .bin above).</div>';
      return;
    }
    for (const f of found) {
      const b = document.createElement('button');
      b.type = 'button'; b.className = 'mble-item';
      b.innerHTML = `<span>${f.path}</span><span class="dim">${fmtBytes(f.size)}</span>`;
      b.addEventListener('click', () => {
        this._path.value = f.path;
        for (const x of this._files.querySelectorAll('.mble-item')) x.classList.toggle('sel', x === b);
      });
      this._files.appendChild(b);
    }
  }

  async flashFromDevice() {
    const path = this._path.value.trim();
    if (!path) { this.log('Select or enter a sd:/ or lfs:/ .bin path first.'); return; }
    this._bar.style.width = '0%';
    try {
      const r = await this.ws.call('mcumgr.upload', {
        action: 'start',
        path,
        image: Number(this.el.querySelector('.b-img').value) || 0,
        test: this.el.querySelector('.b-test').checked,
        confirm: this.el.querySelector('.b-confirm').checked,
        reset: this.el.querySelector('.b-rst').checked,
      });
      this.log(`Started on-board BLE OTA (${path}): ${JSON.stringify(r)}`);
    } catch (e) { this.log(`OTA start error: ${e.message}`); }
  }

  async streamLocalFile() {
    if (!this._localBytes?.length) { this.log('Choose a local .bin file first.'); return; }
    if (this._streaming) return;
    this._streaming = true;
    this._abortStream = false;
    const fw = this._localBytes;
    const img = Number(this.el.querySelector('.b-img').value) || 0;
    const wantTest = this.el.querySelector('.b-test').checked;
    const wantConf = this.el.querySelector('.b-confirm').checked;
    const wantRst = this.el.querySelector('.b-rst').checked;
    try {
      const sha = await sha256Hex(fw);
      const begin = { action: 'begin', size: fw.length, image: img };
      if (sha) begin.sha256 = sha;
      await this.ws.call('mcumgr.upload', begin);
      const t0 = performance.now();
      let off = 0;
      this.log(`Streaming ${this._localName} (${fw.length} B) over BLE…`);
      while (off < fw.length) {
        if (this._abortStream) { await this.ws.call('mcumgr.upload', { action: 'abort' }); this.log('Stream aborted.'); return; }
        const piece = fw.subarray(off, Math.min(fw.length, off + CHUNK_BYTES));
        const wait = this._waitEvt(['mcumgr.chunk.done', 'mcumgr.down'], 30000);
        await this.ws.call('mcumgr.upload', { action: 'chunk', off, b64: bytesToBase64(piece) });
        const ev = await wait;
        if (ev.topic !== 'mcumgr.chunk.done' || (ev.data?.rc ?? -1) < 0) {
          throw new Error(`chunk failed at ${off}: ${JSON.stringify(ev)}`);
        }
        off = Number(ev.data.off);
        const pct = (100 * off) / fw.length;
        this._bar.style.width = `${pct.toFixed(1)}%`;
      }
      const sec = Math.max((performance.now() - t0) / 1000, 0.001);
      this.log(`Uploaded ${fw.length} B in ${sec.toFixed(2)}s (${(fw.length / sec / 1024).toFixed(2)} KiB/s)`);

      const listWait = this._waitEvt(['mcumgr.rsp'], 15000);
      await this.ws.call('mcumgr.cmd', { op: 'list' });
      const lr = (await listWait).data;
      const slot1 = (lr.images || []).find((s) => s.slot === 1 && s.hash);
      if (slot1 && (wantTest || wantConf)) {
        const w2 = this._waitEvt(['mcumgr.rsp'], 15000);
        await this.ws.call('mcumgr.cmd', { op: wantConf ? 'confirm' : 'test', hash: slot1.hash });
        await w2;
      }
      if (wantRst) {
        await this.ws.call('mcumgr.cmd', { op: 'reset' });
        this.log('Sent OS Reset to target.');
      }
    } catch (e) {
      this.log(`Stream OTA error: ${e.message}`);
    } finally {
      this._streaming = false;
    }
  }

  async abortUpload() {
    this._abortStream = true;
    try { await this.ws.call('mcumgr.upload', { action: 'abort' }); this.log('Aborted.'); }
    catch (e) { this.log(`Abort: ${e.message}`); }
  }
}

export function register(app) {
  ensureStyle();
  app.registerEditorTab?.(TAB_PATH, {
    title: 'MCUmgr BLE Flasher',
    create: (el, ctx) => new McumgrBleTab(el, ctx),
  });
  app.registerPexMenuItems?.('mcumgr_ble', [
    { act: 'mcumgr-ble', label: 'MCUmgr BLE Flasher…', icon: 'upload' },
  ], (act) => {
    if (act === 'mcumgr-ble') app.openEditorTab?.(TAB_PATH);
  });
}

export function unregister(app) {
  app.unregisterPexMenuItems?.('mcumgr_ble');
  app.unregisterEditorTab?.(TAB_PATH);
}
