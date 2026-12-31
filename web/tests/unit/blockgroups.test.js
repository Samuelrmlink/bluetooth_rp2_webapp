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
    let notParts = [];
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
      this.draggable = false;
      this.title = '';
      this.type = '';
      this.style = {
        _props: {},
        setProperty(k, v) { this._props[k] = String(v); },
        getPropertyValue(k) { return this._props[k] || ''; },
      };
      this.attributes = {};
      this._listeners = new Map();
      this._text = '';
      this._html = '';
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
    get isConnected() {
      let cur = this;
      while (cur) {
        if (cur === doc.body) return true;
        cur = cur.parentNode;
      }
      return false;
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('modal-header')) {
        const modal = new MockEl('div'); modal.className = 'modal'; modal.setAttribute('role', 'dialog'); modal.setAttribute('tabindex', '-1');
        const grab = new MockEl('div'); grab.className = 'sheet-grab';
        const hdr = new MockEl('div'); hdr.className = 'modal-header';
        const title = new MockEl('span'); title.className = 'dlg-title';
        const closeBtn = new MockEl('button'); closeBtn.className = 'modal-close';
        hdr.appendChild(title); hdr.appendChild(closeBtn);
        const body = new MockEl('div'); body.className = 'modal-body';
        modal.appendChild(grab); modal.appendChild(hdr); modal.appendChild(body);
        this.appendChild(modal);
      } else if (this._html.includes('launch-layers')) {
        const body = new MockEl('div'); body.className = 'sect-body';
        for (const cls of ['launch-sum', 'launch-note', 'launch-actions', 'launch-layers', 'launch-gates-cfg', 'launch-gates-err', 'launch-gates-actions']) {
          const el = new MockEl('div'); el.className = cls; body.appendChild(el);
        }
        this.appendChild(body);
      }
    }
    get innerHTML() { return this._html; }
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
      if (c && c._isFrag) {
        for (const child of [...c.children]) this.appendChild(child);
        return c;
      }
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      return c;
    }
    append(...nodes) {
      for (const n of nodes) if (n) this.appendChild(n);
    }
    insertBefore(node, ref) {
      if (!ref) return this.appendChild(node);
      if (node.parentNode) node.parentNode.removeChild(node);
      const idx = this.children.indexOf(ref);
      node.parentNode = this;
      if (idx < 0) this.children.push(node);
      else this.children.splice(idx, 0, node);
      return node;
    }
    removeChild(c) {
      const i = this.children.indexOf(c);
      if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; }
      return c;
    }
    replaceChildren(...nodes) {
      for (const c of [...this.children]) this.removeChild(c);
      for (const n of nodes) if (n) this.appendChild(n);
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
    blur() { if (doc.activeElement === this) doc.activeElement = doc.body; }
    getClientRects() { return this.hidden ? [] : [{ width: 100, height: 30 }]; }
    getBoundingClientRect() { return { left: 0, top: 0, width: 320, height: 30, right: 320, bottom: 30 }; }
  }

  class MockFrag {
    constructor() { this._isFrag = true; this.children = []; }
    appendChild(c) { this.children.push(c); return c; }
    append(...nodes) { for (const n of nodes) if (n) this.children.push(n); }
  }

  const body = new MockEl('body');
  const settingsBody = new MockEl('div');
  settingsBody.id = 'settings-body';
  body.appendChild(settingsBody);
  const doc = {
    body,
    activeElement: body,
    createElement: (t) => new MockEl(t),
    createDocumentFragment: () => new MockFrag(),
    getElementById: (id) => (id === 'settings-body' ? settingsBody : null),
    addEventListener() {},
    removeEventListener() {},
  };
  const win = {
    innerWidth: 1280,
    innerHeight: 800,
    matchMedia: () => ({
      matches: false,
      addEventListener() {},
      removeEventListener() {},
    }),
    addEventListener() {},
    removeEventListener() {},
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

test('blockgroups.js stays lightweight (<= 5.5 KiB gzipped)', () => {
  const src = fs.readFileSync(new URL('../../js/controls/blockgroups.js', import.meta.url));
  const gz = zlib.gzipSync(src, { level: 9 }).length;
  assert.ok(gz <= 5632, `blockgroups.js gz=${gz} B exceeds 5632 B (5.5 KiB) budget`);
});

test('BlockGroups renders multiple groups without forced badges, supports disabled items and move buttons', async () => {
  const { doc } = installMockDom();
  const { createBlockGroups } = await import('../../js/controls/blockgroups.js');

  const changes = [];
  const bg = createBlockGroups({
    groups: [
      { id: 'exported', title: 'Exported Columns', desc: 'Included in CSV', accent: '#4fd07f' },
      { id: 'unused', title: 'Unused Columns', active: false, emptyText: 'All columns exported' },
    ],
    items: [
      { id: 'vbus', group: 'exported', label: 'VBUS (V)' },
      { id: 'ibus', group: 'exported', label: 'IBUS (A)', badge: 'AVG', badgeClass: 'custom-b' },
      { id: 'power', group: 'unused', label: 'Power (W)', disabled: true },
      { id: 'temp', group: 'unused', label: 'Temp (C)' },
    ],
    renderGroupHeader: (group) => {
      if (group.id !== 'exported') return null;
      const tag = doc.createElement('span');
      tag.className = 'hdr-extra';
      tag.textContent = 'active';
      return tag;
    },
    renderExtras: (item) => {
      if (item.id !== 'vbus') return null;
      const pill = doc.createElement('span');
      pill.className = 'inline-pill';
      pill.textContent = 'live';
      const below = doc.createElement('span');
      below.className = 'below-opt';
      below.textContent = 'sub';
      return { inline: [pill], below: [below] };
    },
    onChange: (items, meta) => changes.push({ items, meta }),
  });
  doc.body.appendChild(bg.el);

  const groups = bg.el.querySelectorAll('.bg-group');
  assert.equal(groups.length, 2);
  assert.equal(groups[0].querySelector('.hdr-extra')?.textContent, 'active');
  assert.equal(groups[1].classList.contains('is-inactive'), true);

  // No forced badge on 'vbus'; explicit badge rendered on 'ibus'
  const cards = bg.el.querySelectorAll('.bg-card');
  assert.equal(cards.length, 4);
  const vbusCard = cards.find((c) => c.dataset.bgId === 'vbus');
  const ibusCard = cards.find((c) => c.dataset.bgId === 'ibus');
  const powerCard = cards.find((c) => c.dataset.bgId === 'power');

  assert.equal(vbusCard.querySelector('.bg-badge'), null, 'no badge rendered unless provided');
  assert.equal(vbusCard.getAttribute('tabindex'), '0');
  assert.equal(vbusCard.getAttribute('role'), 'listitem');
  assert.equal(vbusCard.draggable, true);
  assert.equal(vbusCard.querySelector('.inline-pill')?.textContent, 'live');
  assert.equal(vbusCard.querySelector('.below-opt')?.textContent, 'sub');

  assert.equal(ibusCard.querySelector('.bg-badge')?.textContent, 'AVG');
  assert.equal(ibusCard.querySelector('.bg-badge')?.classList.contains('custom-b'), true);

  // Disabled/greyed card properties and immovability
  assert.equal(powerCard.classList.contains('is-disabled'), true);
  assert.equal(powerCard.draggable, false);
  assert.equal(powerCard.getAttribute('aria-disabled'), 'true');
  assert.equal(powerCard.getAttribute('tabindex'), '-1');
  assert.equal(bg.grab('power'), false);
  assert.equal(bg.moveItem('power', 'exported', 0).ok, false);
  assert.equal(powerCard.querySelector('button[data-bg-do="up"]').disabled, true);
  assert.equal(powerCard.querySelector('button[data-bg-do="down"]').disabled, true);

  // Top-most card up button disabled; clicking down button moves vbus below ibus
  assert.equal(vbusCard.querySelector('button[data-bg-do="up"]').disabled, true);
  vbusCard.querySelector('button[data-bg-do="down"]').dispatchEvent(clickEv());
  assert.deepEqual(bg.getGroupItems('exported').map((i) => i.id), ['ibus', 'vbus']);
  assert.equal(changes.at(-1).meta.via, 'btn-down');

  // Clicking down again crosses from exported into unused
  const vbusCard2 = bg.el.querySelectorAll('.bg-card').find((c) => c.dataset.bgId === 'vbus');
  vbusCard2.querySelector('button[data-bg-do="down"]').dispatchEvent(clickEv());
  assert.deepEqual(bg.getGroupItems('exported').map((i) => i.id), ['ibus']);
  assert.deepEqual(bg.getGroupItems('unused').map((i) => i.id), ['vbus', 'power', 'temp']);

  bg.destroy();
});

test('BlockGroups keyboard Method 1: Space grab -> j/k/arrows across groups, h/l group jump, Space/Enter drop, Esc cancel', async () => {
  const { doc } = installMockDom();
  const { BlockGroups } = await import('../../js/controls/blockgroups.js');

  const bg = new BlockGroups({
    groups: [
      { id: 'g1', title: 'Group 1' },
      { id: 'g2', title: 'Group 2' },
      { id: 'g3', title: 'Group 3' },
    ],
    items: [
      { id: 'a', group: 'g1', label: 'A' },
      { id: 'b', group: 'g1', label: 'B' },
      { id: 'c', group: 'g2', label: 'C' },
    ],
  });
  doc.body.appendChild(bg.el);

  const cardOf = (id) => bg.el.querySelectorAll('.bg-card').find((c) => c.dataset.bgId === id);

  // Focus 'a' and press Space to grab
  cardOf('a').focus();
  const spGrab = keyEv(' ');
  cardOf('a').dispatchEvent(spGrab);
  assert.equal(spGrab.defaultPrevented, true);
  assert.equal(bg.grabbedId, 'a');
  assert.equal(cardOf('a').classList.contains('is-grabbed'), true);
  assert.equal(cardOf('a').getAttribute('aria-grabbed'), 'true');
  assert.equal(cardOf('a').getAttribute('data-nav-editing'), '1');

  // 'j' moves 'a' down within g1 -> ['b', 'a']
  cardOf('a').dispatchEvent(keyEv('j'));
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a']);
  assert.equal(bg.grabbedId, 'a');
  assert.equal(doc.activeElement, cardOf('a'));

  // ArrowDown crosses boundary from g1 bottom to g2 top -> ['a', 'c']
  cardOf('a').dispatchEvent(keyEv('ArrowDown'));
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b']);
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['a', 'c']);

  // 'l' jumps directly to next group (g3)
  cardOf('a').dispatchEvent(keyEv('l'));
  assert.deepEqual(bg.getGroupItems('g3').map((i) => i.id), ['a']);

  // ArrowLeft jumps back to previous group (g2)
  cardOf('a').dispatchEvent(keyEv('ArrowLeft'));
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['c', 'a']);

  // 'k' moves up within g2 -> ['a', 'c']
  cardOf('a').dispatchEvent(keyEv('k'));
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['a', 'c']);

  // ArrowUp crosses boundary back to g1 bottom -> ['b', 'a']
  cardOf('a').dispatchEvent(keyEv('ArrowUp'));
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a']);

  // Space drops in new position
  cardOf('a').dispatchEvent(keyEv(' '));
  assert.equal(bg.grabbedId, null);
  assert.equal(cardOf('a').classList.contains('is-grabbed'), false);
  assert.equal(cardOf('a').getAttribute('aria-grabbed'), null);
  assert.equal(cardOf('a').getAttribute('data-nav-editing'), null);
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a']);

  // Grab 'b', move it with ArrowRight into g2, then press Escape to cancel & restore snapshot
  let parentSawEsc = false;
  doc.body.addEventListener('keydown', (e) => { if (e.key === 'Escape') parentSawEsc = true; });

  cardOf('b').focus();
  cardOf('b').dispatchEvent(keyEv(' '));
  cardOf('b').dispatchEvent(keyEv('ArrowRight'));
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['b', 'c']);

  const esc = keyEv('Escape');
  cardOf('b').dispatchEvent(esc);
  assert.equal(esc.defaultPrevented, true);
  assert.equal(esc.propagationStopped, true, 'Escape stops propagation so parent modal stays open');
  assert.equal(parentSawEsc, false);
  assert.equal(bg.grabbedId, null);
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a'], 'Escape restores pre-grab order');
  assert.equal(doc.activeElement, cardOf('b'));

  // Grab 'a', move up, and commit with Enter
  cardOf('a').focus();
  cardOf('a').dispatchEvent(keyEv(' '));
  cardOf('a').dispatchEvent(keyEv('k'));
  cardOf('a').dispatchEvent(keyEv('Enter'));
  assert.equal(bg.grabbedId, null);
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['a', 'b']);

  bg.destroy();
});

test('BlockGroups keyboard Method 2: Ctrl+Arrow / Ctrl+hjkl moves immediately without grabbing and keeps focus', async () => {
  const { doc } = installMockDom();
  const { BlockGroups } = await import('../../js/controls/blockgroups.js');

  const vias = [];
  const bg = new BlockGroups({
    groups: [
      { id: 'g1', title: 'Group 1' },
      { id: 'g2', title: 'Group 2' },
    ],
    items: [
      { id: 'a', group: 'g1', label: 'A' },
      { id: 'b', group: 'g1', label: 'B' },
      { id: 'c', group: 'g2', label: 'C' },
    ],
    onChange: (_, meta) => vias.push(meta.via),
  });
  doc.body.appendChild(bg.el);
  const cardOf = (id) => bg.el.querySelectorAll('.bg-card').find((c) => c.dataset.bgId === id);

  // Not grabbed
  assert.equal(bg.grabbedId, null);
  cardOf('a').focus();

  const evDown = keyEv('j', { ctrlKey: true });
  cardOf('a').dispatchEvent(evDown);
  assert.equal(evDown.defaultPrevented, true);
  assert.equal(evDown.propagationStopped, true);
  assert.equal(bg.grabbedId, null);
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a']);
  assert.equal(doc.activeElement, cardOf('a'));

  cardOf('a').dispatchEvent(keyEv('ArrowRight', { ctrlKey: true }));
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['a', 'c']);
  assert.equal(doc.activeElement, cardOf('a'));

  cardOf('a').dispatchEvent(keyEv('ArrowDown', { ctrlKey: true }));
  assert.deepEqual(bg.getGroupItems('g2').map((i) => i.id), ['c', 'a']);

  cardOf('a').dispatchEvent(keyEv('h', { ctrlKey: true }));
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['b', 'a']);

  cardOf('a').dispatchEvent(keyEv('k', { ctrlKey: true }));
  assert.deepEqual(bg.getGroupItems('g1').map((i) => i.id), ['a', 'b']);
  assert.equal(doc.activeElement, cardOf('a'));

  assert.deepEqual(vias, ['kbd-ctrl', 'kbd-ctrl', 'kbd-ctrl', 'kbd-ctrl', 'kbd-ctrl']);
  bg.destroy();
});

test('BlockGroups canMove rejects disallowed moves and invokes onReject', async () => {
  const { doc } = installMockDom();
  const { BlockGroups } = await import('../../js/controls/blockgroups.js');

  const rejects = [];
  let changes = 0;
  const bg = new BlockGroups({
    groups: [
      { id: 'active', title: 'Active' },
      { id: 'idle', title: 'Idle' },
    ],
    items: [
      { id: 'm1', group: 'active', label: 'M1' },
      { id: 'm2', group: 'idle', label: 'M2' },
    ],
    canMove: (item, targetGroup) => {
      if (item.group === 'idle' && targetGroup === 'active') {
        return { ok: false, error: 'Active group is full' };
      }
      return { ok: true };
    },
    onReject: (err) => rejects.push(err),
    onChange: () => { changes += 1; },
  });
  doc.body.appendChild(bg.el);

  const res = bg.moveItem('m2', 'active', 0);
  assert.equal(res.ok, false);
  assert.equal(res.changed, false);
  assert.equal(res.error, 'Active group is full');

  // Also rejected via Ctrl+k keyboard shortcut
  const m2Card = bg.el.querySelectorAll('.bg-card').find((c) => c.dataset.bgId === 'm2');
  m2Card.focus();
  m2Card.dispatchEvent(keyEv('k', { ctrlKey: true }));

  assert.deepEqual(rejects, ['Active group is full', 'Active group is full']);
  assert.equal(changes, 0);
  assert.deepEqual(bg.getGroupItems('idle').map((i) => i.id), ['m2']);
  bg.destroy();
});

test('Nav.handle yields plain hjkl/arrows while a BlockGroups card is Space-grabbed (data-nav-editing)', async () => {
  const { doc } = installMockDom();
  const { BlockGroups } = await import('../../js/controls/blockgroups.js');
  const { Nav } = await import('../../js/nav.js');

  const bg = new BlockGroups({
    groups: [{ id: 'g1', title: 'G1' }],
    items: [
      { id: 'a', group: 'g1', label: 'A' },
      { id: 'b', group: 'g1', label: 'B' },
    ],
  });
  doc.body.appendChild(bg.el);

  const nav = new Nav({ getRoots: () => [bg.el] });
  const cardA = bg.el.querySelectorAll('.bg-card')[0];
  cardA.focus();

  // While grabbed (data-nav-editing="1"), Nav.handle must return false so card keeps j/k/arrows!
  bg.grab('a');
  assert.equal(nav.handle(keyEv('j')), false);
  assert.equal(nav.handle(keyEv('ArrowDown')), false);
  assert.equal(nav.handle(keyEv('h')), false);

  bg.drop();
  bg.destroy();
});

test('Dialog supports headerExtra slot, setTitle, stacking zIndex order, and stacked focus restoration', async () => {
  const { doc } = installMockDom();
  const { Dialog } = await import('../../js/modals/dialog.js');

  const headerCtrl = doc.createElement('div');
  headerCtrl.className = 'dlg-header-ctrl';
  const openChildBtn = doc.createElement('button');
  openChildBtn.type = 'button';
  openChildBtn.textContent = '+';
  headerCtrl.appendChild(openChildBtn);

  const body1 = doc.createElement('div');
  const dlg1 = new Dialog({ id: 'parent-dlg', title: 'Export Data', body: body1, headerExtra: headerCtrl });
  const hdr1 = dlg1._overlay.querySelector('.modal-header');
  const close1 = hdr1.querySelector('.modal-close');
  const ctrlIdx = hdr1.children.indexOf(headerCtrl);
  const closeIdx = hdr1.children.indexOf(close1);
  assert.ok(ctrlIdx >= 0 && ctrlIdx < closeIdx, 'headerExtra inserted inside .modal-header before .modal-close');

  dlg1.setTitle('Export CSV');
  assert.equal(dlg1._overlay.querySelector('.dlg-title').textContent, 'Export CSV');
  assert.equal(dlg1.panel.getAttribute('aria-label'), 'Export CSV');

  const body2 = doc.createElement('div');
  const dlg2 = new Dialog({ id: 'child-dlg', title: 'New Preset', body: body2 });

  // Open parent, focus button inside parent, then open child modal
  dlg1.open();
  openChildBtn.focus();
  dlg2.open();

  const z1 = Number(dlg1._overlay.style.zIndex);
  const z2 = Number(dlg2._overlay.style.zIndex);
  assert.ok(z1 >= 1000, `parent zIndex (${z1}) should be >= 1000`);
  assert.ok(z2 > z1, `child zIndex (${z2}) must stack above parent zIndex (${z1})`);
  assert.equal(doc.activeElement, dlg2.panel);

  // Closing child restores focus to the opener button inside parent modal
  dlg2.close();
  assert.equal(doc.activeElement, openChildBtn, 'closing stacked child restores focus to opener in parent');

  // If opener was detached before close, closing child falls back to parent panel
  dlg2.open();
  openChildBtn.remove();
  dlg2.close();
  assert.equal(doc.activeElement, dlg1.panel, 'closing child with detached opener falls back to parent panel');

  // Re-opening dlg1 while dlg2 is open brings dlg1 on top
  dlg2.open();
  const z2Before = Number(dlg2._overlay.style.zIndex);
  dlg1.open();
  assert.ok(Number(dlg1._overlay.style.zIndex) > z2Before, 're-opening dialog raises it above stacked peer');

  dlg1.destroy();
  dlg2.destroy();
});

test('createUiKit exposes BlockGroups/createBlockGroups and StartupSection uses BlockGroups with Space/Ctrl keyboard moves', async () => {
  const { doc } = installMockDom();
  const { createUiKit } = await import('../../js/controls/ui.js');
  const { BlockGroups } = await import('../../js/controls/blockgroups.js');
  const { StartupSection } = await import('../../js/settings/startup.js');

  const ui = createUiKit({});
  assert.equal(ui.BlockGroups, BlockGroups);
  const sampleBg = ui.createBlockGroups({ groups: [{ id: 'g1', title: 'G1' }], items: [] });
  assert.ok(sampleBg instanceof BlockGroups);
  sampleBg.destroy();

  const sec = new StartupSection({}, { sectionVisible: () => true });
  sec._status = {
    phase: 'done',
    gates: { boot: true, wifi: true, wireguard: false },
    entries: [{ kind: 'pex', name: 'anker', when: 'wifi', enabled: true, started: true }],
  };
  sec._installed = [{ kind: 'pex', name: 'anker' }, { kind: 'lua', name: 'pinecil' }];
  sec._entries = [
    { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, stop_on_loss: true, installed: true },
    { kind: 'lua', name: 'pinecil', when: 'none', enabled: false, stop_on_loss: false, installed: true },
  ];
  sec._lastSig = '';
  sec._paint();

  // Verify Startup classes & data attributes are preserved
  const layers = sec._layersEl.querySelectorAll('.launch-layer');
  assert.equal(layers.length, 4);
  assert.equal(layers[1].dataset.layer, 'wifi');
  assert.equal(layers[1].querySelector('.launch-gate')?.textContent, 'open');

  const ankerCard = sec._layersEl.querySelectorAll('.launch-card').find((c) => c.dataset.key === 'pex:anker');
  assert.ok(ankerCard);
  assert.equal(ankerCard.querySelector('.launch-kind')?.textContent, 'PEX');
  assert.equal(ankerCard.querySelector('.launch-pill')?.textContent, 'started');
  assert.ok(ankerCard.querySelector('input.launch-stop-loss'), 'wifi layer renders Unload on drop checkbox');

  // Keyboard Ctrl+ArrowUp moves anker from wifi -> boot and clears stop_on_loss
  ankerCard.focus();
  ankerCard.dispatchEvent(keyEv('ArrowUp', { ctrlKey: true }));
  const ankerAfter = sec._entries.find((e) => e.name === 'anker');
  assert.equal(ankerAfter.when, 'boot');
  assert.equal(ankerAfter.stop_on_loss, false);
  const ankerBootCard = sec._layersEl.querySelectorAll('.launch-card').find((c) => c.dataset.key === 'pex:anker');
  assert.equal(ankerBootCard.querySelector('input.launch-stop-loss'), null, 'boot layer omits Unload on drop');
  assert.equal(doc.activeElement, ankerBootCard);

  // Keyboard Space grab -> j moves anker back down to wifi -> Space drops
  ankerBootCard.dispatchEvent(keyEv(' '));
  assert.equal(sec._bg.grabbedId, 'pex:anker');
  ankerBootCard.dispatchEvent(keyEv('j'));
  assert.equal(sec._entries.find((e) => e.name === 'anker').when, 'wifi');
  const ankerWifiCard = sec._layersEl.querySelectorAll('.launch-card').find((c) => c.dataset.key === 'pex:anker');
  assert.equal(ankerWifiCard.classList.contains('is-grabbed'), true, 'stays grabbed across Startup repaint');
  ankerWifiCard.dispatchEvent(keyEv(' '));
  assert.equal(sec._bg.grabbedId, null);

  sec.dispose();
});
