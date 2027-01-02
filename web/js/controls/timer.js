// Standardized Duration / Countdown Timer control ('compact' | 'pill' | 'mini') for BTGW & PEX UIs.
// Displays live remaining time as zero-padded hh:mm:ss (00:00:00 when off, --:--:-- unknown)
// flanked by configurable decrease/increase step buttons (or absolute presets) and optional clear.
// Manual <input> stays hidden until clicking the hh:mm:ss display or pressing 0-9 / E.
// Keyboard follows the nav.js / keys.js Browse-vs-Edit contract (single focus stop in Browse).

import { parseDuration } from './duration.js';

const setOrRm = (el, k, v) => (v !== '' && v != null ? el.setAttribute(k, String(v)) : el.removeAttribute(k));
const refreshHints = () => { if (typeof window !== 'undefined') window.__btgwApp?.keys?.refreshHint?.(); };
const stop = (e) => { e.preventDefault(); e.stopPropagation(); };

export function formatTimerHMS(secs) {
  if (secs == null || !Number.isFinite(Number(secs))) return '--:--:--';
  const t = Math.max(0, Math.floor(Number(secs)));
  const p = (n) => (n < 10 ? '0' : '') + n;
  return `${p(Math.floor(t / 3600))}:${p(Math.floor((t % 3600) / 60))}:${p(t % 60)}`;
}

export function formatStepLabel(deltaSecs) {
  const n = Math.round(Number(deltaSecs) || 0);
  if (n === 0) return '0';
  const sign = n < 0 ? '\u2212' : '+';
  const a = Math.abs(n);
  if (a % 3600 === 0) return `${sign}${a / 3600}h`;
  if (a % 60 === 0) return `${sign}${a / 60}m`;
  return `${sign}${a}s`;
}

function mkBtn(cls, text, attr, val, ariaLabel) {
  const b = document.createElement('button');
  b.type = 'button';
  b.className = `btgw-tmr-btn ${cls}`;
  b.setAttribute('tabindex', '-1');
  b.setAttribute(attr, String(val));
  if (ariaLabel) {
    b.setAttribute('aria-label', ariaLabel);
    b.setAttribute('title', ariaLabel);
  }
  b.textContent = text;
  return b;
}

export class TimerControl {
  constructor(opts = {}) {
    this._min = opts.min != null ? Math.max(0, Math.round(Number(opts.min))) : 0;
    this._max = opts.max != null ? Math.max(this._min, Math.round(Number(opts.max))) : 86400;
    this._step = opts.step > 0 ? Math.round(Number(opts.step)) : 900;
    this._coarseStep = opts.coarseStep === null || opts.coarseStep === 0
      ? null
      : (opts.coarseStep > 0 ? Math.round(Number(opts.coarseStep)) : 3600);
    this._variant = opts.variant === 'pill' || opts.variant === 'mini' ? opts.variant : 'compact';
    this._showCoarse = opts.showCoarse !== undefined
      ? !!(opts.showCoarse && this._coarseStep)
      : (this._variant !== 'mini' && !!this._coarseStep);
    this._absolute = !!opts.absolute;
    this._countdown = opts.countdown !== false;
    this._autoTick = opts.autoTick !== false;
    this._holdRepeat = opts.holdRepeat !== false && !this._absolute;
    this._disabled = !!opts.disabled;
    this._pending = false;
    this._onChange = typeof opts.onChange === 'function' ? opts.onChange : null;
    this._onInvalid = typeof opts.onInvalid === 'function' ? opts.onInvalid : null;

    this._baseVal = null;
    this._anchorAt = 0;
    this._editVal = null;
    this._preEditVal = null;
    this._editMode = null; // null | 'adjust' | 'typing'
    this._hold = null;
    this._suppressClick = false;
    this._suppressTimer = 0;
    this._tickId = 0;
    this._invalidTimer = 0;
    this._closingInput = false;
    this._destroyed = false;

    const root = document.createElement('div');
    root.className = 'btgw-tmr';
    root.setAttribute('role', 'spinbutton');
    root.setAttribute('tabindex', '0');
    root.setAttribute('data-tmr-variant', this._variant);
    if (this._absolute) root.setAttribute('data-tmr-mode', 'preset');
    if (opts.ariaLabel) root.setAttribute('aria-label', String(opts.ariaLabel));
    this.el = root;

    this._stepBtns = [];
    this._clearBtn = null;

    const display = document.createElement('span');
    display.className = 'btgw-tmr-val';
    display.setAttribute('title', 'Click to enter duration (hh:mm:ss, 1h30m, 90m, or minutes)');
    display.textContent = '--:--:--';
    this._valEl = display;

    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'btgw-tmr-input';
    input.inputMode = 'text';
    input.autocomplete = 'off';
    input.spellcheck = false;
    input.hidden = true;
    input.setAttribute('tabindex', '-1');
    input.setAttribute('placeholder', 'hh:mm:ss');
    input.setAttribute('aria-label', opts.ariaLabel ? `${opts.ariaLabel} manual duration` : 'Manual duration');
    this._input = input;

    const center = document.createElement('span');
    center.className = 'btgw-tmr-center';
    center.append(display, input);
    this._centerEl = center;

    this._buildButtons(opts, root, center);

    this._onClick = (e) => this._handleClick(e);
    this._onPointerDown = (e) => this._handlePointerDown(e);
    this._onPointerEnd = (e) => this._endHold(e?.type === 'pointerup');
    this._onKeyDown = (e) => this._handleKeyDown(e);
    this._onFocusOut = (e) => this._handleFocusOut(e);
    this._onInputKeyDown = (e) => this._handleInputKeyDown(e);
    this._onInputBlur = () => { if (this._editMode === 'typing' && !this._closingInput) this._closeInput({ commit: true, restoreFocus: false }); };

    this._rootEvs = [
      ['click', this._onClick], ['pointerdown', this._onPointerDown],
      ['pointerup', this._onPointerEnd], ['pointercancel', this._onPointerEnd],
      ['keydown', this._onKeyDown], ['focusout', this._onFocusOut], ['blur', this._onFocusOut],
    ];
    for (const [ev, fn] of this._rootEvs) root.addEventListener(ev, fn);
    input.addEventListener('keydown', this._onInputKeyDown);
    input.addEventListener('blur', this._onInputBlur);

    this.setDisabled(this._disabled);
    this.set(Object.prototype.hasOwnProperty.call(opts, 'value') ? opts.value : null);
  }

  _buildButtons(opts, root, center) {
    const dec = [];
    const inc = [];
    const pre = [];
    let hasClear = false;

    if (Array.isArray(opts.steps) && opts.steps.length) {
      for (const [rawV, rawL] of opts.steps) {
        const v = Math.round(Number(rawV) || 0);
        const l = rawL != null ? String(rawL) : formatStepLabel(v);
        if (this._absolute) {
          pre.push({ el: mkBtn(v === 0 ? 'btgw-tmr-clear' : 'btgw-tmr-preset', l, 'data-tmr-abs', v, v === 0 ? 'Clear timer' : `Set timer to ${l}`), val: v, kind: 'abs' });
        } else if (v === 0) {
          hasClear = true;
          this._clearBtn = mkBtn('btgw-tmr-clear', l === 'Cancel' ? '\u00d7' : l, 'data-tmr-clear', 1, 'Clear timer');
        } else if (v < 0) {
          dec.push({ el: mkBtn('btgw-tmr-dec', l, 'data-tmr-delta', v, `Decrease by ${l.replace(/^[\u2212-]/, '')}`), delta: v, kind: 'delta' });
        } else {
          inc.push({ el: mkBtn('btgw-tmr-inc', l, 'data-tmr-delta', v, `Increase by ${l.replace(/^\+/, '')}`), delta: v, kind: 'delta' });
        }
      }
      if (!this._absolute && !hasClear && opts.showClear === true && this._min === 0) {
        this._clearBtn = mkBtn('btgw-tmr-clear', '\u00d7', 'data-tmr-clear', 1, 'Clear timer');
      }
    } else {
      const addPair = (mag, lbl, cls, miniSym = false) => {
        const amt = lbl || formatStepLabel(mag).slice(1);
        const dl = miniSym ? '\u2212' : `\u2212${amt}`;
        const il = miniSym ? '+' : `+${amt}`;
        dec.push({ el: mkBtn(`btgw-tmr-dec${cls}`, dl, 'data-tmr-delta', -mag, `Decrease by ${amt}`), delta: -mag, kind: 'delta' });
        inc.unshift({ el: mkBtn(`btgw-tmr-inc${cls}`, il, 'data-tmr-delta', mag, `Increase by ${amt}`), delta: mag, kind: 'delta' });
      };
      if (this._showCoarse && this._coarseStep) addPair(this._coarseStep, opts.coarseLabel, ' btgw-tmr-coarse');
      addPair(this._step, opts.stepLabel, '', this._variant === 'mini' && !opts.stepLabel);
      if (opts.showClear !== false && this._min === 0) {
        this._clearBtn = mkBtn('btgw-tmr-clear', '\u00d7', 'data-tmr-clear', 1, 'Clear timer');
      }
    }

    if (this._absolute) {
      root.appendChild(center);
      for (const p of pre) { root.appendChild(p.el); this._stepBtns.push(p); }
    } else {
      for (const d of dec) { root.appendChild(d.el); this._stepBtns.push(d); }
      root.appendChild(center);
      for (const i of inc) { root.appendChild(i.el); this._stepBtns.push(i); }
      if (this._clearBtn) root.appendChild(this._clearBtn);
    }
  }

  get isEditing() { return this._editMode !== null || this._hold !== null; }

  _clamp(n) { return Math.max(this._min, Math.min(this._max, Math.round(Number(n) || 0))); }

  _liveSeconds() {
    if (this._editMode === 'adjust' && this._editVal !== null) return this._editVal;
    if (this._baseVal === null) return null;
    if (!this._countdown || this._baseVal <= 0) return this._baseVal;
    return Math.max(0, this._baseVal - Math.max(0, Math.floor((Date.now() - this._anchorAt) / 1000)));
  }

  _syncAutoTick() {
    const need = !this._destroyed && this._autoTick && this._countdown && !this._editMode && (this._liveSeconds() || 0) > 0;
    if (need && !this._tickId) {
      this._tickId = setInterval(() => this.tick(), 1000);
      this._tickId.unref?.();
    } else if (!need && this._tickId) {
      clearInterval(this._tickId);
      this._tickId = 0;
    }
  }

  _paint() {
    const cur = this._liveSeconds();
    const unknown = cur === null;
    const active = cur !== null && cur > 0;
    const txt = formatTimerHMS(cur);
    if (this._valEl.textContent !== txt) this._valEl.textContent = txt;
    this.el.classList.toggle('is-unknown', unknown);
    this.el.classList.toggle('is-active', active);
    this.el.classList.toggle('is-off', !unknown && !active);
    setOrRm(this.el, 'aria-valuemin', this._min);
    setOrRm(this.el, 'aria-valuemax', this._max);
    setOrRm(this.el, 'aria-valuenow', cur !== null ? cur : '');
    this.el.setAttribute('aria-valuetext', unknown ? 'Unknown' : active ? txt : 'Off');

    const atMin = cur !== null && cur <= this._min;
    const atMax = cur !== null && cur >= this._max;
    for (const b of this._stepBtns) {
      if (b.kind === 'delta') b.el.disabled = this._disabled || (b.delta < 0 ? (atMin || cur === null) : atMax);
      else { b.el.disabled = this._disabled; b.el.classList.toggle('is-current', cur !== null && cur === b.val); }
    }
    if (this._clearBtn) this._clearBtn.disabled = this._disabled || !active;
  }

  set(secs) {
    const n = (secs == null || secs === '') ? NaN : Number(secs);
    this._baseVal = Number.isFinite(n) ? this._clamp(n) : null;
    this._anchorAt = this._baseVal !== null ? Date.now() : 0;
    this._paint();
    this._syncAutoTick();
    return this;
  }

  get() { return this._liveSeconds(); }

  tick() {
    if (this._destroyed || this._editMode) return this;
    this._paint();
    if ((this._liveSeconds() || 0) <= 0) this._syncAutoTick();
    return this;
  }

  setDisabled(d) {
    this._disabled = !!d;
    if (this._disabled) { this._cancelHold(); this._clearActiveEdit(true); }
    this.el.classList.toggle('is-disabled', this._disabled);
    setOrRm(this.el, 'aria-disabled', this._disabled ? 'true' : '');
    this.el.setAttribute('tabindex', this._disabled ? '-1' : '0');
    this._paint();
    return this;
  }

  setPending(p) {
    this._pending = !!p;
    this.el.classList.toggle('is-pending', this._pending);
    setOrRm(this.el, 'aria-busy', this._pending ? 'true' : '');
    return this;
  }

  _clearActiveEdit(revert = false) {
    if (this._editMode === 'typing') this._closeInput({ commit: false, restoreFocus: false });
    else if (this._editMode === 'adjust') this._exitAdjust({ revert, silent: !revert });
  }

  _applyDelta(delta) {
    const cur = this._liveSeconds();
    const next = this._clamp((cur === null ? 0 : cur) + delta);
    if (cur !== null && next === cur) return false;
    if (this._editMode === 'adjust') this._editVal = next;
    else { this._baseVal = next; this._anchorAt = Date.now(); }
    this._paint();
    return true;
  }

  _commitValue(next, prev) {
    const clamped = this._clamp(next);
    this._baseVal = clamped;
    this._anchorAt = Date.now();
    this._paint();
    this._syncAutoTick();
    if (clamped !== prev) this._onChange?.(clamped);
  }

  _cancelHold() {
    if (!this._hold) return;
    clearTimeout(this._hold.delayId);
    clearInterval(this._hold.repeatId);
    this._hold = null;
    if (typeof window !== 'undefined') {
      window.removeEventListener?.('pointerup', this._onPointerEnd);
      window.removeEventListener?.('pointercancel', this._onPointerEnd);
    }
  }

  _endHold(fromUp) {
    if (!this._hold) return;
    const { startVal } = this._hold;
    this._cancelHold();
    if (fromUp) {
      this._suppressClick = true;
      clearTimeout(this._suppressTimer);
      this._suppressTimer = setTimeout(() => { this._suppressClick = false; this._suppressTimer = 0; }, 400);
    }
    const finalVal = this._liveSeconds();
    this._syncAutoTick();
    if (finalVal !== null && finalVal !== startVal) this._onChange?.(finalVal);
  }

  _handlePointerDown(e) {
    if (this._disabled || !this._holdRepeat || (e.button != null && e.button !== 0)) return;
    const btn = e.target?.closest?.('[data-tmr-delta]');
    if (!btn || btn.disabled) return;
    const delta = Number(btn.getAttribute('data-tmr-delta'));
    if (!delta) return;
    this._suppressClick = false;
    clearTimeout(this._suppressTimer);
    this._suppressTimer = 0;
    this._clearActiveEdit(false);
    const startVal = this._liveSeconds();
    this._applyDelta(delta);
    const hold = { startVal, delta, delayId: 0, repeatId: 0 };
    hold.delayId = setTimeout(() => {
      if (this._hold !== hold) return;
      hold.repeatId = setInterval(() => { if (this._hold === hold) this._applyDelta(delta); }, 95);
    }, 380);
    this._hold = hold;
    if (typeof window !== 'undefined') {
      window.addEventListener?.('pointerup', this._onPointerEnd);
      window.addEventListener?.('pointercancel', this._onPointerEnd);
    }
  }

  _handleClick(e) {
    if (this._disabled) return;
    if (e.target === this._valEl || e.target?.closest?.('.btgw-tmr-val')) {
      stop(e);
      this.openEdit();
      return;
    }
    const clearBtn = e.target?.closest?.('[data-tmr-clear]');
    if (clearBtn && !clearBtn.disabled) {
      this._clearActiveEdit(false);
      this._commitValue(this._min, this._liveSeconds());
      return;
    }
    const absBtn = e.target?.closest?.('[data-tmr-abs]');
    if (absBtn && !absBtn.disabled) {
      this._clearActiveEdit(false);
      this._commitValue(Number(absBtn.getAttribute('data-tmr-abs')), this._liveSeconds());
      return;
    }
    const btn = e.target?.closest?.('[data-tmr-delta]');
    if (!btn || btn.disabled) return;
    if (this._suppressClick) { this._suppressClick = false; return; }
    const delta = Number(btn.getAttribute('data-tmr-delta'));
    if (!delta) return;
    this._clearActiveEdit(false);
    const prev = this._liveSeconds();
    if (this._applyDelta(delta)) {
      const next = this._liveSeconds();
      this._syncAutoTick();
      if (next !== null && next !== prev) this._onChange?.(next);
    }
  }

  _enterAdjust() {
    this._preEditVal = this._liveSeconds();
    this._editVal = this._preEditVal ?? this._min;
    this._editMode = 'adjust';
    this.el.setAttribute('data-nav-editing', 'adjust');
    this.el.classList.add('is-editing');
    this._syncAutoTick();
    this._paint();
    refreshHints();
  }

  _exitAdjust({ revert = false, silent = false } = {}) {
    if (this._editMode !== 'adjust') return;
    const pre = this._preEditVal;
    const draft = this._editVal;
    this._editMode = this._editVal = this._preEditVal = null;
    this.el.removeAttribute('data-nav-editing');
    this.el.classList.remove('is-editing');
    if (revert) { this._paint(); this._syncAutoTick(); }
    else if (draft !== null) {
      this._baseVal = this._clamp(draft);
      this._anchorAt = Date.now();
      this._paint();
      this._syncAutoTick();
      if (!silent && this._baseVal !== pre) this._onChange?.(this._baseVal);
    }
    refreshHints();
  }

  openEdit(seed = null) {
    if (this._disabled) return this;
    this._cancelHold();
    const cur = this._editMode === 'adjust' ? this._editVal : this._liveSeconds();
    if (this._editMode !== 'typing') this._preEditVal = this._editMode === 'adjust' ? this._preEditVal : cur;
    this._editMode = 'typing';
    this._editVal = null;
    this.el.setAttribute('data-nav-editing', 'typing');
    this.el.classList.add('is-editing', 'is-typing');
    this._valEl.hidden = true;
    this._input.hidden = false;
    this._input.setAttribute('tabindex', '0');
    this._input.setAttribute('data-nav-editing', 'typing');
    this._input.setAttribute('data-nav-own-edit', '1');
    this._input.value = seed != null ? String(seed) : (cur && cur > 0 ? formatTimerHMS(cur) : '');
    this._syncAutoTick();
    this._input.focus?.({ preventScroll: true });
    if (seed == null) this._input.select?.();
    else this._input.setSelectionRange?.(this._input.value.length, this._input.value.length);
    refreshHints();
    return this;
  }

  _closeInput({ commit = false, restoreFocus = true } = {}) {
    if (this._editMode !== 'typing' || this._closingInput) return;
    this._closingInput = true;
    const raw = String(this._input.value ?? '').trim();
    const pre = this._preEditVal;
    this._editMode = this._preEditVal = null;
    this._input.hidden = true;
    this._input.setAttribute('tabindex', '-1');
    this._input.removeAttribute('data-nav-editing');
    this._input.removeAttribute('data-nav-own-edit');
    this._valEl.hidden = false;
    this.el.removeAttribute('data-nav-editing');
    this.el.classList.remove('is-editing', 'is-typing');

    if (commit && raw !== '') {
      const low = raw.toLowerCase();
      const parsed = (low === 'off' || low === '0') ? 0 : parseDuration(raw);
      const err = parsed == null ? 'format' : parsed > this._max ? 'max' : parsed < this._min ? 'min' : null;
      if (err) {
        this.el.classList.add('is-invalid');
        clearTimeout(this._invalidTimer);
        this._invalidTimer = setTimeout(() => { this.el.classList.remove('is-invalid'); this._invalidTimer = 0; }, 900);
        this._onInvalid?.(raw, err);
      } else {
        this._baseVal = this._clamp(parsed);
        this._anchorAt = Date.now();
        if (this._baseVal !== pre) this._onChange?.(this._baseVal);
      }
    }
    this._paint();
    this._syncAutoTick();
    if (restoreFocus) this.el.focus?.({ preventScroll: true });
    this._closingInput = false;
    refreshHints();
  }

  _handleInputKeyDown(e) {
    if (e.altKey || e.ctrlKey || e.metaKey) return;
    if (e.key === 'Enter' || e.code === 'Enter' || e.code === 'NumpadEnter') {
      stop(e); this._closeInput({ commit: true, restoreFocus: true });
    } else if (e.key === 'Escape' || e.code === 'Escape') {
      stop(e); this._closeInput({ commit: false, restoreFocus: true });
    }
  }

  _handleKeyDown(e) {
    if (this._disabled || e.altKey || e.ctrlKey || e.metaKey || e.target === this._input) return;
    const key = e.key || '', code = e.code || '';
    const isAct = code === 'Space' || key === ' ' || code === 'Enter' || key === 'Enter' || code === 'NumpadEnter';

    if (!this._editMode) {
      if (isAct) { stop(e); this._enterAdjust(); }
      else if (key >= '0' && key <= '9') { stop(e); this.openEdit(key); }
      else if (key === 'e' || key === 'E') { stop(e); this.openEdit(); }
      return;
    }
    if (code === 'Escape' || key === 'Escape') { stop(e); this._exitAdjust({ revert: true }); return; }
    if (isAct) { stop(e); this._exitAdjust({ revert: false }); return; }
    const mag = e.shiftKey ? (this._coarseStep || this._step * 4) : this._step;
    if (code === 'ArrowUp' || key === 'ArrowUp' || code === 'KeyK' || code === 'ArrowRight' || key === 'ArrowRight' || code === 'KeyL') {
      stop(e); this._applyDelta(mag);
    } else if (code === 'ArrowDown' || key === 'ArrowDown' || code === 'KeyJ' || code === 'ArrowLeft' || key === 'ArrowLeft' || code === 'KeyH') {
      stop(e); this._applyDelta(-mag);
    } else if (code === 'Home' || key === 'Home' || key === '0' || code === 'Backspace' || code === 'Delete') {
      stop(e); this._editVal = this._min; this._paint();
    } else if (code === 'End' || key === 'End') {
      stop(e); this._editVal = this._max; this._paint();
    } else if ((key >= '1' && key <= '9') || key === ':') {
      stop(e); this.openEdit(key);
    } else if (key === 'e' || key === 'E') {
      stop(e); this.openEdit();
    }
  }

  _handleFocusOut(e) {
    if (!this._editMode) return;
    if (e?.relatedTarget && this.el.contains?.(e.relatedTarget)) return;
    if (this._editMode === 'adjust') this._exitAdjust({ revert: true });
    else if (this._editMode === 'typing' && !this._closingInput) this._closeInput({ commit: true, restoreFocus: false });
  }

  destroy() {
    this._destroyed = true;
    this._cancelHold();
    clearTimeout(this._suppressTimer);
    clearTimeout(this._invalidTimer);
    clearInterval(this._tickId);
    this._suppressTimer = this._invalidTimer = this._tickId = 0;
    if (this._editMode) {
      this._editMode = null;
      this.el.removeAttribute('data-nav-editing');
      this._input.removeAttribute('data-nav-editing');
      this._input.removeAttribute('data-nav-own-edit');
      refreshHints();
    }
    for (const [ev, fn] of this._rootEvs) this.el.removeEventListener(ev, fn);
    this._input.removeEventListener('keydown', this._onInputKeyDown);
    this._input.removeEventListener('blur', this._onInputBlur);
  }
}

export function createTimer(opts) { return new TimerControl(opts); }
