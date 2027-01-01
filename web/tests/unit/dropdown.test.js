import { test } from 'node:test';
import assert from 'node:assert/strict';

function makeDropdownDom() {
  const listeners = { doc: new Map(), win: new Map() };
  const addL = (map, type, fn, capture) => {
    const k = `${type}:${capture ? 1 : 0}`;
    if (!map.has(k)) map.set(k, []);
    map.get(k).push(fn);
  };
  const emitL = (map, type, ev, capture) => {
    const k = `${type}:${capture ? 1 : 0}`;
    for (const fn of map.get(k) || []) fn(ev);
  };

  class FakeNode {}
  class FakeEl extends FakeNode {
    constructor(tag = 'div') {
      super();
      this.tagName = tag.toUpperCase();
      this.id = '';
      this._classes = new Set();
      this.attrs = new Map();
      this.dataset = {};
      this.style = {};
      this.children = [];
      this.parentElement = null;
      this.hidden = false;
      this.disabled = false;
      this.value = '';
      this.label = '';
      this.selectedIndex = 0;
      this.isConnected = true;
      this._text = '';
      this.scrollTop = 0;
      this.clientHeight = 140;
      this._elListeners = new Map();
      this.scrollIntoViewCalls = 0;
      this.focused = false;
      this.classList = {
        add: (...cs) => cs.forEach((c) => this._classes.add(c)),
        remove: (...cs) => cs.forEach((c) => this._classes.delete(c)),
        contains: (c) => this._classes.has(c),
        toggle: (c, f) => (f ? this._classes.add(c) : this._classes.delete(c)),
      };
    }
    set className(v) {
      this._classes = new Set(String(v || '').split(/\s+/).filter(Boolean));
    }
    get className() { return [...this._classes].join(' '); }
    set textContent(v) { this._text = String(v ?? ''); }
    get textContent() { return this._text; }
    get options() {
      const out = [];
      for (const c of this.children) {
        if (c.tagName === 'OPTION') out.push(c);
        else if (c.tagName === 'OPTGROUP') {
          for (const o of c.children) if (o.tagName === 'OPTION') out.push(o);
        }
      }
      return out;
    }
    get offsetTop() {
      if (!this.parentElement) return 0;
      const idx = this.parentElement.children.indexOf(this);
      return idx < 0 ? 0 : idx * 28;
    }
    get offsetHeight() {
      if (this.id === 'dropdown' || this.classList.contains('dropdown-list')) {
        return Math.min(this.clientHeight, this.children.length * 28);
      }
      return 28;
    }
    get offsetWidth() { return 180; }
    get scrollHeight() { return this.children.length * 28; }
    appendChild(c) {
      if (c.parentElement) c.remove();
      c.parentElement = this;
      this.children.push(c);
      return c;
    }
    append(...cs) { cs.forEach((c) => this.appendChild(c)); }
    insertBefore(c, ref) {
      if (c.parentElement) c.remove();
      c.parentElement = this;
      const idx = ref ? this.children.indexOf(ref) : -1;
      if (idx < 0) this.children.push(c);
      else this.children.splice(idx, 0, c);
      return c;
    }
    remove() {
      if (!this.parentElement) return;
      const i = this.parentElement.children.indexOf(this);
      if (i >= 0) this.parentElement.children.splice(i, 1);
      this.parentElement = null;
    }
    replaceChildren(...cs) {
      for (const c of [...this.children]) c.parentElement = null;
      this.children = [];
      for (const c of cs) this.appendChild(c);
      this.scrollTop = 0;
    }
    contains(n) {
      let cur = n;
      while (cur) {
        if (cur === this) return true;
        cur = cur.parentElement;
      }
      return false;
    }
    querySelectorAll() { return []; }
    closest(sel) {
      let cur = this;
      while (cur) {
        if (sel === 'select' && cur.tagName === 'SELECT') return cur;
        if (sel === 'label' && cur.tagName === 'LABEL') return cur;
        if (sel === '.modal' && cur.classList.contains('modal')) return cur;
        if (sel === '.pane-pick-btn' && cur.classList.contains('pane-pick-btn')) return cur;
        if (sel === '.dropdown-toggle' && cur.classList.contains('dropdown-toggle')) return cur;
        if (sel === '.dropdown-item' && cur.classList.contains('dropdown-item')) return cur;
        cur = cur.parentElement;
      }
      return null;
    }
    setAttribute(k, v) { this.attrs.set(k, String(v)); }
    getAttribute(k) { return this.attrs.has(k) ? this.attrs.get(k) : null; }
    removeAttribute(k) { this.attrs.delete(k); }
    addEventListener(type, fn) {
      if (!this._elListeners.has(type)) this._elListeners.set(type, []);
      this._elListeners.get(type).push(fn);
    }
    dispatchEvent(ev) {
      for (const fn of this._elListeners.get(ev.type) || []) fn(ev);
    }
    getBoundingClientRect() { return { left: 20, top: 40, bottom: 68, right: 180, width: 160, height: 28 }; }
    focus() { this.focused = true; }
    scrollIntoView() { this.scrollIntoViewCalls++; }
  }

  const body = new FakeEl('body');
  const document = {
    body,
    createElement: (tag) => new FakeEl(tag),
    getElementById: () => null,
    addEventListener: (t, fn, cap) => addL(listeners.doc, t, fn, !!cap),
    _emit: (t, ev, cap = true) => emitL(listeners.doc, t, ev, !!cap),
  };
  const windowObj = {
    innerWidth: 1200,
    innerHeight: 800,
    PointerEvent: function PointerEvent() {},
    matchMedia: () => ({ matches: false }),
    addEventListener: (t, fn, cap) => addL(listeners.win, t, fn, !!cap),
    _emit: (t, ev, cap = true) => emitL(listeners.win, t, ev, !!cap),
  };
  return { document, window: windowObj, FakeEl, FakeNode };
}

function withDom(fn) {
  const saved = {
    document: globalThis.document,
    window: globalThis.window,
    Element: globalThis.Element,
    Node: globalThis.Node,
    Event: globalThis.Event,
    MutationObserver: globalThis.MutationObserver,
    localStorage: globalThis.localStorage,
  };
  const dom = makeDropdownDom();
  const lsMap = new Map();
  globalThis.document = dom.document;
  globalThis.window = dom.window;
  globalThis.Element = dom.FakeEl;
  globalThis.Node = dom.FakeNode;
  globalThis.Event = class FakeEvent { constructor(type) { this.type = type; } };
  globalThis.MutationObserver = undefined;
  globalThis.localStorage = {
    getItem: (k) => (lsMap.has(k) ? lsMap.get(k) : null),
    setItem: (k, v) => { lsMap.set(String(k), String(v)); },
    removeItem: (k) => { lsMap.delete(k); },
  };
  const restore = () => {
    for (const [k, v] of Object.entries(saved)) {
      if (v === undefined) delete globalThis[k];
      else globalThis[k] = v;
    }
  };
  try {
    const r = fn(dom);
    if (r && typeof r.then === 'function') return r.finally(restore);
    restore();
    return r;
  } catch (e) {
    restore();
    throw e;
  }
}

function makePicker(dom, groups) {
  const sel = dom.document.createElement('select');
  sel.className = 'pane-pick';
  const choose = dom.document.createElement('option');
  choose.value = '';
  choose.textContent = 'choose…';
  sel.appendChild(choose);
  for (const [label, opts] of groups) {
    const g = dom.document.createElement('optgroup');
    g.label = label;
    for (const [value, text, peer] of opts) {
      const o = dom.document.createElement('option');
      o.value = value;
      o.textContent = text;
      if (peer) o.dataset.peer = peer;
      g.appendChild(o);
    }
    sel.appendChild(g);
  }
  dom.document.body.appendChild(sel);
  return sel;
}

test('pane-pick-btn trigger opens Dropdown without focusing hidden native select on iOS/coarse touch', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    dom.window.matchMedia = () => ({ matches: true }); // iOS / touch
    const dd = new Dropdown();
    const sel = makePicker(dom, [['Tools', [['editor', 'Editor'], ['console', 'Console']]]]);
    sel.hidden = true;
    const btn = dom.document.createElement('button');
    btn.className = 'pane-pick-btn';
    const lbl = dom.document.createElement('span');
    lbl.textContent = 'Editor';
    btn.appendChild(lbl);
    btn._select = sel;
    sel._trigger = btn;
    dom.document.body.appendChild(btn);

    dom.document._emit('pointerdown', {
      button: 0,
      target: lbl,
      preventDefault: () => {},
      stopPropagation: () => {},
    }, true);
    assert.equal(dd.isOpen, true);
    assert.equal(sel.focused, false, 'must never focus native <select> on touch');
    assert.equal(btn.focused, true);
    assert.equal(btn.getAttribute('aria-expanded'), 'true');

    dd.close(false);
    assert.equal(sel.focused, false);
    assert.equal(btn.getAttribute('aria-expanded'), 'false');
  });
});

test('pane-pick pointerdown opens custom Dropdown, suppresses native popup, and toggles closed on second click', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const dd = new Dropdown();
    const sel = makePicker(dom, [['Tools', [['editor', 'Editor'], ['console', 'Console']]]]);
    let prevented = false;
    let stopped = false;
    dom.document._emit('pointerdown', {
      button: 0,
      target: sel,
      preventDefault: () => { prevented = true; },
      stopPropagation: () => { stopped = true; },
    }, true);
    assert.equal(prevented, true);
    assert.equal(stopped, true);
    assert.equal(dd.isOpen, true);
    assert.equal(sel.focused, true);

    // Second pointerdown on the same picker toggles it closed instead of reopening.
    dom.document._emit('pointerdown', {
      button: 0,
      target: sel,
      preventDefault: () => {},
      stopPropagation: () => {},
    }, true);
    assert.equal(dd.isOpen, false);
  });
});

test('scrolling inside the Dropdown popup does not close it, while external scroll does', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const dd = new Dropdown();
    const sel = makePicker(dom, [['Tools', [['a', 'A'], ['b', 'B'], ['c', 'C']]]]);
    dd.open(sel);
    assert.equal(dd.isOpen, true);

    // Scroll targeting the dropdown, its list, or one of its rows stays open.
    dom.window._emit('scroll', { target: dd._el }, true);
    assert.equal(dd.isOpen, true);
    dom.window._emit('scroll', { target: dd._list }, true);
    assert.equal(dd.isOpen, true);
    dom.window._emit('scroll', { target: dd._items[0] }, true);
    assert.equal(dd.isOpen, true);

    // Scroll targeting an unrelated sibling pane (e.g. Console auto-scrolling when Anker
    // registers/unregisters windows) MUST NOT close the open dropdown.
    const siblingPane = dom.document.createElement('div');
    dom.document.body.appendChild(siblingPane);
    dom.window._emit('scroll', { target: siblingPane }, true);
    assert.equal(dd.isOpen, true);

    // Scroll targeting the document or an ancestor holding the select closes it.
    dom.window._emit('scroll', { target: dom.document }, true);
    assert.equal(dd.isOpen, false);
  });
});

test('Dropdown.refresh anchors scroll position when windows register/deregister above viewport and reuses DOM nodes', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const dd = new Dropdown();
    const sel = makePicker(dom, [
      ['Anker', [['a1', 'Anker 1'], ['a2', 'Anker 2']]],
      ['Tools', [['t1', 'T1'], ['t2', 'T2'], ['t3', 'T3'], ['t4', 'T4'], ['t5', 'T5'], ['t6', 'T6'], ['t7', 'T7'], ['t8', 'T8']]],
    ]);
    sel.selectedIndex = 1; // 'a1'
    dd.open(sel);

    // Simulate scrolling down so 't2' is 4px above top edge of the scrollable list.
    const t2NodeBefore = dd._items.find((el) => el.dataset.value === 't2');
    const t2TopBefore = t2NodeBefore.offsetTop;
    dd._list.scrollTop = t2TopBefore + 4;
    const prevScrollCalls = dd._items.map((el) => el.scrollIntoViewCalls);

    // Register 3 new windows in a group ABOVE 'Tools'.
    const newGrp = dom.document.createElement('optgroup');
    newGrp.label = 'Meter';
    for (const [v, t] of [['m1', 'M1'], ['m2', 'M2'], ['m3', 'M3']]) {
      const o = dom.document.createElement('option');
      o.value = v;
      o.textContent = t;
      newGrp.appendChild(o);
    }
    sel.insertBefore(newGrp, sel.children[2]); // before 'Tools'

    dd.refresh();

    // Existing 't2' DOM node was reused in place (not wiped by replaceChildren).
    const t2NodeAfter = dd._items.find((el) => el.dataset.value === 't2');
    assert.equal(t2NodeAfter, t2NodeBefore);
    // 't2' shifted down by 4 rows (1 group heading + 3 items = 112px), and scrollTop tracked it!
    assert.equal(t2NodeAfter.offsetTop, t2TopBefore + 112);
    assert.equal(dd._list.scrollTop, t2NodeAfter.offsetTop + 4);
    // Highlighted item did NOT trigger scrollIntoView during background refresh.
    assert.equal(dd._items.find((el) => el.dataset.value === 'a1').scrollIntoViewCalls, prevScrollCalls[0]);

    // Now deregister the anchored item ('t2') itself -> falls back to neighbor 't3' without jumping to 0.
    const t3Node = dd._items.find((el) => el.dataset.value === 't3');
    const t3DeltaBefore = t3Node.offsetTop - dd._list.scrollTop;
    const toolsGrp = sel.children[3];
    toolsGrp.children.find((o) => o.value === 't2').remove();

    dd.refresh();
    assert.equal(dd._list.scrollTop, t3Node.offsetTop - t3DeltaBefore);
    assert.ok(dd._list.scrollTop > 0, 'scrollTop must not reset to 0 when anchor item is removed');
  });
});

test('Dropdown.refresh is a no-op when select options did not change', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const dd = new Dropdown();
    const sel = makePicker(dom, [['Tools', [['t1', 'T1'], ['t2', 'T2'], ['t3', 'T3'], ['t4', 'T4'], ['t5', 'T5']]]]);
    dd.open(sel);
    dd._list.scrollTop = 77;
    const beforeNodes = [...dd._list.children];
    dd.refresh();
    assert.equal(dd._list.scrollTop, 77);
    assert.deepEqual([...dd._list.children], beforeNodes);
  });
});

test('Dropdown Board and Category toggle chips filter dynamically, persist, and preserve exact selectedIndex commit', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const dd = new Dropdown();
    const sel = makePicker(dom, [
      ['Anker [fruitjam]', [['a1@fruitjam', 'C1000 [fruitjam]', 'fruitjam']]],
      ['USB Meters [fruitjam]', [['m1@fruitjam', 'KM003C [fruitjam]', 'fruitjam']]],
      ['Tools [fruitjam]', [['editor@fruitjam', 'Editor [fruitjam]', 'fruitjam'], ['console@fruitjam', 'Console [fruitjam]', 'fruitjam']]],
      ['Anker', [['a1', 'Anker Pairing']]],
      ['Tools', [['editor', 'Editor'], ['console', 'Console']]],
    ]);
    // sel.options indices:
    // 0='', 1='a1@fruitjam', 2='m1@fruitjam', 3='editor@fruitjam', 4='console@fruitjam', 5='a1', 6='editor', 7='console'
    sel.selectedIndex = 6;
    dd.open(sel);
    assert.equal(dd._bar.hidden, false);

    const barChips = (kind) => dd._bar.children
      .flatMap((row) => row.children)
      .filter((el) => el.classList?.contains('dropdown-toggle') && el.dataset.filterKind === kind);

    // Board row lists Local first, then discovered peer board(s).
    assert.deepEqual(barChips('board').map((b) => b.dataset.filterKey), ['local', 'fruitjam']);
    // Category row collapses '[fruitjam]' suffixes into clean base categories.
    assert.deepEqual(barChips('category').map((b) => b.dataset.filterKey), ['Anker', 'USB Meters', 'Tools']);
    assert.equal(barChips('board')[0].getAttribute('aria-pressed'), 'true');
    // Blank 'choose…' placeholder is omitted from the window selection dropdown!
    assert.equal(dd._items.length, 7);
    assert.ok(!dd._values.includes(''), 'window dropdown must not show empty choose… item');

    // Click 'fruitjam' board chip off -> only Local options remain, dropdown stays open
    const fjChip = barChips('board').find((b) => b.dataset.filterKey === 'fruitjam');
    dd._bar.dispatchEvent({ type: 'click', target: fjChip, preventDefault() {}, stopPropagation() {} });
    assert.equal(dd.isOpen, true);
    assert.deepEqual(dd._values, ['a1', 'editor', 'console']);
    // Board row now shows an 'All' reset chip
    assert.ok(barChips('board').some((b) => b.dataset.filterKey === '__all__'));

    // Also hide 'Tools' category -> only 'Anker Pairing' remains (no choose…)
    const toolsChip = barChips('category').find((b) => b.dataset.filterKey === 'Tools');
    dd._bar.dispatchEvent({ type: 'click', target: toolsChip, preventDefault() {}, stopPropagation() {} });
    assert.deepEqual(dd._values, ['a1']);

    // Clicking 'a1' (visible index 0) must commit sel.selectedIndex = 5 (NOT 0!)
    let changed = false;
    sel.addEventListener('change', () => { changed = true; });
    dd._list.dispatchEvent({ type: 'click', target: dd._items[0] });
    assert.equal(dd.isOpen, false);
    assert.equal(sel.selectedIndex, 5);
    assert.equal(changed, true);

    // Reopening remembers hidden board + category from localStorage; clicking All restores board
    dd.open(sel);
    assert.deepEqual(dd._values, ['a1']);
    const allBoardsChip = barChips('board').find((b) => b.dataset.filterKey === '__all__');
    dd._bar.dispatchEvent({ type: 'click', target: allBoardsChip, preventDefault() {}, stopPropagation() {} });
    assert.deepEqual(dd._values, ['a1@fruitjam', 'm1@fruitjam', 'a1']);

    // Hide all remaining visible categories -> shows empty notice without crashing
    dd.setFilter('categories', 'Anker', false);
    dd.setFilter('categories', 'USB Meters', false);
    assert.equal(dd._items.length, 0);
    assert.equal(dd._list.children.length, 1);
    assert.equal(dd._list.children[0].className, 'dropdown-empty');
  });
});

test('Dropdown & Popover: mobile sheet mode matches Settings modal, and swiping/tapping inside never closes', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  const { Popover } = await import('../../js/popover.js');
  withDom((dom) => {
    dom.window.innerWidth = 412;
    dom.window.matchMedia = (q) => ({ matches: q.includes('767') || q.includes('coarse') });

    // 1. Dropdown opens as bottom modal sheet with backdrop & grabber chrome, no 'choose…'
    const dd = new Dropdown();
    const sel = makePicker(dom, [['Tools', [['editor', 'Editor'], ['console', 'Console']]]]);
    dd.open(sel);
    assert.equal(dd.isOpen, true);
    assert.equal(dd._el.classList.contains('is-sheet'), true);
    assert.equal(dd._backdrop.hidden, false);
    assert.equal(dd._chrome.hidden, false);
    assert.ok(!dd._values.includes(''), 'no choose… item');

    // Swiping inside the open dropdown suppresses click and keeps it open
    const item0 = dd._items[0];
    dd._el.dispatchEvent({ type: 'pointerdown', pointerId: 1, clientX: 50, clientY: 100, target: item0 });
    dom.window._emit('pointermove', { pointerId: 1, clientX: 50, clientY: 140 }, true);
    dom.window._emit('pointerup', { type: 'pointerup', pointerId: 1, clientX: 50, clientY: 140 }, true);
    let prevented = false;
    dd._list.dispatchEvent({ type: 'click', target: item0, preventDefault() { prevented = true; }, stopPropagation() {} });
    assert.equal(prevented, true, 'swipe must suppress trailing click on item');
    assert.equal(dd.isOpen, true, 'swiping inside dropdown must not close it');

    // Mobile URL-bar resize & outer scroll must NOT close mobile sheet
    dom.window._emit('resize', {}, false);
    dom.window._emit('scroll', { target: dom.document.createElement('div') }, true);
    assert.equal(dd.isOpen, true);

    // Trailing synthetic click on backdrop right after quick tap on trigger MUST NOT close!
    dd._backdrop.dispatchEvent({ type: 'click', target: dd._backdrop });
    assert.equal(dd.isOpen, true, 'trailing synthetic click on backdrop must not close freshly opened sheet');

    // Quick touch tap on .pane-pick-btn opens on pointerup and MUST NOT close if
    // the browser synthesizes a ghost click onto a .dropdown-item right under the finger!
    dd.close(false);
    const btn = dom.document.createElement('button');
    btn.className = 'pane-pick-btn';
    btn._select = sel;
    sel._trigger = btn;
    dom.document.body.appendChild(btn);
    dom.document._emit('pointerdown', {
      button: 0, pointerType: 'touch', pointerId: 11, clientX: 60, clientY: 420,
      target: btn, preventDefault() {}, stopPropagation() {},
    }, true);
    assert.equal(dd.isOpen, false, 'touch tap defers opening until pointerup');
    dom.window._emit('pointerup', {
      type: 'pointerup', button: 0, pointerType: 'touch', pointerId: 11, clientX: 60, clientY: 420,
      target: btn, preventDefault() {}, stopPropagation() {},
    }, true);
    assert.equal(dd.isOpen, true, 'touch pointerup opens window selector modal');
    // Browser fires trailing synthetic click onto an item under the finger:
    let ghostStopped = false;
    dd._list.dispatchEvent({
      type: 'click', target: dd._items[0],
      preventDefault() { ghostStopped = true; }, stopPropagation() {},
    });
    assert.equal(ghostStopped, true, 'ghost click on item right after touch open must be ignored');
    assert.equal(dd.isOpen, true, 'quick tap must leave narrow-phone window selector open');

    // Real subsequent tap (pointerdown inside sheet -> click on item) commits AND dismisses!
    let sheetChanged = false;
    sel.addEventListener('change', () => { sheetChanged = true; });
    dd._swipedInside = false;
    dd._el.dispatchEvent({ type: 'pointerdown', pointerId: 12, clientX: 60, clientY: 460, target: dd._items[1] });
    dom.window._emit('pointerup', { type: 'pointerup', pointerId: 12, clientX: 60, clientY: 460 }, true);
    dd._list.dispatchEvent({ type: 'click', target: dd._items[1] });
    assert.equal(sheetChanged, true, 'tapping window option commits selection');
    assert.equal(sel.selectedIndex, 2);
    assert.equal(dd.isOpen, false, 'narrow-phone window selector dismisses after selecting a window');

    // Reopen to test backdrop swipe vs tap dismissal
    dd.open(sel);
    // Swiping on backdrop does NOT close; clean tap on backdrop (after 250ms open guard) DOES close
    dd._openedAt = 0;
    dd._backdrop.dispatchEvent({ type: 'pointerdown', pointerId: 2, clientX: 20, clientY: 20, target: dd._backdrop });
    dom.window._emit('pointermove', { pointerId: 2, clientX: 20, clientY: 60 }, true);
    dom.window._emit('pointerup', { type: 'pointerup', pointerId: 2, clientX: 20, clientY: 60 }, true);
    assert.equal(dd.isOpen, true, 'swipe on backdrop must not dismiss');
    dd._backdrop.dispatchEvent({ type: 'pointerdown', pointerId: 3, clientX: 20, clientY: 20, target: dd._backdrop });
    dom.window._emit('pointerup', { type: 'pointerup', pointerId: 3, clientX: 21, clientY: 21 }, true);
    assert.equal(dd.isOpen, false, 'clean tap on backdrop dismisses sheet');
    assert.equal(dd._backdrop.hidden, true);

    // 2. Popover (MenuBar dropdown) also opens as mobile bottom sheet and resists swipes & resizes
    const pop = new Popover();
    const anchor = dom.document.createElement('button');
    anchor.textContent = 'View';
    const content = dom.document.createElement('div');
    content.setAttribute('aria-label', 'View');
    const host = dom.document.createElement('div');
    host.appendChild(content);
    pop.open(anchor, content, 'menubar-test-view');
    assert.equal(pop.isOpen, true);
    assert.equal(pop._el.classList.contains('is-sheet'), true);
    assert.equal(pop._backdrop.hidden, false);
    assert.equal(pop._chrome.hidden, false);

    // Swipe inside popover suppresses click and stays open
    pop._el.dispatchEvent({ type: 'pointerdown', pointerId: 4, clientX: 40, clientY: 120, target: content });
    dom.window._emit('pointermove', { pointerId: 4, clientX: 40, clientY: 170 }, true);
    dom.window._emit('pointerup', { type: 'pointerup', pointerId: 4, clientX: 40, clientY: 170 }, true);
    let popPrevented = false;
    pop._el.dispatchEvent({ type: 'click', target: content, preventDefault() { popPrevented = true; }, stopPropagation() {} });
    assert.equal(popPrevented, true, 'swipe inside popover must suppress click');
    assert.equal(pop.isOpen, true);

    // Resize & scroll do not dismiss mobile sheet popover
    dom.window._emit('resize', {}, false);
    dom.window._emit('scroll', { target: dom.document }, true);
    assert.equal(pop.isOpen, true);

    // Close button dismisses cleanly
    pop._closeBtn.dispatchEvent({ type: 'click', target: pop._closeBtn });
    assert.equal(pop.isOpen, false);
    assert.equal(pop._backdrop.hidden, true);

    // 3. Wide touch screen (e.g. Galaxy Fold / iPad >= 768px, pointer: coarse) MUST use standard anchored popup, NOT mobile sheet!
    dom.window.innerWidth = 900;
    dom.window.matchMedia = (q) => ({ matches: q.includes('coarse') });
    dd.open(sel);
    assert.equal(dd.isOpen, true);
    assert.equal(dd._el.classList.contains('is-sheet'), false, 'wide touch device must not use phone sheet');
    assert.equal(dd._backdrop.hidden, true);
    dd.close(false);

    content.querySelector = () => null;
    pop._body.querySelector = () => null;
    pop.open(anchor, content, 'menubar-test-view');
    assert.equal(pop.isOpen, true);
    assert.equal(pop._el.classList.contains('is-sheet'), false, 'wide touch popover must not use phone sheet');
    assert.equal(pop._backdrop.hidden, true);
    pop.close();
  });
});

test('desktop Dropdown stays open when an unrelated sibling pane scrolls (e.g. Console logging Anker window registration), and closes only when an ancestor scrolls', async () => {
  const { Dropdown } = await import('../../js/dropdown.js');
  withDom((dom) => {
    const tile = dom.document.createElement('div');
    const sel = makePicker(dom, [['Tools', [['console', 'Console']]]]);
    tile.appendChild(sel);
    dom.document.body.appendChild(tile);

    const siblingConsole = dom.document.createElement('div');
    dom.document.body.appendChild(siblingConsole);

    const dd = new Dropdown();
    assert.equal(dd.open(sel), true);
    assert.equal(dd.isOpen, true);
    assert.equal(dd._sheetMode, false);

    // Unrelated sibling scroll (e.g. Console auto-scrolling on Anker window register/unregister)
    dom.window._emit('scroll', { target: siblingConsole }, true);
    assert.equal(dd.isOpen, true, 'Unrelated sibling pane scroll must NOT close open Dropdown');

    // Ancestor scroll (e.g. scrolling a container holding the trigger) DOES close it
    dom.window._emit('scroll', { target: tile }, true);
    assert.equal(dd.isOpen, false, 'Scrolling an ancestor of the Dropdown trigger closes it');
  });
});
