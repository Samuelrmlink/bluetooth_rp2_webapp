// Standalone Compact Meter Readout Window (`usb_meter.readout`).
//
// Modelled on km003c_rp2_webapp's Live Values pane:
// - Compact .pane-bar: auto-hidden meter picker, theme selector (KM003C/KM001/Plain,
//   persisted in localStorage), inline Rate select, Start/Stop toggle, Reset Wh,
//   and live status pill (LIVE 1000 SPS / IDLE).
// - All 3 original themes (KM003C TFT, KM001 OLED, Plain list) with mAh & Temp.
// - Pure rAF pushSeq + stateSeq redraw gating (zero fixed-interval polling).

import { READOUT_THEMES, ReadoutHost } from '../values/index.js';
import { syncSelectOptions } from '../host-deps.js';
import { WIN_IDS } from '../state.js';

function sourceLabel(s) {
  if (!s) return '(none)';
  if (s.kind === 'meter') {
    return `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`;
  }
  return `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`;
}

function defaultPerfNow() {
  return (typeof performance !== 'undefined' && typeof performance.now === 'function')
    ? performance.now()
    : Date.now();
}

// Formats non-negative elapsed seconds as `HH:MM:SS` (hours grow naturally past 99h).
export function formatElapsedHMS(seconds) {
  const s = Number.isFinite(seconds) && seconds > 0 ? Math.floor(seconds) : 0;
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(sec).padStart(2, '0')}`;
}

// Computes active logging session elapsed time from device monotonic timestamps
// (`logTStartUs`, `logTEndUs`, `lastLiveUs`) plus local `performance.now()` offset
// while `recState === 'recording'`. Freezes at `logTEndUs - logTStartUs` when paused.
export function computeSessionElapsed(src, nowPerfMs = defaultPerfNow()) {
  if (!src || src.kind !== 'meter' || src.desc?.isBootloader) {
    return { active: false, state: 'stopped', elapsedSec: 0 };
  }
  const desc = src.desc || {};
  const recState = String(desc.recState || '').toLowerCase();
  const startUs = Number(desc.logTStartUs) || 0;
  const endUs = Number(desc.logTEndUs) || 0;
  const liveUs = Number(src.lastLiveUs) || 0;

  if (recState !== 'recording' && recState !== 'paused') {
    return { active: false, state: 'stopped', elapsedSec: 0 };
  }

  if (recState === 'paused') {
    if (startUs <= 0) {
      return { active: false, state: 'paused', elapsedSec: 0 };
    }
    const frozenEndUs = endUs >= startUs ? endUs : (liveUs >= startUs ? liveUs : startUs);
    return { active: true, state: 'paused', elapsedSec: Math.max(0, (frozenEndUs - startUs) / 1e6) };
  }

  if (startUs <= 0) {
    const refMs = Number(src.statusPerfMs) || 0;
    const deltaSec = (refMs > 0 && Number.isFinite(nowPerfMs) && nowPerfMs >= refMs)
      ? (nowPerfMs - refMs) / 1000
      : 0;
    return { active: true, state: 'recording', elapsedSec: Math.max(0, deltaSec) };
  }

  let refUs = startUs;
  let refPerfMs = Number(src.statusPerfMs) || 0;
  if (liveUs >= endUs && liveUs >= startUs) {
    refUs = liveUs;
    refPerfMs = Number(src.lastLivePerfMs) || Number(src.statusPerfMs) || 0;
  } else if (endUs >= startUs) {
    refUs = endUs;
    refPerfMs = Number(src.statusPerfMs) || Number(src.lastLivePerfMs) || 0;
  }

  const baseSec = Math.max(0, (refUs - startUs) / 1e6);
  const deltaSec = (refPerfMs > 0 && Number.isFinite(nowPerfMs) && nowPerfMs >= refPerfMs)
    ? (nowPerfMs - refPerfMs) / 1000
    : 0;
  return { active: true, state: 'recording', elapsedSec: baseSec + deltaSec };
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
    this._diagOpen = false;
    this._lastStaleCheck = 0;
    this._recTimer = null;
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.READOUT, [
      { keys: 'H/J/K/L', label: 'controls' },
      { keys: 'Space / Enter', label: 'start / stop / action' },
      { keys: 'Tab', label: 'step meter / theme / rate' },
      { keys: 'Alt+,', label: 'theme' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ]) || null;
    this._lastRecText = '';
    this._lastRecState = '';

    el.innerHTML = `
      <div class="um-pane um-readout-pane">
        <div class="um-bar pane-bar">
          <select class="um-ro-src" aria-label="Meter" hidden></select>
          <select class="um-ro-theme" aria-label="Readout theme" title="Readout theme"></select>
          <select class="um-ro-rate" aria-label="Sample rate" title="Sample rate"></select>
          <button type="button" class="pane-btn um-ro-toggle" title="Start or stop streaming">Start</button>
          <button type="button" class="pane-btn um-ro-reset" title="Reset energy counter">Reset Wh</button>
          <button type="button" class="pane-btn um-ro-diag-btn" title="USB host & meter driver diagnostics" aria-expanded="false">Diag</button>
          <span class="um-spacer"></span>
          <span class="um-rec-timer" data-rec="stopped" hidden title="Active logging session elapsed time">00:00:00</span>
          <span class="um-live-pill" data-live="false">IDLE</span>
        </div>
        <div class="pane-settings um-ro-settings" hidden>
          <div class="um-row">
            <label>Readout theme <select class="um-ro-pop-theme"></select></label>
          </div>
        </div>
        <div class="um-ro-diag" hidden>
          <div class="um-row">
            <strong class="dim">USB &amp; Meter Diagnostics</strong>
            <span class="um-spacer"></span>
            <button type="button" class="pane-btn um-ro-diag-refresh">Refresh</button>
          </div>
          <pre class="um-ro-diag-pre" tabindex="0">Click Refresh to query usb.info, usb.log, km003c.diag…</pre>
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
    this._diagBtn = q('.um-ro-diag-btn');
    this._diagEl = q('.um-ro-diag');
    this._diagRefreshBtn = q('.um-ro-diag-refresh');
    this._diagPre = q('.um-ro-diag-pre');
    this._recTimerEl = q('.um-rec-timer');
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

    this._diagBtn.addEventListener('click', () => {
      this._diagOpen = !this._diagOpen;
      this._diagEl.hidden = !this._diagOpen;
      this._diagBtn.setAttribute('aria-expanded', this._diagOpen ? 'true' : 'false');
      if (this._diagOpen) this._loadDiag();
    });

    this._diagRefreshBtn.addEventListener('click', () => this._loadDiag());
  }

  async _loadDiag() {
    if (!this._diagPre) return;
    const call = (op, p = {}) => {
      const ws = this.app?.ws;
      if (!ws || typeof ws.call !== 'function') return Promise.reject(new Error('offline'));
      return ws.call(op, p);
    };
    this._diagRefreshBtn.disabled = true;
    this._diagPre.textContent = 'Querying usb.info / usb.log / km003c.diag…';
    try {
      const [infoR, logR, kmR] = await Promise.allSettled([
        call('usb.info', {}),
        call('usb.log', {}),
        call('km003c.diag', {}),
      ]);
      const lines = [];
      if (infoR.status === 'fulfilled' && infoR.value) {
        const u = infoR.value;
        const st = u.stats || {};
        lines.push(
          `USB Host: ${u.backend || '?'} role=${u.role || '?'} vbus=${u.vbus_on ? 'on' : 'off'} sof_gap=${u.sof_max_gap_us ?? '-'}us`,
          `  mounts=${st.mounts ?? 0} umounts=${st.umounts ?? 0} xfer=${st.xfer_ok ?? 0}/${st.xfer_err ?? 0} ctrl=${st.ctrl_ok ?? 0}/${st.ctrl_err ?? 0}`,
          `  tmo=${st.timeouts ?? 0} aborts=${st.aborts ?? 0} stalls=${st.stalls ?? 0} dead=${st.dead_cutoffs ?? 0} rst=${st.resets ?? 0} drops=${u.pex_event_drops ?? st.event_drops ?? 0}`,
        );
      } else {
        lines.push(`usb.info: ${infoR.reason?.message || 'unavailable'}`);
      }
      if (kmR.status === 'fulfilled' && kmR.value) {
        const devs = kmR.value.devices || [];
        if (!devs.length) {
          lines.push('KM003C: no active slots');
        } else {
          for (const d of devs) {
            const c = d.counters || {};
            lines.push(
              `KM003C[${d.slot}] ${d.serial || d.model} st=${d.st} op=${d.op}/${d.op_step} txn=${d.txn_kind} stream=${d.streaming ? 'on' : 'off'}(want=${d.want_streaming ? 1 : 0}) auth=${d.auth_level}`,
              `  adc=${c.adc_samples ?? 0} (${c.adc_batches ?? 0}b) gd=${c.getdata_ok ?? 0}/${c.getdata_err ?? 0}(empty=${c.getdata_empty ?? 0}) err(o/i/tmo/rej)=${c.out_err ?? 0}/${c.in_err ?? 0}/${c.in_timeouts ?? 0}/${c.pkt_rejected ?? 0} rst=${c.usb_resets ?? 0}`,
              `  ages(ms): reply=${d.last_valid_reply_age_ms ?? -1} adc=${d.last_adc_rx_age_ms ?? -1} auth=${d.last_auth_age_ms ?? -1} err="${d.last_err_reason || ''}"`,
            );
            const evs = (d.events || []).slice(-6);
            if (evs.length) {
              lines.push(`  evts: ${evs.map((e) => `${e.ms}ms:${e.evt}(${e.arg0},${e.arg1})`).join(' ')}`);
            }
          }
        }
      } else {
        lines.push(`km003c.diag: ${kmR.reason?.message || 'unsupported on this firmware/driver'}`);
      }
      if (logR.status === 'fulfilled' && logR.value) {
        const ents = (logR.value.entries || []).slice(-8);
        lines.push(`USB Log (${logR.value.count ?? ents.length}/${logR.value.total ?? 0}):`);
        for (const e of ents) {
          lines.push(`  ${e.ms}ms ${e.kind} h=${e.handle} ep=0x${(e.ep || 0).toString(16)} st=${e.status} len=${e.len}`);
        }
      } else {
        lines.push(`usb.log: ${logR.reason?.message || 'unsupported on this firmware'}`);
      }
      this._diagPre.textContent = lines.join('\n');
    } finally {
      this._diagRefreshBtn.disabled = false;
    }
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
    this._paintRecTimer(this.store.getSource());
  }

  onHide() {
    this._visible = false;
    this._stopRecTimer();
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

    // Pure rAF pushSeq + stateSeq gating: repaint readout only when new data or state arrived,
    // plus a ~1 Hz staleness check while streaming so STALLED / RECOVERING surfaces promptly.
    const nowMs = Date.now();
    if (seq !== this._lastSeq) {
      this._lastSeq = seq;
      this._lastStaleCheck = nowMs;
      this._host.render(src);
      this._paintStatusPill(src);
      this._paintRecTimer(src);
    } else if (src?.kind === 'meter' && src.desc.streaming && nowMs - this._lastStaleCheck >= 1000) {
      this._lastStaleCheck = nowMs;
      this._paintStatusPill(src);
    }
  }

  _paintChrome(src) {
    const sources = this.store.allSources();
    // Auto-hide meter picker when only 0 or 1 source exists
    this._srcSel.hidden = sources.length <= 1;
    if (sources.length > 1) {
      syncSelectOptions(
        this._srcSel,
        sources.map((s) => ({ value: s.id, label: sourceLabel(s) })),
        src ? src.id : undefined,
      );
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
    this._paintRecTimer(src);
  }

  _stopRecTimer() {
    if (this._recTimer !== null) {
      clearInterval(this._recTimer);
      this._recTimer = null;
    }
  }

  _syncRecTimerInterval(shouldTick) {
    if (shouldTick && this._visible) {
      if (this._recTimer === null) {
        this._recTimer = setInterval(() => {
          if (!this._visible) {
            this._stopRecTimer();
            return;
          }
          this._paintRecTimer(this.store.getSource());
        }, 250);
        this._recTimer.unref?.();
      }
    } else {
      this._stopRecTimer();
    }
  }

  _paintRecTimer(src) {
    const info = computeSessionElapsed(src);
    if (!this._recTimerEl) {
      this._syncRecTimerInterval(false);
      return;
    }
    if (!info.active) {
      this._recTimerEl.hidden = true;
      this._recTimerEl.dataset.rec = 'stopped';
      this._lastRecState = 'stopped';
      this._syncRecTimerInterval(false);
      return;
    }
    const text = formatElapsedHMS(info.elapsedSec);
    this._recTimerEl.hidden = false;
    if (info.state !== this._lastRecState) {
      this._lastRecState = info.state;
      this._recTimerEl.dataset.rec = info.state;
      this._recTimerEl.title = info.state === 'paused'
        ? `Logging session paused (${text})`
        : 'Active logging session elapsed time';
    }
    if (text !== this._lastRecText) {
      this._lastRecText = text;
      this._recTimerEl.textContent = text;
      if (info.state === 'paused') {
        this._recTimerEl.title = `Logging session paused (${text})`;
      }
    }
    this._syncRecTimerInterval(info.state === 'recording');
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
      if (this.store.isLiveStale?.(src)) {
        this._pill.dataset.live = 'stale';
        this._pill.textContent = 'STALLED / RECOVERING';
      } else {
        this._pill.dataset.live = 'true';
        this._pill.textContent = `LIVE ${src.desc.sps || 0} SPS`;
      }
    } else {
      this._pill.dataset.live = 'false';
      this._pill.textContent = 'IDLE';
    }
  }

  dispose() {
    this._visible = false;
    this._stopRecTimer();
    this.store.releaseLease('readout');
    this._disposeHints?.();
    this._unsub?.();
  }

  destroy() {
    this.dispose();
  }
}
