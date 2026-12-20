// Unified USB Meter PEX UI Entrypoint (`js/pexui/usb_meter/index.js`).
//
// Loaded on demand by uihost.js when usb_meter.pex calls:
//   pex_ui_register("usb_meter", "USB Meters", "js/pexui/usb_meter/index.js")
//
// Fully compatible with both the local App and PeerApp (multiple instances can
// run side-by-side without sharing globals, never assumes app.keys exists, and
// tears down every window, bus listener, timer, dialog, and style cleanly).

import { acquireStyle, releaseStyle } from './styles.js';
import { UsbMeterStore, WIN_IDS } from './state.js';
import { UsbMeterHubWindow } from './windows/hub-win.js';
import { UsbMeterReadoutWindow } from './windows/readout-win.js';
import { UsbMeterGraphWindow } from './windows/graph-win.js';
import { UsbMeterPdWindow } from './windows/pd-win.js';
import { UsbMeterTriggerWindow } from './windows/trigger-win.js';
import { UsbMeterFlasherWindow } from './windows/flasher-win.js';
import { LogDialog } from './modals/log-dialog.js';

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('usb_meter register(app): app is required');
  if (instances.has(app)) unregister(app);

  acquireStyle();

  const store = new UsbMeterStore(app, {
    createReadout:   (el, st) => new UsbMeterReadoutWindow(el, st),
    createGraph:     (el, st) => new UsbMeterGraphWindow(el, st),
    createPd:        (el, st) => new UsbMeterPdWindow(el, st),
    createTrigger:   (el, st) => new UsbMeterTriggerWindow(el, st),
    createFlasher:   (el, st) => new UsbMeterFlasherWindow(el, st),
    createLogDialog: (st) => new LogDialog(st),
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
