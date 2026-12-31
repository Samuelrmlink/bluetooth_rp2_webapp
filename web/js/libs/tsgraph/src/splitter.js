// Pointer-event drag splitter with touch-action: none, pointer capture, and dblclick / double-tap reset.
export const clamp = (v, lo, hi) => Math.max(lo, Math.min(v, hi));

export function makeSplitter(handle, { axis = 'y', shouldStart, onStart, onDrag, onEnd, onReset } = {}) {
  let id = null, sx = 0, sy = 0, moved = false, tapAt = 0, tapX = 0, tapY = 0;
  const ac = new AbortController(), opt = { signal: ac.signal };
  const setSel = (v) => { if (typeof document !== 'undefined' && document.body?.style) document.body.style.userSelect = v; };

  handle.addEventListener('pointerdown', (e) => {
    if (!e.isPrimary || (e.pointerType === 'mouse' && e.button !== 0) || e.button > 0 || (shouldStart && !shouldStart(e))) return;
    id = e.pointerId; sx = e.clientX; sy = e.clientY; moved = false;
    try { handle.setPointerCapture?.(e.pointerId); } catch {}
    handle.classList?.add('dragging'); setSel('none'); onStart?.(); e.preventDefault();
  }, opt);

  if (typeof window !== 'undefined') {
    window.addEventListener('pointermove', (e) => {
      if (e.pointerId !== id) return;
      const dx = e.clientX - sx, dy = e.clientY - sy;
      if (Math.abs(dx) > 4 || Math.abs(dy) > 4) moved = true;
      onDrag?.(axis === 'x' ? dx : dy, { dx, dy }); e.preventDefault();
    }, opt);
    const end = (e) => {
      if (e.pointerId !== id) return;
      id = null;
      try { handle.releasePointerCapture?.(e.pointerId); } catch {}
      handle.classList?.remove('dragging'); setSel(''); onEnd?.();
      if (!moved && e.type === 'pointerup' && e.pointerType !== 'mouse' && onReset) {
        const now = Date.now();
        if (now - tapAt <= 320 && Math.hypot(e.clientX - tapX, e.clientY - tapY) < 28) { tapAt = 0; onReset(); }
        else { tapAt = now; tapX = e.clientX; tapY = e.clientY; }
      }
    };
    window.addEventListener('pointerup', end, opt);
    window.addEventListener('pointercancel', end, opt);
  }
  if (onReset) handle.addEventListener('dblclick', (e) => { e.preventDefault(); onReset(); }, opt);
  if (handle.style) { handle.style.cursor = axis === 'x' ? 'col-resize' : 'row-resize'; handle.style.touchAction = 'none'; }
  return { destroy() { if (id !== null) { id = null; setSel(''); } ac.abort(); } };
}
