// Standardized keyboard navigation & Y-axis channel picker for tsgraph.
// Works identically inside BTGW (integrating with app.popover & app.keys.nav)
// and in standalone HTML / unit-test environments with zero external deps.

const DEFAULT_PAN_FRAC = 0.2;
const FAST_PAN_FRAC = 0.5;
const DEFAULT_ZOOM_STEP = 1.4;

function isTextInput(el) {
  if (!el) return false;
  if (el.isContentEditable) return true;
  const tag = String(el.tagName || '').toUpperCase();
  if (tag === 'TEXTAREA') return true;
  if (tag === 'INPUT') {
    const t = String(el.type || 'text').toLowerCase();
    return !['checkbox', 'radio', 'range', 'button', 'submit', 'reset', 'color', 'file'].includes(t);
  }
  return false;
}

function hasAttr(el, name) {
  if (!el) return false;
  if (typeof el.hasAttribute === 'function') return el.hasAttribute(name);
  const v = el.getAttribute?.(name);
  return v !== null && v !== undefined;
}

function setAttr(el, name, val = '') {
  el?.setAttribute?.(name, val);
}

function delAttr(el, name) {
  if (!el) return;
  if (typeof el.removeAttribute === 'function') el.removeAttribute(name);
  else el.attributes?.delete?.(name);
}

function digitFromEvent(e) {
  const code = String(e.code || '');
  if (/^Digit[1-9]$/.test(code)) return Number(code.slice(5));
  if (/^Numpad[1-9]$/.test(code)) return Number(code.slice(6));
  const key = String(e.key || '');
  if (/^[1-9]$/.test(key)) return Number(key);
  return 0;
}

function isZoomInKey(e) {
  return e.key === '+' || e.key === '=' || e.code === 'Equal' || e.code === 'NumpadAdd';
}

function isZoomOutKey(e) {
  return (!e.shiftKey && (e.key === '-' || e.code === 'Minus')) || e.code === 'NumpadSubtract';
}

function isPanLeftKey(e) {
  return e.key === '[' || e.code === 'BracketLeft';
}

function isPanRightKey(e) {
  return e.key === ']' || e.code === 'BracketRight';
}

function isFollowKey(e) {
  if (e.shiftKey) return false;
  return e.key === 'f' || e.key === 'F' || e.code === 'KeyF' || e.key === 'End' || e.code === 'End';
}

function isResetYKey(e) {
  if (e.shiftKey) return false;
  return e.key === '0' || e.code === 'Digit0' || e.code === 'Numpad0'
    || e.key === 'r' || e.key === 'R' || e.code === 'KeyR';
}

function isChannelsKey(e) {
  if (e.shiftKey) return false;
  return e.key === 'y' || e.key === 'Y' || e.code === 'KeyY';
}

function isActivateKey(e) {
  if (e.shiftKey) return false;
  return e.code === 'Space' || e.key === ' ' || e.code === 'Enter' || e.code === 'NumpadEnter' || e.key === 'Enter';
}

function isEscapeKey(e) {
  return e.key === 'Escape' || e.code === 'Escape';
}

function focusEl(el) {
  try {
    el?.focus?.({ preventScroll: true });
  } catch {
    el?.focus?.();
  }
}

export function standardGraphHints({
  active = false,
  hasChannels = true,
  canFollow = true,
  extra = [],
} = {}) {
  const tail = Array.isArray(extra) ? extra : [];
  if (active) {
    return [
      { keys: 'H/L / ←→', label: 'pan (Shift: fast)' },
      { keys: 'J/K / ↑↓', label: 'zoom' },
      ...(canFollow ? [{ keys: 'f', label: 'follow live' }] : []),
      { keys: '0', label: 'reset Y' },
      ...(hasChannels ? [{ keys: 'y / 1–9', label: 'Y channels' }] : []),
      { keys: 'Esc', label: 'exit graph' },
      ...tail,
    ];
  }
  return [
    { keys: 'H/J/K/L', label: 'controls' },
    { keys: 'Space', label: 'activate / plot nav' },
    { keys: '+ / -', label: 'zoom' },
    { keys: '[ / ]', label: 'pan' },
    ...(canFollow ? [{ keys: 'f', label: 'live' }] : []),
    { keys: '0', label: 'reset Y' },
    ...(hasChannels ? [{ keys: 'y / 1–9', label: 'Y channels' }] : []),
    ...tail,
    { keys: 'Alt+HJKL', label: 'focus window' },
  ];
}

function resolveChart(target) {
  if (!target) return null;
  if (typeof target.listChannels === 'function' || typeof target.zoomIn === 'function') return target;
  if (target.chart) return target.chart;
  return target;
}

export function openChannelPicker(target, opts = {}) {
  if (typeof document === 'undefined') return null;
  const chart = resolveChart(target);
  const getChannels = () => {
    if (typeof opts.listChannels === 'function') return opts.listChannels() || [];
    if (typeof target?.listChannels === 'function') return target.listChannels() || [];
    if (typeof chart?.listChannels === 'function') return chart.listChannels() || [];
    return [];
  };
  const setVisible = (id, vis) => {
    let res;
    if (typeof opts.setChannelVisible === 'function') res = opts.setChannelVisible(id, vis);
    else if (typeof target?.setChannelVisible === 'function') res = target.setChannelVisible(id, vis);
    else if (typeof chart?.setChannelVisible === 'function') res = chart.setChannelVisible(id, vis);
    else if (typeof target?.setSeriesVisible === 'function') { target.setSeriesVisible(id, vis); res = !!vis; }
    else if (typeof chart?.setSeriesVisible === 'function') { chart.setSeriesVisible(id, vis); res = !!vis; }
    opts.onChannelsChange?.({ id, visible: !!vis });
    return res;
  };
  const toggleById = (id) => {
    const ch = getChannels().find((c) => c.id === id);
    if (!ch) return null;
    const next = !ch.visible;
    setVisible(id, next);
    return next;
  };

  const anchor = opts.anchor || opts.plotEl || null;
  const hostContainer = opts.hostEl || opts.scopeEl || document.body;
  const popoverHost = opts.popoverHost || null;
  const paneId = opts.paneId || 'tsg-y-channels';
  const prevFocused = document.activeElement && document.activeElement !== document.body
    ? document.activeElement
    : null;

  const panel = document.createElement('div');
  panel.className = 'tsg-ch-picker';
  panel.setAttribute('role', 'menu');
  panel.setAttribute('aria-label', opts.title || 'Y-Axis Channels');

  const head = document.createElement('div');
  head.className = 'tsg-ch-picker-head';
  const titleEl = document.createElement('span');
  titleEl.className = 'tsg-ch-picker-title';
  titleEl.textContent = opts.title || 'Y-Axis Channels';
  const hintEl = document.createElement('span');
  hintEl.className = 'tsg-ch-picker-hint';
  hintEl.textContent = 'j/k move · Space toggle · Esc close';
  head.append(titleEl, hintEl);

  const listEl = document.createElement('div');
  listEl.className = 'tsg-ch-picker-list';
  panel.append(head, listEl);

  let closed = false;
  let inputs = [];

  const getRows = () => inputs;

  const syncCheckedStates = (focusId = null) => {
    const channels = getChannels();
    const curIds = inputs.map((i) => i.dataset.chId);
    const sameOrder = curIds.length === channels.length
      && channels.every((c, idx) => curIds[idx] === c.id);
    if (sameOrder) {
      channels.forEach((ch, idx) => {
        const cb = inputs[idx];
        const row = cb.parentNode;
        cb.checked = !!ch.visible;
        row?.setAttribute?.('aria-checked', ch.visible ? 'true' : 'false');
        row?.classList?.toggle?.('is-on', !!ch.visible);
      });
      if (focusId) {
        const targetCb = inputs.find((i) => i.dataset.chId === focusId);
        if (targetCb) focusEl(targetCb);
      }
      return;
    }
    buildRows(focusId);
  };

  const buildRows = (focusId = null) => {
    const channels = getChannels();
    inputs = [];
    if (!channels.length) {
      const empty = document.createElement('div');
      empty.className = 'tsg-ch-picker-empty';
      empty.textContent = 'No channels available';
      listEl.replaceChildren(empty);
      return;
    }
    const rows = channels.map((ch, idx) => {
      const row = document.createElement('label');
      row.className = `tsg-ch-row${ch.visible ? ' is-on' : ''}`;
      row.setAttribute('role', 'menuitemcheckbox');
      row.setAttribute('aria-checked', ch.visible ? 'true' : 'false');
      row.dataset.chId = ch.id;

      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.className = 'tsg-ch-cb';
      cb.dataset.chId = ch.id;
      cb.checked = !!ch.visible;
      cb.setAttribute('aria-label', ch.chipLabel || ch.label || ch.id);
      cb.addEventListener('change', () => {
        setVisible(ch.id, cb.checked);
        syncCheckedStates(ch.id);
      });

      const dot = document.createElement('span');
      dot.className = 'tsg-dot';
      if (ch.color) dot.style.background = ch.color;

      const name = document.createElement('span');
      name.className = 'tsg-ch-lbl';
      name.textContent = ch.chipLabel || ch.label || ch.id;

      row.append(cb, dot, name);

      if (ch.unit && !String(name.textContent).includes(ch.unit)) {
        const unit = document.createElement('span');
        unit.className = 'tsg-ch-unit';
        unit.textContent = ch.unit;
        row.append(unit);
      }
      if (idx < 9) {
        const kbd = document.createElement('kbd');
        kbd.className = 'tsg-ch-key';
        kbd.textContent = String(idx + 1);
        row.append(kbd);
      }
      inputs.push(cb);
      return row;
    });
    listEl.replaceChildren(...rows);
    const targetCb = (focusId && inputs.find((i) => i.dataset.chId === focusId)) || inputs[0];
    if (targetCb) focusEl(targetCb);
  };

  let ac = new AbortController();

  const restoreFocus = () => {
    const targetFocus = (prevFocused && prevFocused.isConnected !== false)
      ? prevFocused
      : (opts.plotEl || anchor);
    if (targetFocus) focusEl(targetFocus);
  };

  const close = ({ restore = true } = {}) => {
    if (closed) return;
    closed = true;
    ac.abort();
    if (popoverHost) {
      if (popoverHost.isOpen && popoverHost.paneId === paneId) {
        popoverHost.close();
      }
    } else {
      panel.remove?.();
    }
    if (restore) restoreFocus();
    opts.onClose?.();
  };

  const moveFocus = (delta) => {
    const list = getRows();
    if (!list.length) return false;
    const cur = list.indexOf(document.activeElement);
    const next = cur < 0
      ? (delta >= 0 ? 0 : list.length - 1)
      : (cur + delta + list.length) % list.length;
    focusEl(list[next]);
    return true;
  };

  const handleKey = (e) => {
    if (closed || e.altKey || e.ctrlKey || e.metaKey) return false;
    if (isEscapeKey(e) || isChannelsKey(e)) {
      e.preventDefault?.();
      e.stopPropagation?.();
      close({ restore: true });
      return true;
    }
    const list = getRows();
    if (e.code === 'ArrowDown' || e.code === 'KeyJ' || e.key === 'ArrowDown' || e.key === 'j') {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(1);
    }
    if (e.code === 'ArrowUp' || e.code === 'KeyK' || e.key === 'ArrowUp' || e.key === 'k') {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(-1);
    }
    if (e.code === 'Home' || e.key === 'Home') {
      e.preventDefault?.();
      e.stopPropagation?.();
      if (list[0]) focusEl(list[0]);
      return true;
    }
    if (e.code === 'End' || e.key === 'End') {
      e.preventDefault?.();
      e.stopPropagation?.();
      if (list.length) focusEl(list[list.length - 1]);
      return true;
    }
    if (isActivateKey(e)) {
      e.preventDefault?.();
      e.stopPropagation?.();
      const idx = list.indexOf(document.activeElement);
      const cb = idx >= 0 ? list[idx] : list[0];
      if (cb) {
        const id = cb.dataset.chId;
        toggleById(id);
        syncCheckedStates(id);
      }
      return true;
    }
    const d = !e.shiftKey ? digitFromEvent(e) : 0;
    if (d >= 1 && d <= 9) {
      const channels = getChannels();
      const ch = channels[d - 1];
      if (ch) {
        e.preventDefault?.();
        e.stopPropagation?.();
        toggleById(ch.id);
        syncCheckedStates(ch.id);
        return true;
      }
    }
    return false;
  };

  buildRows();

  if (popoverHost && typeof popoverHost.open === 'function') {
    popoverHost.open(anchor || opts.plotEl || hostContainer, panel, paneId, {
      title: opts.title || 'Y-Axis Channels',
      onKey: handleKey,
      onClose: () => {
        if (!closed) {
          closed = true;
          ac.abort();
          restoreFocus();
          opts.onClose?.();
        }
      },
    });
    if (inputs[0]) focusEl(inputs[0]);
  } else {
    panel.classList.add('tsg-popover');
    hostContainer?.appendChild?.(panel);
    panel.addEventListener('keydown', (e) => handleKey(e), { signal: ac.signal });
    document.addEventListener('pointerdown', (e) => {
      if (closed) return;
      if (panel.contains?.(e.target)) return;
      if (anchor && anchor.contains?.(e.target)) return;
      close({ restore: false });
    }, { capture: true, signal: ac.signal });
    if (inputs[0]) focusEl(inputs[0]);
  }

  return {
    el: panel,
    get isOpen() { return !closed; },
    handleKey,
    sync: syncCheckedStates,
    close,
  };
}

export class GraphKeyboard {
  constructor(target, opts = {}) {
    this._target = target;
    this._chart = resolveChart(target);
    this._opts = opts;
    this._scopeEl = opts.scopeEl || opts.plotEl || target?.plotAreaEl || target?._plotArea || null;
    this._plotEl = opts.plotEl || target?.plotAreaEl || target?._plotArea || this._scopeEl;
    this._anchorEl = opts.anchorEl || null;
    this._popoverHost = opts.popoverHost || null;
    this._paneId = opts.paneId || 'tsg-y-channels';
    this._panFrac = Number.isFinite(opts.panFraction) ? opts.panFraction : DEFAULT_PAN_FRAC;
    this._fastPanFrac = Number.isFinite(opts.fastPanFraction) ? opts.fastPanFraction : FAST_PAN_FRAC;
    this._zoomStep = Number.isFinite(opts.zoomStep) && opts.zoomStep > 1 ? opts.zoomStep : DEFAULT_ZOOM_STEP;
    this._active = false;
    this._picker = null;
    this._keys = null;
    this._disposed = false;
    this._ac = new AbortController();

    this._setupPlotAttrs();
    this._wireDom();
    if (opts.keys) this.attachKeys(opts.keys);
  }

  get isActive() { return this._active; }
  get isPickerOpen() { return !!this._picker?.isOpen; }
  get plotEl() { return this._plotEl; }
  get scopeEl() { return this._scopeEl; }

  _setupPlotAttrs() {
    const p = this._plotEl;
    if (!p) return;
    if (!p.getAttribute?.('tabindex')) setAttr(p, 'tabindex', '0');
    if (!p.getAttribute?.('role')) setAttr(p, 'role', 'application');
    if (!p.getAttribute?.('aria-label')) {
      setAttr(p, 'aria-label', this._opts.ariaLabel || 'Interactive time-series graph. Press Space or Enter to pan and zoom, y for Y-axis channels.');
    }
  }

  _canFollowLive() {
    if (typeof this._opts.canFollowLive === 'function') return !!this._opts.canFollowLive();
    return true;
  }

  _setActive(next) {
    const v = !!next;
    if (this._active === v) return;
    this._active = v;
    if (this._plotEl) {
      if (v) {
        setAttr(this._plotEl, 'data-graph-active', '');
        if (this._keys) setAttr(this._plotEl, 'data-nav-active', '');
      } else {
        delAttr(this._plotEl, 'data-graph-active');
        if (this._keys) delAttr(this._plotEl, 'data-nav-active');
      }
    }
    this._opts.onActiveChange?.(v);
  }

  enterActive() {
    this._setActive(true);
    return true;
  }

  exitActive() {
    this._setActive(false);
    return true;
  }

  listChannels() {
    if (typeof this._opts.listChannels === 'function') return this._opts.listChannels() || [];
    if (typeof this._target?.listChannels === 'function') return this._target.listChannels() || [];
    if (typeof this._chart?.listChannels === 'function') return this._chart.listChannels() || [];
    return [];
  }

  setChannelVisible(id, visible) {
    let res;
    if (typeof this._opts.setChannelVisible === 'function') {
      res = this._opts.setChannelVisible(id, visible);
    } else if (typeof this._target?.setChannelVisible === 'function') {
      res = this._target.setChannelVisible(id, visible);
    } else if (typeof this._chart?.setChannelVisible === 'function') {
      res = this._chart.setChannelVisible(id, visible);
    } else if (typeof this._target?.setSeriesVisible === 'function') {
      this._target.setSeriesVisible(id, visible);
      res = !!visible;
    } else if (typeof this._chart?.setSeriesVisible === 'function') {
      this._chart.setSeriesVisible(id, visible);
      res = !!visible;
    }
    this._opts.onChannelsChange?.({ id, visible: !!visible });
    this._picker?.sync?.();
    return res;
  }

  toggleChannel(id) {
    const ch = this.listChannels().find((c) => c.id === id);
    if (!ch) return null;
    const next = !ch.visible;
    this.setChannelVisible(id, next);
    return next;
  }

  toggleChannelByIndex(zeroBasedIdx) {
    const list = this.listChannels();
    const ch = list[zeroBasedIdx];
    if (!ch) return null;
    return this.toggleChannel(ch.id);
  }

  zoomIn() {
    if (typeof this._opts.onZoomIn === 'function') {
      this._opts.onZoomIn();
    } else if (typeof this._target?.zoomIn === 'function') {
      this._target.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?.zoomIn === 'function') {
      this._chart.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?._zoomAround === 'function') {
      const anchor = this._chart.live
        ? this._chart.xMax
        : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, 1 / this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.('zoomIn');
    return true;
  }

  zoomOut() {
    if (typeof this._opts.onZoomOut === 'function') {
      this._opts.onZoomOut();
    } else if (typeof this._target?.zoomOut === 'function') {
      this._target.zoomOut(this._zoomStep);
    } else if (typeof this._chart?.zoomOut === 'function') {
      this._chart.zoomOut(this._zoomStep);
    } else if (typeof this._chart?._zoomAround === 'function') {
      const anchor = this._chart.live
        ? this._chart.xMax
        : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.('zoomOut');
    return true;
  }

  pan(fraction) {
    const canFollowLive = this._canFollowLive();
    if (typeof this._opts.onPan === 'function') {
      this._opts.onPan(fraction, { canFollowLive });
    } else if (typeof this._target?.panFraction === 'function') {
      this._target.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?.panFraction === 'function') {
      this._chart.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?._panBy === 'function') {
      const span = Math.max(0.05, (this._chart.xMax - this._chart.xMin) || this._chart.windowSeconds || 10);
      this._chart._panBy(span * fraction);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.(fraction < 0 ? 'panLeft' : 'panRight');
    return true;
  }

  followLive() {
    if (!this._canFollowLive()) return false;
    if (typeof this._opts.onFollowLive === 'function') {
      this._opts.onFollowLive();
    } else if (typeof this._target?.followLive === 'function') {
      this._target.followLive();
    } else if (typeof this._chart?.followLive === 'function') {
      this._chart.followLive();
    } else if (typeof this._target?.setLiveLock === 'function') {
      this._target.setLiveLock(true);
    } else if (typeof this._chart?.setLiveLock === 'function') {
      this._chart.setLiveLock(true);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.('followLive');
    return true;
  }

  resetYAxes() {
    if (typeof this._opts.onResetY === 'function') {
      this._opts.onResetY();
    } else if (typeof this._target?.resetYAxes === 'function') {
      this._target.resetYAxes();
    } else if (typeof this._chart?.resetYAxes === 'function') {
      this._chart.resetYAxes();
    } else if (typeof this._target?.resetAllAxisLimits === 'function') {
      this._target.resetAllAxisLimits();
    } else if (typeof this._chart?.resetAllAxisLimits === 'function') {
      this._chart.resetAllAxisLimits();
    }
    this._target?.render?.({ force: true });
    this._opts.onLimitsReset?.();
    return true;
  }

  openChannelPicker(anchor = null) {
    if (this._picker?.isOpen) {
      this._picker.close({ restore: true });
      this._picker = null;
      return null;
    }
    this._picker = openChannelPicker(this._target, {
      anchor: anchor || this._anchorEl || this._plotEl,
      plotEl: this._plotEl,
      scopeEl: this._scopeEl,
      popoverHost: this._popoverHost,
      paneId: this._paneId,
      listChannels: () => this.listChannels(),
      setChannelVisible: (id, vis) => this.setChannelVisible(id, vis),
      onClose: () => {
        this._picker = null;
      },
    });
    return this._picker;
  }

  closeChannelPicker(opts) {
    if (this._picker?.isOpen) this._picker.close(opts);
    this._picker = null;
  }

  handleKey(e, { fromNavList = false } = {}) {
    if (this._disposed || !e) return false;
    if (e.defaultPrevented || e.isComposing) return false;
    if (e.altKey || e.ctrlKey || e.metaKey) return false;

    if (this._picker?.isOpen) {
      return this._picker.handleKey(e);
    }
    if (this._popoverHost?.isOpen) return false;

    const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
    if (isTextInput(activeEl) || isTextInput(e.target)) return false;

    const onPlot = !!(this._plotEl && (activeEl === this._plotEl || e.target === this._plotEl || fromNavList));

    // Toggle interactive [data-graph-active] mode on focused plot
    if (onPlot && isActivateKey(e)) {
      if (this._active) this.exitActive();
      else this.enterActive();
      return true;
    }

    // Active plot navigation mode: h/l/←→ pan (Shift = 50%), k/j/↑↓ zoom, Esc exits
    if (this._active) {
      if (isEscapeKey(e)) {
        this.exitActive();
        return true;
      }
      const step = e.shiftKey ? this._fastPanFrac : this._panFrac;
      if (e.code === 'ArrowLeft' || e.code === 'KeyH' || e.key === 'ArrowLeft' || e.key === 'h' || e.key === 'H') {
        return this.pan(-step);
      }
      if (e.code === 'ArrowRight' || e.code === 'KeyL' || e.key === 'ArrowRight' || e.key === 'l' || e.key === 'L') {
        return this.pan(step);
      }
      if (e.code === 'ArrowUp' || e.code === 'KeyK' || e.key === 'ArrowUp' || e.key === 'k' || e.key === 'K') {
        return this.zoomIn();
      }
      if (e.code === 'ArrowDown' || e.code === 'KeyJ' || e.key === 'ArrowDown' || e.key === 'j' || e.key === 'J') {
        return this.zoomOut();
      }
    }

    // Window-wide graph shortcuts (work both in [data-graph-active] and anywhere in graph window)
    if (isZoomInKey(e)) return this.zoomIn();
    if (isZoomOutKey(e)) return this.zoomOut();
    if (isPanLeftKey(e)) return this.pan(-(e.shiftKey ? this._fastPanFrac : this._panFrac));
    if (isPanRightKey(e)) return this.pan(e.shiftKey ? this._fastPanFrac : this._panFrac);
    if (isFollowKey(e)) return this.followLive();
    if (isResetYKey(e)) return this.resetYAxes();
    if (isChannelsKey(e)) {
      this.openChannelPicker();
      return true;
    }

    if (!e.shiftKey) {
      const d = digitFromEvent(e);
      if (d >= 1 && d <= 9) {
        const res = this.toggleChannelByIndex(d - 1);
        if (res !== null) return true;
      }
    }

    return false;
  }

  attachKeys(keys) {
    if (!keys?.nav?.registerList || !this._plotEl) return;
    if (this._keys === keys) return;
    this._detachKeys();
    this._keys = keys;
    keys.nav.registerList(this._plotEl, {
      enter: () => this.enterActive(),
      move: (d) => (d < 0 ? this.zoomIn() : this.zoomOut()),
      first: () => {},
      last: () => this.followLive(),
      count: () => 1,
      activate: () => this.exitActive(),
      key: (e) => this.handleKey(e, { fromNavList: true }),
    });
  }

  _detachKeys() {
    if (this._keys && this._plotEl) {
      this._keys.nav?.unregisterList?.(this._plotEl);
    }
    this._keys = null;
  }

  _wireDom() {
    const sig = this._ac.signal;
    if (this._scopeEl) {
      this._scopeEl.addEventListener('keydown', (e) => {
        if (this.handleKey(e)) {
          e.preventDefault?.();
          e.stopPropagation?.();
        }
      }, { signal: sig });
    }
    if (this._plotEl) {
      this._plotEl.addEventListener('focusout', (e) => {
        const rel = e?.relatedTarget;
        if (rel && this._plotEl.contains?.(rel)) return;
        if (this._active) this.exitActive();
      }, { signal: sig });
      this._plotEl.addEventListener('blur', () => {
        if (this._active) this.exitActive();
      }, { signal: sig });
    }
  }

  dispose() {
    this._disposed = true;
    this.closeChannelPicker({ restore: false });
    this._setActive(false);
    this._detachKeys();
    this._ac.abort();
  }
}

export function attachGraphKeyboard(target, opts = {}) {
  return new GraphKeyboard(target, opts);
}
