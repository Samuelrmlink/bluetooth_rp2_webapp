// A window whose feature has not loaded yet (js/features.js). It holds the
// window's place -- a tile, a tab, a picker entry -- from the first frame,
// shows the feature's progress, and is replaced by the real window when the
// code arrives (App._fillWindow). Until then it remembers what the app told
// it (shown, keys) so the real window starts in the same state.

export class LazyWindow {
  constructor(el, def) {
    this.lazy = true;
    this.el = el;
    this.def = def;
    this.shown = false;
    this.keys = null;
    el.innerHTML = `<div class="lazy-pane dim" role="status">
      <div class="lazy-title"></div>
      <div class="lazy-bar"><div class="lazy-fill"></div></div>
    </div>`;
    this._title = el.querySelector('.lazy-title');
    this._fill = el.querySelector('.lazy-fill');
    this.progress({ state: 'waiting' });
  }

  // s: a Features status entry.
  progress(s) {
    const name = this.def.title;
    let text = `${name}: waiting for the page to finish loading`;
    let frac = 0;
    if (s?.state === 'loading') {
      frac = s.total ? Math.min(1, s.got / s.total) : 0;
      text = `Loading ${name}…${s.total ? ` ${Math.round(frac * 100)}%` : ''}`;
    } else if (s?.state === 'failed') {
      text = `${name} could not be loaded: ${s.error || 'unknown error'}`;
      this.el.querySelector('.lazy-pane')?.classList.add('err');
    } else if (s?.state === 'ready') {
      frac = 1;
      text = `Starting ${name}…`;
    }
    this._title.textContent = text;
    this._fill.style.width = `${Math.round(frac * 100)}%`;
  }

  onShow() { this.shown = true; }
  onHide() { this.shown = false; }
  attachKeys(keys) { this.keys = keys; }
}
