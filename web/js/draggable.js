// Drag-by-header for the floating Settings panel and the Live Values panel —
// mirrors ImGui, where every window/popup is draggable by its title bar. Pure
// position tracking, no dependency on the panel's starting layout (flex-
// centered modal or already-fixed floating panel): the first press pins it to
// `position: fixed` at its current on-screen spot, then every subsequent drag
// just moves left/top from there.
//
// Pointer events rather than mouse events, for the same reasons spelled out in
// splitter.js: one path for mouse/touch/pen, `touch-action: none` so the
// browser doesn't claim the gesture for scrolling, setPointerCapture so the
// drag survives the pointer leaving the header, and `pointercancel` so an
// interrupted gesture doesn't leave the panel stuck to the cursor.
// `enabled()` lets this share a handle with sheet.js: the Settings panel is a
// free-floating window on a desktop and a bottom sheet on a phone, and both
// behaviours stay bound for the life of the page, each bailing at pointerdown
// when the viewport isn't theirs. Rebinding on a media-query change instead
// would risk orphaning a drag mid-gesture.
const SWIPE_PX = 8;

export function makeDraggable(panel, handle, { enabled } = {}) {
  let activeId = null;
  let pending = null; // deferred touch drag starting on a <select>
  let startX = 0;
  let startY = 0;
  let startLeft = 0;
  let startTop = 0;

  const beginDrag = (pointerId, cx, cy) => {
    const rect = panel.getBoundingClientRect();
    panel.style.position = 'fixed';
    panel.style.left = `${rect.left}px`;
    panel.style.top = `${rect.top}px`;
    panel.style.right = 'auto';
    panel.style.bottom = 'auto';
    panel.style.margin = '0';
    startLeft = rect.left;
    startTop = rect.top;
    startX = cx;
    startY = cy;
    activeId = pointerId;
    try {
      handle.setPointerCapture?.(pointerId);
    } catch { /* see splitter.js: capture is an optimization, not a requirement */ }
    // Matches splitter.js: without it, dragging selects the header text and
    // the browser's drag-select fights the move.
    document.body.style.userSelect = 'none';
  };

  handle.addEventListener('pointerdown', (e) => {
    if (!e.isPrimary || (e.pointerType === 'mouse' && e.button !== 0) || e.button > 0) return;
    if (enabled && !enabled()) return;
    const hit = typeof e.target?.closest === 'function' ? e.target : e.target?.parentElement;
    if (hit?.closest?.('button, a, input, textarea, label')) return;
    if (hit?.closest?.('select')) {
      // Mouse clicks open native <select> on mousedown; touch/pen taps open on
      // touchend/click, so defer drag until movement crosses SWIPE_PX.
      if (e.pointerType === 'mouse') return;
      pending = { id: e.pointerId, startX: e.clientX, startY: e.clientY };
      return;
    }
    beginDrag(e.pointerId, e.clientX, e.clientY);
    e.preventDefault();
  });

  // window, not the handle — same reasoning as splitter.js: capture retargets
  // here anyway, and this is what keeps the drag alive if capture failed.
  window.addEventListener('pointermove', (e) => {
    if (pending && e.pointerId === pending.id) {
      if (Math.hypot(e.clientX - pending.startX, e.clientY - pending.startY) < SWIPE_PX) return;
      const p = pending;
      pending = null;
      beginDrag(p.id, p.startX, p.startY);
    }
    if (e.pointerId !== activeId) return;
    const rect = panel.getBoundingClientRect();
    const vw = window.visualViewport?.width ?? window.innerWidth;
    const vh = window.visualViewport?.height ?? window.innerHeight;
    // Keep at least a sliver of the header on-screen so a dragged panel
    // can never end up somewhere it can't be grabbed back from.
    const minVisible = 40;
    const left = clamp(startLeft + (e.clientX - startX), minVisible - rect.width, vw - minVisible);
    const top = clamp(startTop + (e.clientY - startY), 0, vh - minVisible);
    panel.style.left = `${left}px`;
    panel.style.top = `${top}px`;
    e.preventDefault();
  });

  const end = (e) => {
    if (pending && e.pointerId === pending.id) pending = null;
    if (e.pointerId !== activeId) return;
    activeId = null;
    try { handle.releasePointerCapture?.(e.pointerId); } catch { /* not captured */ }
    document.body.style.userSelect = '';
  };
  window.addEventListener('pointerup', end);
  window.addEventListener('pointercancel', end);

  handle.style.cursor = 'move';
  // Required on touch browsers (especially Chromium Android): without
  // touch-action: none on the drag handle itself, the compositor claims the
  // gesture for scrolling after ~30-50px and aborts the drag with pointercancel.
  // Taps on interactive children (<select>, <button>) are unaffected because
  // touch-action only governs pan/zoom and pointerdown bails early above.
  handle.style.touchAction = 'none';
}

function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(v, hi));
}
