import test from 'node:test';
import assert from 'node:assert/strict';

function installMockDom(narrow) {
  let isNarrow = narrow;
  const mqListeners = new Set();

  class MockClassList {
    constructor(el) { this._el = el; this._set = new Set(); }
    add(...a) { for (const x of a) if (x) this._set.add(x); this._el.className = [...this._set].join(' '); }
    remove(...a) { for (const x of a) this._set.delete(x); this._el.className = [...this._set].join(' '); }
    toggle(x, f) { (f === undefined ? !this._set.has(x) : f) ? this._set.add(x) : this._set.delete(x); this._el.className = [...this._set].join(' '); }
    contains(x) { return this._set.has(x); }
  }

  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.id = '';
      this.className = '';
      this.classList = new MockClassList(this);
      this.children = [];
      this.parentNode = null;
      this.hidden = false;
      this.style = {};
      this.attributes = {};
      this._listeners = new Map();
      this._text = '';
      this._html = '';
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('modal-header')) {
        const modal = new MockEl('div'); modal.classList.add('modal');
        const grab = new MockEl('div'); grab.classList.add('sheet-grab');
        const hdr = new MockEl('div'); hdr.classList.add('modal-header');
        const title = new MockEl('span'); title.classList.add('dlg-title');
        const closeBtn = new MockEl('button'); closeBtn.classList.add('modal-close');
        hdr.appendChild(title); hdr.appendChild(closeBtn);
        const body = new MockEl('div'); body.classList.add('modal-body');
        modal.appendChild(grab); modal.appendChild(hdr); modal.appendChild(body);
        this.appendChild(modal);
      }
    }
    get innerHTML() { return this._html; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    get isConnected() { return true; }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    appendChild(c) {
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      return c;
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
    querySelector(sel) {
      const cls = sel.startsWith('.') ? sel.slice(1) : null;
      const walk = (n) => {
        for (const c of n.children) {
          if (cls && c.classList.contains(cls)) return c;
          const f = walk(c);
          if (f) return f;
        }
        return null;
      };
      return walk(this);
    }
    addEventListener(type, fn) {
      if (!this._listeners.has(type)) this._listeners.set(type, new Set());
      this._listeners.get(type).add(fn);
    }
    removeEventListener(type, fn) { this._listeners.get(type)?.delete(fn); }
    dispatchEvent(e) {
      e.target ||= this;
      for (const fn of this._listeners.get(e.type) || []) fn(e);
    }
    focus() {}
    getClientRects() { return [{ width: 100, height: 40 }]; }
    getBoundingClientRect() { return { left: 0, top: 0, width: 400, height: 300, right: 400, bottom: 300 }; }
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
    innerWidth: narrow ? 390 : 1280,
    innerHeight: 844,
    matchMedia: (q) => ({
      get matches() { return q.includes('max-width: 767px') ? isNarrow : false; },
      addEventListener: (t, fn) => { if (t === 'change') mqListeners.add(fn); },
      removeEventListener: (t, fn) => { if (t === 'change') mqListeners.delete(fn); },
    }),
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.document = doc;
  globalThis.window = win;

  return {
    MockEl,
    setNarrow(v) {
      isNarrow = v;
      win.innerWidth = v ? 390 : 1280;
      for (const fn of mqListeners) fn({ matches: v });
    },
  };
}

test('AdaptivePanel: inline below tickbox on narrow phone, floating modal with close button on desktop/tablet', async () => {
  const env = installMockDom(true);
  const { createUiKit } = await import('../../js/controls/ui.js');

  const dialogs = [];
  const app = {
    registerDialog(d) { dialogs.push(d); return d; },
    unregisterDialog(d) { const i = dialogs.indexOf(d); if (i >= 0) dialogs.splice(i, 1); },
  };
  const ui = createUiKit(app);

  const content = document.createElement('div');
  content.classList.add('diag-content');
  let opens = 0;
  let closes = 0;
  const panel = ui.createAdaptivePanel({
    id: 'test-diag',
    title: 'USB & Meter Diagnostics',
    content,
    onOpen: () => { opens++; },
    onClose: () => { closes++; },
  });

  const inlineHost = document.createElement('div');
  panel.widgetItem('diag-inline').render(inlineHost);
  assert.equal(inlineHost.hidden, true, 'inline slot hidden before open');
  assert.equal(inlineHost.classList.contains('mi-detail'), true);

  // 1. Narrow phone: open mounts inline directly below tickbox (no floating dialog)
  panel.open();
  assert.equal(opens, 1);
  assert.equal(panel.isOpen, true);
  assert.equal(inlineHost.hidden, false, 'narrow mobile shows detail inline below tickbox');
  assert.equal(content.parentNode, inlineHost);
  assert.equal(dialogs.length, 0, 'narrow mobile does not spawn a separate floating modal');

  // 2. Breakpoint widens (phone -> tablet/desktop): moves into floating Dialog automatically
  env.setNarrow(false);
  assert.equal(inlineHost.hidden, true, 'inline slot hides when switching to wide viewport');
  assert.equal(dialogs.length, 1, 'floating modal created on wide viewport');
  assert.equal(panel.dialog.isOpen, true, 'floating modal opens on wide viewport');
  assert.equal(content.parentNode, panel.dialog.body);
  assert.equal(closes, 0, 'moving across breakpoint must not fire onClose');

  // 3. Clicking floating modal × close button closes panel and fires onClose
  const closeBtn = panel.dialog._overlay.querySelector('.modal-close');
  assert.ok(closeBtn, 'floating modal has close button');
  closeBtn.dispatchEvent({ type: 'click' });
  assert.equal(panel.dialog.isOpen, false);
  assert.equal(panel.isOpen, false);
  assert.equal(closes, 1, 'closing desktop modal syncs checked state via onClose');

  // 4. Reopening on desktop opens floating modal directly (inline stays hidden)
  panel.toggle();
  assert.equal(opens, 2);
  assert.equal(panel.dialog.isOpen, true);
  assert.equal(inlineHost.hidden, true);

  // 5. Destroy cleans up dialog & overlay
  panel.destroy();
  assert.equal(dialogs.length, 0);
});
