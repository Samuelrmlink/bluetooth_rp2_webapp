// Self-contained pointer-event drag splitter with touch-action: none,
// setPointerCapture, pointercancel cleanup, and double-tap / double-click reset.

export function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(v, hi));
}

export function makeSplitter(handle, {
  axis = 'y',
  shouldStart,
  onStart,
  onDrag,
  onEnd,
  onReset,
} = {}) {
  let activeId = null;
  let startX = 0;
  let startY = 0;
  let moved = false;
  let lastTapAt = 0;
  let lastTapX = 0;
  let lastTapY = 0;
  const ac = new AbortController();
  const opts = { signal: ac.signal };

  handle.addEventListener('pointerdown', (e) => {
    if (!e.isPrimary || (e.pointerType === 'mouse' && e.button !== 0) || e.button > 0) return;
    if (shouldStart && !shouldStart(e)) return;
    activeId = e.pointerId;
    startX = e.clientX;
    startY = e.clientY;
    moved = false;
    try {
      handle.setPointerCapture?.(e.pointerId);
    } catch { /* capture is optional for synthetic events */ }
    handle.classList?.add('dragging');
    if (typeof document !== 'undefined' && document.body?.style) {
      document.body.style.userSelect = 'none';
    }
    onStart?.();
    e.preventDefault();
  }, opts);

  if (typeof window !== 'undefined') {
    window.addEventListener('pointermove', (e) => {
      if (e.pointerId !== activeId) return;
      const dx = e.clientX - startX;
      const dy = e.clientY - startY;
      if (Math.abs(dx) > 4 || Math.abs(dy) > 4) moved = true;
      onDrag?.(axis === 'x' ? dx : dy, { dx, dy });
      e.preventDefault();
    }, opts);

    const end = (e) => {
      if (e.pointerId !== activeId) return;
      activeId = null;
      try { handle.releasePointerCapture?.(e.pointerId); } catch { /* not captured */ }
      handle.classList?.remove('dragging');
      if (typeof document !== 'undefined' && document.body?.style) {
        document.body.style.userSelect = '';
      }
      onEnd?.();
      if (!moved && e.type === 'pointerup' && e.pointerType !== 'mouse' && typeof onReset === 'function') {
        const now = Date.now();
        if (now - lastTapAt <= 320 && Math.hypot(e.clientX - lastTapX, e.clientY - lastTapY) < 28) {
          lastTapAt = 0;
          onReset();
        } else {
          lastTapAt = now;
          lastTapX = e.clientX;
          lastTapY = e.clientY;
        }
      }
    };
    window.addEventListener('pointerup', end, opts);
    window.addEventListener('pointercancel', end, opts);
  }

  if (typeof onReset === 'function') {
    handle.addEventListener('dblclick', (e) => {
      e.preventDefault();
      onReset();
    }, opts);
  }

  if (handle.style) {
    handle.style.cursor = axis === 'x' ? 'col-resize' : 'row-resize';
    handle.style.touchAction = 'none';
  }

  return {
    destroy() {
      if (activeId !== null) {
        activeId = null;
        if (typeof document !== 'undefined' && document.body?.style) {
          document.body.style.userSelect = '';
        }
      }
      ac.abort();
    },
  };
}
