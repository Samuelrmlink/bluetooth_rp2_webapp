import { test } from 'node:test';
import assert from 'node:assert/strict';

class FakeTarget {
  constructor() {
    this._map = new Map();
    this.blurred = 0;
  }
  addEventListener(type, fn, opts) {
    const cap = typeof opts === 'boolean' ? opts : !!opts?.capture;
    const key = `${type}:${cap ? 'c' : 'b'}`;
    if (!this._map.has(key)) this._map.set(key, new Set());
    this._map.get(key).add(fn);
  }
  removeEventListener(type, fn, opts) {
    const cap = typeof opts === 'boolean' ? opts : !!opts?.capture;
    this._map.get(`${type}:${cap ? 'c' : 'b'}`)?.delete(fn);
  }
  emit(type, ev = {}) {
    let prevented = false;
    let stopped = false;
    const e = {
      type,
      cancelable: true,
      preventDefault() { prevented = true; },
      stopImmediatePropagation() { stopped = true; },
      ...ev,
    };
    for (const phase of ['c', 'b']) {
      for (const fn of this._map.get(`${type}:${phase}`) || []) {
        fn(e);
        if (stopped) break;
      }
      if (stopped) break;
    }
    return { prevented, stopped };
  }
  blur() { this.blurred += 1; }
}

test('guardTapOnlySelect allows pure taps and blocks swipes on or near the select', async () => {
  const prevWin = globalThis.window;
  const win = new FakeTarget();
  globalThis.window = win;
  try {
    const { guardTapOnlySelect } = await import('../../js/modals/settings.js');
    const header = new FakeTarget();
    const select = new FakeTarget();
    const dispose = guardTapOnlySelect(select, { nearEl: header, swipePx: 8, suppressMs: 450 });

    // 1. Pure touch tap (< 8px jitter) MUST NOT be prevented
    header.emit('touchstart', { touches: [{ identifier: 1, clientX: 100, clientY: 20 }], changedTouches: [{ identifier: 1, clientX: 100, clientY: 20 }] });
    win.emit('touchmove', { touches: [{ identifier: 1, clientX: 103, clientY: 22 }] });
    const tapEnd = select.emit('touchend', { changedTouches: [{ identifier: 1, clientX: 103, clientY: 22 }] });
    const tapMouse = select.emit('mousedown');
    const tapClick = select.emit('click');
    assert.equal(tapEnd.prevented, false, 'pure tap touchend allowed');
    assert.equal(tapMouse.prevented, false, 'pure tap mousedown allowed');
    assert.equal(tapClick.prevented, false, 'pure tap click allowed');

    // 2. Touch swipe (>= 8px) MUST prevent touchend, mousedown, click and blur select
    header.emit('touchstart', { touches: [{ identifier: 2, clientX: 100, clientY: 20 }], changedTouches: [{ identifier: 2, clientX: 100, clientY: 20 }] });
    win.emit('touchmove', { touches: [{ identifier: 2, clientX: 100, clientY: 50 }] });
    const swipeEnd = select.emit('touchend', { changedTouches: [{ identifier: 2, clientX: 100, clientY: 50 }] });
    const swipeMouse = select.emit('mousedown');
    const swipeClick = select.emit('click');
    assert.equal(swipeEnd.prevented, true, 'swipe touchend prevented');
    assert.equal(swipeMouse.prevented, true, 'swipe mousedown prevented');
    assert.equal(swipeClick.prevented, true, 'swipe click prevented');
    assert.ok(select.blurred >= 1, 'select blurred on swipe');

    // 3. Immediate tap right after a swipe MUST still work cleanly
    header.emit('touchstart', { touches: [{ identifier: 3, clientX: 110, clientY: 20 }], changedTouches: [{ identifier: 3, clientX: 110, clientY: 20 }] });
    const nextEnd = select.emit('touchend', { changedTouches: [{ identifier: 3, clientX: 110, clientY: 20 }] });
    const nextClick = select.emit('click');
    assert.equal(nextEnd.prevented, false, 'follow-up tap touchend allowed');
    assert.equal(nextClick.prevented, false, 'follow-up tap click allowed');

    // 4. Pointer-only swipe (e.g. touch pointer events without touch events) blocks click
    header.emit('pointerdown', { isPrimary: true, pointerType: 'touch', pointerId: 9, clientX: 50, clientY: 10 });
    win.emit('pointermove', { pointerId: 9, clientX: 80, clientY: 12 });
    win.emit('pointerup', { pointerId: 9, clientX: 80, clientY: 12 });
    const ptrClick = select.emit('click');
    assert.equal(ptrClick.prevented, true, 'pointer swipe blocks click');

    dispose();
  } finally {
    globalThis.window = prevWin;
  }
});
