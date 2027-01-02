// Standardized Sliding Segmented Control for BTGW core & PEX UIs.
// Styles: 'pill' | 'inset' | 'underline' | 'outline'.
// Tones: 'default' | 'accent' | 'ok' | 'warn' | 'danger' (or custom opt.color).
// Keyboard: Browse-vs-Edit contract with nav.js/keys.js (data-nav-editing="select").

const STYLES = new Set(['pill', 'inset', 'underline', 'outline']);
const TONES = new Set(['default', 'accent', 'ok', 'warn', 'danger']);
const setOrRm = (el, k, v) => (v ? el.setAttribute(k, v) : el.removeAttribute(k));
const refreshHints = () => { if (typeof window !== 'undefined') window.__btgwApp?.keys?.refreshHint?.(); };

function normOpt(raw) {
  let value, label, extra;
  if (Array.isArray(raw)) [value, label, extra] = raw;
  else if (raw && typeof raw === 'object') ({ value, label, ...extra } = raw);
  else value = raw;
  const key = String(value);
  const lbl = label != null ? String(label) : key;
  const tone = TONES.has(extra?.tone) ? extra.tone : 'default';
  const color = extra?.color ? String(extra.color) : '';
  const disabled = !!extra?.disabled;
  const clean = { ...(extra || {}), value, label: lbl, tone, disabled };
  if (color) clean.color = color;
  return { value, key, label: lbl, tone, color, disabled, raw: clean };
}

export class SegmentedControl {
  constructor(opts = {}) {
    this._opts = (opts.options || []).map(normOpt);
    this._style = STYLES.has(opts.style) ? opts.style : 'pill';
    this._disabled = !!opts.disabled;
    this._pending = false;
    this._onChange = typeof opts.onChange === 'function' ? opts.onChange : null;
    this._valueKey = null;
    this._editing = false;
    this._preEditKey = null;
    this._btns = [];
    this._raf = 0;

    const root = document.createElement('div');
    root.className = 'btgw-seg';
    root.setAttribute('role', 'radiogroup');
    root.setAttribute('tabindex', '0');
    root.setAttribute('data-seg-style', this._style);
    root.setAttribute('data-seg-tone', 'default');
    if (opts.ariaLabel) root.setAttribute('aria-label', String(opts.ariaLabel));
    this.el = root;

    const thumb = document.createElement('span');
    thumb.className = 'btgw-seg-thumb';
    thumb.setAttribute('aria-hidden', 'true');
    this._thumb = thumb;
    root.appendChild(thumb);

    for (const opt of this._opts) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'btgw-seg-opt';
      btn.setAttribute('role', 'radio');
      btn.setAttribute('tabindex', '-1');
      btn.setAttribute('aria-checked', 'false');
      btn.setAttribute('data-seg-val', opt.key);
      btn.setAttribute('data-seg-tone', opt.tone);
      if (opt.color) btn.style.setProperty('--seg-custom', opt.color);
      btn.textContent = opt.label;
      btn.disabled = this._disabled || opt.disabled;
      this._btns.push(btn);
      root.appendChild(btn);
    }

    this._onClick = (e) => this._handleClick(e);
    this._onKeyDown = (e) => this._handleKeyDown(e);
    this._onFocusOut = (e) => this._handleFocusOut(e);
    root.addEventListener('click', this._onClick);
    root.addEventListener('keydown', this._onKeyDown);
    root.addEventListener('focusout', this._onFocusOut);
    root.addEventListener('blur', this._onFocusOut);

    this._ro = typeof ResizeObserver === 'function' ? new ResizeObserver(() => this.layout()) : null;
    this._ro?.observe(root);

    this.setDisabled(this._disabled);
    if (opts.value !== undefined) this.set(opts.value);
    else if (this._opts.length) this._applyKey((this._opts.find((o) => !o.disabled) || this._opts[0]).key);
    else this.layout();

    if (typeof requestAnimationFrame === 'function') {
      this._raf = requestAnimationFrame(() => { this._raf = 0; this.layout(); });
    }
  }

  get isEditing() { return this._editing; }

  _optIndex(key) {
    if (key == null) return -1;
    const s = String(key);
    return this._opts.findIndex((o) => o.key === s);
  }

  _setCustomColor(color) {
    if (color) {
      this.el.style.setProperty('--seg-custom', color);
      this.el.setAttribute('data-seg-custom', '1');
    } else {
      if (typeof this.el.style.removeProperty === 'function') this.el.style.removeProperty('--seg-custom');
      else this.el.style.setProperty?.('--seg-custom', '');
      this.el.removeAttribute('data-seg-custom');
    }
  }

  _applyKey(key) {
    const idx = this._optIndex(key);
    this._valueKey = idx >= 0 ? this._opts[idx].key : null;
    this._btns.forEach((btn, i) => {
      const active = i === idx;
      btn.setAttribute('aria-checked', String(active));
      btn.classList.toggle('is-active', active);
    });
    const opt = idx >= 0 ? this._opts[idx] : null;
    this.el.setAttribute('data-seg-tone', opt?.tone || 'default');
    this._setCustomColor(opt?.color || '');
    this.layout();
  }

  layout() {
    const idx = this._optIndex(this._valueKey);
    const n = this._btns.length;
    if (idx < 0 || !n) {
      this._thumb.style.opacity = '0';
      this._thumb.style.width = '0px';
      this._thumb.style.transform = 'translate3d(0, 0, 0)';
      this.el.classList.add('is-empty');
      return this;
    }
    this.el.classList.remove('is-empty');
    this._thumb.style.opacity = '';
    const btn = this._btns[idx];
    const w = Number(btn.offsetWidth) || 0;
    const h = Number(btn.offsetHeight) || 0;
    const x = Number(btn.offsetLeft) || 0;
    const y = Number(btn.offsetTop) || 0;
    if (w > 0) {
      this._thumb.style.width = `${w}px`;
      if (h > 0) {
        if (this._style === 'underline') {
          this._thumb.style.top = `${y + h - 2}px`;
          this._thumb.style.bottom = 'auto';
          this._thumb.style.height = '2px';
          this._thumb.style.transform = `translate3d(${x}px, 0, 0)`;
        } else {
          this._thumb.style.top = '0px';
          this._thumb.style.bottom = 'auto';
          this._thumb.style.height = `${h}px`;
          this._thumb.style.transform = `translate3d(${x}px, ${y}px, 0)`;
        }
      } else {
        this._thumb.style.transform = `translate3d(${x}px, 0, 0)`;
      }
    } else {
      this._thumb.style.width = `${100 / n}%`;
      this._thumb.style.transform = `translate3d(${idx * 100}%, 0, 0)`;
    }
    return this;
  }

  set(value) { this._applyKey(value == null ? null : String(value)); return this; }

  get() {
    const idx = this._optIndex(this._valueKey);
    return idx >= 0 ? this._opts[idx].value : undefined;
  }

  setDisabled(d) {
    this._disabled = !!d;
    if (this._disabled && this._editing) this._exitEdit({ revert: true });
    this.el.classList.toggle('is-disabled', this._disabled);
    setOrRm(this.el, 'aria-disabled', this._disabled ? 'true' : '');
    this.el.setAttribute('tabindex', this._disabled ? '-1' : '0');
    this._btns.forEach((b, i) => { b.disabled = this._disabled || this._opts[i].disabled; });
    return this;
  }

  setPending(p) {
    this._pending = !!p;
    this.el.classList.toggle('is-pending', this._pending);
    setOrRm(this.el, 'aria-busy', this._pending ? 'true' : '');
    return this;
  }

  setStyle(style) {
    this._style = STYLES.has(style) ? style : 'pill';
    this.el.setAttribute('data-seg-style', this._style);
    return this.layout();
  }

  _enabled() { return this._opts.map((o, i) => (o.disabled ? -1 : i)).filter((i) => i >= 0); }

  _setEditing(on) {
    this._editing = on;
    setOrRm(this.el, 'data-nav-editing', on ? 'select' : '');
    this.el.classList.toggle('is-editing', on);
    refreshHints();
  }

  _enterEdit() {
    if (this._disabled || this._editing || !this._enabled().length) return;
    this._preEditKey = this._valueKey;
    this._setEditing(true);
  }

  _exitEdit({ commit = false, revert = false } = {}) {
    if (!this._editing) return;
    const prevKey = this._preEditKey;
    this._preEditKey = null;
    this._setEditing(false);
    if (revert) this._applyKey(prevKey);
    else if (commit && this._valueKey !== prevKey) {
      const opt = this._opts[this._optIndex(this._valueKey)];
      if (opt) this._onChange?.(opt.value, opt.raw);
    }
  }

  _move(delta, edge = null) {
    const en = this._enabled();
    if (!en.length) return;
    let nextIdx;
    if (edge !== null) {
      nextIdx = edge < 0 ? en[en.length - 1] : en[0];
    } else {
      const pos = en.indexOf(this._optIndex(this._valueKey));
      const p = pos < 0 ? (delta >= 0 ? 0 : en.length - 1) : Math.max(0, Math.min(en.length - 1, pos + delta));
      nextIdx = en[p];
    }
    const opt = this._opts[nextIdx];
    if (opt && opt.key !== this._valueKey) this._applyKey(opt.key);
  }

  _handleClick(e) {
    if (this._disabled) return;
    const btn = e.target?.closest?.('.btgw-seg-opt');
    if (!btn || !this.el.contains(btn) || btn.disabled) return;
    const opt = this._opts[this._optIndex(btn.getAttribute('data-seg-val'))];
    if (!opt || opt.disabled) return;
    const prevCommitted = this._editing ? this._preEditKey : this._valueKey;
    if (this._editing) { this._preEditKey = null; this._setEditing(false); }
    this._applyKey(opt.key);
    if (opt.key !== prevCommitted) this._onChange?.(opt.value, opt.raw);
  }

  _handleKeyDown(e) {
    if (this._disabled || e.altKey || e.ctrlKey || e.metaKey) return;
    const k = e.code || e.key;
    const isAct = k === 'Space' || e.key === ' ' || k === 'Enter' || e.key === 'Enter';
    if (!this._editing) {
      if (isAct && !e.repeat) { e.preventDefault?.(); e.stopPropagation?.(); this._enterEdit(); }
      return;
    }
    const consume = () => { e.preventDefault?.(); e.stopPropagation?.(); };
    if (isAct) { consume(); this._exitEdit({ commit: true }); }
    else if (k === 'Escape' || e.key === 'Escape') { consume(); this._exitEdit({ revert: true }); }
    else if (k === 'ArrowLeft' || k === 'KeyH' || e.key === 'h' || e.key === 'H') { consume(); this._move(-1); }
    else if (k === 'ArrowRight' || k === 'KeyL' || e.key === 'l' || e.key === 'L') { consume(); this._move(1); }
    else if (k === 'Home' || e.key === 'Home') { consume(); this._move(0, 0); }
    else if (k === 'End' || e.key === 'End') { consume(); this._move(0, -1); }
  }

  _handleFocusOut(e) {
    if (!this._editing) return;
    if (e?.relatedTarget && this.el.contains(e.relatedTarget)) return;
    this._exitEdit({ revert: true });
  }

  destroy() {
    if (this._raf && typeof cancelAnimationFrame === 'function') { cancelAnimationFrame(this._raf); this._raf = 0; }
    this._ro?.disconnect?.();
    this._ro = null;
    this.el.removeEventListener('click', this._onClick);
    this.el.removeEventListener('keydown', this._onKeyDown);
    this.el.removeEventListener('focusout', this._onFocusOut);
    this.el.removeEventListener('blur', this._onFocusOut);
    if (this._editing) { this._preEditKey = null; this._setEditing(false); }
  }
}

export const createSegmented = (opts) => new SegmentedControl(opts);
