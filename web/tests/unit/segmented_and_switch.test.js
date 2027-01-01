import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import zlib from 'node:zlib';

function installMockDom() {
  class MockClassList {
    constructor(el) {
      this._el = el;
      this._set = new Set();
    }
    _sync() { this._el._className = [...this._set].join(' '); }
    add(...args) { for (const c of args) if (c) this._set.add(c); this._sync(); }
    remove(...args) { for (const c of args) this._set.delete(c); this._sync(); }
    toggle(c, force) {
      const on = force === undefined ? !this._set.has(c) : !!force;
      if (on) this._set.add(c);
      else this._set.delete(c);
      this._sync();
      return on;
    }
    contains(c) { return this._set.has(c); }
  }

  function matchesSimple(el, sel) {
    sel = sel.trim();
    if (!sel) return false;
    if (sel.includes(',')) return sel.split(',').some((s) => matchesSimple(el, s));

    let rest = sel;
    const notParts = [];
    rest = rest.replace(/:not\(([^)]+)\)/g, (_, inner) => {
      notParts.push(inner.trim());
      return '';
    });

    for (const np of notParts) {
      if (np === ':disabled' && el.disabled) return false;
      if (np.startsWith('[') && matchesSimple(el, np)) return false;
      if (np.startsWith('.') && el.classList.contains(np.slice(1))) return false;
    }

    const attrs = [];
    rest = rest.replace(/\[([^\]]+)\]/g, (_, body) => {
      attrs.push(body);
      return '';
    });

    const classes = [];
    rest = rest.replace(/\.([A-Za-z0-9_-]+)/g, (_, cls) => {
      classes.push(cls);
      return '';
    });

    const tag = rest.trim().toUpperCase();
    if (tag && el.tagName !== tag) return false;
    for (const c of classes) {
      if (!el.classList.contains(c)) return false;
    }
    for (const a of attrs) {
      const eq = a.indexOf('=');
      if (eq < 0) {
        if (!el.hasAttribute(a)) return false;
      } else {
        const k = a.slice(0, eq).trim();
        const v = a.slice(eq + 1).trim().replace(/^["']|["']$/g, '');
        if (el.getAttribute(k) !== v) return false;
      }
    }
    return true;
  }

  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.id = '';
      this._className = '';
      this.classList = new MockClassList(this);
      this.children = [];
      this.parentNode = null;
      this.hidden = false;
      this.disabled = false;
      this.title = '';
      this.type = '';
      this.offsetLeft = 0;
      this.offsetWidth = 0;
      this.style = {
        _props: {},
        width: '',
        transform: '',
        opacity: '',
        setProperty(k, v) { this._props[k] = String(v); },
        getPropertyValue(k) { return this._props[k] || ''; },
        removeProperty(k) { delete this._props[k]; },
      };
      this.attributes = {};
      this._listeners = new Map();
      this._text = '';
      this.dataset = new Proxy({}, {
        get: (_, prop) => {
          const attr = 'data-' + String(prop).replace(/[A-Z]/g, (m) => '-' + m.toLowerCase());
          return this.attributes[attr];
        },
        set: (_, prop, val) => {
          const attr = 'data-' + String(prop).replace(/[A-Z]/g, (m) => '-' + m.toLowerCase());
          this.attributes[attr] = String(val);
          return true;
        },
      });
    }
    get className() { return this._className; }
    set className(v) {
      this.classList._set = new Set(String(v || '').split(/\s+/).filter(Boolean));
      this._className = [...this.classList._set].join(' ');
    }
    get parentElement() { return this.parentNode; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    setAttribute(k, v) {
      this.attributes[k] = String(v);
      if (k === 'class') this.className = v;
    }
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k) ? this.attributes[k] : null; }
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k); }
    removeAttribute(k) { delete this.attributes[k]; }
    appendChild(c) {
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      return c;
    }
    append(...nodes) {
      for (const n of nodes) if (n) this.appendChild(n);
    }
    removeChild(c) {
      const i = this.children.indexOf(c);
      if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; }
      return c;
    }
    remove() { this.parentNode?.removeChild(this); }
    contains(n) {
      let cur = n;
      while (cur) { if (cur === this) return true; cur = cur.parentNode; }
      return false;
    }
    matches(sel) { return matchesSimple(this, sel); }
    closest(sel) {
      let cur = this;
      while (cur) {
        if (matchesSimple(cur, sel)) return cur;
        cur = cur.parentNode;
      }
      return null;
    }
    querySelectorAll(sel) {
      const out = [];
      const walk = (n) => {
        for (const c of n.children) {
          if (matchesSimple(c, sel)) out.push(c);
          walk(c);
        }
      };
      walk(this);
      return out;
    }
    querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
    addEventListener(type, fn) {
      if (!this._listeners.has(type)) this._listeners.set(type, new Set());
      this._listeners.get(type).add(fn);
    }
    removeEventListener(type, fn) { this._listeners.get(type)?.delete(fn); }
    dispatchEvent(e) {
      e.target ||= this;
      let cur = this;
      while (cur) {
        for (const fn of cur._listeners.get(e.type) || []) fn(e);
        if (e.propagationStopped || !e.bubbles) break;
        cur = cur.parentNode;
      }
    }
    focus() { doc.activeElement = this; }
    blur() {
      if (doc.activeElement === this) doc.activeElement = doc.body;
      this.dispatchEvent({ type: 'blur', bubbles: false, relatedTarget: null });
    }
    getClientRects() { return this.hidden ? [] : [{ width: 120, height: 28 }]; }
    getBoundingClientRect() { return { left: 0, top: 0, width: 220, height: 28, right: 220, bottom: 28 }; }
  }

  const body = new MockEl('body');
  const doc = {
    body,
    activeElement: body,
    createElement: (t) => new MockEl(t),
    addEventListener() {},
    removeEventListener() {},
  };
  const win = {
    innerWidth: 1280,
    innerHeight: 800,
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
    _listeners: new Map(),
    addEventListener(type, fn) {
      if (!this._listeners.has(type)) this._listeners.set(type, new Set());
      this._listeners.get(type).add(fn);
    },
    removeEventListener(type, fn) { this._listeners.get(type)?.delete(fn); },
    dispatchEvent(e) {
      for (const fn of [...(this._listeners.get(e.type) || [])]) fn(e);
    },
  };
  globalThis.document = doc;
  globalThis.window = win;
  return { doc, win, MockEl };
}

function keyEv(key, opts = {}) {
  const code = opts.code || (
    key === ' ' ? 'Space'
      : key.length === 1 && /[a-z]/i.test(key) ? `Key${key.toUpperCase()}`
      : key
  );
  return {
    type: 'keydown',
    key,
    code,
    ctrlKey: !!opts.ctrlKey,
    altKey: !!opts.altKey,
    metaKey: !!opts.metaKey,
    shiftKey: !!opts.shiftKey,
    repeat: !!opts.repeat,
    bubbles: true,
    defaultPrevented: false,
    propagationStopped: false,
    preventDefault() { this.defaultPrevented = true; },
    stopPropagation() { this.propagationStopped = true; },
  };
}

function clickEv() {
  return {
    type: 'click',
    bubbles: true,
    defaultPrevented: false,
    propagationStopped: false,
    preventDefault() { this.defaultPrevented = true; },
    stopPropagation() { this.propagationStopped = true; },
  };
}

function ptrEv(type, opts = {}) {
  return {
    type,
    button: opts.button ?? 0,
    bubbles: true,
    defaultPrevented: false,
    propagationStopped: false,
    preventDefault() { this.defaultPrevented = true; },
    stopPropagation() { this.propagationStopped = true; },
  };
}

test('switches.js, segmented.js, and stepper.js stay lightweight (<= 6.5 KiB combined gzipped)', () => {
  const swSrc = fs.readFileSync(new URL('../../js/controls/switches.js', import.meta.url));
  const segSrc = fs.readFileSync(new URL('../../js/controls/segmented.js', import.meta.url));
  const stepSrc = fs.readFileSync(new URL('../../js/controls/stepper.js', import.meta.url));
  const swSegGz = zlib.gzipSync(Buffer.concat([swSrc, segSrc]), { level: 9 }).length;
  const allGz = zlib.gzipSync(Buffer.concat([swSrc, segSrc, stepSrc]), { level: 9 }).length;
  assert.ok(swSegGz <= 3584, `switches+segmented gz=${swSegGz} B exceeds 3584 B (3.5 KiB) budget`);
  assert.ok(allGz <= 6656, `switches+segmented+stepper gz=${allGz} B exceeds 6656 B (6.5 KiB) budget`);
});

test('ToggleSwitch pill & track variants: click/Space/Enter toggle, set(null/true/false), revert, setDisabled, setPending', async () => {
  const { doc } = installMockDom();
  const { ToggleSwitch, createSwitch } = await import('../../js/controls/switches.js');

  const events = [];
  const pill = createSwitch({
    checked: false,
    ariaLabel: 'AC Output',
    onChange: (next) => events.push(next),
  });
  doc.body.appendChild(pill.el);

  assert.ok(pill instanceof ToggleSwitch);
  assert.equal(pill.el.tagName, 'BUTTON');
  assert.equal(pill.el.type, 'button');
  assert.equal(pill.el.classList.contains('ctl-switch'), true);
  assert.equal(pill.el.classList.contains('btgw-sw'), true);
  assert.equal(pill.el.getAttribute('role'), 'switch');
  assert.equal(pill.el.getAttribute('aria-checked'), 'false');
  assert.equal(pill.el.getAttribute('data-sw-variant'), 'pill');
  assert.equal(pill.el.getAttribute('aria-label'), 'AC Output');
  assert.equal(pill.el.textContent, 'Off');
  assert.equal(pill.get(), false);

  // Click toggles to On
  pill.el.dispatchEvent(clickEv());
  assert.equal(pill.get(), true);
  assert.equal(pill.el.getAttribute('aria-checked'), 'true');
  assert.equal(pill.el.textContent, 'On');
  assert.deepEqual(events, [true]);

  // Space toggles to Off; caller can cleanly revert on cancelled confirm dialog
  const sp = keyEv(' ');
  pill.el.dispatchEvent(sp);
  assert.equal(sp.defaultPrevented, true);
  assert.deepEqual(events, [true, false]);
  assert.equal(pill.get(), false);
  pill.set(true); // revert after user cancels confirm
  assert.equal(pill.get(), true);
  assert.equal(pill.el.getAttribute('aria-checked'), 'true');
  assert.equal(pill.el.textContent, 'On');

  // Enter also toggles
  const ent = keyEv('Enter');
  pill.el.dispatchEvent(ent);
  assert.equal(ent.defaultPrevented, true);
  assert.equal(pill.get(), false);
  assert.deepEqual(events, [true, false, false]);

  // set(null) & set(undefined) show em-dash and aria-checked="false"
  pill.set(null);
  assert.equal(pill.get(), null);
  assert.equal(pill.el.getAttribute('aria-checked'), 'false');
  assert.equal(pill.el.textContent, '—');
  assert.equal(pill.el.classList.contains('is-unknown'), true);

  pill.set(undefined);
  assert.equal(pill.get(), null);
  assert.equal(pill.el.textContent, '—');

  // setPending toggles class & aria-busy
  pill.setPending(true);
  assert.equal(pill.el.classList.contains('is-pending'), true);
  assert.equal(pill.el.getAttribute('aria-busy'), 'true');
  pill.setPending(false);
  assert.equal(pill.el.classList.contains('is-pending'), false);
  assert.equal(pill.el.getAttribute('aria-busy'), null);

  // setDisabled blocks clicks and keyboard toggles
  pill.setDisabled(true);
  assert.equal(pill.el.disabled, true);
  pill.el.dispatchEvent(clickEv());
  pill.el.dispatchEvent(keyEv(' '));
  assert.equal(events.length, 3);
  pill.setDisabled(false);
  assert.equal(pill.el.disabled, false);

  pill.destroy();

  // Track variant renders sliding track, thumb, and custom On/Off labels
  const trackChanges = [];
  const track = createSwitch({
    variant: 'track',
    checked: true,
    onLabel: 'Enabled',
    offLabel: 'Disabled',
    onChange: (v) => trackChanges.push(v),
  });
  doc.body.appendChild(track.el);

  assert.equal(track.el.getAttribute('data-sw-variant'), 'track');
  assert.equal(track.el.getAttribute('aria-checked'), 'true');
  assert.ok(track.el.querySelector('.btgw-sw-track'));
  assert.ok(track.el.querySelector('.btgw-sw-thumb'));
  assert.equal(track.el.querySelector('.btgw-sw-lbl')?.textContent, 'Enabled');

  track.el.dispatchEvent(clickEv());
  assert.equal(track.get(), false);
  assert.equal(track.el.querySelector('.btgw-sw-lbl')?.textContent, 'Disabled');
  assert.deepEqual(trackChanges, [false]);

  track.set(null);
  assert.equal(track.el.querySelector('.btgw-sw-lbl')?.textContent, '—');
  assert.equal(track.el.getAttribute('aria-checked'), 'false');

  track.destroy();
});

test('SegmentedControl: all 4 styles, sliding thumb layout (fallback & measured), per-option danger tone & custom color, click selection', async () => {
  const { doc } = installMockDom();
  const { SegmentedControl, createSegmented } = await import('../../js/controls/segmented.js');

  const changes = [];
  const seg = createSegmented({
    ariaLabel: 'Light Mode',
    style: 'pill',
    value: 0,
    options: [
      { value: 0, label: 'Off' },
      { value: 1, label: 'Low', tone: 'accent' },
      [2, 'Mid'],
      { value: 3, label: 'High', tone: 'warn' },
      { value: 4, label: 'SOS', tone: 'danger' },
      { value: 5, label: 'Custom', color: '#c678dd' },
    ],
    onChange: (val, opt) => changes.push({ val, opt }),
  });
  doc.body.appendChild(seg.el);

  assert.ok(seg instanceof SegmentedControl);
  assert.equal(seg.el.getAttribute('role'), 'radiogroup');
  assert.equal(seg.el.getAttribute('tabindex'), '0');
  assert.equal(seg.el.getAttribute('aria-label'), 'Light Mode');
  assert.equal(seg.el.getAttribute('data-seg-style'), 'pill');
  assert.equal(seg.el.getAttribute('data-seg-tone'), 'default');

  const thumb = seg.el.querySelector('.btgw-seg-thumb');
  const btns = seg.el.querySelectorAll('.btgw-seg-opt');
  assert.ok(thumb);
  assert.equal(btns.length, 6);
  for (const b of btns) {
    assert.equal(b.getAttribute('role'), 'radio');
    assert.equal(b.getAttribute('tabindex'), '-1');
  }

  // Fallback equal-percentage geometry when offsetWidth === 0
  assert.equal(thumb.style.transform, 'translate3d(0%, 0, 0)');
  assert.equal(seg.get(), 0);
  assert.strictEqual(typeof seg.get(), 'number');

  // Verify all 4 styles via setStyle
  for (const st of ['inset', 'underline', 'outline', 'pill']) {
    seg.setStyle(st);
    assert.equal(seg.el.getAttribute('data-seg-style'), st);
  }

  // Simulate measured DOM layout metrics and select SOS (danger tone -> red)
  btns.forEach((b, i) => { b.offsetLeft = 2 + i * 52; b.offsetWidth = 52; });
  btns[4].dispatchEvent(clickEv());
  assert.equal(seg.get(), 4);
  assert.strictEqual(typeof seg.get(), 'number', 'preserves typed numeric option value');
  assert.equal(seg.el.getAttribute('data-seg-tone'), 'danger');
  assert.equal(btns[4].getAttribute('aria-checked'), 'true');
  assert.equal(btns[0].getAttribute('aria-checked'), 'false');
  assert.equal(thumb.style.width, '52px');
  assert.equal(thumb.style.transform, 'translate3d(210px, 0, 0)');
  assert.equal(changes.length, 1);
  assert.equal(changes[0].val, 4);
  assert.equal(changes[0].opt.label, 'SOS');
  assert.equal(changes[0].opt.tone, 'danger');

  // Custom color sets --seg-custom and data-seg-custom
  btns[5].dispatchEvent(clickEv());
  assert.equal(seg.get(), 5);
  assert.equal(seg.el.style.getPropertyValue('--seg-custom'), '#c678dd');
  assert.equal(seg.el.getAttribute('data-seg-custom'), '1');

  // Tuple option [2, 'Mid'] normalizes cleanly and clears --seg-custom
  seg.set('2');
  assert.equal(seg.get(), 2);
  assert.equal(btns[2].textContent, 'Mid');
  assert.equal(btns[2].getAttribute('aria-checked'), 'true');
  assert.equal(seg.el.getAttribute('data-seg-custom'), null);
  assert.equal(thumb.style.transform, 'translate3d(106px, 0, 0)');

  seg.destroy();
});

test('SegmentedControl Browse-vs-Edit keyboard flow + Nav.handle() yielding h/l while data-nav-editing is set', async () => {
  const { doc } = installMockDom();
  const { createSegmented } = await import('../../js/controls/segmented.js');
  const { Nav } = await import('../../js/nav.js');

  const committed = [];
  const seg = createSegmented({
    value: 'off',
    options: [
      { value: 'off', label: 'Off' },
      { value: 'low', label: 'Low' },
      { value: 'mid', label: 'Mid', disabled: true },
      { value: 'high', label: 'High', tone: 'warn' },
      { value: 'sos', label: 'SOS', tone: 'danger' },
    ],
    onChange: (v) => committed.push(v),
  });
  const neighborBtn = doc.createElement('button');
  neighborBtn.type = 'button';
  neighborBtn.textContent = 'Next';
  const wrap = doc.createElement('div');
  wrap.append(seg.el, neighborBtn);
  doc.body.appendChild(wrap);

  const nav = new Nav({ getRoots: () => [wrap] });
  seg.el.focus();

  // Browse Mode: h/l/ArrowRight are NOT swallowed by SegmentedControl
  assert.equal(seg.el.getAttribute('data-nav-editing'), null);
  const browseRight = keyEv('l');
  seg.el.dispatchEvent(browseRight);
  assert.equal(browseRight.defaultPrevented, false);
  assert.equal(seg.get(), 'off');

  // Press Space -> enters Edit Mode (data-nav-editing="select")
  const enterEdit = keyEv(' ');
  seg.el.dispatchEvent(enterEdit);
  assert.equal(enterEdit.defaultPrevented, true);
  assert.equal(seg.el.getAttribute('data-nav-editing'), 'select');
  assert.equal(seg.isEditing, true);

  // While editing, Nav.handle() MUST yield h/l/arrows so SegmentedControl keeps them
  assert.equal(nav.handle(keyEv('l')), false);
  assert.equal(nav.handle(keyEv('h')), false);
  assert.equal(nav.handle(keyEv('ArrowRight')), false);
  assert.equal(nav.handle(keyEv('ArrowLeft')), false);

  // Slide right with 'l' -> 'low', then ArrowRight -> skips disabled 'mid' to 'high'
  seg.el.dispatchEvent(keyEv('l'));
  assert.equal(seg.get(), 'low');
  assert.equal(committed.length, 0, 'live preview does not commit until Space/Enter');

  seg.el.dispatchEvent(keyEv('ArrowRight'));
  assert.equal(seg.get(), 'high');
  assert.equal(seg.el.getAttribute('data-seg-tone'), 'warn');

  // End jumps to SOS (danger), Home jumps back to Off
  seg.el.dispatchEvent(keyEv('End'));
  assert.equal(seg.get(), 'sos');
  assert.equal(seg.el.getAttribute('data-seg-tone'), 'danger');

  // Enter commits 'sos' and exits Edit Mode
  const commitEv = keyEv('Enter');
  seg.el.dispatchEvent(commitEv);
  assert.equal(commitEv.defaultPrevented, true);
  assert.equal(seg.isEditing, false);
  assert.equal(seg.el.getAttribute('data-nav-editing'), null);
  assert.deepEqual(committed, ['sos']);

  // Enter Edit Mode again, slide left to 'high', then press Escape -> reverts to 'sos' without onChange
  seg.el.dispatchEvent(keyEv('Enter'));
  assert.equal(seg.isEditing, true);
  seg.el.dispatchEvent(keyEv('h'));
  assert.equal(seg.get(), 'high');

  const esc = keyEv('Escape');
  seg.el.dispatchEvent(esc);
  assert.equal(esc.defaultPrevented, true);
  assert.equal(esc.propagationStopped, true);
  assert.equal(seg.isEditing, false);
  assert.equal(seg.el.getAttribute('data-nav-editing'), null);
  assert.equal(seg.get(), 'sos', 'Escape reverts to pre-edit value');
  assert.equal(seg.el.getAttribute('data-seg-tone'), 'danger');
  assert.deepEqual(committed, ['sos']);

  // Blur/focusout exits Edit Mode and reverts uncommitted preview cleanly
  seg.el.dispatchEvent(keyEv(' '));
  seg.el.dispatchEvent(keyEv('Home'));
  assert.equal(seg.get(), 'off');
  seg.el.blur();
  assert.equal(seg.isEditing, false);
  assert.equal(seg.el.getAttribute('data-nav-editing'), null);
  assert.equal(seg.get(), 'sos');
  assert.deepEqual(committed, ['sos']);

  // setDisabled exits edit mode and removes focusability
  seg.el.focus();
  seg.el.dispatchEvent(keyEv(' '));
  seg.setDisabled(true);
  assert.equal(seg.isEditing, false);
  assert.equal(seg.el.getAttribute('tabindex'), '-1');
  assert.equal(seg.el.classList.contains('is-disabled'), true);

  seg.destroy();
});

test('kit.js kind: segmented and createUiKit facade exports', async () => {
  const { doc } = installMockDom();
  const { createUiKit } = await import('../../js/controls/ui.js');
  const { ToggleSwitch } = await import('../../js/controls/switches.js');
  const { SegmentedControl } = await import('../../js/controls/segmented.js');
  const { buildControl } = await import('../../js/controls/kit.js');

  // Verify createUiKit facade exports
  const ui = createUiKit({});
  assert.equal(ui.ToggleSwitch, ToggleSwitch);
  assert.equal(ui.SegmentedControl, SegmentedControl);
  const sw = ui.createSwitch({ checked: true });
  const sg = ui.createSegmented({ options: [['a', 'A'], ['b', 'B']], value: 'a' });
  assert.ok(sw instanceof ToggleSwitch);
  assert.ok(sg instanceof SegmentedControl);
  sw.destroy();
  sg.destroy();

  // Verify kit.js buildControl({ kind: 'segmented' })
  const writes = [];
  const ctl = buildControl({
    kind: 'segmented',
    field: 'light_mode',
    label: 'Light',
    style: 'inset',
    options: [
      { value: 0, label: 'Off' },
      { value: 1, label: 'On', tone: 'ok' },
      { value: 2, label: 'SOS', tone: 'danger' },
    ],
    value: 0,
  }, (v) => writes.push(v));
  doc.body.appendChild(ctl.el);

  const segEl = ctl.el.querySelector('.btgw-seg');
  assert.ok(segEl);
  assert.equal(segEl.getAttribute('data-seg-style'), 'inset');
  assert.equal(segEl.getAttribute('aria-label'), 'Light');

  // Clicking segment calls onWrite with typed value
  const opts = segEl.querySelectorAll('.btgw-seg-opt');
  opts[2].dispatchEvent(clickEv());
  assert.deepEqual(writes, [2]);
  assert.equal(segEl.getAttribute('data-seg-tone'), 'danger');

  // set(v) respects active edit mode unless force=true
  ctl.set(0);
  assert.equal(opts[0].getAttribute('aria-checked'), 'true');
  segEl.focus();
  segEl.dispatchEvent(keyEv(' '));
  segEl.dispatchEvent(keyEv('l'));
  assert.equal(opts[1].getAttribute('aria-checked'), 'true');
  ctl.set(0); // telemetry poll while user is editing does not clobber preview
  assert.equal(opts[1].getAttribute('aria-checked'), 'true');
  ctl.set(2, true); // forced update overrides
  assert.equal(opts[2].getAttribute('aria-checked'), 'true');
  segEl.dispatchEvent(keyEv('Escape'));

  // setPending toggles pending state & reverts on null
  ctl.set(0, true);
  ctl.setPending(1);
  assert.equal(ctl.el.classList.contains('is-pending'), true);
  assert.equal(segEl.classList.contains('is-pending'), true);
  assert.equal(opts[1].getAttribute('aria-checked'), 'true');
  ctl.setPending(null);
  assert.equal(ctl.el.classList.contains('is-pending'), false);
  assert.equal(segEl.classList.contains('is-pending'), false);
  assert.equal(opts[0].getAttribute('aria-checked'), 'true');

  // setDisabled & setEnabled propagate to SegmentedControl
  ctl.setDisabled(true, 'disconnected');
  assert.equal(segEl.classList.contains('is-disabled'), true);
  assert.equal(opts[0].disabled, true);
  ctl.setEnabled(true);
  assert.equal(segEl.classList.contains('is-disabled'), false);
  assert.equal(opts[0].disabled, false);
});

test('Stepper: compact & pill variants, coarse buttons, float precision, bounds clamping, set(null), setDisabled, setPending', async () => {
  const { doc } = installMockDom();
  const { Stepper, createStepper } = await import('../../js/controls/stepper.js');

  const changes = [];
  const st = createStepper({
    value: 700,
    min: 100,
    max: 1300,
    step: 100,
    coarseStep: 300,
    showCoarse: true,
    unit: 'W',
    variant: 'compact',
    ariaLabel: 'AC Charge Limit',
    onChange: (v) => changes.push(v),
  });
  doc.body.appendChild(st.el);

  assert.ok(st instanceof Stepper);
  assert.equal(st.el.getAttribute('role'), 'spinbutton');
  assert.equal(st.el.getAttribute('tabindex'), '0');
  assert.equal(st.el.getAttribute('data-step-variant'), 'compact');
  assert.equal(st.el.getAttribute('aria-label'), 'AC Charge Limit');
  assert.equal(st.el.getAttribute('aria-valuemin'), '100');
  assert.equal(st.el.getAttribute('aria-valuemax'), '1300');
  assert.equal(st.el.getAttribute('aria-valuenow'), '700');
  assert.equal(st.el.getAttribute('aria-valuetext'), '700 W');
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '700 W');

  const decBtn = st.el.querySelector('.btgw-step-dec');
  const incBtn = st.el.querySelector('.btgw-step-inc');
  const coarseBtns = st.el.querySelectorAll('.btgw-step-coarse');
  assert.equal(coarseBtns.length, 2);
  assert.equal(decBtn.getAttribute('tabindex'), '-1');
  assert.equal(incBtn.getAttribute('tabindex'), '-1');
  assert.equal(decBtn.disabled, false);
  assert.equal(incBtn.disabled, false);

  // Single clicks on +/- and coarse buttons
  incBtn.dispatchEvent(clickEv());
  assert.equal(st.get(), 800);
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '800 W');
  assert.deepEqual(changes, [800]);

  coarseBtns[1].dispatchEvent(clickEv()); // +300 -> 1100
  assert.equal(st.get(), 1100);
  coarseBtns[1].dispatchEvent(clickEv()); // +300 clamped to 1300
  assert.equal(st.get(), 1300);
  assert.equal(incBtn.disabled, true, 'inc button disabled at max');
  assert.equal(coarseBtns[1].disabled, true);
  assert.deepEqual(changes, [800, 1100, 1300]);

  // Clicking disabled inc does nothing
  incBtn.dispatchEvent(clickEv());
  assert.equal(changes.length, 3);

  // setBounds clamps value & updates ARIA
  st.setBounds({ min: 200, max: 1000, step: 100 });
  assert.equal(st.get(), 1000);
  assert.equal(st.el.getAttribute('aria-valuemin'), '200');
  assert.equal(st.el.getAttribute('aria-valuemax'), '1000');
  assert.equal(incBtn.disabled, true);

  // At min disables decrement buttons
  st.set(200);
  assert.equal(decBtn.disabled, true);
  assert.equal(coarseBtns[0].disabled, true);
  assert.equal(incBtn.disabled, false);

  // set(null) displays em-dash and clears aria-valuenow
  st.set(null);
  assert.equal(st.get(), null);
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '—');
  assert.equal(st.el.getAttribute('aria-valuenow'), null);
  assert.equal(st.el.classList.contains('is-unknown'), true);

  // setPending & setDisabled
  st.setPending(true);
  assert.equal(st.el.classList.contains('is-pending'), true);
  assert.equal(st.el.getAttribute('aria-busy'), 'true');
  st.setPending(false);
  assert.equal(st.el.classList.contains('is-pending'), false);

  st.setDisabled(true);
  assert.equal(st.el.classList.contains('is-disabled'), true);
  assert.equal(st.el.getAttribute('tabindex'), '-1');
  assert.equal(incBtn.disabled, true);
  st.destroy();

  // Floating-point precision & pill variant
  const voltChanges = [];
  const volt = createStepper({
    value: 0.1,
    min: 0,
    max: 5,
    step: 0.1,
    digits: 1,
    unit: 'V',
    variant: 'pill',
    onChange: (v) => voltChanges.push(v),
  });
  assert.equal(volt.el.getAttribute('data-step-variant'), 'pill');
  volt.el.querySelector('.btgw-step-inc').dispatchEvent(clickEv());
  volt.el.querySelector('.btgw-step-inc').dispatchEvent(clickEv());
  assert.equal(volt.get(), 0.3, 'avoids 0.30000000000000004 float drift');
  assert.equal(volt.el.querySelector('.btgw-step-val')?.textContent, '0.3 V');
  assert.deepEqual(voltChanges, [0.2, 0.3]);
  volt.destroy();
});

test('Stepper holdRepeat: steps visually while held and invokes onChange once on pointerup/pointercancel', async () => {
  const { doc, win } = installMockDom();
  const { createStepper } = await import('../../js/controls/stepper.js');

  const committed = [];
  const st = createStepper({
    value: 100,
    min: 100,
    max: 1300,
    step: 100,
    unit: 'W',
    holdRepeat: true,
    onChange: (v) => committed.push(v),
  });
  doc.body.appendChild(st.el);
  const incBtn = st.el.querySelector('.btgw-step-inc');

  // Hold pointerdown for ~620 ms: initial step (200) + 380ms step (300) + ~2 repeats (400, 500)
  incBtn.dispatchEvent(ptrEv('pointerdown'));
  assert.equal(st.get(), 200);
  assert.equal(committed.length, 0, 'does not emit onChange during hold');

  await new Promise((r) => setTimeout(r, 620));
  assert.ok(st.get() >= 400, `expected held value >= 400, got ${st.get()}`);
  assert.equal(committed.length, 0, 'still 0 onChange calls while holding');

  const heldVal = st.get();
  win.dispatchEvent(ptrEv('pointerup'));
  assert.deepEqual(committed, [heldVal], 'emits onChange exactly once on pointerup');

  // Trailing synthetic click right after pointerup is suppressed (no double-step)
  incBtn.dispatchEvent(clickEv());
  assert.equal(st.get(), heldVal);
  assert.deepEqual(committed, [heldVal]);

  // Quick single tap (pointerdown + pointerup before 380ms) commits once on release
  const beforeTap = st.get();
  incBtn.dispatchEvent(ptrEv('pointerdown'));
  assert.equal(st.get(), beforeTap + 100);
  assert.equal(committed.length, 1);
  win.dispatchEvent(ptrEv('pointerup'));
  assert.deepEqual(committed, [heldVal, beforeTap + 100]);

  // pointercancel also commits once cleanly
  const beforeCancel = st.get();
  incBtn.dispatchEvent(ptrEv('pointerdown'));
  assert.equal(st.get(), beforeCancel + 100);
  win.dispatchEvent(ptrEv('pointercancel'));
  assert.deepEqual(committed, [heldVal, beforeTap + 100, beforeCancel + 100]);

  st.destroy();
});

test('Stepper Browse-vs-Edit keyboard contract (adjust + direct typing) + Nav.handle() yielding', async () => {
  const { doc } = installMockDom();
  const { createStepper } = await import('../../js/controls/stepper.js');
  const { Nav } = await import('../../js/nav.js');

  const committed = [];
  const st = createStepper({
    value: 500,
    min: 100,
    max: 1300,
    step: 100,
    coarseStep: 300,
    unit: 'W',
    onChange: (v) => committed.push(v),
  });
  const wrap = doc.createElement('div');
  wrap.appendChild(st.el);
  doc.body.appendChild(wrap);

  const nav = new Nav({ getRoots: () => [wrap] });
  st.el.focus();

  // Browse Mode: plain hjkl/arrows are NOT consumed
  const browseK = keyEv('k');
  st.el.dispatchEvent(browseK);
  assert.equal(browseK.defaultPrevented, false);
  assert.equal(st.get(), 500);

  // Space enters adjust mode (data-nav-editing="adjust")
  st.el.dispatchEvent(keyEv(' '));
  assert.equal(st.el.getAttribute('data-nav-editing'), 'adjust');
  assert.equal(st.isEditing, true);

  // Nav.handle() yields hjkl/arrows while editing
  assert.equal(nav.handle(keyEv('j')), false);
  assert.equal(nav.handle(keyEv('k')), false);
  assert.equal(nav.handle(keyEv('l')), false);
  assert.equal(nav.handle(keyEv('ArrowUp')), false);

  // Adjust keys: k (+100 -> 600), Shift+l (+300 -> 900), j (-100 -> 800), End (1300), Home (100)
  st.el.dispatchEvent(keyEv('k'));
  assert.equal(st.get(), 600);
  st.el.dispatchEvent(keyEv('l', { shiftKey: true }));
  assert.equal(st.get(), 900);
  st.el.dispatchEvent(keyEv('j'));
  assert.equal(st.get(), 800);
  assert.equal(committed.length, 0);

  st.el.dispatchEvent(keyEv('End'));
  assert.equal(st.get(), 1300);
  st.el.dispatchEvent(keyEv('Home'));
  assert.equal(st.get(), 100);

  // Enter commits 100 and exits edit mode
  st.el.dispatchEvent(keyEv('Enter'));
  assert.equal(st.isEditing, false);
  assert.equal(st.el.getAttribute('data-nav-editing'), null);
  assert.deepEqual(committed, [100]);

  // Enter adjust mode, step up, press Escape -> reverts to 100 without onChange
  st.el.dispatchEvent(keyEv('Enter'));
  st.el.dispatchEvent(keyEv('ArrowUp'));
  assert.equal(st.get(), 200);
  const esc = keyEv('Escape');
  st.el.dispatchEvent(esc);
  assert.equal(esc.defaultPrevented, true);
  assert.equal(esc.propagationStopped, true);
  assert.equal(st.isEditing, false);
  assert.equal(st.get(), 100);
  assert.deepEqual(committed, [100]);

  // Direct numeric typing from Browse Mode: '8', '5', '0', Backspace -> '85', '5' -> '855', Enter -> snaps to 900
  st.el.dispatchEvent(keyEv('8', { code: 'Digit8' }));
  assert.equal(st.el.getAttribute('data-nav-editing'), 'typing');
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '8 W');
  st.el.dispatchEvent(keyEv('5', { code: 'Digit5' }));
  st.el.dispatchEvent(keyEv('0', { code: 'Digit0' }));
  st.el.dispatchEvent(keyEv('Backspace'));
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '85 W');
  st.el.dispatchEvent(keyEv('5', { code: 'Digit5' }));
  assert.equal(st.el.querySelector('.btgw-step-val')?.textContent, '855 W');
  st.el.dispatchEvent(keyEv('Enter'));
  assert.equal(st.isEditing, false);
  assert.equal(st.get(), 900, 'snaps 855 to nearest 100 W step (900)');
  assert.deepEqual(committed, [100, 900]);

  // Direct typing clamps above max (e.g. 9999 -> 1300)
  st.el.dispatchEvent(keyEv('9', { code: 'Digit9' }));
  st.el.dispatchEvent(keyEv('9', { code: 'Digit9' }));
  st.el.dispatchEvent(keyEv('9', { code: 'Digit9' }));
  st.el.dispatchEvent(keyEv('9', { code: 'Digit9' }));
  st.el.dispatchEvent(keyEv(' '));
  assert.equal(st.get(), 1300);
  assert.deepEqual(committed, [100, 900, 1300]);

  // Direct typing from Adjust Mode + Escape reverts
  st.el.dispatchEvent(keyEv(' '));
  st.el.dispatchEvent(keyEv('4', { code: 'Digit4' }));
  assert.equal(st.el.getAttribute('data-nav-editing'), 'typing');
  st.el.dispatchEvent(keyEv('Escape'));
  assert.equal(st.isEditing, false);
  assert.equal(st.get(), 1300);
  assert.deepEqual(committed, [100, 900, 1300]);

  // Blur during adjust mode reverts cleanly
  st.el.dispatchEvent(keyEv(' '));
  st.el.dispatchEvent(keyEv('h'));
  assert.equal(st.get(), 1200);
  st.el.blur();
  assert.equal(st.isEditing, false);
  assert.equal(st.get(), 1300);
  assert.deepEqual(committed, [100, 900, 1300]);

  st.destroy();

  // Negative & decimal typing allowed when min < 0 and step has decimals
  const tempCommitted = [];
  const temp = createStepper({
    value: 0,
    min: -10,
    max: 10,
    step: 0.5,
    digits: 1,
    unit: '°C',
    onChange: (v) => tempCommitted.push(v),
  });
  temp.el.focus();
  temp.el.dispatchEvent(keyEv('-', { code: 'Minus' }));
  temp.el.dispatchEvent(keyEv('2', { code: 'Digit2' }));
  temp.el.dispatchEvent(keyEv('.', { code: 'Period' }));
  temp.el.dispatchEvent(keyEv('5', { code: 'Digit5' }));
  temp.el.dispatchEvent(keyEv('Enter'));
  assert.equal(temp.get(), -2.5);
  assert.deepEqual(tempCommitted, [-2.5]);
  temp.destroy();
});

test('kit.js kind: stepper and createUiKit Stepper facade exports', async () => {
  const { doc } = installMockDom();
  const { createUiKit } = await import('../../js/controls/ui.js');
  const { Stepper } = await import('../../js/controls/stepper.js');
  const { buildControl } = await import('../../js/controls/kit.js');

  const ui = createUiKit({});
  assert.equal(ui.Stepper, Stepper);
  const s = ui.createStepper({ value: 500, min: 100, max: 1300, step: 100, unit: 'W' });
  assert.ok(s instanceof Stepper);
  s.destroy();

  const writes = [];
  const ctl = buildControl({
    kind: 'stepper',
    field: 'ac_charge_limit',
    label: 'AC Charge Limit',
    min: 100,
    max: 1300,
    step: 100,
    unit: 'W',
    variant: 'pill',
    value: 700,
  }, (v) => writes.push(v));
  doc.body.appendChild(ctl.el);

  const stepEl = ctl.el.querySelector('.btgw-step');
  assert.ok(stepEl);
  assert.equal(stepEl.getAttribute('data-step-variant'), 'pill');
  assert.equal(stepEl.getAttribute('aria-label'), 'AC Charge Limit');

  // Increment click invokes onWrite
  stepEl.querySelector('.btgw-step-inc').dispatchEvent(clickEv());
  assert.deepEqual(writes, [800]);

  // set() respects edit mode unless force=true
  stepEl.focus();
  stepEl.dispatchEvent(keyEv(' '));
  stepEl.dispatchEvent(keyEv('k'));
  assert.equal(stepEl.querySelector('.btgw-step-val')?.textContent, '900 W');
  ctl.set(700); // telemetry poll does not clobber active adjust preview
  assert.equal(stepEl.querySelector('.btgw-step-val')?.textContent, '900 W');
  ctl.set(600, true); // forced update overrides
  assert.equal(stepEl.querySelector('.btgw-step-val')?.textContent, '600 W');
  stepEl.dispatchEvent(keyEv('Escape'));

  // setPending & revert on null
  ctl.set(700, true);
  ctl.setPending(900);
  assert.equal(ctl.el.classList.contains('is-pending'), true);
  assert.equal(stepEl.classList.contains('is-pending'), true);
  assert.equal(stepEl.querySelector('.btgw-step-val')?.textContent, '900 W');
  ctl.setPending(null);
  assert.equal(ctl.el.classList.contains('is-pending'), false);
  assert.equal(stepEl.querySelector('.btgw-step-val')?.textContent, '700 W');

  // setDisabled & setEnabled propagate
  ctl.setDisabled(true, 'offline');
  assert.equal(stepEl.classList.contains('is-disabled'), true);
  ctl.setEnabled(true);
  assert.equal(stepEl.classList.contains('is-disabled'), false);
});
