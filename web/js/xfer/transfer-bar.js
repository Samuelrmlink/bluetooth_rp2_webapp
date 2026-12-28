/* Non-blocking floating background transfer status bar.
 * Displays active paced file downloads/exports with progress bar, KB/s,
 * transport badge (WS vs HTTP Range), live Speed selector (Auto / Gentle /
 * Balanced / Fast), Pause/Resume, and Cancel using existing shell CSS tokens. */

import { PACE_MODES } from './pacer.js';

const STYLE_ID = 'btgw-transfer-bar-style';
const BAR_ID = 'btgw-transfer-bar';

const CSS = `
#${BAR_ID} {
  position: fixed;
  right: 12px;
  bottom: 12px;
  z-index: 950;
  display: flex;
  flex-direction: column;
  gap: 6px;
  max-width: min(460px, calc(100vw - 24px));
  pointer-events: none;
}
#${BAR_ID}[hidden] { display: none; }
#${BAR_ID} .tb-row {
  pointer-events: auto;
  background: var(--bg, #111113);
  color: var(--fg, #d8dbe0);
  border: 1px solid var(--border, #2a2d33);
  border-radius: 6px;
  padding: 7px 10px;
  box-shadow: 0 6px 20px rgba(0, 0, 0, 0.45);
  display: flex;
  flex-direction: column;
  gap: 5px;
  font-size: 12px;
}
#${BAR_ID} .tb-top {
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
}
#${BAR_ID} .tb-name {
  font-weight: 600;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
  flex: 1 1 auto;
}
#${BAR_ID} .tb-via {
  font-size: 11px;
  padding: 1px 6px;
  border-radius: 3px;
  border: 1px solid var(--border, #2a2d33);
  color: var(--dim, #8a8f98);
  white-space: nowrap;
}
#${BAR_ID} .tb-track {
  height: 4px;
  border-radius: 2px;
  background: var(--border, #2a2d33);
  overflow: hidden;
}
#${BAR_ID} .tb-fill {
  height: 100%;
  width: 0%;
  background: var(--green, #4fd07f);
  transition: width 120ms linear;
}
#${BAR_ID} .tb-row.is-paused .tb-fill { background: var(--orange, #e6a83d); }
#${BAR_ID} .tb-row.is-err .tb-fill { background: var(--red, #e05c52); }
#${BAR_ID} .tb-bot {
  display: flex;
  align-items: center;
  gap: 6px;
  flex-wrap: wrap;
}
#${BAR_ID} .tb-meta {
  color: var(--dim, #8a8f98);
  flex: 1 1 auto;
  min-width: 110px;
  font-variant-numeric: tabular-nums;
}
#${BAR_ID} .tb-speed {
  font-size: 11px;
  padding: 1px 4px;
  border-radius: 4px;
  border: 1px solid var(--border, #2a2d33);
  background: var(--bg, #111113);
  color: var(--fg, #d8dbe0);
}
#${BAR_ID} .pane-btn {
  font-size: 11px;
  padding: 2px 7px;
}
`;

function fmtBytes(n) {
  const v = Number(n) || 0;
  if (v < 1024) return `${v} B`;
  if (v < 1024 * 1024) return `${(v / 1024).toFixed(1)} KB`;
  return `${(v / (1024 * 1024)).toFixed(2)} MB`;
}

function fmtRate(bps) {
  const v = Number(bps) || 0;
  if (v <= 0) return '0 KB/s';
  if (v < 1024) return `${Math.round(v)} B/s`;
  if (v < 1024 * 1024) return `${(v / 1024).toFixed(1)} KB/s`;
  return `${(v / (1024 * 1024)).toFixed(2)} MB/s`;
}

function ensureStyle() {
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = CSS;
  document.head?.appendChild(st);
}

let seq = 1;

export class TransferBar {
  constructor(parent = null) {
    this._rows = new Map();
    if (typeof document === 'undefined') {
      this.el = null;
      return;
    }
    ensureStyle();
    this.el = document.getElementById(BAR_ID);
    if (!this.el) {
      this.el = document.createElement('div');
      this.el.id = BAR_ID;
      this.el.hidden = true;
      this.el.setAttribute('aria-live', 'polite');
      (parent || document.body).appendChild(this.el);
    }
  }

  _syncVisible() {
    if (!this.el) return;
    this.el.hidden = this._rows.size === 0;
  }

  track({
    id = `xfer-${seq++}`,
    filename = 'file',
    via = 'WS',
    pacer = null,
    abortController = null,
    onCancel = null,
  } = {}) {
    if (!this.el) {
      return {
        id,
        update() {},
        done() {},
        fail() {},
        aborted() {},
        remove() {},
      };
    }

    const row = document.createElement('div');
    row.className = 'tb-row';
    row.dataset.xferId = id;

    const top = document.createElement('div');
    top.className = 'tb-top';
    const nameEl = document.createElement('span');
    nameEl.className = 'tb-name';
    nameEl.textContent = filename;
    nameEl.title = filename;
    const viaEl = document.createElement('span');
    viaEl.className = 'tb-via';
    viaEl.textContent = via;
    top.append(nameEl, viaEl);

    const trackEl = document.createElement('div');
    trackEl.className = 'tb-track';
    const fillEl = document.createElement('div');
    fillEl.className = 'tb-fill';
    trackEl.appendChild(fillEl);

    const bot = document.createElement('div');
    bot.className = 'tb-bot';
    const metaEl = document.createElement('span');
    metaEl.className = 'tb-meta';
    metaEl.textContent = 'Starting…';

    const speedSel = document.createElement('select');
    speedSel.className = 'tb-speed';
    speedSel.setAttribute('aria-label', 'Transfer speed');
    for (const m of Object.values(PACE_MODES)) {
      const opt = document.createElement('option');
      opt.value = m.id;
      opt.textContent = m.label;
      if ((pacer?.mode || 'auto') === m.id) opt.selected = true;
      speedSel.appendChild(opt);
    }
    speedSel.addEventListener('change', () => {
      pacer?.setMode?.(speedSel.value);
    });

    const pauseBtn = document.createElement('button');
    pauseBtn.type = 'button';
    pauseBtn.className = 'pane-btn';
    pauseBtn.textContent = 'Pause';
    pauseBtn.addEventListener('click', () => {
      if (!pacer) return;
      if (pacer.paused) {
        pacer.resume();
        pauseBtn.textContent = 'Pause';
        row.classList.remove('is-paused');
      } else {
        pacer.pause();
        pauseBtn.textContent = 'Resume';
        row.classList.add('is-paused');
        metaEl.textContent = 'Paused';
      }
    });

    const cancelBtn = document.createElement('button');
    cancelBtn.type = 'button';
    cancelBtn.className = 'pane-btn';
    cancelBtn.textContent = 'Cancel';

    let finished = false;
    let dismissTimer = null;

    const remove = () => {
      if (dismissTimer != null) {
        clearTimeout(dismissTimer);
        dismissTimer = null;
      }
      row.remove();
      this._rows.delete(id);
      this._syncVisible();
    };

    cancelBtn.addEventListener('click', () => {
      if (finished) {
        remove();
        return;
      }
      pacer?.resume?.();
      abortController?.abort?.();
      onCancel?.();
    });

    bot.append(metaEl, speedSel, pauseBtn, cancelBtn);
    row.append(top, trackEl, bot);
    this.el.appendChild(row);
    this._rows.set(id, row);
    this._syncVisible();

    const finishState = (text, { isErr = false, autoDismissMs = 4500 } = {}) => {
      finished = true;
      row.classList.remove('is-paused');
      row.classList.toggle('is-err', isErr);
      speedSel.hidden = true;
      pauseBtn.hidden = true;
      cancelBtn.textContent = 'Dismiss';
      metaEl.textContent = text;
      if (!isErr) fillEl.style.width = '100%';
      if (autoDismissMs > 0) {
        dismissTimer = setTimeout(remove, autoDismissMs);
        dismissTimer.unref?.();
      }
    };

    return {
      id,
      update({ got = 0, total = 0, bps = 0, via: curVia, paused = false } = {}) {
        if (finished) return;
        if (curVia) viaEl.textContent = curVia;
        row.classList.toggle('is-paused', !!paused);
        pauseBtn.textContent = paused ? 'Resume' : 'Pause';
        if (total > 0) {
          const pct = Math.min(100, Math.max(0, Math.round((got / total) * 100)));
          fillEl.style.width = `${pct}%`;
          metaEl.textContent = paused
            ? `Paused · ${fmtBytes(got)} / ${fmtBytes(total)}`
            : `${fmtBytes(got)} / ${fmtBytes(total)} · ${fmtRate(bps)}`;
        } else {
          fillEl.style.width = got > 0 ? '35%' : '5%';
          metaEl.textContent = paused
            ? `Paused · ${fmtBytes(got)}`
            : `${fmtBytes(got)} · ${fmtRate(bps)}`;
        }
      },
      done(summary) {
        finishState(summary || 'Done', { isErr: false, autoDismissMs: 4000 });
      },
      fail(err) {
        finishState(`Failed: ${err || 'error'}`, { isErr: true, autoDismissMs: 8000 });
      },
      aborted() {
        finishState('Cancelled', { isErr: false, autoDismissMs: 2500 });
      },
      remove,
    };
  }
}

let singleton = null;

export function getTransferBar() {
  if (!singleton) singleton = new TransferBar();
  return singleton;
}
