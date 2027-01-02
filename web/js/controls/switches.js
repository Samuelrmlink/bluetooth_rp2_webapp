// Standardized On/Off Toggle Switch ('pill' | 'track' | 'inset' | 'square', sizes 'xs'..'lg').
const sa = (el, k, v) => (v ? el.setAttribute(k, v) : el.removeAttribute(k));
const mk = (c, t) => { const e = document.createElement('span'); e.className = c; if (t != null) e.textContent = t; return e; };
const pick = (v, list, def) => (list.includes(v) ? v : def);

export class ToggleSwitch {
  constructor(opts = {}) {
    this._onLabel = opts.onLabel ?? 'On';
    this._offLabel = opts.offLabel ?? 'Off';
    this._variant = pick(opts.variant, ['pill', 'track', 'inset', 'square'], 'pill');
    this._size = pick(opts.size, ['xs', 'sm', 'md', 'lg'], 'md');
    this._tone = pick(opts.tone, ['ok', 'accent', 'warn', 'danger'], 'ok');
    this._showLabel = this._variant === 'pill' ? true : (opts.showLabel !== undefined ? !!opts.showLabel : this._variant === 'track');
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
    btn.setAttribute('data-sw-size', this._size);
    if (this._tone !== 'ok') btn.setAttribute('data-sw-tone', this._tone);
    if (this._variant !== 'pill' && !this._showLabel) btn.setAttribute('data-sw-bare', '1');
    if (opts.ariaLabel) btn.setAttribute('aria-label', String(opts.ariaLabel));
    this.el = btn;

    this._lblEl = null;
    if (this._variant !== 'pill') {
      const tr = mk('btgw-sw-track');
      tr.setAttribute('aria-hidden', 'true');
      if (this._variant === 'inset') {
        tr.append(mk('btgw-sw-in btgw-sw-in-on', String(this._onLabel).toUpperCase()), mk('btgw-sw-in btgw-sw-in-off', String(this._offLabel).toUpperCase()));
      }
      tr.appendChild(mk('btgw-sw-thumb'));
      btn.appendChild(tr);
      if (this._showLabel) {
        this._lblEl = mk('btgw-sw-lbl');
        btn.appendChild(this._lblEl);
      }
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
    else if (this._variant === 'pill') this.el.textContent = text;
    return this;
  }

  get() { return this._val; }

  setDisabled(d) {
    this._disabled = !!d;
    this.el.disabled = this._disabled;
    sa(this.el, 'aria-disabled', this._disabled ? 'true' : '');
    return this;
  }

  setPending(p) {
    this._pending = !!p;
    this.el.classList.toggle('is-pending', this._pending);
    sa(this.el, 'aria-busy', this._pending ? 'true' : '');
    return this;
  }

  destroy() {
    this.el.removeEventListener('click', this._onClick);
    this.el.removeEventListener('keydown', this._onKeyDown);
  }
}

export const createSwitch = (opts) => new ToggleSwitch(opts);
