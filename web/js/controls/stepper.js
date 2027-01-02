// Standardized Increment Stepper control ('compact' | 'pill') for BTGW & PEX UIs.
// Pointer: single click/tap steps & commits; hold-to-repeat (380 ms delay,
// 95 ms interval) previews visually and invokes onChange once on release.
// Keyboard: Browse-vs-Edit contract with nav.js/keys.js:
//   - Browse: plain hjkl/arrows pass through; Space/Enter -> data-nav-editing="adjust";
//     0-9 (or -/. when allowed) -> data-nav-editing="typing".
//   - Adjust: k/Up/l/Right (+step, Shift coarse), j/Down/h/Left (-step), Home/End,
//     digits switch to typing, Space/Enter commits, Esc/blur reverts.
//   - Typing: multi-digit entry + Backspace, Space/Enter clamps/snaps & commits,
//     Esc/blur reverts.

const setOrRm = (el, k, v) => (v !== '' && v != null ? el.setAttribute(k, String(v)) : el.removeAttribute(k));
const refreshHints = () => { if (typeof window !== 'undefined') window.__btgwApp?.keys?.refreshHint?.(); };

function decimalsOf(n) {
  if (!Number.isFinite(n)) return 0;
  const s = String(n).toLowerCase();
  if (s.includes('e-')) return Number(s.split('e-')[1]) || 0;
  const dot = s.indexOf('.');
  return dot < 0 ? 0 : s.length - dot - 1;
}

function mkBtn(cls, text, dir, label) {
  const b = document.createElement('button');
  b.type = 'button';
  b.className = `btgw-step-btn ${cls}`;
  b.setAttribute('tabindex', '-1');
  b.setAttribute('data-step-dir', String(dir));
  b.setAttribute('aria-label', label);
  b.textContent = text;
  return b;
}

export class Stepper {
  constructor(opts = {}) {
    this._min = opts.min != null ? Number(opts.min) : -Infinity;
    this._max = opts.max != null ? Number(opts.max) : Infinity;
    this._step = opts.step > 0 ? Number(opts.step) : 1;
    this._coarseStep = opts.coarseStep > 0 ? Number(opts.coarseStep) : null;
    this._showCoarse = !!(opts.showCoarse && this._coarseStep);
    this._unit = opts.unit ? String(opts.unit) : '';
    this._digits = opts.digits != null ? Number(opts.digits) : null;
    this._variant = opts.variant === 'pill' ? 'pill' : 'compact';
    this._disabled = !!opts.disabled;
    this._pending = false;
    this._holdRepeat = opts.holdRepeat !== false;
    this._onChange = typeof opts.onChange === 'function' ? opts.onChange : null;

    this._val = null;
    this._editMode = null; // null | 'adjust' | 'typing'
    this._preEditVal = null;
    this._draft = '';
    this._hold = null;
    this._suppressClick = false;
    this._suppressTimer = 0;

    const root = document.createElement('div');
    root.className = 'btgw-step';
    root.setAttribute('role', 'spinbutton');
    root.setAttribute('tabindex', '0');
    root.setAttribute('data-step-variant', this._variant);
    if (opts.ariaLabel) root.setAttribute('aria-label', String(opts.ariaLabel));
    this.el = root;

    this._cDecBtn = this._showCoarse ? mkBtn('btgw-step-coarse', '\u00ab', -2, `Decrease by ${this._coarseStep}`) : null;
    this._decBtn = mkBtn('btgw-step-dec', '\u2212', -1, 'Decrease');
    this._valEl = document.createElement('span');
    this._valEl.className = 'btgw-step-val';
    this._incBtn = mkBtn('btgw-step-inc', '+', 1, 'Increase');
    this._cIncBtn = this._showCoarse ? mkBtn('btgw-step-coarse', '\u00bb', 2, `Increase by ${this._coarseStep}`) : null;

    if (this._cDecBtn) root.appendChild(this._cDecBtn);
    root.append(this._decBtn, this._valEl, this._incBtn);
    if (this._cIncBtn) root.appendChild(this._cIncBtn);

    this._onClick = (e) => this._handleClick(e);
    this._onPointerDown = (e) => this._handlePointerDown(e);
    this._onPointerEnd = (e) => this._endHold(e?.type === 'pointerup');
    this._onKeyDown = (e) => this._handleKeyDown(e);
    this._onFocusOut = (e) => this._handleFocusOut(e);

    root.addEventListener('click', this._onClick);
    root.addEventListener('pointerdown', this._onPointerDown);
    root.addEventListener('pointerup', this._onPointerEnd);
    root.addEventListener('pointercancel', this._onPointerEnd);
    root.addEventListener('keydown', this._onKeyDown);
    root.addEventListener('focusout', this._onFocusOut);
    root.addEventListener('blur', this._onFocusOut);

    this.setDisabled(this._disabled);
    this.set(Object.prototype.hasOwnProperty.call(opts, 'value') ? opts.value : null);
  }

  get isEditing() { return this._editMode !== null || this._hold !== null; }

  _prec(extra = 0) {
    return Math.min(10, Math.max(
      decimalsOf(this._step),
      decimalsOf(extra),
      Number.isFinite(this._min) ? decimalsOf(this._min) : 0,
      this._digits != null ? this._digits : 0,
    ));
  }

  _clamp(n) {
    if (Number.isFinite(this._min) && n < this._min) n = this._min;
    if (Number.isFinite(this._max) && n > this._max) n = this._max;
    return Object.is(n, -0) ? 0 : n;
  }

  _snapClamp(n) {
    if (!Number.isFinite(n)) return null;
    const step = this._step > 0 ? this._step : 1;
    const base = Number.isFinite(this._min) ? this._min : 0;
    let v = base + Math.round((n - base) / step) * step;
    v = Number(this._clamp(v).toFixed(this._prec()));
    return Object.is(v, -0) ? 0 : v;
  }

  _stepBy(delta, isCoarse = false) {
    let next;
    if (this._val === null) {
      const start = delta >= 0
        ? (Number.isFinite(this._min) ? this._min : 0)
        : (Number.isFinite(this._max) ? this._max : 0);
      next = this._snapClamp(start);
    } else if (isCoarse) {
      next = Number(this._clamp(this._val + delta).toFixed(this._prec(Math.abs(delta))));
      if (Object.is(next, -0)) next = 0;
    } else {
      next = this._snapClamp(this._val + delta);
    }
    if (next === null || next === this._val) return false;
    this._val = next;
    this._paint();
    return true;
  }

  _format(val) {
    if (val === null) return '\u2014';
    const num = this._digits != null ? val.toFixed(this._digits) : String(val);
    return this._unit ? `${num} ${this._unit}` : num;
  }

  _paint() {
    const typing = this._editMode === 'typing';
    const unknown = !typing && this._val === null;
    const txt = typing
      ? (this._draft ? (this._unit ? `${this._draft} ${this._unit}` : this._draft) : '\u2014')
      : this._format(this._val);

    this._valEl.textContent = txt;
    this.el.classList.toggle('is-unknown', unknown);

    setOrRm(this.el, 'aria-valuemin', Number.isFinite(this._min) ? this._min : '');
    setOrRm(this.el, 'aria-valuemax', Number.isFinite(this._max) ? this._max : '');
    setOrRm(this.el, 'aria-valuenow', this._val !== null ? this._val : '');
    this.el.setAttribute('aria-valuetext', txt);

    const atMin = this._val !== null && Number.isFinite(this._min) && this._val <= this._min;
    const atMax = this._val !== null && Number.isFinite(this._max) && this._val >= this._max;
    const decOff = this._disabled || atMin;
    const incOff = this._disabled || atMax;
    this._decBtn.disabled = decOff;
    if (this._cDecBtn) this._cDecBtn.disabled = decOff;
    this._incBtn.disabled = incOff;
    if (this._cIncBtn) this._cIncBtn.disabled = incOff;
  }

  set(val) {
    if (val == null || val === '') this._val = null;
    else {
      const n = Number(val);
      this._val = Number.isFinite(n) ? (Object.is(n, -0) ? 0 : n) : null;
    }
    this._paint();
    return this;
  }

  get() { return this._val; }

  setDisabled(d) {
    this._disabled = !!d;
    if (this._disabled) {
      this._cancelHold();
      if (this._editMode) this._exitEdit({ revert: true });
    }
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

  setBounds({ min, max, step, coarseStep } = {}) {
    if (min !== undefined) this._min = min != null ? Number(min) : -Infinity;
    if (max !== undefined) this._max = max != null ? Number(max) : Infinity;
    if (step !== undefined && step > 0) this._step = Number(step);
    if (coarseStep !== undefined) this._coarseStep = coarseStep > 0 ? Number(coarseStep) : null;
    if (this._val !== null) this._val = this._clamp(this._val);
    this._paint();
    return this;
  }

  _dirInfo(btn) {
    const dir = Number(btn?.getAttribute?.('data-step-dir'));
    if (!dir) return null;
    const isCoarse = Math.abs(dir) === 2;
    const mag = isCoarse ? (this._coarseStep || this._step * 5) : this._step;
    return { delta: dir > 0 ? mag : -mag, isCoarse };
  }

  _clearEditForPointer() {
    if (!this._editMode) return;
    this._editMode = null;
    this._preEditVal = null;
    this._draft = '';
    this.el.removeAttribute('data-nav-editing');
    this.el.classList.remove('is-editing');
    refreshHints();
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
    if (this._val !== startVal) this._onChange?.(this._val);
  }

  _handlePointerDown(e) {
    if (this._disabled || !this._holdRepeat) return;
    if (e.button != null && e.button !== 0) return;
    const btn = e.target?.closest?.('.btgw-step-btn');
    if (!btn || !this.el.contains(btn) || btn.disabled) return;
    const info = this._dirInfo(btn);
    if (!info) return;

    this._suppressClick = false;
    clearTimeout(this._suppressTimer);
    this._suppressTimer = 0;
    this._clearEditForPointer();
    this._cancelHold();
    const startVal = this._val;
    this._stepBy(info.delta, info.isCoarse);

    const hold = { startVal, delayId: 0, repeatId: 0 };
    hold.delayId = setTimeout(() => {
      if (this._hold !== hold) return;
      this._stepBy(info.delta, info.isCoarse);
      hold.repeatId = setInterval(() => {
        if (this._hold !== hold || this._disabled) { this._cancelHold(); return; }
        this._stepBy(info.delta, info.isCoarse);
      }, 95);
    }, 380);
    this._hold = hold;

    if (typeof window !== 'undefined') {
      window.addEventListener?.('pointerup', this._onPointerEnd);
      window.addEventListener?.('pointercancel', this._onPointerEnd);
    }
  }

  _handleClick(e) {
    if (this._disabled) return;
    if (this._suppressClick) {
      this._suppressClick = false;
      clearTimeout(this._suppressTimer);
      this._suppressTimer = 0;
      return;
    }
    const btn = e.target?.closest?.('.btgw-step-btn');
    if (!btn || !this.el.contains(btn) || btn.disabled) return;
    const info = this._dirInfo(btn);
    if (!info) return;

    this._clearEditForPointer();
    if (this._stepBy(info.delta, info.isCoarse)) {
      this._onChange?.(this._val);
    }
  }

  _allowMinus() { return !(Number.isFinite(this._min) && this._min >= 0); }
  _allowDot() { return decimalsOf(this._step) > 0 || (this._digits != null && this._digits > 0); }

  _isNumStartKey(key) {
    if (key >= '0' && key <= '9') return true;
    if (key === '-' && this._allowMinus()) return true;
    if (key === '.' && this._allowDot()) return true;
    return false;
  }

  _enterEdit(mode, draft = '') {
    if (this._disabled) return;
    if (!this._editMode) this._preEditVal = this._val;
    this._editMode = mode;
    this._draft = draft;
    this.el.setAttribute('data-nav-editing', mode);
    this.el.classList.add('is-editing');
    this._paint();
    refreshHints();
  }

  _exitEdit({ commit = false, revert = false } = {}) {
    if (!this._editMode) return;
    const mode = this._editMode;
    const prev = this._preEditVal;
    const draft = this._draft;
    this._editMode = null;
    this._preEditVal = null;
    this._draft = '';
    this.el.removeAttribute('data-nav-editing');
    this.el.classList.remove('is-editing');

    if (revert) {
      this._val = prev;
      this._paint();
    } else if (commit) {
      if (mode === 'typing') {
        const parsed = draft.trim() === '' ? NaN : Number(draft);
        if (Number.isFinite(parsed)) this._val = this._snapClamp(parsed);
        else this._val = prev;
      }
      this._paint();
      if (this._val !== prev) this._onChange?.(this._val);
    } else {
      this._paint();
    }
    refreshHints();
  }

  _handleKeyDown(e) {
    if (this._disabled || e.altKey || e.ctrlKey || e.metaKey) return;
    const k = e.code || e.key;
    const isAct = k === 'Space' || e.key === ' ' || k === 'Enter' || e.key === 'Enter';
    const consume = () => { e.preventDefault?.(); e.stopPropagation?.(); };

    if (!this._editMode) {
      if (isAct && !e.repeat) { consume(); this._enterEdit('adjust'); return; }
      if (typeof e.key === 'string' && e.key.length === 1 && this._isNumStartKey(e.key)) {
        consume();
        this._enterEdit('typing', e.key);
      }
      return;
    }

    if (isAct) { consume(); this._exitEdit({ commit: true }); return; }
    if (k === 'Escape' || e.key === 'Escape') { consume(); this._exitEdit({ revert: true }); return; }

    if (this._editMode === 'typing') {
      if (k === 'Backspace' || e.key === 'Backspace') {
        consume();
        this._draft = this._draft.slice(0, -1);
        this._paint();
        return;
      }
      if (typeof e.key === 'string' && e.key.length === 1) {
        if (e.key >= '0' && e.key <= '9') {
          consume();
          this._draft += e.key;
          this._paint();
        } else if (e.key === '-' && this._allowMinus() && this._draft === '') {
          consume();
          this._draft = '-';
          this._paint();
        } else if (e.key === '.' && this._allowDot() && !this._draft.includes('.')) {
          consume();
          this._draft += '.';
          this._paint();
        }
      }
      return;
    }

    // Adjust mode
    if (typeof e.key === 'string' && e.key.length === 1 && this._isNumStartKey(e.key)) {
      consume();
      this._enterEdit('typing', e.key);
      return;
    }
    const coarse = !!e.shiftKey;
    const mag = coarse ? (this._coarseStep || this._step * 5) : this._step;
    if (k === 'ArrowUp' || k === 'KeyK' || e.key === 'k' || e.key === 'K' || k === 'ArrowRight' || k === 'KeyL' || e.key === 'l' || e.key === 'L') {
      consume();
      this._stepBy(mag, coarse);
    } else if (k === 'ArrowDown' || k === 'KeyJ' || e.key === 'j' || e.key === 'J' || k === 'ArrowLeft' || k === 'KeyH' || e.key === 'h' || e.key === 'H') {
      consume();
      this._stepBy(-mag, coarse);
    } else if (k === 'Home' || e.key === 'Home') {
      consume();
      if (Number.isFinite(this._min)) { this._val = this._snapClamp(this._min); this._paint(); }
    } else if (k === 'End' || e.key === 'End') {
      consume();
      if (Number.isFinite(this._max)) { this._val = this._snapClamp(this._max); this._paint(); }
    }
  }

  _handleFocusOut(e) {
    if (!this._editMode) return;
    if (e?.relatedTarget && this.el.contains(e.relatedTarget)) return;
    this._exitEdit({ revert: true });
  }

  destroy() {
    this._cancelHold();
    clearTimeout(this._suppressTimer);
    this._suppressTimer = 0;
    this.el.removeEventListener('click', this._onClick);
    this.el.removeEventListener('pointerdown', this._onPointerDown);
    this.el.removeEventListener('pointerup', this._onPointerEnd);
    this.el.removeEventListener('pointercancel', this._onPointerEnd);
    this.el.removeEventListener('keydown', this._onKeyDown);
    this.el.removeEventListener('focusout', this._onFocusOut);
    this.el.removeEventListener('blur', this._onFocusOut);
    if (this._editMode) {
      this._editMode = null;
      this._preEditVal = null;
      this._draft = '';
      this.el.removeAttribute('data-nav-editing');
      this.el.classList.remove('is-editing');
    }
  }
}

export const createStepper = (opts) => new Stepper(opts);
