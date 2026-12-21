// Standalone Compact Meter Readout Window (`usb_meter.readout`).
//
// Modelled on km003c_rp2_webapp's Live Values pane:
// - Compact .pane-bar: auto-hidden meter picker, theme selector (KM003C/KM001/Plain,
//   persisted in localStorage), inline Rate select, Start/Stop toggle, Reset Wh,
//   and live status pill (LIVE 1000 SPS / IDLE).
// - All 3 original themes (KM003C TFT, KM001 OLED, Plain list) with mAh & Temp.
// - Pure rAF pushSeq + stateSeq redraw gating (zero fixed-interval polling).

import { READOUT_THEMES, ReadoutHost } from '../values/index.js';
import { WIN_IDS } from '../state.js';

function sourceLabel(s) {
  if (!s) return '(none)';
  if (s.kind === 'meter') {
    return `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`;
  }
  return `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`;
}

export class UsbMeterReadoutWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._dirty = true;
    this._lastSeq = -1;
    this._lastSrcId = '';
    this._lastTheme = '';
    this._busy = false;

    el.innerHTML = `
      <div class="um-pane um-readout-pane">
        <div class="um-bar pane-bar">
          <select class="um-ro-src" aria-label="Meter" hidden></select>
          <select class="um-ro-theme" aria-label="Readout theme" title="Readout theme"></select>
          <select class="um-ro-rate" aria-label="Sample rate" title="Sample rate"></select>
          <button type="button" class="pane-btn um-ro-toggle" title="Start or stop streaming">Start</button>
          <button type="button" class="pane-btn um-ro-reset" title="Reset energy counter">Reset Wh</button>
          <span class="um-spacer"></span>
          <span class="um-live-pill" data-live="false">IDLE</span>
        </div>
        <div class="pane-settings um-ro-settings" hidden>
          <div class="um-row">
            <label>Readout theme <select class="um-ro-pop-theme"></select></label>
          </div>
        </div>
        <div class="um-readout-body values-body"></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._srcSel = q('.um-ro-src');
    this._themeSel = q('.um-ro-theme');
    this._popThemeSel = q('.um-ro-pop-theme');
    this._settingsEl = q('.um-ro-settings');
    this._rateSel = q('.um-ro-rate');
    this._toggleBtn = q('.um-ro-toggle');
    this._resetBtn = q('.um-ro-reset');
    this._pill = q('.um-live-pill');
    this._bodyEl = q('.um-readout-body');

    for (const sel of [this._themeSel, this._popThemeSel]) {
      for (const t of READOUT_THEMES) {
        const o = document.createElement('option');
        o.value = t.id;
        o.textContent = t.id === 'km003c' ? 'KM003C' : t.id === 'km001' ? 'KM001' : 'Plain';
        sel.appendChild(o);
      }
      sel.value = store.themeId;
    }

    this._host = new ReadoutHost(this._bodyEl, store.themeId);
    this._lastTheme = this._host.themeId;

    this._wireEvents();
    this._unsub = store.subscribe((reason) => {
      if (reason === 'theme') {
        this._syncTheme(store.themeId);
        this._dirty = true;
        return;
      }
      if (reason === 'samples') {
        // rAF render() checks pushSeq + stateSeq; no extra dirty flip needed for chrome
        return;
      }
      this._dirty = true;
      if (this._visible) this._syncLease();
    });
  }

  _wireEvents() {
    this._srcSel.addEventListener('change', () => {
      this.store.selectSource(this._srcSel.value);
      this._dirty = true;
      this._syncLease();
    });

    const onThemeChange = (val) => {
      this.store.setThemeId(val);
      this._syncTheme(val);
      this._lastSeq = -1;
      this._dirty = true;
    };
    this._themeSel.addEventListener('change', () => onThemeChange(this._themeSel.value));
    this._popThemeSel.addEventListener('change', () => onThemeChange(this._popThemeSel.value));

    this._rateSel.addEventListener('change', async () => {
      const m = this._activeMeter();
      if (!m || m.desc.isBootloader) return;
      const sps = Number(this._rateSel.value);
      if (!Number.isFinite(sps) || sps <= 0) return;
      try {
        await this.store.control(m.devId, 'set_rate', { sps });
        this.store.refreshAll();
      } catch {}
    });

    this._toggleBtn.addEventListener('click', async () => {
      const m = this._activeMeter();
      if (!m || this._busy || m.desc.isBootloader) return;
      this._busy = true;
      this._toggleBtn.disabled = true;
      try {
        if (m.desc.streaming) {
          await this.store.control(m.devId, 'stop');
        } else {
          const selSps = Number(this._rateSel.value);
          const sps = (Number.isFinite(selSps) && selSps > 0) ? selSps : (m.desc.sps || 10);
          await this.store.control(m.devId, 'start', { sps });
        }
        this.store.refreshAll();
      } catch {} finally {
        this._busy = false;
        this._dirty = true;
      }
    });

    this._resetBtn.addEventListener('click', () => {
      const m = this._activeMeter();
      if (m) this.store.control(m.devId, 'energy_reset').catch(() => {});
    });
  }

  openSettings() {
    if (!this.app.popover) return;
    this.app.popover.open(this._themeSel, this._settingsEl, WIN_IDS.READOUT);
  }

  _syncTheme(id) {
    this._host.setTheme(id);
    const resolved = this._host.themeId;
    this._themeSel.value = resolved;
    this._popThemeSel.value = resolved;
    this._lastTheme = resolved;
  }

  _activeMeter() {
    const src = this.store.getSource();
    return src && src.kind === 'meter' ? src : null;
  }

  _syncLease() {
    const m = this._activeMeter();
    if (this._visible && m && !m.desc.isBootloader) {
      this.store.acquireLease('readout', m.devId, { wantPd: false });
    } else {
      this.store.releaseLease('readout');
    }
  }

  onShow() {
    this._visible = true;
    this._dirty = true;
    this._lastSeq = -1;
    this._syncLease();
  }

  onHide() {
    this._visible = false;
    this.store.releaseLease('readout');
  }

  render() {
    if (!this._visible) return;
    const src = this.store.getSource();
    const srcId = src ? src.id : '';
    const seq = src ? ((src.pushSeq || 0) + (src.stateSeq || 0)) : 0;

    if (this._dirty || srcId !== this._lastSrcId || this._lastTheme !== this.store.themeId) {
      this._dirty = false;
      this._lastSrcId = srcId;
      if (this._lastTheme !== this.store.themeId) this._syncTheme(this.store.themeId);
      this._paintChrome(src);
      this._lastSeq = -1;
    }

    // Pure rAF pushSeq + stateSeq gating: repaint readout only when new data or state arrived
    if (seq !== this._lastSeq) {
      this._lastSeq = seq;
      this._host.render(src);
      this._paintStatusPill(src);
    }
  }

  _paintChrome(src) {
    const sources = this.store.allSources();
    // Auto-hide meter picker when only 0 or 1 source exists
    this._srcSel.hidden = sources.length <= 1;
    if (sources.length > 1) {
      this._srcSel.replaceChildren(...sources.map((s) => {
        const o = document.createElement('option');
        o.value = s.id;
        o.textContent = sourceLabel(s);
        return o;
      }));
      if (src) this._srcSel.value = src.id;
    }

    const m = src && src.kind === 'meter' ? src : null;
    const usable = !!m && !m.desc.isBootloader;
    this._rateSel.hidden = !usable;
    this._toggleBtn.hidden = !usable;
    this._resetBtn.disabled = !usable;

    if (usable) {
      const rates = m.desc.rates?.length ? m.desc.rates : [2, 10, 50, 1000];
      const rateFocused = typeof document !== 'undefined' && document.activeElement === this._rateSel;
      if (!rateFocused) {
        const curRates = [...this._rateSel.options].map((o) => Number(o.value));
        if (curRates.length !== rates.length || curRates.some((v, i) => v !== rates[i])) {
          this._rateSel.replaceChildren(...rates.map((r) => {
            const o = document.createElement('option');
            o.value = String(r);
            o.textContent = `${r} SPS`;
            return o;
          }));
        }
        const wantRate = String(m.desc.sps || rates[0]);
        if (this._rateSel.value !== wantRate) this._rateSel.value = wantRate;
      }
      this._toggleBtn.disabled = this._busy;
      this._toggleBtn.textContent = m.desc.streaming ? 'Stop' : 'Start';
    }
    this._paintStatusPill(src);
  }

  _paintStatusPill(src) {
    if (!src) {
      this._pill.dataset.live = 'false';
      this._pill.textContent = 'NO METER';
      return;
    }
    if (src.kind !== 'meter') {
      this._pill.dataset.live = 'false';
      this._pill.textContent = src.kind === 'sd' ? 'SD LOG' : 'CAPTURE';
      return;
    }
    if (src.desc.isBootloader) {
      this._pill.dataset.live = 'false';
      this._pill.textContent = 'DFU BOOT';
      return;
    }
    if (src.desc.streaming) {
      this._pill.dataset.live = 'true';
      this._pill.textContent = `LIVE ${src.desc.sps || 0} SPS`;
    } else {
      this._pill.dataset.live = 'false';
      this._pill.textContent = 'IDLE';
    }
  }

  dispose() {
    this._visible = false;
    this.store.releaseLease('readout');
    this._unsub?.();
  }
}
