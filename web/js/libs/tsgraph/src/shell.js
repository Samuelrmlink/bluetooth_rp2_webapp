// Thin configurable UI shell around LockStepChartGroup (`TimeSeriesGraphView`).
// Works identically inside BTGW (optionally plugging into app.popover) and
// standalone offline HTML pages with zero external dependencies.

import { acquireTsGraphStyle, releaseTsGraphStyle } from './styles.js';
import { LockStepChartGroup } from './chart-lite.js';
import { attachGraphKeyboard, standardGraphHints } from './keyboard.js';
import {
  formatSpanLabel,
  nearestWindowIndex,
  normalizeConfig,
  addPlotToConfig,
  removePlotFromConfig,
  addSeriesToConfig,
  removeSeriesFromConfig,
} from './config.js';

function exportSeriesCsvBlob({ xs, ysById, series = [] }) {
  const cols = series.filter((s) => ysById?.has?.(s.id));
  const esc = (v) => {
    const s = String(v ?? '');
    return /[",\r\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
  };
  const header = ['t_s', ...cols.map((s) => (s.unit ? `${s.label} (${s.unit})` : s.label))].map(esc).join(',');
  const rows = [header];
  const n = xs?.length || 0;
  for (let i = 0; i < n; i++) {
    const line = [Number.isFinite(xs[i]) ? xs[i].toFixed(6) : ''];
    for (const s of cols) {
      const v = ysById.get(s.id)?.[i];
      line.push(v !== null && v !== undefined && Number.isFinite(v) ? v.toFixed(s.decimals ?? 4) : '');
    }
    rows.push(line.join(','));
  }
  return new Blob([`${rows.join('\n')}\n`], { type: 'text/csv;charset=utf-8' });
}

function downloadCsvBlob(filename, blob) {
  if (typeof document === 'undefined' || typeof URL === 'undefined') return;
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body?.appendChild?.(a);
  a.click?.();
  a.remove?.();
  setTimeout(() => URL.revokeObjectURL?.(url), 1000);
}

const SHELL_STYLE_ID = 'tsgraph-shell-style';
let shellStyleRefs = 0;

const TSGRAPH_SHELL_CSS = `
.tsg-root {
  --tsg-bg: var(--bg, #111419);
  --tsg-panel: var(--panel, #181c23);
  --tsg-danger: var(--red, #f87171);
  --tsg-input: #1c1f24;
  display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0;
  overflow: hidden; background: var(--tsg-bg); color: var(--tsg-fg);
  font: 12px/1.4 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  position: relative;
}
@media (prefers-color-scheme: light) {
  .tsg-root[data-theme="auto"] {
    --tsg-bg: var(--bg, #f8fafc); --tsg-panel: var(--panel, #ffffff); --tsg-input: #ffffff;
    --tsg-fg: var(--fg, #0f172a); --tsg-dim: var(--dim, #64748b);
    --tsg-border: var(--border, #cbd5e1); --tsg-accent: var(--green, #16a34a);
  }
}
.tsg-bar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 5px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-bg); flex: 0 0 auto; min-height: 32px;
}
.tsg-bar-slot, .tsg-bar-secondary { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-spacer { flex: 1 1 auto; }
.tsg-btn {
  background: transparent; color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 4px; padding: 3px 8px; font: inherit; cursor: pointer; line-height: 1.3; white-space: nowrap;
}
.tsg-btn:hover { background: rgba(255,255,255,0.06); }
.tsg-btn:disabled { opacity: 0.45; cursor: default; }
.tsg-btn.on, .tsg-btn[aria-pressed="true"] {
  color: var(--tsg-accent); border-color: rgba(79,208,127,0.45); background: rgba(79,208,127,0.12);
}
.tsg-live-btn { font-weight: 600; letter-spacing: 0.04em; }
.tsg-win-lbl { color: var(--tsg-dim); font-variant-numeric: tabular-nums; font-weight: 600; min-width: 2.5em; }
.tsg-status { color: var(--tsg-dim); font-size: 11.5px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 280px; }
.tsg-more-btn { display: none; }
.tsg-root.tsg-mobile .tsg-bar { gap: 4px; padding: 4px 6px; }
.tsg-root.tsg-mobile .tsg-bar-secondary { display: none; }
.tsg-root.tsg-mobile .tsg-more-btn { display: inline-flex; align-items: center; }
.tsg-root.tsg-mobile .tsg-status { max-width: 120px; font-size: 11px; }
.tsg-mobile-drawer {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 6px 8px; border-bottom: 1px solid var(--tsg-border); background: var(--tsg-panel); flex: 0 0 auto;
}
.tsg-mobile-drawer[hidden], .tsg-popover[hidden] { display: none; }
.tsg-popover {
  position: absolute; top: 36px; left: 8px; z-index: 300;
  background: var(--tsg-panel); color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 6px; padding: 10px 12px; box-shadow: 0 10px 28px rgba(0,0,0,0.48);
  display: flex; flex-direction: column; gap: 8px;
  max-width: min(520px, calc(100% - 16px)); max-height: calc(100% - 48px); overflow: auto;
}
.tsg-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 10px; }
.tsg-row label { display: inline-flex; align-items: center; gap: 4px; cursor: pointer; }
.tsg-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.tsg-presets { display: inline-flex; flex-wrap: wrap; gap: 4px; }
.tsg-preset-btn { padding: 1px 6px; font-size: 11px; }
.tsg-lim-row { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-lim-lbl { min-width: 96px; font-weight: 600; white-space: nowrap; }
.tsg-lim-in {
  width: 74px; font: inherit; background: var(--tsg-input); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 3px; padding: 2px 6px;
}
.tsg-lim-in.is-invalid { border-color: var(--tsg-danger); background: rgba(248,113,113,0.14); }
.tsg-lim-foot { display: flex; align-items: center; gap: 8px; padding-top: 4px; border-top: 1px solid var(--tsg-border); }
.tsg-lim-err { color: var(--tsg-danger); font-size: 11px; }
`;

function acquireShellStyle() {
  shellStyleRefs++;
  if (typeof document === 'undefined' || document.getElementById(SHELL_STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = SHELL_STYLE_ID;
  st.textContent = TSGRAPH_SHELL_CSS;
  document.head.appendChild(st);
}

function releaseShellStyle() {
  shellStyleRefs = Math.max(0, shellStyleRefs - 1);
  if (shellStyleRefs === 0 && typeof document !== 'undefined') document.getElementById(SHELL_STYLE_ID)?.remove();
}

export class TimeSeriesGraphView {
  constructor(container, config = {}, dataSource = null, opts = {}) {
    if (!container) throw new Error('TimeSeriesGraphView: container element is required');
    acquireTsGraphStyle();
    acquireShellStyle();
    this.container = container;
    this.config = normalizeConfig(config);
    this.config.ui = {
      title: '', showToolbar: true, showChannels: true, showLimits: true, showLiveLock: true,
      showWindowSlider: true, showWindowPresets: true, showTiers: false, showExport: false,
      extraActions: [], mobileBreakpointPx: 640, ...(this.config.ui || {}),
    };
    this.dataSource = dataSource || null;
    this._popoverHost = opts.popoverHost || null;
    this._onViewChangeCb = opts.onViewChange || null;
    this._onLiveChangeCb = opts.onLiveChange || null;
    this._onMarkerPickCb = opts.onMarkerPick || null;
    this._onWindowChangeCb = opts.onWindowChange || null;
    this._syncingSlider = false;
    this._unsubDs = null;
    this._ro = null;
    this._ac = new AbortController();

    this._buildDom();

    this.chart = new LockStepChartGroup(this._plotArea, {
      config: this.config,
      dataSource: this.dataSource,
      inspectBarEl: this._inspectBar,
      onMarkerPick: (pick) => this._onMarkerPickCb?.(pick),
      onLiveChange: (live) => {
        this._paintLiveBtn(live);
        this._onLiveChangeCb?.(live);
      },
      onWindowChange: (span) => {
        this._syncWindowUi(span);
        this._onWindowChangeCb?.(span);
      },
      onViewChange: (view) => {
        this.dataSource?.requestViewport?.(view.fromUs, view.toUs, {
          plotPx: this.chart.lastView?.plotPx || 600,
          immediate: false,
        });
        this._onViewChangeCb?.(view);
      },
    });

    this._wireControls();
    this._wireResponsive();
    this._bindDataSource(this.dataSource);
    this._kbd = attachGraphKeyboard(this.chart, {
      scopeEl: this.container,
      plotEl: this._plotArea,
      anchorEl: this._channelsBtn || this._bar || this._plotArea,
      popoverHost: this._popoverHost || null,
      paneId: `${this.config?.id || 'tsgraph'}-chpicker`,
      canFollowLive: () => !!this.config?.ui?.showLiveLock,
      onChannelsChange: () => {
        this._rebuildChannelsPopover();
        this._rebuildLimitsPopover();
      },
      onLimitsReset: () => {
        this._rebuildLimitsPopover();
      },
      onViewAction: () => {
        this._paintLiveBtn(this.chart.live);
        this._syncWindowUi(this.chart.windowSeconds);
      },
      onActiveChange: () => {
        this._onActiveChange?.(!!this._kbd?.isActive);
      },
    });
    this._paintLiveBtn(this.chart.live);
    this._syncWindowUi(this.chart.windowSeconds);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
  }

  get keyboard() { return this._kbd; }
  listChannels() { return this.chart.listChannels(); }
  setChannelVisible(id, visible) {
    const next = this.chart.setChannelVisible(id, visible);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    return next;
  }
  toggleChannel(id) {
    const next = this.chart.toggleChannel(id);
    if (next !== null) {
      this._rebuildChannelsPopover();
      this._rebuildLimitsPopover();
    }
    return next;
  }

  attachKeys(keys) {
    this._kbd?.attachKeys(keys);
    return this;
  }

  openChannelPicker(anchor = null) {
    return this._kbd?.openChannelPicker(anchor || this._channelsBtn || this._plotArea) || null;
  }

  hints(extra = []) {
    return standardGraphHints({
      active: !!this._kbd?.isActive,
      hasChannels: (this.config?.series?.length || 0) > 0,
      canFollow: !!this.config?.ui?.showLiveLock,
      extra,
    });
  }

  _buildDom() {
    const ui = this.config.ui;
    const windows = this.config.timeline.windows;
    const defIdx = nearestWindowIndex(this.config.timeline.defaultWindowSec, windows);

    this.container.innerHTML = `
      <div class="tsg-root" data-theme="dark">
        <div class="tsg-bar"${ui.showToolbar ? '' : ' hidden'}>
          <span class="tsg-bar-slot tsg-slot-left"></span>
          <button type="button" class="tsg-btn tsg-live-btn" aria-pressed="${this.config.timeline.liveLock ? 'true' : 'false'}"${ui.showLiveLock ? '' : ' hidden'}>Live</button>
          <span class="tsg-win-lbl">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
          <button type="button" class="tsg-btn tsg-channels-btn"${ui.showChannels ? '' : ' hidden'}>Channels ▾</button>
          <button type="button" class="tsg-btn tsg-limits-btn"${ui.showLimits ? '' : ' hidden'}>Limits ▾</button>
          <span class="tsg-bar-secondary">
            <button type="button" class="tsg-btn tsg-export-btn"${ui.showExport ? '' : ' hidden'}>Export CSV</button>
            <span class="tsg-extra-actions"></span>
          </span>
          <button type="button" class="tsg-btn tsg-more-btn" aria-expanded="false">More ▾</button>
          <span class="tsg-spacer"></span>
          <span class="tsg-bar-slot tsg-slot-right"></span>
          <span class="tsg-status"></span>
        </div>
        <div class="tsg-mobile-drawer" hidden></div>
        <div class="tsg-popover tsg-channels-pop" hidden>
          <div class="tsg-row tsg-pop-chans"></div>
          <div class="tsg-row tsg-pop-win"${ui.showWindowSlider ? '' : ' hidden'}>
            <label>Window <input type="range" class="tsg-win-slider" min="0" max="${Math.max(0, windows.length - 1)}" value="${defIdx}"></label>
            <span class="tsg-win-val">${formatSpanLabel(this.config.timeline.defaultWindowSec)}</span>
            <span class="tsg-presets"></span>
          </div>
          <div class="tsg-row tsg-pop-locks"></div>
          <div class="tsg-row tsg-pop-markers"></div>
          <div class="tsg-row tsg-pop-extra"></div>
        </div>
        <div class="tsg-popover tsg-limits-pop" hidden></div>
        <div class="tsg-inspect-bar" hidden></div>
        <div class="tsg-plot-area"></div>
      </div>
    `;

    const q = (s) => this.container.querySelector(s);
    this._root = q('.tsg-root');
    this._bar = q('.tsg-bar');
    this._slotLeft = q('.tsg-slot-left');
    this._slotRight = q('.tsg-slot-right');
    this._liveBtn = q('.tsg-live-btn');
    this._winLbl = q('.tsg-win-lbl');
    this._channelsBtn = q('.tsg-channels-btn');
    this._limitsBtn = q('.tsg-limits-btn');
    this._exportBtn = q('.tsg-export-btn');
    this._extraWrap = q('.tsg-extra-actions');
    this._moreBtn = q('.tsg-more-btn');
    this._mobileDrawer = q('.tsg-mobile-drawer');
    this._statusEl = q('.tsg-status');
    this._channelsPop = q('.tsg-channels-pop');
    this._popChans = q('.tsg-pop-chans');
    this._popWin = q('.tsg-pop-win');
    this._slider = q('.tsg-win-slider');
    this._winVal = q('.tsg-win-val');
    this._presetsEl = q('.tsg-presets');
    this._popLocks = q('.tsg-pop-locks');
    this._popMarkers = q('.tsg-pop-markers');
    this._popExtra = q('.tsg-pop-extra');
    this._limitsPop = q('.tsg-limits-pop');
    this._inspectBar = q('.tsg-inspect-bar');
    this._plotArea = q('.tsg-plot-area');

    this._renderExtraActions();
    this._renderPresets();
  }

  get leftSlot() { return this._slotLeft; }
  get rightSlot() { return this._slotRight; }
  get toolbarEl() { return this._bar; }
  get settingsExtraSlot() { return this._popExtra; }
  get plotAreaEl() { return this._plotArea; }

  setStatus(text) {
    if (this._statusEl) this._statusEl.textContent = String(text || '');
  }

  _renderExtraActions() {
    const actions = this.config.ui.extraActions || [];
    const mkButtons = () => actions.map((act) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = `tsg-btn ${act.className || ''}`.trim();
      if (act.id) btn.dataset.action = act.id;
      btn.textContent = act.label || act.id || 'Action';
      if (act.title) btn.title = act.title;
      btn.addEventListener('click', () => act.onClick?.(this, btn));
      return btn;
    });
    this._extraWrap?.replaceChildren?.(...mkButtons());
    if (this._mobileDrawer) {
      const drawerBtns = mkButtons();
      if (this.config.ui.showExport) {
        const exp = document.createElement('button');
        exp.type = 'button';
        exp.className = 'tsg-btn';
        exp.textContent = 'Export CSV';
        exp.addEventListener('click', () => this.exportCsv());
        drawerBtns.unshift(exp);
      }
      this._mobileDrawer.replaceChildren(...drawerBtns);
      if (this._moreBtn) this._moreBtn.hidden = drawerBtns.length === 0;
    }
  }

  _renderPresets() {
    if (!this._presetsEl || !this.config.ui.showWindowPresets) return;
    const windows = this.config.timeline.windows;
    const pick = [1, 10, 60, 300, 3600].filter((w) => windows.includes(w));
    const list = pick.length ? pick : windows.slice(0, 5);
    this._presetsEl.replaceChildren(...list.map((sec) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'tsg-btn tsg-preset-btn';
      b.textContent = formatSpanLabel(sec);
      b.addEventListener('click', () => this.setWindowSeconds(sec));
      return b;
    }));
  }

  _wireControls() {
    const sig = this._ac.signal;
    this._liveBtn?.addEventListener('click', () => {
      this.setLiveLock(!this.chart.live);
    }, { signal: sig });

    this._channelsBtn?.addEventListener('click', (e) => {
      e.stopPropagation();
      this._togglePopover('channels');
    }, { signal: sig });

    this._limitsBtn?.addEventListener('click', (e) => {
      e.stopPropagation();
      this._togglePopover('limits');
    }, { signal: sig });

    this._exportBtn?.addEventListener('click', () => this.exportCsv(), { signal: sig });

    this._moreBtn?.addEventListener('click', () => {
      const open = this._mobileDrawer.hidden;
      this._mobileDrawer.hidden = !open;
      this._moreBtn.setAttribute('aria-expanded', open ? 'true' : 'false');
      this.resize();
    }, { signal: sig });

    this._slider?.addEventListener('input', () => {
      if (this._syncingSlider) return;
      const windows = this.config.timeline.windows;
      const idx = Math.max(0, Math.min(windows.length - 1, parseInt(this._slider.value, 10) || 0));
      this.setWindowSeconds(windows[idx]);
    }, { signal: sig });

    if (typeof document !== 'undefined') {
      document.addEventListener('click', (e) => {
        if (this._popoverHost) return;
        if (!this._channelsPop.hidden && !this._channelsPop.contains(e.target) && e.target !== this._channelsBtn) {
          this._channelsPop.hidden = true;
        }
        if (!this._limitsPop.hidden && !this._limitsPop.contains(e.target) && e.target !== this._limitsBtn) {
          this._limitsPop.hidden = true;
        }
      }, { signal: sig });
    }
  }

  _wireResponsive() {
    const check = () => {
      const w = this.container?.clientWidth || 0;
      const bp = this.config.ui.mobileBreakpointPx || 640;
      if (w > 0) this._root?.classList?.toggle('tsg-mobile', w < bp);
    };
    check();
    if (typeof ResizeObserver === 'function') {
      this._ro = new ResizeObserver(() => {
        check();
        this.chart.resize();
      });
      this._ro.observe(this.container);
    }
  }

  _togglePopover(which) {
    if (which === 'channels') {
      this._rebuildChannelsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._channelsBtn, this._channelsPop, 'tsg-channels');
        return;
      }
      const next = this._channelsPop.hidden;
      this._limitsPop.hidden = true;
      this._channelsPop.hidden = !next;
    } else if (which === 'limits') {
      this._rebuildLimitsPopover();
      if (this._popoverHost) {
        this._popoverHost.open(this._limitsBtn, this._limitsPop, 'tsg-limits');
        return;
      }
      const next = this._limitsPop.hidden;
      this._channelsPop.hidden = true;
      this._limitsPop.hidden = !next;
    }
  }

  _paintLiveBtn(live) {
    if (!this._liveBtn) return;
    this._liveBtn.setAttribute('aria-pressed', live ? 'true' : 'false');
    this._liveBtn.textContent = live ? 'Live Lock' : 'Paused';
  }

  _syncWindowUi(spanSeconds) {
    const lbl = formatSpanLabel(spanSeconds);
    if (this._winLbl) this._winLbl.textContent = lbl;
    if (this._winVal) this._winVal.textContent = lbl;
    if (this._slider) {
      const idx = nearestWindowIndex(spanSeconds, this.config.timeline.windows);
      this._syncingSlider = true;
      try {
        this._slider.value = String(idx);
      } finally {
        this._syncingSlider = false;
      }
    }
  }

  _syncLimitsHighlight() {
    this._limitsBtn?.classList?.toggle('on', this.chart.hasCustomLimits());
  }

  _rebuildChannelsPopover() {
    if (!this._popChans) return;
    const chips = [];
    for (const s of this.config.series) {
      const lbl = document.createElement('label');
      lbl.className = 'tsg-chip';
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.series = s.id;
      cb.checked = this.chart.isSeriesVisible(s.id);
      cb.addEventListener('change', () => {
        this.chart.setSeriesVisible(s.id, cb.checked);
        this._rebuildLimitsPopover();
        this.render({ force: true });
      });
      const dot = document.createElement('span');
      dot.className = 'tsg-dot';
      dot.style.background = s.color;
      lbl.append(cb, dot, document.createTextNode(s.chipLabel || s.label));
      chips.push(lbl);
    }
    this._popChans.replaceChildren(...chips);

    // Axis lock shortcuts
    const locks = [];
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const lbl = document.createElement('label');
        const cb = document.createElement('input');
        cb.type = 'checkbox';
        cb.dataset.axis = ax.limitKey;
        cb.checked = this.chart.isAxisLocked(ax.limitKey);
        cb.addEventListener('change', () => {
          this.chart.setAxisLock(ax.limitKey, cb.checked);
          this._syncLimitsHighlight();
          this.render({ force: true });
        });
        const text = sub.axes.length > 1 ? `Lock ${sub.plot.label} (${ax.spec.label || ax.spec.id})` : ax.spec.lockLabel;
        lbl.append(cb, document.createTextNode(text));
        locks.push(lbl);
      }
    }
    this._popLocks?.replaceChildren?.(...locks);

    // Marker toggles
    const mNodes = [];
    for (const m of this.config.markers) {
      const lbl = document.createElement('label');
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.marker = m.id;
      cb.checked = this.chart.isMarkerVisible(m.id);
      cb.addEventListener('change', () => {
        this.chart.setMarkerVisible(m.id, cb.checked);
        this.render({ force: true });
      });
      lbl.append(cb, document.createTextNode(m.label));
      mNodes.push(lbl);
    }
    if (this._popMarkers) {
      this._popMarkers.hidden = mNodes.length === 0;
      this._popMarkers.replaceChildren(...mNodes);
    }
    this._syncLimitsHighlight();
  }

  _rebuildLimitsPopover() {
    if (!this._limitsPop) return;
    const rows = [];
    const errEl = document.createElement('span');
    errEl.className = 'tsg-lim-err';

    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const key = ax.limitKey;
        const lim = this.chart.getAxisLimit(key);
        const row = document.createElement('div');
        row.className = 'tsg-lim-row';

        const lbl = document.createElement('span');
        lbl.className = 'tsg-lim-lbl';
        const sideTag = sub.axes.length > 1 ? ` [${ax.spec.side === 'right' ? 'R' : 'L'}]` : '';
        const unitTag = ax.spec.unit ? ` (${ax.spec.unit})` : '';
        lbl.textContent = `${sub.plot.label}${sub.axes.length > 1 ? ` · ${ax.spec.label || ax.spec.id}` : ''}${unitTag}${sideTag}`;

        const minIn = document.createElement('input');
        minIn.type = 'number';
        minIn.step = 'any';
        minIn.placeholder = 'Auto';
        minIn.className = 'tsg-lim-in';
        if (lim.mode !== 'auto' && lim.min !== null && Number.isFinite(lim.min)) {
          minIn.value = String(Number(lim.min.toFixed(4)));
        }

        const maxIn = document.createElement('input');
        maxIn.type = 'number';
        maxIn.step = 'any';
        maxIn.placeholder = 'Auto';
        maxIn.className = 'tsg-lim-in';
        if (lim.mode !== 'auto' && lim.max !== null && Number.isFinite(lim.max)) {
          maxIn.value = String(Number(lim.max.toFixed(4)));
        }

        const apply = () => {
          const minStr = minIn.value.trim();
          const maxStr = maxIn.value.trim();
          const minVal = minStr !== '' && Number.isFinite(Number(minStr)) ? Number(minStr) : null;
          const maxVal = maxStr !== '' && Number.isFinite(Number(maxStr)) ? Number(maxStr) : null;
          if (minVal !== null && maxVal !== null && maxVal <= minVal) {
            minIn.classList.add('is-invalid');
            maxIn.classList.add('is-invalid');
            errEl.textContent = `${lbl.textContent}: Max must be > Min`;
            return;
          }
          minIn.classList.remove('is-invalid');
          maxIn.classList.remove('is-invalid');
          errEl.textContent = '';
          this.chart.setAxisLimit(key, (minVal === null && maxVal === null)
            ? { mode: 'auto' }
            : { mode: 'manual', min: minVal, max: maxVal });
          this._syncLimitsHighlight();
          this.render({ force: true });
        };
        minIn.addEventListener('input', apply);
        maxIn.addEventListener('input', apply);

        const lockBtn = document.createElement('button');
        lockBtn.type = 'button';
        lockBtn.className = 'tsg-btn';
        lockBtn.textContent = 'Lock';
        lockBtn.addEventListener('click', () => {
          const [curMin, curMax] = ax.yRange || [0, 1];
          const rMin = Number(curMin.toFixed(4));
          const rMax = Number(curMax.toFixed(4));
          minIn.value = String(rMin);
          maxIn.value = String(rMax);
          this.chart.setAxisLimit(key, { mode: 'manual', min: rMin, max: rMax });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });

        const autoBtn = document.createElement('button');
        autoBtn.type = 'button';
        autoBtn.className = 'tsg-btn';
        autoBtn.textContent = 'Auto';
        autoBtn.addEventListener('click', () => {
          minIn.value = '';
          maxIn.value = '';
          this.chart.setAxisLimit(key, { mode: 'auto' });
          this._syncLimitsHighlight();
          this.render({ force: true });
        });

        row.append(lbl, minIn, maxIn, lockBtn, autoBtn);
        rows.push(row);
      }
    }

    const foot = document.createElement('div');
    foot.className = 'tsg-lim-foot';
    const resetBtn = document.createElement('button');
    resetBtn.type = 'button';
    resetBtn.className = 'tsg-btn';
    resetBtn.textContent = 'Reset all to Auto';
    resetBtn.addEventListener('click', () => {
      this.chart.resetAllAxisLimits();
      this._rebuildLimitsPopover();
      this._syncLimitsHighlight();
      this.render({ force: true });
    });
    foot.append(resetBtn, errEl);
    rows.push(foot);

    this._limitsPop.replaceChildren(...rows);
    this._syncLimitsHighlight();
  }

  _bindDataSource(ds) {
    this._unsubDs?.();
    this._unsubDs = null;
    if (ds && typeof ds.onUpdate === 'function') {
      this._unsubDs = ds.onUpdate(() => {
        this.chart.dirty = true;
      });
    }
  }

  // --- Public Imperative API ---

  setConfig(cfg) {
    this.config = normalizeConfig(cfg);
    this.chart.setConfig(this.config, { force: true });
    this._renderExtraActions();
    this._renderPresets();
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  setDataSource(ds, { fitRange = false } = {}) {
    this.dataSource = ds || null;
    this.chart.setDataSource(this.dataSource);
    this._bindDataSource(this.dataSource);
    if (fitRange && ds?.getBounds) {
      const b = ds.getBounds();
      if (b.endUs > b.startUs) {
        this.chart.showWholeRange((b.endUs - b.startUs) * 1e-6);
      }
    }
    this.render({ force: true });
  }

  setLiveLock(bool) {
    this.chart.setLiveLock(bool);
    this._paintLiveBtn(this.chart.live);
    this.render({ force: true });
  }

  setWindowSeconds(sec) {
    this.chart.setWindowSeconds(sec);
    this._syncWindowUi(this.chart.windowSeconds);
    this.render({ force: true });
  }

  setViewRange(xMin, xMax) {
    this.chart.setViewRange(xMin, xMax);
    this.render({ force: true });
  }

  addPlot(plotSpec) {
    this.config = addPlotToConfig(this.config, plotSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  removePlot(plotId) {
    this.config = removePlotFromConfig(this.config, plotId);
    this.chart.removePlot(plotId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  addSeries(seriesSpec) {
    this.config = addSeriesToConfig(this.config, seriesSpec);
    this.chart.setConfig(this.config, { force: true });
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  removeSeries(seriesId) {
    this.config = removeSeriesFromConfig(this.config, seriesId);
    this.chart.removeSeries(seriesId);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  setPlotRatios(ratios) {
    this.chart.setPlotRatios(ratios);
  }

  getPlotRatios() {
    return this.chart.getPlotRatios();
  }

  setSeriesVisible(id, vis) {
    this.chart.setSeriesVisible(id, vis);
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  setMarkerVisible(id, vis) {
    this.chart.setMarkerVisible(id, vis);
    this.render({ force: true });
  }

  setAxisLimit(key, spec) {
    const ok = this.chart.setAxisLimit(key, spec);
    if (ok) {
      this._syncLimitsHighlight();
      this.render({ force: true });
    }
    return ok;
  }

  resetAllAxisLimits() {
    this.chart.resetAllAxisLimits();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  exportCsv(filename = 'tsgraph-export.csv') {
    const last = this.chart._lastSeries;
    if (!last || !last.xs?.length) return null;
    const vis = this.config.series.filter((s) => this.chart.isSeriesVisible(s.id));
    const blob = exportSeriesCsvBlob({ xs: last.xs, ysById: last.ysById, series: vis });
    if (typeof document !== 'undefined') downloadCsvBlob(filename, blob);
    return blob;
  }

  render(opts = null) {
    if (!opts?.force && !this.chart.dirty) return false;
    this.chart.dirty = false;
    return this.chart.update(opts);
  }

  resize() {
    this.chart.resize();
  }

  saveState() {
    const visibleSeries = {};
    for (const s of this.config.series) visibleSeries[s.id] = this.chart.isSeriesVisible(s.id);
    const limits = {};
    for (const sub of this.chart.subplots) {
      for (const ax of sub.axes) {
        const lim = this.chart.getAxisLimit(ax.limitKey);
        if (lim.mode !== 'auto') limits[ax.limitKey] = lim;
      }
    }
    return {
      liveLock: this.chart.live,
      windowSeconds: this.chart.windowSeconds,
      xMin: this.chart.xMin,
      xMax: this.chart.xMax,
      ratios: this.chart.getPlotRatios(),
      visibleSeries,
      limits,
    };
  }

  restoreState(st) {
    if (!st || typeof st !== 'object') return;
    if (st.visibleSeries && typeof st.visibleSeries === 'object') {
      for (const [id, v] of Object.entries(st.visibleSeries)) {
        this.chart.setSeriesVisible(id, !!v);
      }
    }
    if (st.limits && typeof st.limits === 'object') {
      for (const [k, lim] of Object.entries(st.limits)) {
        this.chart.setAxisLimit(k, lim);
      }
    }
    if (st.ratios) this.chart.setPlotRatios(st.ratios, { persist: false });
    if (Number.isFinite(st.windowSeconds)) this.chart.setWindowSeconds(st.windowSeconds);
    if (st.liveLock === false && Number.isFinite(st.xMin) && Number.isFinite(st.xMax) && st.xMax > st.xMin) {
      this.chart.setViewRange(st.xMin, st.xMax);
    } else if (typeof st.liveLock === 'boolean') {
      this.chart.setLiveLock(st.liveLock);
    }
    this._rebuildChannelsPopover();
    this._rebuildLimitsPopover();
    this.render({ force: true });
  }

  dispose() {
    this._kbd?.dispose?.();
    this._ac.abort();
    this._ro?.disconnect?.();
    this._ro = null;
    this._unsubDs?.();
    this._unsubDs = null;
    this.chart.destroy();
    releaseShellStyle();
    releaseTsGraphStyle();
  }
}

export function createTimeSeriesGraph(container, config = {}, dataSource = null, opts = {}) {
  return new TimeSeriesGraphView(container, config, dataSource, opts);
}
