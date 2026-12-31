import test from 'node:test';
import assert from 'node:assert/strict';

import {
  isNumericField,
  isStringTextField,
  isRangeField,
  isFieldEditing,
  enterFieldEdit,
  exitFieldEdit,
  handleFieldKey,
} from '../../js/nav.js';
import { MenuBar } from '../../js/controls/menubar.js';

function makeInput(type, { value = '', min = '', max = '', step = '1', attrs = {} } = {}) {
  const map = new Map(Object.entries(attrs));
  const events = [];
  return {
    tagName: 'INPUT',
    type,
    value: String(value),
    min: String(min),
    max: String(max),
    step: String(step),
    events,
    getAttribute(k) { return map.has(k) ? map.get(k) : null; },
    setAttribute(k, v) { map.set(k, String(v)); },
    removeAttribute(k) { map.delete(k); },
    hasAttribute(k) { return map.has(k); },
    dispatchEvent(ev) { events.push(ev.type); return true; },
  };
}

function keyEv(key, code = '', extra = {}) {
  return {
    key,
    code: code || (key === ' ' ? 'Space' : key.length === 1 && /[a-z]/i.test(key) ? `Key${key.toUpperCase()}` : key),
    altKey: false,
    ctrlKey: false,
    metaKey: false,
    shiftKey: false,
    defaultPrevented: false,
    preventDefault() { this.defaultPrevented = true; },
    ...extra,
  };
}

test('string textbox: browse mode blocks typing & lets hjkl/arrows navigate; Space enters, Esc exits keeping focus', () => {
  const el = makeInput('text', { value: 'hello' });
  assert.equal(isStringTextField(el), true);
  assert.equal(isNumericField(el), false);
  assert.equal(isFieldEditing(el), false);

  // Browse mode: hjkl and arrows return false so nav.js moves focus across the page.
  for (const [k, c] of [['h', 'KeyH'], ['j', 'KeyJ'], ['k', 'KeyK'], ['l', 'KeyL'], ['ArrowDown', 'ArrowDown'], ['ArrowUp', 'ArrowUp']]) {
    assert.equal(handleFieldKey(keyEv(k, c), el), false, `browse ${k} passes through to navigation`);
  }

  // Browse mode: plain characters / Backspace are suppressed so stray typing never edits the field.
  assert.equal(handleFieldKey(keyEv('a', 'KeyA'), el), 'suppress');
  assert.equal(handleFieldKey(keyEv('5', 'Digit5'), el), 'suppress');
  assert.equal(handleFieldKey(keyEv('Backspace', 'Backspace'), el), 'suppress');
  assert.equal(isFieldEditing(el), false);

  // Space enters Edit Mode (consumed so no literal space is inserted).
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), 'consumed');
  assert.equal(isFieldEditing(el), true);

  // Edit mode: normal typing (including h/j/k/l, letters, Space) passes through to the browser.
  assert.equal(handleFieldKey(keyEv('j', 'KeyJ'), el), false);
  assert.equal(handleFieldKey(keyEv('a', 'KeyA'), el), false);
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), false);

  // Escape exits Edit Mode cleanly while keeping field ready for navigation.
  assert.equal(handleFieldKey(keyEv('Escape', 'Escape'), el), 'consumed');
  assert.equal(isFieldEditing(el), false);
  assert.equal(handleFieldKey(keyEv('j', 'KeyJ'), el), false);
});

test('numerical field: browse lets hjkl/arrows navigate, digits clear & start multi-digit entry, Space enters adjust mode', () => {
  const el = makeInput('number', { value: '100', min: '0', max: '500', step: '5' });
  assert.equal(isNumericField(el), true);
  assert.equal(isFieldEditing(el), false);

  // Browse mode: hjkl and arrows navigate page without stepping value.
  for (const [k, c] of [['h', 'KeyH'], ['j', 'KeyJ'], ['k', 'KeyK'], ['l', 'KeyL'], ['ArrowUp', 'ArrowUp'], ['ArrowDown', 'ArrowDown']]) {
    assert.equal(handleFieldKey(keyEv(k, c), el), false, `browse ${k} does not step numeric field`);
  }
  assert.equal(el.value, '100');

  // Browse mode: non-numeric letters are suppressed.
  assert.equal(handleFieldKey(keyEv('a', 'KeyA'), el), 'suppress');
  assert.equal(handleFieldKey(keyEv('x', 'KeyX'), el), 'suppress');
  assert.equal(el.value, '100');

  // Browse mode: pressing a digit clears existing value and enters multi-digit typing mode!
  assert.equal(handleFieldKey(keyEv('4', 'Digit4'), el), 'consumed');
  assert.equal(el.value, '4');
  assert.equal(el.getAttribute('data-nav-editing'), 'typing');

  // Subsequent digits pass through natively to allow multi-digit entry (e.g. 42.5), while letters stay blocked!
  assert.equal(handleFieldKey(keyEv('2', 'Digit2'), el), false);
  assert.equal(handleFieldKey(keyEv('.', 'Period'), el), false);
  assert.equal(handleFieldKey(keyEv('5', 'Digit5'), el), false);
  assert.equal(handleFieldKey(keyEv('Backspace', 'Backspace'), el), false);
  assert.equal(handleFieldKey(keyEv('a', 'KeyA'), el), 'suppress');
  assert.equal(handleFieldKey(keyEv('j', 'KeyJ'), el), 'suppress');

  // Space commits and exits back to Browse Mode.
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), 'consumed');
  assert.equal(isFieldEditing(el), false);
  assert.ok(el.events.includes('change'));

  // Space enters Adjust Mode: k/ArrowUp increments, j/ArrowDown decrements.
  el.value = '50';
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), 'consumed');
  assert.equal(el.getAttribute('data-nav-editing'), 'adjust');
  assert.equal(handleFieldKey(keyEv('k', 'KeyK'), el), 'consumed');
  assert.equal(el.value, '55');
  assert.equal(handleFieldKey(keyEv('j', 'KeyJ'), el), 'consumed');
  assert.equal(el.value, '50');
  assert.equal(handleFieldKey(keyEv('ArrowUp', 'ArrowUp'), el), 'consumed');
  assert.equal(el.value, '55');

  // Pressing a digit inside Adjust Mode clears the value and switches to multi-digit Typing Mode!
  assert.equal(handleFieldKey(keyEv('9', 'Digit9'), el), 'consumed');
  assert.equal(el.value, '9');
  assert.equal(el.getAttribute('data-nav-editing'), 'typing');
  assert.equal(handleFieldKey(keyEv('0', 'Digit0'), el), false);

  // Escape exits back to Browse Mode.
  assert.equal(handleFieldKey(keyEv('Escape', 'Escape'), el), 'consumed');
  assert.equal(isFieldEditing(el), false);
});

test('range slider: browse lets hjkl/arrows navigate, Space enters adjust mode, Space/Esc exits', () => {
  const el = makeInput('range', { value: '10', min: '0', max: '100', step: '5' });
  assert.equal(isRangeField(el), true);

  // Browse mode: directions pass through to page navigation without changing slider value.
  assert.equal(handleFieldKey(keyEv('l', 'KeyL'), el), false);
  assert.equal(handleFieldKey(keyEv('j', 'KeyJ'), el), false);
  assert.equal(el.value, '10');

  // Space enters adjust mode; k/l/ArrowRight step up, j/h/ArrowLeft step down.
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), 'consumed');
  assert.equal(isFieldEditing(el), true);
  assert.equal(handleFieldKey(keyEv('k', 'KeyK'), el), 'consumed');
  assert.equal(el.value, '15');
  assert.equal(handleFieldKey(keyEv('h', 'KeyH'), el), 'consumed');
  assert.equal(el.value, '10');

  // Space exits adjust mode keeping slider selected.
  assert.equal(handleFieldKey(keyEv(' ', 'Space'), el), 'consumed');
  assert.equal(isFieldEditing(el), false);

  // Enter again and exit with Esc.
  enterFieldEdit(el, 'adjust');
  assert.equal(handleFieldKey(keyEv('Escape', 'Escape'), el), 'consumed');
  assert.equal(isFieldEditing(el), false);
  exitFieldEdit(el);
});

test('MenuBar _onKey keeps j/k navigation across Browse-mode embedded inputs and pauses while data-nav-editing is active', () => {
  const fakeBtn = {
    tagName: 'BUTTON',
    disabled: false,
    hidden: false,
    focused: false,
    classList: { contains: () => false },
    getBoundingClientRect: () => ({ width: 80, height: 24 }),
    focus() { this.focused = true; globalThis.document.activeElement = this; },
    closest() { return null; },
  };
  const fakeInput = {
    ...makeInput('number', { value: '12' }),
    disabled: false,
    hidden: false,
    focused: false,
    getBoundingClientRect: () => ({ width: 60, height: 24 }),
    focus() { this.focused = true; globalThis.document.activeElement = this; },
    closest(sel) { return sel.includes('input') ? this : null; },
  };
  const menuEl = {
    querySelectorAll() { return [fakeInput, fakeBtn]; },
  };

  const prevDoc = globalThis.document;
  globalThis.document = { activeElement: fakeInput };
  try {
    const bar = Object.create(MenuBar.prototype);
    bar.el = { querySelectorAll: () => [] };
    bar._dynMenus = new Map();
    bar._barEls = new Map();
    bar.close = () => {};

    // In Browse Mode (no data-nav-editing): j moves focus from embedded input to next menu item!
    const moved = bar._onKey({ ...keyEv('j', 'KeyJ'), target: fakeInput }, menuEl, 'view');
    assert.equal(moved, true);
    assert.equal(globalThis.document.activeElement, fakeBtn);

    // Space on Browse-mode embedded input returns false so handleFieldKey can enter Edit Mode.
    globalThis.document.activeElement = fakeInput;
    const sp = bar._onKey({ ...keyEv(' ', 'Space'), target: fakeInput }, menuEl, 'view');
    assert.equal(sp, false);

    // In Edit Mode (data-nav-editing present): j is NOT hijacked by MenuBar!
    enterFieldEdit(fakeInput, 'adjust');
    const blocked = bar._onKey({ ...keyEv('j', 'KeyJ'), target: fakeInput }, menuEl, 'view');
    assert.equal(blocked, false);
    assert.equal(globalThis.document.activeElement, fakeInput);
  } finally {
    globalThis.document = prevDoc;
  }
});
