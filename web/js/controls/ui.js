// Lightweight boot-loaded BTGW UI Framework facade exposed on `app.ui`.
// Gives every core window and PEX UI zero-overhead access to standardized
// MenuBar, Grid, confirm dialogs, floating Dialogs, adaptive toggle panels,
// and inline sprite icons.

import { MenuBar } from './menubar.js';
import { Grid } from './grid.js';
import { BlockGroups, createBlockGroups } from './blockgroups.js';
import { ToggleSwitch, createSwitch } from './switches.js';
import { SegmentedControl, createSegmented } from './segmented.js';
import { Stepper, createStepper } from './stepper.js';
import { TimerControl, createTimer, formatTimerHMS } from './timer.js';
import { askConfirm } from './confirm.js';
import { Dialog } from '../modals/dialog.js';

const NARROW_MOBILE_MQ = '(max-width: 767px)';

export function isNarrowMobile() {
  if (typeof window === 'undefined') return false;
  if (typeof window.matchMedia === 'function') return window.matchMedia(NARROW_MOBILE_MQ).matches;
  return Number(window.innerWidth) > 0 && window.innerWidth <= 767;
}

// Adaptive toggle detail panel:
// - Narrow phone (<= 767px): mounts inline directly below its menu tickbox inside
//   the open bottom sheet (.mi-detail) so output is visible without stacking modals.
// - Wide screens (>= 768px — desktop, tablet, unfolded fold): mounts in a separate
//   floating draggable Dialog with a header and × close button.
export class AdaptivePanel {
  constructor(app, { id, title, content, className, onOpen, onClose } = {}) {
    this._app = app;
    this._id = id;
    this._title = title || '';
    this._content = content || null;
    this._className = className || '';
    this._onOpen = onOpen || null;
    this._onClose = onClose || null;
    this._open = false;
    this._inlineHost = null;
    this._dlg = null;
    this._moving = false;
    this._mq = typeof window !== 'undefined' && typeof window.matchMedia === 'function'
      ? window.matchMedia(NARROW_MOBILE_MQ)
      : null;
    this._onMqChange = () => { if (this._open) this._place(false); };
    this._mq?.addEventListener?.('change', this._onMqChange);
  }

  get isOpen() { return this._open; }
  get dialog() { return this._dlg; }
  get inlineHost() { return this._inlineHost; }

  widgetItem(widgetId) {
    return { widget: widgetId, render: (host) => this.attachInline(host) };
  }

  attachInline(host) {
    this._inlineHost = host;
    if (!host) return;
    host.classList?.add?.('mi-detail');
    this._place(false);
  }

  _ensureDialog() {
    if (this._dlg) return this._dlg;
    const d = new Dialog({ id: this._id, title: this._title });
    if (this._className) {
      for (const cls of this._className.split(/\s+/).filter(Boolean)) {
        d._overlay?.classList?.add?.(cls);
      }
    }
    d.onClose = () => {
      if (this._moving) return;
      if (this._open) {
        this._open = false;
        if (this._inlineHost) this._inlineHost.hidden = true;
        this._onClose?.();
      }
    };
    this._dlg = this._app?.registerDialog ? this._app.registerDialog(d) : d;
    return this._dlg;
  }

  _place(scrollIntoView) {
    const narrow = isNarrowMobile();
    if (!this._open) {
      if (this._inlineHost) this._inlineHost.hidden = true;
      if (this._dlg?.isOpen) {
        this._moving = true;
        try { this._dlg.close(); } finally { this._moving = false; }
      }
      return;
    }
    if (narrow) {
      if (this._dlg?.isOpen) {
        this._moving = true;
        try { this._dlg.close(); } finally { this._moving = false; }
      }
      if (this._inlineHost) {
        if (this._content && this._content.parentNode !== this._inlineHost) {
          this._inlineHost.appendChild(this._content);
        }
        this._inlineHost.hidden = false;
        if (scrollIntoView) {
          setTimeout(() => this._inlineHost?.scrollIntoView?.({ block: 'nearest' }), 0);
        }
      }
    } else {
      if (this._inlineHost) this._inlineHost.hidden = true;
      const dlg = this._ensureDialog();
      if (this._content && dlg.body && this._content.parentNode !== dlg.body) {
        dlg.body.appendChild(this._content);
      }
      if (!dlg.isOpen) dlg.open();
    }
  }

  open() {
    const wasOpen = this._open;
    this._open = true;
    this._place(true);
    if (!wasOpen) this._onOpen?.();
  }

  close() {
    if (!this._open) return;
    this._open = false;
    if (this._inlineHost) this._inlineHost.hidden = true;
    if (this._dlg?.isOpen) {
      this._moving = true;
      try { this._dlg.close(); } finally { this._moving = false; }
    }
    this._onClose?.();
  }

  toggle() {
    if (this._open) this.close();
    else this.open();
  }

  sync() {
    this._place(false);
  }

  destroy() {
    this._mq?.removeEventListener?.('change', this._onMqChange);
    this._open = false;
    if (this._dlg) {
      this._moving = true;
      try { this._dlg.destroy(); } finally { this._moving = false; }
      this._app?.unregisterDialog?.(this._dlg);
      this._dlg = null;
    }
  }
}

export function iconHtml(id) {
  return `<svg class="btgw-ico" aria-hidden="true"><use href="#i-${id}" xlink:href="#i-${id}"/></svg>`;
}

export function createUiKit(app) {
  return {
    MenuBar,
    Grid,
    BlockGroups,
    ToggleSwitch,
    SegmentedControl,
    Stepper,
    TimerControl,
    Dialog,
    AdaptivePanel,
    isNarrowMobile,
    icon: iconHtml,
    createMenuBar: (opts) => new MenuBar(app, { icon: iconHtml, ...opts }),
    createGrid: (table, opts) => new Grid(table, opts),
    createBlockGroups: (opts) => createBlockGroups(opts),
    createSwitch: (opts) => createSwitch(opts),
    createSegmented: (opts) => createSegmented(opts),
    createStepper: (opts) => createStepper(opts),
    createTimer: (opts) => createTimer(opts),
    formatTimerHMS,
    createDialog: (opts) => {
      const d = new Dialog(opts);
      return app?.registerDialog ? app.registerDialog(d) : d;
    },
    createAdaptivePanel: (opts) => new AdaptivePanel(app, opts),
    confirm: (opts) => askConfirm(app, opts),
    startJob: (title, opts) => (app?.startJob ? app.startJob(title, opts) : null),
    registerHints: (contextId, hints, opts) => {
      if (app?.keys?.registerHints) return app.keys.registerHints(contextId, hints, opts);
      // Queued if called before app._initKeys() finishes during boot.
      (app._pendingHints ||= []).push([contextId, hints, opts]);
      return () => {
        if (app?.keys?.unregisterHints) app.keys.unregisterHints(contextId);
        else if (app?._pendingHints) app._pendingHints = app._pendingHints.filter(([id]) => id !== contextId);
      };
    },
    unregisterHints: (contextId) => app?.keys?.unregisterHints?.(contextId),
    refreshHints: () => app?.keys?.refreshHint?.(),
  };
}
