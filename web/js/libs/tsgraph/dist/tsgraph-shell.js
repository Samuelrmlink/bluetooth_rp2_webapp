// web/js/libs/tsgraph/src/shell.js
import { acquireTsGraphStyle, releaseTsGraphStyle } from "./tsgraph-lite.js";
import { LockStepChartGroup } from "./tsgraph-lite.js";

// web/js/libs/tsgraph/src/keyboard.js
var DEFAULT_PAN_FRAC = 0.2;
var FAST_PAN_FRAC = 0.5;
var DEFAULT_ZOOM_STEP = 1.4;
function isTextInput(el) {
  if (!el) return false;
  if (el.isContentEditable) return true;
  const tag = String(el.tagName || "").toUpperCase();
  if (tag === "TEXTAREA") return true;
  if (tag === "INPUT") {
    const t = String(el.type || "text").toLowerCase();
    return !["checkbox", "radio", "range", "button", "submit", "reset", "color", "file"].includes(t);
  }
  return false;
}
function setAttr(el, name, val = "") {
  el?.setAttribute?.(name, val);
}
function delAttr(el, name) {
  if (!el) return;
  if (typeof el.removeAttribute === "function") el.removeAttribute(name);
  else el.attributes?.delete?.(name);
}
function digitFromEvent(e) {
  const code = String(e.code || "");
  if (/^Digit[1-9]$/.test(code)) return Number(code.slice(5));
  if (/^Numpad[1-9]$/.test(code)) return Number(code.slice(6));
  const key = String(e.key || "");
  if (/^[1-9]$/.test(key)) return Number(key);
  return 0;
}
function isZoomInKey(e) {
  return e.key === "+" || e.key === "=" || e.code === "Equal" || e.code === "NumpadAdd";
}
function isZoomOutKey(e) {
  return !e.shiftKey && (e.key === "-" || e.code === "Minus") || e.code === "NumpadSubtract";
}
function isPanLeftKey(e) {
  return e.key === "[" || e.code === "BracketLeft";
}
function isPanRightKey(e) {
  return e.key === "]" || e.code === "BracketRight";
}
function isFollowKey(e) {
  if (e.shiftKey) return false;
  return e.key === "f" || e.key === "F" || e.code === "KeyF" || e.key === "End" || e.code === "End";
}
function isResetYKey(e) {
  if (e.shiftKey) return false;
  return e.key === "0" || e.code === "Digit0" || e.code === "Numpad0" || e.key === "r" || e.key === "R" || e.code === "KeyR";
}
function isChannelsKey(e) {
  if (e.shiftKey) return false;
  return e.key === "y" || e.key === "Y" || e.code === "KeyY";
}
function isActivateKey(e) {
  if (e.shiftKey) return false;
  return e.code === "Space" || e.key === " " || e.code === "Enter" || e.code === "NumpadEnter" || e.key === "Enter";
}
function isEscapeKey(e) {
  return e.key === "Escape" || e.code === "Escape";
}
function focusEl(el) {
  try {
    el?.focus?.({ preventScroll: true });
  } catch {
    el?.focus?.();
  }
}
function standardGraphHints({
  active = false,
  hasChannels = true,
  canFollow = true,
  extra = []
} = {}) {
  const tail = Array.isArray(extra) ? extra : [];
  if (active) {
    return [
      { keys: "H/L / \u2190\u2192", label: "pan (Shift: fast)" },
      { keys: "J/K / \u2191\u2193", label: "zoom" },
      ...canFollow ? [{ keys: "f", label: "follow live" }] : [],
      { keys: "0", label: "reset Y" },
      ...hasChannels ? [{ keys: "y / 1\u20139", label: "Y channels" }] : [],
      { keys: "Esc", label: "exit graph" },
      ...tail
    ];
  }
  return [
    { keys: "H/J/K/L", label: "controls" },
    { keys: "Space", label: "activate / plot nav" },
    { keys: "+ / -", label: "zoom" },
    { keys: "[ / ]", label: "pan" },
    ...canFollow ? [{ keys: "f", label: "live" }] : [],
    { keys: "0", label: "reset Y" },
    ...hasChannels ? [{ keys: "y / 1\u20139", label: "Y channels" }] : [],
    ...tail,
    { keys: "Alt+HJKL", label: "focus window" }
  ];
}
function resolveChart(target) {
  if (!target) return null;
  if (typeof target.listChannels === "function" || typeof target.zoomIn === "function") return target;
  if (target.chart) return target.chart;
  return target;
}
function openChannelPicker(target, opts = {}) {
  if (typeof document === "undefined") return null;
  const chart = resolveChart(target);
  const getChannels = () => {
    if (typeof opts.listChannels === "function") return opts.listChannels() || [];
    if (typeof target?.listChannels === "function") return target.listChannels() || [];
    if (typeof chart?.listChannels === "function") return chart.listChannels() || [];
    return [];
  };
  const setVisible = (id, vis) => {
    let res;
    if (typeof opts.setChannelVisible === "function") res = opts.setChannelVisible(id, vis);
    else if (typeof target?.setChannelVisible === "function") res = target.setChannelVisible(id, vis);
    else if (typeof chart?.setChannelVisible === "function") res = chart.setChannelVisible(id, vis);
    else if (typeof target?.setSeriesVisible === "function") {
      target.setSeriesVisible(id, vis);
      res = !!vis;
    } else if (typeof chart?.setSeriesVisible === "function") {
      chart.setSeriesVisible(id, vis);
      res = !!vis;
    }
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
  const paneId = opts.paneId || "tsg-y-channels";
  const prevFocused = document.activeElement && document.activeElement !== document.body ? document.activeElement : null;
  const panel = document.createElement("div");
  panel.className = "tsg-ch-picker";
  panel.setAttribute("role", "menu");
  panel.setAttribute("aria-label", opts.title || "Y-Axis Channels");
  const head = document.createElement("div");
  head.className = "tsg-ch-picker-head";
  const titleEl = document.createElement("span");
  titleEl.className = "tsg-ch-picker-title";
  titleEl.textContent = opts.title || "Y-Axis Channels";
  const hintEl = document.createElement("span");
  hintEl.className = "tsg-ch-picker-hint";
  hintEl.textContent = "j/k move \xB7 Space toggle \xB7 Esc close";
  head.append(titleEl, hintEl);
  const listEl = document.createElement("div");
  listEl.className = "tsg-ch-picker-list";
  panel.append(head, listEl);
  let closed = false;
  let inputs = [];
  const getRows = () => inputs;
  const syncCheckedStates = (focusId = null) => {
    const channels = getChannels();
    const curIds = inputs.map((i) => i.dataset.chId);
    const sameOrder = curIds.length === channels.length && channels.every((c, idx) => curIds[idx] === c.id);
    if (sameOrder) {
      channels.forEach((ch, idx) => {
        const cb = inputs[idx];
        const row = cb.parentNode;
        cb.checked = !!ch.visible;
        row?.setAttribute?.("aria-checked", ch.visible ? "true" : "false");
        row?.classList?.toggle?.("is-on", !!ch.visible);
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
      const empty = document.createElement("div");
      empty.className = "tsg-ch-picker-empty";
      empty.textContent = "No channels available";
      listEl.replaceChildren(empty);
      return;
    }
    const rows = channels.map((ch, idx) => {
      const row = document.createElement("label");
      row.className = `tsg-ch-row${ch.visible ? " is-on" : ""}`;
      row.setAttribute("role", "menuitemcheckbox");
      row.setAttribute("aria-checked", ch.visible ? "true" : "false");
      row.dataset.chId = ch.id;
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.className = "tsg-ch-cb";
      cb.dataset.chId = ch.id;
      cb.checked = !!ch.visible;
      cb.setAttribute("aria-label", ch.chipLabel || ch.label || ch.id);
      cb.addEventListener("change", () => {
        setVisible(ch.id, cb.checked);
        syncCheckedStates(ch.id);
      });
      const dot = document.createElement("span");
      dot.className = "tsg-dot";
      if (ch.color) dot.style.background = ch.color;
      const name = document.createElement("span");
      name.className = "tsg-ch-lbl";
      name.textContent = ch.chipLabel || ch.label || ch.id;
      row.append(cb, dot, name);
      if (ch.unit && !String(name.textContent).includes(ch.unit)) {
        const unit = document.createElement("span");
        unit.className = "tsg-ch-unit";
        unit.textContent = ch.unit;
        row.append(unit);
      }
      if (idx < 9) {
        const kbd = document.createElement("kbd");
        kbd.className = "tsg-ch-key";
        kbd.textContent = String(idx + 1);
        row.append(kbd);
      }
      inputs.push(cb);
      return row;
    });
    listEl.replaceChildren(...rows);
    const targetCb = focusId && inputs.find((i) => i.dataset.chId === focusId) || inputs[0];
    if (targetCb) focusEl(targetCb);
  };
  let ac = new AbortController();
  const restoreFocus = () => {
    const targetFocus = prevFocused && prevFocused.isConnected !== false ? prevFocused : opts.plotEl || anchor;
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
    const next = cur < 0 ? delta >= 0 ? 0 : list.length - 1 : (cur + delta + list.length) % list.length;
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
    if (e.code === "ArrowDown" || e.code === "KeyJ" || e.key === "ArrowDown" || e.key === "j") {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(1);
    }
    if (e.code === "ArrowUp" || e.code === "KeyK" || e.key === "ArrowUp" || e.key === "k") {
      e.preventDefault?.();
      e.stopPropagation?.();
      return moveFocus(-1);
    }
    if (e.code === "Home" || e.key === "Home") {
      e.preventDefault?.();
      e.stopPropagation?.();
      if (list[0]) focusEl(list[0]);
      return true;
    }
    if (e.code === "End" || e.key === "End") {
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
  if (popoverHost && typeof popoverHost.open === "function") {
    popoverHost.open(anchor || opts.plotEl || hostContainer, panel, paneId, {
      title: opts.title || "Y-Axis Channels",
      onKey: handleKey,
      onClose: () => {
        if (!closed) {
          closed = true;
          ac.abort();
          restoreFocus();
          opts.onClose?.();
        }
      }
    });
    if (inputs[0]) focusEl(inputs[0]);
  } else {
    panel.classList.add("tsg-popover");
    hostContainer?.appendChild?.(panel);
    panel.addEventListener("keydown", (e) => handleKey(e), { signal: ac.signal });
    document.addEventListener("pointerdown", (e) => {
      if (closed) return;
      if (panel.contains?.(e.target)) return;
      if (anchor && anchor.contains?.(e.target)) return;
      close({ restore: false });
    }, { capture: true, signal: ac.signal });
    if (inputs[0]) focusEl(inputs[0]);
  }
  return {
    el: panel,
    get isOpen() {
      return !closed;
    },
    handleKey,
    sync: syncCheckedStates,
    close
  };
}
var GraphKeyboard = class {
  constructor(target, opts = {}) {
    this._target = target;
    this._chart = resolveChart(target);
    this._opts = opts;
    this._scopeEl = opts.scopeEl || opts.plotEl || target?.plotAreaEl || target?._plotArea || null;
    this._plotEl = opts.plotEl || target?.plotAreaEl || target?._plotArea || this._scopeEl;
    this._anchorEl = opts.anchorEl || null;
    this._popoverHost = opts.popoverHost || null;
    this._paneId = opts.paneId || "tsg-y-channels";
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
  get isActive() {
    return this._active;
  }
  get isPickerOpen() {
    return !!this._picker?.isOpen;
  }
  get plotEl() {
    return this._plotEl;
  }
  get scopeEl() {
    return this._scopeEl;
  }
  _setupPlotAttrs() {
    const p = this._plotEl;
    if (!p) return;
    if (!p.getAttribute?.("tabindex")) setAttr(p, "tabindex", "0");
    if (!p.getAttribute?.("role")) setAttr(p, "role", "application");
    if (!p.getAttribute?.("aria-label")) {
      setAttr(p, "aria-label", this._opts.ariaLabel || "Interactive time-series graph. Press Space or Enter to pan and zoom, y for Y-axis channels.");
    }
  }
  _canFollowLive() {
    if (typeof this._opts.canFollowLive === "function") return !!this._opts.canFollowLive();
    return true;
  }
  _setActive(next) {
    const v = !!next;
    if (this._active === v) return;
    this._active = v;
    if (this._plotEl) {
      if (v) {
        setAttr(this._plotEl, "data-graph-active", "");
        if (this._keys) setAttr(this._plotEl, "data-nav-active", "");
      } else {
        delAttr(this._plotEl, "data-graph-active");
        if (this._keys) delAttr(this._plotEl, "data-nav-active");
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
    if (typeof this._opts.listChannels === "function") return this._opts.listChannels() || [];
    if (typeof this._target?.listChannels === "function") return this._target.listChannels() || [];
    if (typeof this._chart?.listChannels === "function") return this._chart.listChannels() || [];
    return [];
  }
  setChannelVisible(id, visible) {
    let res;
    if (typeof this._opts.setChannelVisible === "function") {
      res = this._opts.setChannelVisible(id, visible);
    } else if (typeof this._target?.setChannelVisible === "function") {
      res = this._target.setChannelVisible(id, visible);
    } else if (typeof this._chart?.setChannelVisible === "function") {
      res = this._chart.setChannelVisible(id, visible);
    } else if (typeof this._target?.setSeriesVisible === "function") {
      this._target.setSeriesVisible(id, visible);
      res = !!visible;
    } else if (typeof this._chart?.setSeriesVisible === "function") {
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
    if (typeof this._opts.onZoomIn === "function") {
      this._opts.onZoomIn();
    } else if (typeof this._target?.zoomIn === "function") {
      this._target.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?.zoomIn === "function") {
      this._chart.zoomIn(1 / this._zoomStep);
    } else if (typeof this._chart?._zoomAround === "function") {
      const anchor = this._chart.live ? this._chart.xMax : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, 1 / this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("zoomIn");
    return true;
  }
  zoomOut() {
    if (typeof this._opts.onZoomOut === "function") {
      this._opts.onZoomOut();
    } else if (typeof this._target?.zoomOut === "function") {
      this._target.zoomOut(this._zoomStep);
    } else if (typeof this._chart?.zoomOut === "function") {
      this._chart.zoomOut(this._zoomStep);
    } else if (typeof this._chart?._zoomAround === "function") {
      const anchor = this._chart.live ? this._chart.xMax : (this._chart.xMin + this._chart.xMax) / 2;
      this._chart._zoomAround(anchor, this._zoomStep);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("zoomOut");
    return true;
  }
  pan(fraction) {
    const canFollowLive = this._canFollowLive();
    if (typeof this._opts.onPan === "function") {
      this._opts.onPan(fraction, { canFollowLive });
    } else if (typeof this._target?.panFraction === "function") {
      this._target.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?.panFraction === "function") {
      this._chart.panFraction(fraction, { canFollowLive });
    } else if (typeof this._chart?._panBy === "function") {
      const span = Math.max(0.05, this._chart.xMax - this._chart.xMin || this._chart.windowSeconds || 10);
      this._chart._panBy(span * fraction);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.(fraction < 0 ? "panLeft" : "panRight");
    return true;
  }
  followLive() {
    if (!this._canFollowLive()) return false;
    if (typeof this._opts.onFollowLive === "function") {
      this._opts.onFollowLive();
    } else if (typeof this._target?.followLive === "function") {
      this._target.followLive();
    } else if (typeof this._chart?.followLive === "function") {
      this._chart.followLive();
    } else if (typeof this._target?.setLiveLock === "function") {
      this._target.setLiveLock(true);
    } else if (typeof this._chart?.setLiveLock === "function") {
      this._chart.setLiveLock(true);
    }
    this._target?.render?.({ force: true });
    this._opts.onViewAction?.("followLive");
    return true;
  }
  resetYAxes() {
    if (typeof this._opts.onResetY === "function") {
      this._opts.onResetY();
    } else if (typeof this._target?.resetYAxes === "function") {
      this._target.resetYAxes();
    } else if (typeof this._chart?.resetYAxes === "function") {
      this._chart.resetYAxes();
    } else if (typeof this._target?.resetAllAxisLimits === "function") {
      this._target.resetAllAxisLimits();
    } else if (typeof this._chart?.resetAllAxisLimits === "function") {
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
      }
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
    const activeEl = typeof document !== "undefined" ? document.activeElement : null;
    if (isTextInput(activeEl) || isTextInput(e.target)) return false;
    const onPlot = !!(this._plotEl && (activeEl === this._plotEl || e.target === this._plotEl || fromNavList));
    if (onPlot && isActivateKey(e)) {
      if (this._active) this.exitActive();
      else this.enterActive();
      return true;
    }
    if (this._active) {
      if (isEscapeKey(e)) {
        this.exitActive();
        return true;
      }
      const step = e.shiftKey ? this._fastPanFrac : this._panFrac;
      if (e.code === "ArrowLeft" || e.code === "KeyH" || e.key === "ArrowLeft" || e.key === "h" || e.key === "H") {
        return this.pan(-step);
      }
      if (e.code === "ArrowRight" || e.code === "KeyL" || e.key === "ArrowRight" || e.key === "l" || e.key === "L") {
        return this.pan(step);
      }
      if (e.code === "ArrowUp" || e.code === "KeyK" || e.key === "ArrowUp" || e.key === "k" || e.key === "K") {
        return this.zoomIn();
      }
      if (e.code === "ArrowDown" || e.code === "KeyJ" || e.key === "ArrowDown" || e.key === "j" || e.key === "J") {
        return this.zoomOut();
      }
    }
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
      move: (d) => d < 0 ? this.zoomIn() : this.zoomOut(),
      first: () => {
      },
      last: () => this.followLive(),
      count: () => 1,
      activate: () => this.exitActive(),
      key: (e) => this.handleKey(e, { fromNavList: true })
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
      this._scopeEl.addEventListener("keydown", (e) => {
        if (this.handleKey(e)) {
          e.preventDefault?.();
          e.stopPropagation?.();
        }
      }, { signal: sig });
    }
    if (this._plotEl) {
      this._plotEl.addEventListener("focusout", (e) => {
        const rel = e?.relatedTarget;
        if (rel && this._plotEl.contains?.(rel)) return;
        if (this._active) this.exitActive();
      }, { signal: sig });
      this._plotEl.addEventListener("blur", () => {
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
};
function attachGraphKeyboard(target, opts = {}) {
  return new GraphKeyboard(target, opts);
}

// web/js/libs/tsgraph/src/shell.js
import {
  formatSpanLabel,
  nearestWindowIndex,
  normalizeConfig,
  addPlotToConfig,
  removePlotFromConfig,
  addSeriesToConfig,
  removeSeriesFromConfig
} from "./tsgraph-lite.js";
function exportSeriesCsvBlob({ xs, ysById, series = [] }) {
  const cols = series.filter((s) => ysById?.has?.(s.id));
  const esc = (v) => {
    const s = String(v ?? "");
    return /[",\r\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
  };
  const header = ["t_s", ...cols.map((s) => s.unit ? `${s.label} (${s.unit})` : s.label)].map(esc).join(",");
  const rows = [header];
  const n = xs?.length || 0;
  for (let i = 0; i < n; i++) {
    const line = [Number.isFinite(xs[i]) ? xs[i].toFixed(6) : ""];
    for (const s of cols) {
      const v = ysById.get(s.id)?.[i];
      line.push(v !== null && v !== void 0 && Number.isFinite(v) ? v.toFixed(s.decimals ?? 4) : "");
    }
    rows.push(line.join(","));
  }
  return new Blob([`${rows.join("\n")}
`], { type: "text/csv;charset=utf-8" });
}
function downloadCsvBlob(filename, blob) {
  if (typeof document === "undefined" || typeof URL === "undefined") return;
  const url = URL.createObjectURL(blob);
  const a = document.createElement("a");
  a.href = url;
  a.download = filename;
  document.body?.appendChild?.(a);
  a.click?.();
  a.remove?.();
  setTimeout(() => URL.revokeObjectURL?.(url), 1e3);
}
var SHELL_STYLE_ID = "tsgraph-shell-style";
var shellStyleRefs = 0;
var TSGRAPH_SHELL_CSS = `
.tsg-root {
  --tsg-bg: var(--bg, #111419);
  --tsg-panel: var(--panel, #181c23);
  --tsg-danger: var(--red, #f87171);
  --tsg-input: #1c1f24;
  display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0;
  overflow: hidden; background: var(--tsg-bg); color: var(--tsg-fg);
  font: 12px/1.4 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  position: relative;
}
@media (prefers-color-scheme: light) {
  .tsg-root[data-theme="auto"] {
    --tsg-bg: var(--bg, #f8fafc); --tsg-panel: var(--panel, #ffffff); --tsg-input: #ffffff;
    --tsg-fg: var(--fg, #0f172a); --tsg-dim: var(--dim, #64748b);
    --tsg-border: var(--border, #cbd5e1); --tsg-accent: var(--green, #16a34a);
  }
}
.tsg-bar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 5px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-bg); flex: 0 0 auto; min-height: 32px;
}
.tsg-bar-slot, .tsg-bar-secondary { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-spacer { flex: 1 1 auto; }
.tsg-btn {
  background: transparent; color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 4px; padding: 3px 8px; font: inherit; cursor: pointer; line-height: 1.3; white-space: nowrap;
}
.tsg-btn:hover { background: rgba(255,255,255,0.06); }
.tsg-btn:disabled { opacity: 0.45; cursor: default; }
.tsg-btn.on, .tsg-btn[aria-pressed="true"] {
  color: var(--tsg-accent); border-color: rgba(79,208,127,0.45); background: rgba(79,208,127,0.12);
}
.tsg-live-btn { font-weight: 600; letter-spacing: 0.04em; }
.tsg-win-lbl { color: var(--tsg-dim); font-variant-numeric: tabular-nums; font-weight: 600; min-width: 2.5em; }
.tsg-status { color: var(--tsg-dim); font-size: 11.5px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 280px; }
.tsg-more-btn { display: none; }
.tsg-root.tsg-mobile .tsg-bar { gap: 4px; padding: 4px 6px; }
.tsg-root.tsg-mobile .tsg-bar-secondary { display: none; }
.tsg-root.tsg-mobile .tsg-more-btn { display: inline-flex; align-items: center; }
.tsg-root.tsg-mobile .tsg-status { max-width: 120px; font-size: 11px; }
.tsg-mobile-drawer {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 6px 8px; border-bottom: 1px solid var(--tsg-border); background: var(--tsg-panel); flex: 0 0 auto;
}
.tsg-mobile-drawer[hidden], .tsg-popover[hidden] { display: none; }
.tsg-popover {
  position: absolute; top: 36px; left: 8px; z-index: 300;
  background: var(--tsg-panel); color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 6px; padding: 10px 12px; box-shadow: 0 10px 28px rgba(0,0,0,0.48);
  display: flex; flex-direction: column; gap: 8px;
  max-width: min(520px, calc(100% - 16px)); max-height: calc(100% - 48px); overflow: auto;
}
.tsg-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 10px; }
.tsg-row label { display: inline-flex; align-items: center; gap: 4px; cursor: pointer; }
.tsg-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.tsg-presets { display: inline-flex; flex-wrap: wrap; gap: 4px; }
.tsg-preset-btn { padding: 1px 6px; font-size: 11px; }
.tsg-lim-row { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-lim-lbl { min-width: 96px; font-weight: 600; white-space: nowrap; }
.tsg-lim-in {
  width: 74px; font: inherit; background: var(--tsg-input); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 3px; padding: 2px 6px;
}
.tsg-lim-in.is-invalid { border-color: var(--tsg-danger); background: rgba(248,113,113,0.14); }
.tsg-lim-foot { display: flex; align-items: center; gap: 8px; padding-top: 4px; border-top: 1px solid var(--tsg-border); }
.tsg-lim-err { color: var(--tsg-danger); font-size: 11px; }
`;
function acquireShellStyle() {
  shellStyleRefs++;
  if (typeof document === "undefined" || document.getElementById(SHELL_STYLE_ID)) return;
  const st = document.createElement("style");
  st.id = SHELL_STYLE_ID;
  st.textContent = TSGRAPH_SHELL_CSS;
  document.head.appendChild(st);
}
function releaseShellStyle() {
  shellStyleRefs = Math.max(0, shellStyleRefs - 1);
  if (shellStyleRefs === 0 && typeof document !== "undefined") document.getElementById(SHELL_STYLE_ID)?.remove();
}
var TimeSeriesGraphView = class {
  constructor(container, config = {}, dataSource = null, opts = {}) {
    if (!container) throw new Error("TimeSeriesGraphView: container element is required");
    acquireTsGraphStyle();
    acquireShellStyle();
    this.container = container;
    this.config = normalizeConfig(config);
    this.config.ui = {
      title: "",
      showToolbar: true,
      showChannels: true,
      showLimits: true,
      showLiveLock: true,
      showWindowSlider: true,
      showWindowPresets: true,
      showTiers: false,
      showExport: false,
      extraActions: [],
      mobileBreakpointPx: 640,
      ...this.config.ui || {}
    };
    this.dataSource = dataSource || null;
    this._popoverHost = opts.popoverHost || null;
    this._onViewChangeCb = opts.onViewChange || null;
    this._onLiveChangeCb = opts.onLiveChange || null;
    this._onMarkerPickCb = opts.onMarkerPick || null;
    this._onWindowChangeCb = opts.onWindowChange || null;
    this._syncingSlider = false;
    this._unsubDs = null;
    this._ro = null;
    this._ac = new AbortController();
    this._buildDom();
    this.chart = new LockStepChartGroup(this._plotArea, {
      config: this.config,
      dataSource: this.dataSource,
      inspectBarEl: this._inspectBar,
      onMarkerPick: (pick) => this._onMarkerPickCb?.(pick),
      onLiveChange: (live) => {
        this._paintLiveBtn(live);
        this._onLiveChangeCb?.(live);
      },
      onWindowChange: (span) => {
        this._syncWindowUi(span);
        this._onWindowChangeCb?.(span);
      },
      onViewChange: (view) => {
        this.dataSource?.requestViewport?.(view.fromUs, view.toUs, {
          plotPx: this.chart.lastView?.plotPx || 600,
          immediate: false
        });
        this._onViewChangeCb?.(view);
      }
    });
    this._wireControls();
    this._wireResponsive();
    this._bindDataSource(this.dataSource);
    this._kbd = attachGraphKeyboard(this.chart, {
      scopeEl: this.container,
      plotEl: this._plotArea,
      anchorEl: this._channelsBtn || this._bar || this._plotArea,
      popoverHost: this._popoverHost || null,
      paneId: `${this.config?.id || "tsgraph"}-chpicker`,
      canFollowLive: () => !!this.config?.ui?.showLiveLock,
      onChannelsChange: () => {
        this._rebuildChannelsPopover();
        this._rebuildLimitsPopover();
      },
      onLimitsReset: () => {
        this._rebuildLimitsPopover();
      },
      onViewAction: () => {
        this._paintLiveBtn(this.chart.live);
        this._syncWindowUi(this.chart.windowSeconds);
      },
      onActiveChange: () => {
        this._onActiveChange?.(!!this._kbd?.isActive);
      }
    });
    this._paintLiveBtn(this.chart.live);
    this._syncWindowUi(this.chart.windowSeconds);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
  }
  get keyboard() {
    return this._kbd;
  }
  listChannels() {
    return this.chart.listChannels();
  }
  setChannelVisible(id, visible) {
    const next = this.chart.setChannelVisible(id, visible);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    return next;
  }
  toggleChannel(id) {
    const next = this.chart.toggleChannel(id);
    if (next !== null) {
      this._rebuildChannelsPopover();
      this._rebuildLimitsPopover();
    }
    return next;
  }
  attachKeys(keys) {
    this._kbd?.attachKeys(keys);
    return this;
  }
  openChannelPicker(anchor = null) {
    return this._kbd?.openChannelPicker(anchor || this._channelsBtn || this._plotArea) || null;
  }
  hints(extra = []) {
    return standardGraphHints({
      active: !!this._kbd?.isActive,
      hasChannels: (this.config?.series?.length || 0) > 0,
      canFollow: !!this.config?.ui?.showLiveLock,
      extra
    });
  }
  _buildDom() {
    const ui = this.config.ui;
    const windows = this.config.timeline.windows;
    const defIdx = nearestWindowIndex(this.config.timeline.defaultWindowSec, windows);
    this.container.innerHTML = `
      <div class="tsg-root" data-theme="dark">
        <div class="tsg-bar"${ui.showToolbar ? "" : " hidden"}>
          <span class="tsg-bar-slot tsg-slot-left"></span>
          <button type="button" class="tsg-btn tsg-live-btn" aria-pressed="${this.config.timeline.liveLock ? "true" : "false"}"${ui.showLiveLock ? "" : " hidden"}>Live</button>
          <span class="tsg-win-lbl">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
          <button type="button" class="tsg-btn tsg-channels-btn"${ui.showChannels ? "" : " hidden"}>Channels \u25BE</button>
          <button type="button" class="tsg-btn tsg-limits-btn"${ui.showLimits ? "" : " hidden"}>Limits \u25BE</button>
          <span class="tsg-bar-secondary">
            <button type="button" class="tsg-btn tsg-export-btn"${ui.showExport ? "" : " hidden"}>Export CSV</button>
            <span class="tsg-extra-actions"></span>
          </span>
          <button type="button" class="tsg-btn tsg-more-btn" aria-expanded="false">More \u25BE</button>
          <span class="tsg-spacer"></span>
          <span class="tsg-bar-slot tsg-slot-right"></span>
          <span class="tsg-status"></span>
        </div>
        <div class="tsg-mobile-drawer" hidden></div>
        <div class="tsg-popover tsg-channels-pop" hidden>
          <div class="tsg-row tsg-pop-chans"></div>
          <div class="tsg-row tsg-pop-win"${ui.showWindowSlider ? "" : " hidden"}>
            <label>Window <input type="range" class="tsg-win-slider" min="0" max="${Math.max(0, windows.length - 1)}" value="${defIdx}"></label>
            <span class="tsg-win-val">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
            <span class="tsg-presets"></span>
          </div>
          <div class="tsg-row tsg-pop-locks"></div>
          <div class="tsg-row tsg-pop-markers"></div>
          <div class="tsg-row tsg-pop-extra"></div>
        </div>
        <div class="tsg-popover tsg-limits-pop" hidden></div>
        <div class="tsg-inspect-bar" hidden></div>
        <div class="tsg-plot-area"></div>
      </div>
    `;
    const q = (s) => this.container.querySelector(s);
    this._root = q(".tsg-root");
    this._bar = q(".tsg-bar");
    this._slotLeft = q(".tsg-slot-left");
    this._slotRight = q(".tsg-slot-right");
    this._liveBtn = q(".tsg-live-btn");
    this._winLbl = q(".tsg-win-lbl");
    this._channelsBtn = q(".tsg-channels-btn");
    this._limitsBtn = q(".tsg-limits-btn");
    this._exportBtn = q(".tsg-export-btn");
    this._extraWrap = q(".tsg-extra-actions");
    this._moreBtn = q(".tsg-more-btn");
    this._mobileDrawer = q(".tsg-mobile-drawer");
    this._statusEl = q(".tsg-status");
    this._channelsPop = q(".tsg-channels-pop");
    this._popChans = q(".tsg-pop-chans");
    this._popWin = q(".tsg-pop-win");
    this._slider = q(".tsg-win-slider");
    this._winVal = q(".tsg-win-val");
    this._presetsEl = q(".tsg-presets");
    this._popLocks = q(".tsg-pop-locks");
    this._popMarkers = q(".tsg-pop-markers");
    this._popExtra = q(".tsg-pop-extra");
    this._limitsPop = q(".tsg-limits-pop");
    this._inspectBar = q(".tsg-inspect-bar");
    this._plotArea = q(".tsg-plot-area");
    this._renderExtraActions();
    this._renderPresets();
  }
  get leftSlot() {
    return this._slotLeft;
  }
  get rightSlot() {
    return this._slotRight;
  }
  get toolbarEl() {
    return this._bar;
  }
  get settingsExtraSlot() {
    return this._popExtra;
  }
  get plotAreaEl() {
    return this._plotArea;
  }
  setStatus(text) {
    if (this._statusEl) this._statusEl.textContent = String(text || "");
  }
  _renderExtraActions() {
    const actions = this.config.ui.extraActions || [];
    const mkButtons = () => actions.map((act) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = `tsg-btn ${act.className || ""}`.trim();
      if (act.id) btn.dataset.action = act.id;
      btn.textContent = act.label || act.id || "Action";
      if (act.title) btn.title = act.title;
      btn.addEventListener("click", () => act.onClick?.(this, btn));
      return btn;
    });
    this._extraWrap?.replaceChildren?.(...mkButtons());
    if (this._mobileDrawer) {
      const drawerBtns = mkButtons();
      if (this.config.ui.showExport) {
        const exp = document.createElement("button");
        exp.type = "button";
        exp.className = "tsg-btn";
        exp.textContent = "Export CSV";
        exp.addEventListener("click", () => this.exportCsv());
        drawerBtns.unshift(exp);
      }
      this._mobileDrawer.replaceChildren(...drawerBtns);
      if (this._moreBtn) this._moreBtn.hidden = drawerBtns.length === 0;
    }
  }
  _renderPresets() {
    if (!this._presetsEl || !this.config.ui.showWindowPresets) return;
    const windows = this.config.timeline.windows;
    const pick = [1, 10, 60, 300, 3600].filter((w) => windows.includes(w));
    const list = pick.length ? pick : windows.slice(0, 5);
    this._presetsEl.replaceChildren(...list.map((sec) => {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "tsg-btn tsg-preset-btn";
      b.textContent = formatSpanLabel(sec);
      b.addEventListener("click", () => this.setWindowSeconds(sec));
      return b;
    }));
  }
  _wireControls() {
    const sig = this._ac.signal;
    this._liveBtn?.addEventListener("click", () => {
      this.setLiveLock(!this.chart.live);
    }, { signal: sig });
    this._channelsBtn?.addEventListener("click", (e) => {
      e.stopPropagation();
      this._togglePopover("channels");
    }, { signal: sig });
    this._limitsBtn?.addEventListener("click", (e) => {
      e.stopPropagation();
      this._togglePopover("limits");
    }, { signal: sig });
    this._exportBtn?.addEventListener("click", () => this.exportCsv(), { signal: sig });
    this._moreBtn?.addEventListener("click", () => {
      const open = this._mobileDrawer.hidden;
      this._mobileDrawer.hidden = !open;
      this._moreBtn.setAttribute("aria-expanded", open ? "true" : "false");
      this.resize();
    }, { signal: sig });
    this._slider?.addEventListener("input", () => {
      if (this._syncingSlider) return;
      const windows = this.config.timeline.windows;
      const idx = Math.max(0, Math.min(windows.length - 1, parseInt(this._slider.value, 10) || 0));
      this.setWindowSeconds(windows[idx]);
    }, { signal: sig });
    if (typeof document !== "undefined") {
      document.addEventListener("click", (e) => {
        if (this._popoverHost) return;
        if (!this._channelsPop.hidden && !this._channelsPop.contains(e.target) && e.target !== this._channelsBtn) {
          this._channelsPop.hidden = true;
        }
        if (!this._limitsPop.hidden && !this._limitsPop.contains(e.target) && e.target !== this._limitsBtn) {
          this._limitsPop.hidden = true;
        }
      }, { signal: sig });
    }
  }
  _wireResponsive() {
    const check = () => {
      const w = this.container?.clientWidth || 0;
      const bp = this.config.ui.mobileBreakpointPx || 640;
      if (w > 0) this._root?.classList?.toggle("tsg-mobile", w < bp);
    };
    check();
    if (typeof ResizeObserver === "function") {
      this._ro = new ResizeObserver(() => {
        check();
        this.chart.resize();
      });
      this._ro.observe(this.container);
    }
  }
  _togglePopover(which) {
    if (which === "channels") {
      this._rebuildChannelsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._channelsBtn, this._channelsPop, "tsg-channels");
        return;
      }
      const next = this._channelsPop.hidden;
      this._limitsPop.hidden = true;
      this._channelsPop.hidden = !next;
    } else if (which === "limits") {
      this._rebuildLimitsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._limitsBtn, this._limitsPop, "tsg-limits");
        return;
      }
      const next = this._limitsPop.hidden;
      this._channelsPop.hidden = true;
      this._limitsPop.hidden = !next;
    }
  }
  _paintLiveBtn(live) {
    if (!this._liveBtn) return;
    this._liveBtn.setAttribute("aria-pressed", live ? "true" : "false");
    this._liveBtn.textContent = live ? "Live Lock" : "Paused";
  }
  _syncWindowUi(spanSeconds) {
    const lbl = formatSpanLabel(spanSeconds);
    if (this._winLbl) this._winLbl.textContent = lbl;
    if (this._winVal) this._winVal.textContent = lbl;
    if (this._slider) {
      const idx = nearestWindowIndex(spanSeconds, this.config.timeline.windows);
      this._syncingSlider = true;
      try {
        this._slider.value = String(idx);
      } finally {
        this._syncingSlider = false;
      }
    }
  }
  _syncLimitsHighlight() {
    this._limitsBtn?.classList?.toggle("on", this.chart.hasCustomLimits());
  }
  _rebuildChannelsPopover() {
    if (!this._popChans) return;
    const chips = [];
    for (const s of this.config.series) {
      const lbl = document.createElement("label");
      lbl.className = "tsg-chip";
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.dataset.series = s.id;
      cb.checked = this.chart.isSeriesVisible(s.id);
      cb.addEventListener("change", () => {
        this.chart.setSeriesVisible(s.id, cb.checked);
        this._rebuildLimitsPopover();
        this.render({ force: true });
      });
      const dot = document.createElement("span");
      dot.className = "tsg-dot";
      dot.style.background = s.color;
      lbl.append(cb, dot, document.createTextNode(s.chipLabel || s.label));
      chips.push(lbl);
    }
    this._popChans.replaceChildren(...chips);
    const locks = [];
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const lbl = document.createElement("label");
        const cb = document.createElement("input");
        cb.type = "checkbox";
        cb.dataset.axis = ax.limitKey;
        cb.checked = this.chart.isAxisLocked(ax.limitKey);
        cb.addEventListener("change", () => {
          this.chart.setAxisLock(ax.limitKey, cb.checked);
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        const text = sub.axes.length > 1 ? `Lock ${sub.plot.label} (${ax.spec.label || ax.spec.id})` : ax.spec.lockLabel;
        lbl.append(cb, document.createTextNode(text));
        locks.push(lbl);
      }
    }
    this._popLocks?.replaceChildren?.(...locks);
    const mNodes = [];
    for (const m of this.config.markers) {
      const lbl = document.createElement("label");
      const cb = document.createElement("input");
      cb.type = "checkbox";
      cb.dataset.marker = m.id;
      cb.checked = this.chart.isMarkerVisible(m.id);
      cb.addEventListener("change", () => {
        this.chart.setMarkerVisible(m.id, cb.checked);
        this.render({ force: true });
      });
      lbl.append(cb, document.createTextNode(m.label));
      mNodes.push(lbl);
    }
    if (this._popMarkers) {
      this._popMarkers.hidden = mNodes.length === 0;
      this._popMarkers.replaceChildren(...mNodes);
    }
    this._syncLimitsHighlight();
  }
  _rebuildLimitsPopover() {
    if (!this._limitsPop) return;
    const rows = [];
    const errEl = document.createElement("span");
    errEl.className = "tsg-lim-err";
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const key = ax.limitKey;
        const lim = this.chart.getAxisLimit(key);
        const row = document.createElement("div");
        row.className = "tsg-lim-row";
        const lbl = document.createElement("span");
        lbl.className = "tsg-lim-lbl";
        const sideTag = sub.axes.length > 1 ? ` [${ax.spec.side === "right" ? "R" : "L"}]` : "";
        const unitTag = ax.spec.unit ? ` (${ax.spec.unit})` : "";
        lbl.textContent = `${sub.plot.label}${sub.axes.length > 1 ? ` \xB7 ${ax.spec.label || ax.spec.id}` : ""}${unitTag}${sideTag}`;
        const minIn = document.createElement("input");
        minIn.type = "number";
        minIn.step = "any";
        minIn.placeholder = "Auto";
        minIn.className = "tsg-lim-in";
        if (lim.mode !== "auto" && lim.min !== null && Number.isFinite(lim.min)) {
          minIn.value = String(Number(lim.min.toFixed(4)));
        }
        const maxIn = document.createElement("input");
        maxIn.type = "number";
        maxIn.step = "any";
        maxIn.placeholder = "Auto";
        maxIn.className = "tsg-lim-in";
        if (lim.mode !== "auto" && lim.max !== null && Number.isFinite(lim.max)) {
          maxIn.value = String(Number(lim.max.toFixed(4)));
        }
        const apply = () => {
          const minStr = minIn.value.trim();
          const maxStr = maxIn.value.trim();
          const minVal = minStr !== "" && Number.isFinite(Number(minStr)) ? Number(minStr) : null;
          const maxVal = maxStr !== "" && Number.isFinite(Number(maxStr)) ? Number(maxStr) : null;
          if (minVal !== null && maxVal !== null && maxVal <= minVal) {
            minIn.classList.add("is-invalid");
            maxIn.classList.add("is-invalid");
            errEl.textContent = `${lbl.textContent}: Max must be > Min`;
            return;
          }
          minIn.classList.remove("is-invalid");
          maxIn.classList.remove("is-invalid");
          errEl.textContent = "";
          this.chart.setAxisLimit(key, minVal === null && maxVal === null ? { mode: "auto" } : { mode: "manual", min: minVal, max: maxVal });
          this._syncLimitsHighlight();
          this.render({ force: true });
        };
        minIn.addEventListener("input", apply);
        maxIn.addEventListener("input", apply);
        const lockBtn = document.createElement("button");
        lockBtn.type = "button";
        lockBtn.className = "tsg-btn";
        lockBtn.textContent = "Lock";
        lockBtn.addEventListener("click", () => {
          const [curMin, curMax] = ax.yRange || [0, 1];
          const rMin = Number(curMin.toFixed(4));
          const rMax = Number(curMax.toFixed(4));
          minIn.value = String(rMin);
          maxIn.value = String(rMax);
          this.chart.setAxisLimit(key, { mode: "manual", min: rMin, max: rMax });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        const autoBtn = document.createElement("button");
        autoBtn.type = "button";
        autoBtn.className = "tsg-btn";
        autoBtn.textContent = "Auto";
        autoBtn.addEventListener("click", () => {
          minIn.value = "";
          maxIn.value = "";
          this.chart.setAxisLimit(key, { mode: "auto" });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        row.append(lbl, minIn, maxIn, lockBtn, autoBtn);
        rows.push(row);
      }
    }
    const foot = document.createElement("div");
    foot.className = "tsg-lim-foot";
    const resetBtn = document.createElement("button");
    resetBtn.type = "button";
    resetBtn.className = "tsg-btn";
    resetBtn.textContent = "Reset all to Auto";
    resetBtn.addEventListener("click", () => {
      this.chart.resetAllAxisLimits();
      this._rebuildLimitsPopover();
      this._syncLimitsHighlight();
      this.render({ force: true });
    });
    foot.append(resetBtn, errEl);
    rows.push(foot);
    this._limitsPop.replaceChildren(...rows);
    this._syncLimitsHighlight();
  }
  _bindDataSource(ds) {
    this._unsubDs?.();
    this._unsubDs = null;
    if (ds && typeof ds.onUpdate === "function") {
      this._unsubDs = ds.onUpdate(() => {
        this.chart.dirty = true;
      });
    }
  }
  // --- Public Imperative API ---
  setConfig(cfg) {
    this.config = normalizeConfig(cfg);
    this.chart.setConfig(this.config, { force: true });
    this._renderExtraActions();
    this._renderPresets();
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setDataSource(ds, { fitRange = false } = {}) {
    this.dataSource = ds || null;
    this.chart.setDataSource(this.dataSource);
    this._bindDataSource(this.dataSource);
    if (fitRange && ds?.getBounds) {
      const b = ds.getBounds();
      if (b.endUs > b.startUs) {
        this.chart.showWholeRange((b.endUs - b.startUs) * 1e-6);
      }
    }
    this.render({ force: true });
  }
  setLiveLock(bool) {
    this.chart.setLiveLock(bool);
    this._paintLiveBtn(this.chart.live);
    this.render({ force: true });
  }
  setWindowSeconds(sec) {
    this.chart.setWindowSeconds(sec);
    this._syncWindowUi(this.chart.windowSeconds);
    this.render({ force: true });
  }
  setViewRange(xMin, xMax) {
    this.chart.setViewRange(xMin, xMax);
    this.render({ force: true });
  }
  addPlot(plotSpec) {
    this.config = addPlotToConfig(this.config, plotSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  removePlot(plotId) {
    this.config = removePlotFromConfig(this.config, plotId);
    this.chart.removePlot(plotId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  addSeries(seriesSpec) {
    this.config = addSeriesToConfig(this.config, seriesSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  removeSeries(seriesId) {
    this.config = removeSeriesFromConfig(this.config, seriesId);
    this.chart.removeSeries(seriesId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setPlotRatios(ratios) {
    this.chart.setPlotRatios(ratios);
  }
  getPlotRatios() {
    return this.chart.getPlotRatios();
  }
  setSeriesVisible(id, vis) {
    this.chart.setSeriesVisible(id, vis);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  setMarkerVisible(id, vis) {
    this.chart.setMarkerVisible(id, vis);
    this.render({ force: true });
  }
  setAxisLimit(key, spec) {
    const ok = this.chart.setAxisLimit(key, spec);
    if (ok) {
      this._syncLimitsHighlight();
      this.render({ force: true });
    }
    return ok;
  }
  resetAllAxisLimits() {
    this.chart.resetAllAxisLimits();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  exportCsv(filename = "tsgraph-export.csv") {
    const last = this.chart._lastSeries;
    if (!last || !last.xs?.length) return null;
    const vis = this.config.series.filter((s) => this.chart.isSeriesVisible(s.id));
    const blob = exportSeriesCsvBlob({ xs: last.xs, ysById: last.ysById, series: vis });
    if (typeof document !== "undefined") downloadCsvBlob(filename, blob);
    return blob;
  }
  render(opts = null) {
    if (!opts?.force && !this.chart.dirty) return false;
    this.chart.dirty = false;
    return this.chart.update(opts);
  }
  resize() {
    this.chart.resize();
  }
  saveState() {
    const visibleSeries = {};
    for (const s of this.config.series) visibleSeries[s.id] = this.chart.isSeriesVisible(s.id);
    const limits = {};
    for (const sub of this.chart.subplots) {
      for (const ax of sub.axes) {
        const lim = this.chart.getAxisLimit(ax.limitKey);
        if (lim.mode !== "auto") limits[ax.limitKey] = lim;
      }
    }
    return {
      liveLock: this.chart.live,
      windowSeconds: this.chart.windowSeconds,
      xMin: this.chart.xMin,
      xMax: this.chart.xMax,
      ratios: this.chart.getPlotRatios(),
      visibleSeries,
      limits
    };
  }
  restoreState(st) {
    if (!st || typeof st !== "object") return;
    if (st.visibleSeries && typeof st.visibleSeries === "object") {
      for (const [id, v] of Object.entries(st.visibleSeries)) {
        this.chart.setSeriesVisible(id, !!v);
      }
    }
    if (st.limits && typeof st.limits === "object") {
      for (const [k, lim] of Object.entries(st.limits)) {
        this.chart.setAxisLimit(k, lim);
      }
    }
    if (st.ratios) this.chart.setPlotRatios(st.ratios, { persist: false });
    if (Number.isFinite(st.windowSeconds)) this.chart.setWindowSeconds(st.windowSeconds);
    if (st.liveLock === false && Number.isFinite(st.xMin) && Number.isFinite(st.xMax) && st.xMax > st.xMin) {
      this.chart.setViewRange(st.xMin, st.xMax);
    } else if (typeof st.liveLock === "boolean") {
      this.chart.setLiveLock(st.liveLock);
    }
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }
  dispose() {
    this._kbd?.dispose?.();
    this._ac.abort();
    this._ro?.disconnect?.();
    this._ro = null;
    this._unsubDs?.();
    this._unsubDs = null;
    this.chart.destroy();
    releaseShellStyle();
    releaseTsGraphStyle();
  }
};
function createTimeSeriesGraph(container, config = {}, dataSource = null, opts = {}) {
  return new TimeSeriesGraphView(container, config, dataSource, opts);
}
export {
  TimeSeriesGraphView,
  createTimeSeriesGraph
};
