// Unified USB Meter PEX UI Entrypoint (`js/pexui/usb_meter/index.js`).
//
// Loaded on demand by uihost.js (or via `usb_meter_adv`).
// Core windows — Hub (`usb_meter`), Meter Readout (`usb_meter.readout`),
// USB-PD Analyzer (`usb_meter.pd`), Trigger (`usb_meter.trigger`), and
// DFU Flasher (`usb_meter.flasher`) — load ZERO graphing/tsgraph code.
//
// Meter Graph (`usb_meter.graph`) and the Logging dialog (`LogDialog`)
// dynamically import `./graph.js` (and `../../libs/tsgraph.js`) ONLY when
// the user actually opens them.

import { acquireStyle, releaseStyle } from './styles.js';
import { UsbMeterStore, WIN_IDS } from './state.js';
import { UsbMeterHubWindow } from './windows/hub-win.js';
import { UsbMeterReadoutWindow } from './windows/readout-win.js';
import { UsbMeterPdWindow } from './windows/pd-win.js';
import { UsbMeterTriggerWindow } from './windows/trigger-win.js';
import { UsbMeterFlasherWindow } from './windows/flasher-win.js';

const instances = new WeakMap();

const loadGraphBundle = () => import('./graph-bundle.js');

export class LazyGraphWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._disposed = false;
    this._loading = false;
    this._real = null;
    this._keys = null;
    this._releaseTsStyle = null;
    this._renderPlaceholder('Meter Graph loads on demand when opened.', false);
  }

  get chart() {
    return this._real?.chart || null;
  }

  _renderPlaceholder(msg, busy, err = false) {
    if (!this.el || this._real || this._disposed) return;
    this.el.innerHTML =
      `<div class="um-pane" style="align-items:center;justify-content:center;padding:16px;text-align:center;gap:8px">` +
      `<div class="${err ? 'um-err' : 'dim'}"></div>` +
      `<button type="button" class="pane-btn um-g-lazy-btn"${busy ? ' disabled' : ''}>${busy ? 'Loading…' : (err ? 'Retry Load Graph' : 'Load Meter Graph')}</button>` +
      `</div>`;
    const msgEl = this.el.querySelector('div > div');
    if (msgEl) msgEl.textContent = msg;
    this.el.querySelector('.um-g-lazy-btn')?.addEventListener('click', () => {
      this._ensureLoaded();
    });
  }

  async _ensureLoaded() {
    if (this._real || this._loading || this._disposed) return this._real;
    this._loading = true;
    this._renderPlaceholder('Loading Meter Graph & tsgraph…', true);
    try {
      const mod = await this.store.ensureGraphBundle();
      if (this._disposed) return null;
      if (typeof mod?.acquireTsGraphStyle === 'function') {
        mod.acquireTsGraphStyle();
        this._releaseTsStyle = typeof mod.releaseTsGraphStyle === 'function' ? mod.releaseTsGraphStyle : null;
      }
      if (typeof mod?.UsbMeterGraphWindow !== 'function') {
        throw new Error('Missing UsbMeterGraphWindow in graph bundle');
      }
      this.el.innerHTML = '';
      this._real = new mod.UsbMeterGraphWindow(this.el, this.store);
      if (this._keys) this._real.attachKeys?.(this._keys);
      if (this._visible) {
        this._real.onShow?.();
        this._real.render?.();
        if (typeof requestAnimationFrame === 'function') {
          requestAnimationFrame(() => {
            if (!this._disposed && this._visible && this._real) {
              this._real.onResize?.();
              this._real.render?.();
            }
          });
        }
      }
      return this._real;
    } catch (err) {
      if (!this._disposed) {
        this._renderPlaceholder(`Failed to load Meter Graph: ${err?.message || err}`, false, true);
      }
      return null;
    } finally {
      this._loading = false;
    }
  }

  onShow() {
    this._visible = true;
    if (this._real) {
      this._real.onShow?.();
      this._real.render?.();
      return;
    }
    const src = this.store.getSource?.();
    if (src?.kind === 'meter') {
      this.store.acquireLease?.('graph', src.devId, { wantPd: !!this.store.graphPdVisible });
    }
    this._ensureLoaded();
  }

  onHide() {
    this._visible = false;
    if (this._real) {
      this._real.onHide?.();
    } else {
      this.store.releaseLease?.('graph');
    }
  }

  onResize() {
    this._real?.onResize?.();
  }

  render(t) {
    this._real?.render?.(t);
  }

  attachKeys(keys) {
    this._keys = keys;
    this._real?.attachKeys?.(keys);
  }

  context() {
    return this._real?.context?.();
  }

  openChannelPicker(anchor) {
    if (this._real) return this._real.openChannelPicker?.(anchor);
    this._ensureLoaded().then((r) => { if (this._visible) r?.openChannelPicker?.(anchor); });
  }

  openSettings() {
    if (this._real) return this._real.openSettings?.();
    this._ensureLoaded().then((r) => { if (this._visible) r?.openSettings?.(); });
  }

  openLimits() {
    if (this._real) return this._real.openLimits?.();
    this._ensureLoaded().then((r) => { if (this._visible) r?.openLimits?.(); });
  }

  dispose() {
    this._disposed = true;
    this._visible = false;
    try {
      if (this._real) this._real.dispose?.();
      else this.store.releaseLease?.('graph');
    } finally {
      this._real = null;
      if (this._releaseTsStyle) {
        try { this._releaseTsStyle(); } catch {}
        this._releaseTsStyle = null;
      }
    }
  }
}

export function register(app, savedState) {
  if (!app) throw new Error('usb_meter register(app): app is required');
  if (instances.has(app)) unregister(app);

  acquireStyle();

  const store = new UsbMeterStore(app, {
    createReadout:   (el, st) => new UsbMeterReadoutWindow(el, st),
    createGraph:     (el, st) => new LazyGraphWindow(el, st),
    createPd:        (el, st) => new UsbMeterPdWindow(el, st),
    createTrigger:   (el, st) => new UsbMeterTriggerWindow(el, st),
    createFlasher:   (el, st) => new UsbMeterFlasherWindow(el, st),
    loadGraphBundle,
  });
  instances.set(app, store);

  if (savedState !== undefined) store.restoreState(savedState);

  app.addWindow?.(
    WIN_IDS.HUB,
    { title: 'USB Meters', short: 'USB Meters', group: 'USB Meters' },
    (el) => new UsbMeterHubWindow(el, store),
  );

  if (app.ws?.connected) {
    store.refreshAll();
  }
  return store;
}

export function unregister(app) {
  const store = instances.get(app);
  if (!store) return;
  instances.delete(app);
  try {
    store.dispose();
  } finally {
    app?.removeWindow?.(WIN_IDS.HUB);
    releaseStyle();
  }
}

export function saveState(app) {
  return instances.get(app)?.saveState();
}

export function restoreState(app, state) {
  instances.get(app)?.restoreState(state);
}
