// Standardized On/Off Toggle Switch control ('pill' | 'track') for BTGW & PEX UIs.

const setOrRm = (el, k, v) => (v ? el.setAttribute(k, v) : el.removeAttribute(k));

export class ToggleSwitch {
  constructor(opts = {}) {
    this._onLabel = opts.onLabel ?? 'On';
    this._offLabel = opts.offLabel ?? 'Off';
    this._variant = opts.variant === 'track' ? 'track' : 'pill';
    this._onChange = typeof opts.onChange === 'function' ? opts.onChange : null;
    this._disabled = !!opts.disabled;
    this._pending = false;
    this._val = null;

    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'ctl-switch btgw-sw';
    btn.setAttribute('role', 'switch');
    btn.setAttribute('aria-checked', 'false');
    btn.setAttribute('data-sw-variant', this._variant);
    if (opts.ariaLabel) btn.setAttribute('aria-label', String(opts.ariaLabel));
    this.el = btn;

    this._lblEl = null;
    if (this._variant === 'track') {
      const track = document.createElement('span');
      track.className = 'btgw-sw-track';
      track.setAttribute('aria-hidden', 'true');
      const thumb = document.createElement('span');
      thumb.className = 'btgw-sw-thumb';
      track.appendChild(thumb);
      const lbl = document.createElement('span');
      lbl.className = 'btgw-sw-lbl';
      btn.append(track, lbl);
      this._lblEl = lbl;
    }

    this._onClick = (e) => {
      if (this._disabled || this.el.disabled) return;
      e.preventDefault?.();
      this._toggle();
    };
    this._onKeyDown = (e) => {
      if (this._disabled || this.el.disabled || e.altKey || e.ctrlKey || e.metaKey || e.repeat) return;
      if (e.code !== 'Space' && e.key !== ' ' && e.code !== 'Enter' && e.key !== 'Enter') return;
      e.preventDefault?.();
      e.stopPropagation?.();
      this._toggle();
    };

    btn.addEventListener('click', this._onClick);
    btn.addEventListener('keydown', this._onKeyDown);

    this.setDisabled(this._disabled);
    this.set(Object.prototype.hasOwnProperty.call(opts, 'checked') ? opts.checked : false);
  }

  _toggle() {
    const next = !(this._val === true);
    this.set(next);
    this._onChange?.(next);
  }

  set(val) {
    this._val = val == null ? null : Boolean(val);
    const unknown = this._val === null;
    const isOn = this._val === true;
    const text = unknown ? '\u2014' : (isOn ? this._onLabel : this._offLabel);
    this.el.setAttribute('aria-checked', String(isOn));
    this.el.classList.toggle('is-unknown', unknown);
    if (this._lblEl) this._lblEl.textContent = text;
    else this.el.textContent = text;
    return this;
  }

  get() { return this._val; }

  setDisabled(d) {
    this._disabled = !!d;
    this.el.disabled = this._disabled;
    setOrRm(this.el, 'aria-disabled', this._disabled ? 'true' : '');
    return this;
  }

  setPending(p) {
    this._pending = !!p;
    this.el.classList.toggle('is-pending', this._pending);
    setOrRm(this.el, 'aria-busy', this._pending ? 'true' : '');
    return this;
  }

  destroy() {
    this.el.removeEventListener('click', this._onClick);
    this.el.removeEventListener('keydown', this._onKeyDown);
  }
}

export const createSwitch = (opts) => new ToggleSwitch(opts);
