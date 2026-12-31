// Standalone Compact Meter Readout Window (`usb_meter.readout`).
//
// - Built on the boot-loaded BTGW MenuBar framework (`app.ui.createMenuBar`):
//   Data | View | Logging | Help + compact right-side timer & Live pill.
// - Shares the exact Data (Meter, Sample Rate, Start/Pause, Reset Wh) and
//   Logging (Start/Pause/Stop/Restart Recording, Manage Logs & Browser Cache)
//   menus with Meter Graph without loading any graphing/tsgraph bundles.
// - All 3 original themes (KM003C TFT, KM001 OLED, Plain list) with mAh & Temp.

import { READOUT_THEMES, ReadoutHost } from '../values/index.js';
import { WIN_IDS } from '../state.js';
import { MenuBar } from '../../../../../../../web/js/controls/menubar.js';
import { askConfirm } from '../../../../../../../web/js/controls/confirm.js';
import {
  buildDataMenuSpec,
  buildLoggingMenuSpec,
  buildMetersSubmenuItems,
  buildRatesSubmenuItems,
  populateSharedMeterStates,
  handleSharedMeterAction,
} from './meter-menus.js';

function defaultPerfNow() {
  return (typeof performance !== 'undefined' && typeof performance.now === 'function')
    ? performance.now()
    : Date.now();
}

export function formatElapsedHMS(seconds) {
  const s = Number.isFinite(seconds) && seconds > 0 ? Math.floor(seconds) : 0;
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(sec).padStart(2, '0')}`;
}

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

let diagDlgSeq = 0;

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
    this._diagOpen = false;
    this._lastStaleCheck = 0;
    this._recTimer = null;
    this._lastRecText = '';
    this._lastRecState = '';

    el.innerHTML = `
      <div class="um-pane um-readout-pane">
        <div class="um-ro-bar-host"></div>
        <div class="um-ro-diag" hidden>
          <div class="um-row">
            <span class="dim um-ro-diag-sub">usb.info · usb.log · km003c.diag</span>
            <span class="um-spacer"></span>
            <button type="button" class="pane-btn um-ro-diag-refresh">Refresh</button>
          </div>
          <pre class="um-ro-diag-pre">Click Refresh to query usb.info, usb.log, km003c.diag…</pre>
        </div>
        <div class="um-readout-body values-body"></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._barHost = q('.um-ro-bar-host');
    this._diagEl = q('.um-ro-diag');
    this._diagRefreshBtn = q('.um-ro-diag-refresh');
    this._diagPre = q('.um-ro-diag-pre');
    this._bodyEl = q('.um-readout-body');
    this._diagPanel = null;
    if (this.app?.ui?.createAdaptivePanel && this._diagEl) {
      this._diagEl.remove?.();
      this._diagEl.hidden = false;
      this._diagEl.classList?.add?.('um-ro-diag-body');
      this._diagPanel = this.app.ui.createAdaptivePanel({
        id: `um-ro-diag-dlg-${++diagDlgSeq}`,
        title: 'USB & Meter Diagnostics',
        className: 'um-diag-modal',
        content: this._diagEl,
        onOpen: () => this._loadDiag(),
        onClose: () => {
          this._diagOpen = false;
          this.menuBar?.sync();
        },
      });
    }

    this._statusSlot = document.createElement('span');
    this._statusSlot.className = 'um-ro-status';
    this._statusSlot.innerHTML =
      '<span class="um-rec-timer" data-rec="stopped" hidden title="Active logging session elapsed time">00:00:00</span>'
      + '<span class="um-live-pill" data-live="false">IDLE</span>';
    this._recTimerEl = this._statusSlot.querySelector('.um-rec-timer');
    this._pill = this._statusSlot.querySelector('.um-live-pill');

    this._host = new ReadoutHost(this._bodyEl, store.themeId);
    this._lastTheme = this._host.themeId;

    this._buildMenuBar();
    this._diagRefreshBtn.addEventListener('click', () => this._loadDiag());

    this._unsub = store.subscribe((reason) => {
      if (reason === 'theme') {
        this._syncTheme(store.themeId);
        this._dirty = true;
        this.menuBar?.sync();
        return;
      }
      if (reason === 'samples' || reason === 'pd' || reason === 'view-window' || reason === 'event-selection' || reason === 'backlog' || reason === 'gap' || reason === 'resume' || reason === 'highres') return;
      this._dirty = true;
      this._syncDataMenus();
      if (this._visible) this._syncLease();
    });
    this._syncDataMenus();
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.READOUT, () => [
      { keys: 'Alt+U / F10', label: 'menu bar' },
      { keys: 'Tab / j k', label: 'controls' },
      { keys: 'Enter / Space', label: 'activate' },
    ]) || null;
  }

  _buildMenuBar() {
    const themeItems = READOUT_THEMES.map((t) => ({
      act: `theme:${t.id}`,
      label: t.id === 'km003c' ? 'KM003C (TFT)' : t.id === 'km001' ? 'KM001 (OLED)' : 'Plain List',
      radio: 'theme',
      checked: this.store.themeId === t.id,
    }));

    const menus = [
      buildDataMenuSpec({ includeResetWh: true }),
      {
        id: 'view',
        label: 'View',
        title: 'Readout theme, diagnostics, and toolbar',
        items: [
          { sub: 'theme', label: 'Theme', open: false, items: themeItems },
          { act: 'diag', label: 'USB & Meter Diagnostics', check: true, short: 'Diag' },
          ...(this._diagPanel ? [this._diagPanel.widgetItem('diag-inline')] : []),
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
      buildLoggingMenuSpec({ includeResetWh: false }),
    ];

    const opts = {
      id: 'usb_meter.readout',
      menus,
      slots: { status: this._statusSlot },
      slotMeta: [{ id: 'status', label: 'Live pill & recording timer', face: 'Live' }],
      defaultLayout: {
        left: ['m:data', 'm:view', 'm:logging'],
        center: [],
        right: ['status'],
      },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._actionStates(),
      onOpenMenu: (which) => {
        if (which === 'data') this._syncDataMenus();
        if (which === 'view') this._diagPanel?.sync();
      },
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.appendChild(this.menuBar.el);
  }

  _confirm(opts) {
    if (this.app?.ui?.confirm) return this.app.ui.confirm(opts);
    return askConfirm(this.app, opts);
  }

  _syncDataMenus() {
    const cur = this.store.getSource();
    this.menuBar?.setSubmenuItems('data', 'meters', buildMetersSubmenuItems(this.store, cur));
    this.menuBar?.setSubmenuItems('data', 'rates', buildRatesSubmenuItems(cur));
    this.menuBar?.sync();
  }

  _actionStates() {
    const s = new Map();
    const cur = this.store.getSource();
    populateSharedMeterStates(s, this.store, cur);
    for (const t of READOUT_THEMES) {
      s.set(`theme:${t.id}`, { checked: this._host?.themeId === t.id });
    }
    s.set('diag', { checked: !!this._diagOpen });
    return s;
  }

  async _onMenuAction(act) {
    const cur = this.store.getSource();
    const handled = await handleSharedMeterAction(act, {
      store: this.store,
      app: this.app,
      cur,
      confirm: (opts) => this._confirm(opts),
      onSourceSelected: () => {
        this._dirty = true;
        this._syncDataMenus();
        this._syncLease();
      },
      onSynced: () => {
        this._dirty = true;
        this._syncDataMenus();
      },
    });
    if (handled) return;

    if (act.startsWith('theme:')) {
      const id = act.slice(6);
      this.store.setThemeId(id);
      this._syncTheme(id);
      this._lastSeq = -1;
      this._dirty = true;
      this.menuBar?.sync();
      return;
    }
    if (act === 'diag') {
      if (this._diagPanel) {
        this._diagPanel.toggle();
        this._diagOpen = this._diagPanel.isOpen;
        if (this._diagOpen && this.app?.ui?.isNarrowMobile?.() && !this.menuBar?.isOpen()) {
          this.menuBar?.openMenu('view');
        }
      } else {
        this._diagOpen = !this._diagOpen;
        this._diagEl.hidden = !this._diagOpen;
        if (this._diagOpen) this._loadDiag();
      }
      this.menuBar?.sync();
    }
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
    this.menuBar?.openMenu('view');
  }

  _syncTheme(id) {
    this._host.setTheme(id);
    this._lastTheme = this._host.themeId;
  }

  _activeMeter() {
    const src = this.store.getSource();
    return src && src.kind === 'meter' ? src : null;
  }

  _syncLease() {
    const m = this._activeMeter();
    if (this._visible && m && !m.desc.isBootloader) {
      this.store.acquireLease('readout', m.devId, { wantPd: true });
    } else {
      this.store.releaseLease('readout');
    }
  }

  onShow() {
    this._visible = true;
    this._dirty = true;
    this._lastSeq = -1;
    this._syncDataMenus();
    this._syncLease();
    this._paintRecTimer(this.store.getSource());
  }

  onHide() {
    this._visible = false;
    this.menuBar?.close();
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
    this._syncDataMenus();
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
    this._disposeHints?.();
    this._diagPanel?.destroy();
    this.menuBar?.destroy();
    this._stopRecTimer();
    this.store.releaseLease('readout');
    this._unsub?.();
  }

  destroy() {
    this.dispose();
  }
}
