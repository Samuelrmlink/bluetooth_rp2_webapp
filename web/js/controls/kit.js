// The control kit: one builder per kind a device plugin can declare.
//
//   switch    on/off                         { on: 1, off: 0 }
//   segmented sliding radio bar              { options: [...], style, ariaLabel }
//   stepper   increment/decrement stepper    { min, max, step, coarseStep, showCoarse, unit, digits, variant }
//   select    one of a list                  { options: [[value, label], ...] }
//   number    a value you type               { min, max, step, unit }
//   slider    a value you drag               { min, max, step, unit }
//   readout   a value you only read          { unit, digits, format(v) }
//   button    an action                      { value }
//   timer     a countdown in seconds         { max, steps: [[secs, label], ...] }
//
// Every one is an ordinary focusable form element, so hjkl moves between
// them, Space presses, a <select> opens the keyboard popup, and a range
// steps with h/l -- nav.js already knows all of it. Each returns
//   { el, set(value), setPending(target|null), setEnabled(ok, why) }
// and calls onWrite(value) when the user asks for a change; what a write
// means, and whether it is allowed yet, is the device window's business.
// A timer also has tick(), called every frame: between telemetry samples it
// counts down locally, so the shown time does not stall for a second or two.

import { createSwitch } from './switches.js';
import { createSegmented } from './segmented.js';
import { createStepper } from './stepper.js';
import { createTimer, formatTimerHMS } from './timer.js';

function row(label, input, extra) {
  const r = document.createElement('div');
  r.className = 'ctl';
  const l = document.createElement('label');
  l.className = 'ctl-label';
  l.textContent = label;
  const v = document.createElement('div');
  v.className = 'ctl-value';
  v.appendChild(input);
  if (extra) v.appendChild(extra);
  const note = document.createElement('span');
  note.className = 'ctl-note dim';
  v.appendChild(note);
  r.append(l, v);
  return { r, note };
}

function fmt(c, v, sample) {
  if (v == null || v === '') return '—';
  if (c.format) return c.format(v, sample);
  const n = Number(v);
  const s = Number.isFinite(n) && c.digits != null ? n.toFixed(c.digits) : String(v);
  return c.unit ? `${s} ${c.unit}` : s;
}

export function buildControl(c, onWrite) {
  let input;
  let set;
  let setDisabledCtrl = null;
  let setPendingCtrl = null;
  let current;
  let lastSample;
  let tick = null;
  let extraEls = [];
  const unit = document.createElement('span');
  unit.className = 'ctl-unit dim';

  switch (c.kind) {
    case 'switch': {
      const on = c.on ?? 1, off = c.off ?? 0;
      const sw = createSwitch({
        checked: null,
        onLabel: c.onLabel ?? 'On',
        offLabel: c.offLabel ?? 'Off',
        variant: c.variant || 'pill',
        size: c.size || 'md',
        showLabel: c.showLabel,
        tone: c.tone || 'ok',
        ariaLabel: c.ariaLabel || c.label || c.field || '',
        disabled: !!c.disabled,
        onChange: (next) => onWrite(next ? on : off),
      });
      input = sw.el;
      set = (v) => {
        sw.set(v == null ? null : !!Number(v === true ? 1 : v));
      };
      setDisabledCtrl = (d) => sw.setDisabled(d);
      setPendingCtrl = (p) => sw.setPending(p);
      break;
    }
    case 'segmented': {
      const seg = createSegmented({
        options: c.options || [],
        value: c.value,
        style: c.style || 'pill',
        ariaLabel: c.ariaLabel || c.label || c.field || '',
        disabled: !!c.disabled,
        onChange: (val) => onWrite(val),
      });
      input = seg.el;
      set = (v, force) => {
        if (v == null) return;
        if (force || !seg.isEditing) seg.set(v);
      };
      setDisabledCtrl = (d) => seg.setDisabled(d);
      setPendingCtrl = (p) => seg.setPending(p);
      break;
    }
    case 'stepper': {
      const st = createStepper({
        value: c.value ?? null,
        min: c.min ?? -Infinity,
        max: c.max ?? Infinity,
        step: c.step ?? 1,
        coarseStep: c.coarseStep ?? null,
        showCoarse: !!c.showCoarse,
        unit: c.unit || '',
        digits: c.digits ?? null,
        variant: c.variant || 'compact',
        ariaLabel: c.ariaLabel || c.label || c.field || '',
        disabled: !!c.disabled,
        holdRepeat: c.holdRepeat !== false,
        onChange: (val) => onWrite(val),
      });
      input = st.el;
      set = (v, force) => {
        if (force || !st.isEditing) st.set(v);
      };
      setDisabledCtrl = (d) => st.setDisabled(d);
      setPendingCtrl = (p) => st.setPending(p);
      break;
    }
    case 'select': {
      input = document.createElement('select');
      for (const [v, label] of c.options || []) {
        const o = document.createElement('option');
        o.value = String(v);
        o.textContent = label;
        input.appendChild(o);
      }
      input.addEventListener('change', () => onWrite(Number.isNaN(Number(input.value)) ? input.value : Number(input.value)));
      // force: put the device's value back even with the select focused (a
      // cancelled or refused write -- otherwise it kept showing the choice
      // that was never made)
      set = (v, force) => {
        if (v == null) return;
        if (![...input.options].some((o) => o.value === String(v))) {
          // The device reported a value the plugin did not list: show it
          // rather than silently displaying the wrong option.
          const o = document.createElement('option');
          o.value = String(v);
          o.textContent = `${v} (reported)`;
          input.appendChild(o);
        }
        if (force || document.activeElement !== input) input.value = String(v);
      };
      break;
    }
    case 'number':
    case 'slider': {
      input = document.createElement('input');
      input.type = c.kind === 'slider' ? 'range' : 'number';
      for (const k of ['min', 'max', 'step']) if (c[k] != null) input[k] = c[k];
      unit.textContent = c.unit || '';
      if (c.kind === 'slider') unit.className = 'ctl-unit';
      // Commit on change (Enter, blur, slider release), never per keystroke.
      // `live` also commits a number while it is edited, so a count follows
      // the spinner. Out-of-range drafts are not sent.
      let liveTimer = 0;
      const commit = () => onWrite(Number(input.value));
      input.addEventListener('change', () => {
        if (liveTimer) { clearTimeout(liveTimer); liveTimer = 0; }
        commit();
      });
      if (c.live && c.kind === 'number') {
        input.addEventListener('input', () => {
          const n = Number(input.value);
          if (!Number.isFinite(n) || (c.min != null && n < c.min) || (c.max != null && n > c.max)) return;
          clearTimeout(liveTimer);
          liveTimer = setTimeout(() => { liveTimer = 0; commit(); }, 50);
        });
      }
      set = (v) => {
        if (v == null || document.activeElement === input) return;
        input.value = String(v);
        if (c.kind === 'slider') unit.textContent = fmt(c, v);
      };
      if (c.kind === 'slider') input.addEventListener('input', () => { unit.textContent = fmt(c, input.value); });
      break;
    }
    case 'button': {
      input = document.createElement('button');
      input.type = 'button';
      input.className = 'pane-btn';
      input.textContent = c.action || 'Send';
      input.addEventListener('click', () => onWrite(c.value ?? 1));
      set = () => {};
      break;
    }
    case 'timer': {
      const max = c.max ?? 86400;
      const tmr = createTimer({
        min: c.min ?? 0,
        max,
        step: c.step ?? 900,
        coarseStep: c.coarseStep !== undefined ? c.coarseStep : 3600,
        showCoarse: c.showCoarse,
        steps: c.steps,
        absolute: !!c.absolute,
        showClear: c.showClear,
        countdown: c.countdown !== false,
        variant: c.variant || 'compact',
        ariaLabel: c.ariaLabel || c.label || c.field || '',
        disabled: !!c.disabled,
        onChange: (secs) => onWrite(secs),
        onInvalid: (raw, reason) => api.flash(
          reason === 'max' ? `at most ${formatTimerHMS(max)}` : `"${raw}" is not a time`,
        ),
      });
      input = tmr.el;
      set = (v, force) => {
        if (v == null) return;
        if (force || !tmr.isEditing) tmr.set(v);
      };
      setDisabledCtrl = (d) => tmr.setDisabled(d);
      setPendingCtrl = (p) => tmr.setPending(p);
      tick = () => tmr.tick();
      break;
    }
    default: {                                   // readout
      // A button that looks like text: a keyboard stop (hjkl reach it), and
      // Enter / Space / a click open its menu (the device window's: copy
      // the value, as in Telemetry).
      input = document.createElement('button');
      input.type = 'button';
      input.className = 'ctl-readout';
      input.title = 'Copy…';
      set = (v) => { input.textContent = fmt(c, v, lastSample); };
    }
  }

  let extra = unit.textContent || c.kind === 'slider' ? unit : null;
  if (extraEls.length) {
    extra = document.createElement('span');
    extra.className = 'ctl-steps';
    extra.append(...extraEls);
  }
  const { r, note } = row(c.label || c.field, input, extra);
  if (c.kind === 'readout') r.classList.add('is-readout');
  let why = '';

  const api = {
    el: r,
    set(v, sampleOrForce) {
      current = v;
      if (sampleOrForce === true) {
        set(v, true);
      } else {
        if (sampleOrForce) lastSample = sampleOrForce;
        set(v, false);
      }
    },
    setPending(target) {
      const pending = target != null;
      r.classList.toggle('is-pending', pending);
      if (setPendingCtrl) setPendingCtrl(pending);
      if (pending) set(target, true);
      else set(current, true);
    },
    setEnabled(ok, reason = '') {
      if (c.kind === 'readout') return;
      if (setDisabledCtrl) setDisabledCtrl(!ok);
      else input.disabled = !ok;
      for (const b of extraEls) b.disabled = !ok;
      why = reason;
      note.textContent = why;
    },
    setDisabled(d, reason = '') {
      this.setEnabled(!d, reason);
    },
    flash(text) {
      note.textContent = text;
      clearTimeout(this._t);
      this._t = setTimeout(() => { note.textContent = why; }, 4000);
    },
  };
  if (tick) api.tick = tick;
  return api;
}
