// Devices and their plugins: discovered from telemetry, loaded only when
// looked at, and taken apart again when they are not.
//
//   discovered   a running script publishes profile.<x>.telemetry; the
//                registry names a plugin and the device's windows are
//                REGISTERED -- they appear in the window picker. Nothing is
//                fetched yet.
//   mounted      one of those windows comes on screen: the plugin module is
//                imported (once per type; ES modules are cached by the
//                browser), its stylesheet linked, the window built.
//   unmounted    the window is parked or closed: its DOM is emptied, every
//                subscription it made is dropped through its bus scope, and
//                the stylesheet goes with the type's last mounted window.
//   gone         profile.<name>.gone removes that device's windows at once,
//                including one that is on screen. An address picks one
//                device (Anker). Without one, the device is the one keyed
//                by profile.<name>.telemetry. Silence still does the same
//                after GONE_MS, but only once none of them are open.
//
// "Unloading" cannot mean evicting the module -- no browser does that -- so
// it means nothing of the plugin remains wired to the page: no DOM, no
// listener, no stylesheet. That is the part that costs anything.

import { pluginFor, deviceKey, DEFAULT_WINDOWS } from './registry.js';
import { BUILTIN_KINDS } from './windows.js';
import { packedUrl } from '../packurl.js';

const GONE_MS = 30000;
const RESYNC_COOLDOWN_MS = 2000;

class LazyWindow {
  constructor(host, dev, spec, el) {
    this.host = host;
    this.dev = dev;
    this.spec = spec;
    this.el = el;
    this.inst = null;
    this._gen = 0;
    this._onSample = (s) => this.inst?.update?.(s);
  }

  async onShow() {
    const gen = ++this._gen;
    const plugin = await this.host.load(this.dev.plugin);
    if (gen !== this._gen || this.inst) return;       // hidden again while loading
    this.scope = this.host.app.bus.owner();
    const Kind = plugin.windows?.[this.spec.kind] || BUILTIN_KINDS[this.spec.kind];
    this.el.replaceChildren();
    this.inst = new Kind(this.el, {
      app: this.host.app,
      ws: this.host.app.ws,
      bus: this.scope,
      device: this.dev,
      plugin,
      log: (s, t) => this.host.app.log(s, t),
    });
    // made after the app wired its keys: hand them over now (a table's
    // cell cursor, Enter for its cell menu)
    if (this.host.app.keys) this.inst.attachKeys?.(this.host.app.keys);
    this.host.cssAcquire(this.dev.plugin, plugin);
    this.dev.listeners.add(this._onSample);
    if (this.dev.seen) this.inst.update?.(this.dev.sample);
  }

  onHide() {
    this._gen++;
    if (!this.inst) return;
    this.inst.unmount?.();
    this.dev.listeners.delete(this._onSample);
    this.scope.dispose();
    this.el.replaceChildren();
    this.inst = null;
    this.host.cssRelease(this.dev.plugin);
  }

  render(t) { this.inst?.render?.(t); }
  attachKeys(keys) { this.inst?.attachKeys?.(keys); }
  get mounted() { return !!this.inst; }
}

export class DeviceHost {
  constructor(app) {
    this.app = app;
    this.devices = new Map();          // key -> device
    this._modules = new Map();         // plugin id -> Promise<module>
    this._revs = new Map();            // plugin id -> cache-bust rev for live reload
    this._css = new Map();             // plugin id -> { link, count }
    this._resyncAt = new Map();        // addr key -> last anker.snapshot request timestamp
    this._deferred = new Map();        // key -> { topic, ev, pexUiId } waiting on initial ui.list
    this._graceUntil = 0;
    this.scope = app.bus.owner();
    this.scope.on('profile.*', (d, topic) => this._onEvent(topic, d));
    this.scope.on('ui.added', (u) => this._onUiAdded(u), { passive: true });
    this.scope.on('_open', () => this.requestSnapshot());
    this.scope.on('_close', () => this.clearAll('connection closed'));
    this._timer = setInterval(() => this._sweep(), 5000);
    this._timer.unref?.();
    if (app.ws?.connected) this.requestSnapshot();
  }

  // Ask the gateway's Anker driver (if loaded) for a full snapshot of every
  // connected device (or one address). Silently ignored when not loaded.
  requestSnapshot(addr = '') {
    const ws = this.app?.ws;
    if (!ws?.connected || typeof ws.call !== 'function') return Promise.resolve(null);
    return ws.call('anker.snapshot', addr ? { device: addr } : {}).catch(() => null);
  }

  _requestResync(addr = '') {
    const key = addr ? String(addr).replace(/[^A-Za-z0-9]/g, '').toUpperCase() : '*';
    const now = Date.now();
    const last = this._resyncAt.get(key) || 0;
    if (now - last < RESYNC_COOLDOWN_MS) return false;
    this._resyncAt.set(key, now);
    this.requestSnapshot(addr);
    return true;
  }

  // Suppress stale-device eviction after wake/reconnect until fresh telemetry arrives.
  pauseEviction(ms = 15000) {
    const dur = Math.max(0, Number(ms) || 0);
    this._graceUntil = Math.max(this._graceUntil, Date.now() + dur);
  }

  // Tear down listeners, sweep timer, stylesheets, and registered device windows.
  dispose() {
    clearInterval(this._timer);
    this._timer = 0;
    this.scope?.dispose?.();
    for (const dev of this.devices.values()) {
      for (const id of dev.windows.keys()) this.app.removeWindow?.(id);
    }
    this.devices.clear();
    this._resyncAt.clear();
    this._deferred.clear();
    for (const c of this._css.values()) c.link?.remove?.();
    this._css.clear();
  }

  // A plugin's module; the generic plugin has none. Imported once (or re-imported on reloadPlugin).
  load(entry) {
    if (!entry.module) return Promise.resolve(entry);
    if (!this._modules.has(entry.id)) {
      // Through app.features when there is one: packed, a plugin is its own
      // feature (dev-anker, ...) and its pack is fetched now.
      const rev = this._revs.get(entry.id) || null;
      const base = new URL(entry.module, import.meta.url).href;
      const imp = this.app.features
        ? this.app.features.import(base, rev ? { rev } : {})
        : import(rev ? `${base}?v=${encodeURIComponent(String(rev))}` : base);
      this._modules.set(entry.id, imp
        .then((m) => ({ ...entry, ...m }))
        .catch((e) => {
          this._modules.delete(entry.id);   // let a later open retry
          this.app.log('!', `plugin ${entry.id}: ${e.message}`);
          return entry;                     // fall back to the built-in windows
        }));
    }
    return this._modules.get(entry.id);
  }

  cssAcquire(entry, plugin) {
    if (!plugin.css) return;
    let c = this._css.get(entry.id);
    if (!c) {
      const link = document.createElement('link');
      link.rel = 'stylesheet';
      const raw = packedUrl(new URL(plugin.css, new URL(entry.module, import.meta.url)).href);
      const rev = this._revs.get(entry.id);
      link.href = (rev && !raw.startsWith('blob:'))
        ? `${raw}${raw.includes('?') ? '&' : '?'}v=${encodeURIComponent(String(rev))}`
        : raw;
      link.dataset.plugin = entry.id;
      document.head.appendChild(link);
      c = { link, count: 0 };
      this._css.set(entry.id, c);
    }
    c.count++;
  }

  cssRelease(entry) {
    const c = this._css.get(entry.id);
    if (!c) return;
    if (--c.count <= 0) {
      c.link.remove();
      this._css.delete(entry.id);
    }
  }

  _uiHost() {
    return this.app?.pexUi || this.app?._peerRow?.uiHost || null;
  }

  _hasPexUi(pexUiId) {
    if (typeof pexUiId !== 'string' || !pexUiId) return false;
    const host = this._uiHost();
    if (!host) return false;
    if (typeof host.has === 'function') return host.has(pexUiId);
    if (host.loaded && typeof host.loaded.has === 'function') return host.loaded.has(pexUiId);
    return false;
  }

  _dropRedundantForPexUi(pexUiId) {
    if (!pexUiId) return;
    for (const [key, item] of [...this._deferred]) {
      if (item.pexUiId === pexUiId) this._deferred.delete(key);
    }
    for (const [key, dev] of [...this.devices]) {
      if (dev.pexUi !== pexUiId) continue;
      for (const id of dev.windows.keys()) this.app.removeWindow?.(id);
      this.devices.delete(key);
    }
  }

  onPexUiAdded(id) {
    if (typeof id === 'string' && id) this._dropRedundantForPexUi(id);
  }

  onPexUiSynced() {
    if (!this._deferred.size) return;
    const pending = [...this._deferred.values()];
    this._deferred.clear();
    for (const item of pending) {
      if (item.pexUiId && this._hasPexUi(item.pexUiId)) continue;
      this._onEvent(item.topic, item.ev);
    }
  }

  _onUiAdded(u) {
    const id = typeof u?.id === 'string' ? u.id : '';
    if (id) this.onPexUiAdded(id);
  }

  _onEvent(topic, d) {
    const gone = /^profile\.(.+)\.gone$/.exec(topic);
    if (gone) {
      this._retire(gone[1], d);
      return;
    }
    if (!topic.endsWith('.telemetry') || !d || typeof d !== 'object') return;
    // Strip delta/heartbeat protocol metadata so UnclassifiedWindow never displays them.
    const { delta, full, seq, hb, ...fields } = d;
    const key = deviceKey(topic, fields);
    let dev = this.devices.get(key);
    const pexUiId = (topic === 'profile.anker.telemetry' && typeof fields.pex_ui === 'string' && fields.pex_ui)
      ? fields.pex_ui
      : '';
    if (pexUiId && this._hasPexUi(pexUiId)) {
      this._deferred.delete(key);
      if (dev) {
        for (const id of dev.windows.keys()) this.app.removeWindow?.(id);
        this.devices.delete(key);
      }
      return;
    }
    // Wait for the initial ui.list sync before registering a legacy fallback
    // window for a device that advertises a dedicated PEX UI, preventing a
    // startup race where telemetry arrives before ui.list completes.
    if (pexUiId && !dev && this._uiHost()?.synced === false) {
      const prev = this._deferred.get(key);
      if (!prev || full === true || delta !== true) {
        this._deferred.set(key, { topic, ev: d, pexUiId });
      } else if (hb !== true) {
        this._deferred.set(key, { topic, ev: { ...prev.ev, ...fields }, pexUiId });
      }
      return;
    }
    const now = Date.now();

    if (full === true) {
      if (!dev) {
        const plugin = pluginFor(topic, fields);
        const name = plugin.name(fields, topic);
        dev = {
          key, plugin, topic, addr: fields.addr || '', pexUi: pexUiId, sample: {}, seen: 0, gone: false,
          hasFull: true, seq: seq ?? null, resyncAt: 0,
          name: this._uniqueName(name, fields.addr), listeners: new Set(), windows: new Map(),
        };
        this.devices.set(key, dev);
        this._register(dev);
      } else if (pexUiId) {
        dev.pexUi = pexUiId;
      }
      dev.sample = { ...fields };
      dev.hasFull = true;
      dev.seq = seq ?? null;
      dev.resyncAt = 0;
      dev.seen = now;
      dev.gone = false;
      for (const fn of dev.listeners) fn(dev.sample);
      return;
    }

    if (delta === true) {
      if (!dev || !dev.hasFull) {
        // Never register a half-populated device from a delta; request a full snapshot.
        this._requestResync(fields.addr || '');
        return;
      }
      if (hb === true) {
        if (seq != null && dev.seq != null && seq !== dev.seq) {
          dev.resyncAt = now;
          this._requestResync(dev.addr || fields.addr || '');
        }
        dev.seen = now;
        dev.gone = false;
        return;
      }
      const seqNum = typeof seq === 'number' ? seq : null;
      const expected = typeof dev.seq === 'number' ? dev.seq + 1 : null;
      if (seqNum != null && expected != null && seqNum !== expected) {
        if (seqNum > dev.seq) {
          dev.sample = { ...dev.sample, ...fields };
          dev.seq = seqNum;
          dev.seen = now;
          dev.gone = false;
          for (const fn of dev.listeners) fn(dev.sample);
        } else {
          dev.seen = now;
          dev.gone = false;
        }
        dev.resyncAt = now;
        this._requestResync(dev.addr || fields.addr || '');
        return;
      }
      dev.sample = { ...dev.sample, ...fields };
      if (seqNum != null) dev.seq = seqNum;
      dev.seen = now;
      dev.gone = false;
      for (const fn of dev.listeners) fn(dev.sample);
      return;
    }

    // Legacy payload (neither full nor delta): shallow merge for Pinecil, WS2812, old firmware.
    if (!dev) {
      const plugin = pluginFor(topic, fields);
      const name = plugin.name(fields, topic);
      dev = {
        key, plugin, topic, addr: fields.addr || '', pexUi: pexUiId, sample: {}, seen: 0, gone: false,
        hasFull: true, seq: null, resyncAt: 0,
        name: this._uniqueName(name, fields.addr), listeners: new Set(), windows: new Map(),
      };
      this.devices.set(key, dev);
      this._register(dev);
    } else if (pexUiId) {
      dev.pexUi = pexUiId;
    }
    dev.sample = { ...dev.sample, ...fields };
    dev.seen = now;
    dev.gone = false;
    for (const fn of dev.listeners) fn(dev.sample);
  }

  // Two C1000s must not share a picker group: add the address's tail.
  _uniqueName(name, addr) {
    const clash = [...this.devices.values()].some((x) => x.name === name);
    return clash && addr ? `${name} (${addr.slice(-5)})` : name;
  }

  _register(dev) {
    const specs = dev.plugin.windows || DEFAULT_WINDOWS;
    for (const spec of specs) {
      const id = `${dev.plugin.id}.${spec.kind}@${dev.key}`;
      const win = this.app.addWindow(id, {
        // short is what a picker shows CLOSED: with two devices, "Controls"
        // alone does not say whose -- so it carries the device name too.
        title: `${dev.name} · ${spec.title}`, group: dev.name, short: `${dev.name} · ${spec.title}`,
      }, (el) => new LazyWindow(this, dev, spec, el));
      dev.windows.set(id, win);
    }
    this.app.log('device', `${dev.name} discovered — open it from any window's picker`);
  }

  // profile.<name>.gone drops the windows now, even if one is open.
  // The tile keeps the pane id, so the next session lands there.
  // A bare gone does not match a device that has an address: that key is
  // the topic, and the device's key is the address.
  _retire(name, d) {
    const topic = `profile.${name}.telemetry`;
    const addr = d && typeof d.addr === 'string' ? d.addr : '';
    const dev = this.devices.get(deviceKey(topic, addr ? { addr } : {}));
    if (!dev || (!addr && dev.addr)) return;
    for (const id of dev.windows.keys()) this.app.removeWindow(id);
    this.devices.delete(dev.key);
    this.app.log('device', `${dev.name} stopped — its windows were removed`);
  }

  // Live-reload a device plugin (e.g. 'anker' for dev-anker -> anker-pps & anker-scp)
  // without dropping discovered devices or telemetry state.
  async reloadPlugin(prefixOrId, rev = null) {
    const stamp = rev || Date.now();
    const match = (pid) => !prefixOrId || pid === prefixOrId || pid.startsWith(`${prefixOrId}-`);
    for (const pid of [...this._modules.keys()]) {
      if (match(pid)) this._modules.delete(pid);
    }
    const remounted = [];
    for (const dev of this.devices.values()) {
      if (!match(dev.plugin.id)) continue;
      this._revs.set(dev.plugin.id, stamp);
      for (const [id, lw] of dev.windows) {
        if (!lw.mounted) continue;
        let saved;
        try { saved = lw.inst?.saveState?.(); } catch {}
        lw.onHide();
        await lw.onShow();
        if (saved !== undefined) {
          try { lw.inst?.restoreState?.(saved); } catch {}
        }
        remounted.push(id);
      }
    }
    return remounted;
  }

  // Connection dropped or switched to another gateway: deregister and unload
  // every device window (even ones currently open) so stale devices never
  // linger across disconnects or reconnects.
  clearAll(reason = 'disconnected') {
    this._deferred.clear();
    if (!this.devices.size) return;
    const names = [];
    for (const dev of this.devices.values()) {
      for (const id of dev.windows.keys()) this.app.removeWindow(id);
      names.push(dev.name);
    }
    this.devices.clear();
    this.app.log('device', `${names.join(', ')} removed (${reason})`);
  }

  _sweep() {
    const now = Date.now();
    if (now < this._graceUntil) return;
    for (const [key, dev] of this.devices) {
      if (!dev.seen || now - dev.seen < GONE_MS) continue;
      dev.gone = true;
      const onScreen = [...dev.windows.values()].some((w) => w.mounted);
      if (onScreen) continue;          // say "not heard for N s" until closed
      for (const id of dev.windows.keys()) this.app.removeWindow(id);
      this.devices.delete(key);
      this.app.log('device', `${dev.name} went quiet — its windows were removed`);
    }
  }
}
