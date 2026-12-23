// Settings -> Crash & event logs (CONFIG_SD_CRASHLOG).
// Shown only when the firmware lists the `crashlog` module in sys.info.
// Configures cfg/crashlog.json via crashlog.get / crashlog.set, writes
// synthetic test reports (crashlog.test), opens sd/crash_reports/ in the
// Editor, and clears saved reports (crashlog.clear).
import { makeSection, kvRows, setNote, PolledSection } from './common.js';
import { fmtBytes } from './sd-format.js';

const CATS = [
  ['fault', 'Faults (watchdog / HardFault)'],
  ['wifi',  'Wi-Fi (drops, scan/join timeouts, BT windows)'],
  ['radio', 'Radio (CYW43 ioctl/stall, loop stalls)'],
  ['wg',    'WireGuard & uplinks (peer/confirm loss, failover)'],
  ['eth',   'Ethernet (W5500 link/DHCP/chip errors)'],
  ['bt',    'Bluetooth LE (supervision/GATT timeouts)'],
  ['usb',   'USB Host (dead endpoints, resets, timeout bursts)'],
];

export class CrashlogSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-crashlog', Infinity);
    const catHtml = CATS.map(([k, label]) => `
      <div class="row">
        <label for="cl-cat-${k}">${label}</label>
        <input id="cl-cat-${k}" type="checkbox" data-cat="${k}">
      </div>`).join('');

    const d = makeSection(this.id, 'Crash & event logs', `
      <div class="kv-list cl-status"></div>
      <hr>
      <form class="cl-form">
        <div class="row">
          <label for="cl-enabled"><strong>Enable SD crash &amp; event logging</strong></label>
          <input id="cl-enabled" type="checkbox">
        </div>
        <div class="dim">Categories written under <code>sd/crash_reports/&lt;category&gt;/</code>:</div>
        ${catHtml}
        <div class="row">
          <label for="cl-max">Max reports per category</label>
          <input id="cl-max" type="number" min="5" max="500" step="1" inputmode="numeric" style="width:76px">
        </div>
        <div class="row">
          <label for="cl-cool">Cooldown (s)</label>
          <input id="cl-cool" type="number" min="0" max="3600" step="1" inputmode="numeric" style="width:76px" title="Per-category rate limit (faults are exempt)">
          <span class="dim">faults exempt</span>
        </div>
        <div class="row">
          <button type="submit" class="pane-btn cl-save">Save</button>
          <button type="button" class="pane-btn cl-test">Write test report</button>
          <button type="button" class="pane-btn cl-open">Open <code>sd/crash_reports/</code> in Editor</button>
          <button type="button" class="pane-btn cl-clear">Clear reports…</button>
        </div>
      </form>
      <div class="dim cl-note"></div>`);
    this._d = d;
    d.hidden = true; // until sys.info lists `crashlog`

    const q = (s) => d.querySelector(s);
    this._status  = q('.cl-status');
    this._form    = q('.cl-form');
    this._enabled = q('#cl-enabled');
    this._max     = q('#cl-max');
    this._cool    = q('#cl-cool');
    this._saveBtn = q('.cl-save');
    this._testBtn = q('.cl-test');
    this._openBtn = q('.cl-open');
    this._clearBtn = q('.cl-clear');
    this._note    = q('.cl-note');
    this._cats    = Object.fromEntries(CATS.map(([k]) => [k, q(`#cl-cat-${k}`)]));
    this._dir     = 'sd/crash_reports';
    this._dirty   = false;
    this._seeded  = false;

    const markDirty = () => { this._dirty = true; };
    this._enabled.addEventListener('change', markDirty);
    this._max.addEventListener('input', markDirty);
    this._cool.addEventListener('input', markDirty);
    for (const cb of Object.values(this._cats)) cb.addEventListener('change', markDirty);

    this._form.addEventListener('submit', (e) => { e.preventDefault(); this._save(); });
    this._testBtn.addEventListener('click', () => this._writeTest());
    this._openBtn.addEventListener('click', () => this._openInEditor());
    this._clearBtn.addEventListener('click', () => this._clearAll());
  }

  _applyState(r) {
    if (!r) return;
    if (r.dir) this._dir = r.dir;
    const st = r.stats || {};
    const pc = st.per_cat || {};
    const sdText = r.sd_ready
      ? `ready (${fmtBytes(r.sd_free_bytes || 0)} free)`
      : 'not ready';
    const counts = `${st.written ?? 0} written · ${st.pending ?? 0} pending · ${st.suppressed ?? 0} suppressed · ${st.dropped ?? 0} dropped`;
    const perCat = CATS.map(([k]) => `${k} ${pc[k] ?? 0}`).join(' · ');
    kvRows(this._status, [
      ['SD card', r.clearing ? `${sdText} · clearing…` : sdText],
      ['Session', counts],
      ['By category', perCat],
      ['Directory', `${this._dir}/`],
    ]);

    const c = r.config;
    if (c && (!this._seeded || !this._dirty)) {
      this._enabled.checked = !!c.enabled;
      const cats = c.categories || {};
      for (const [k, cb] of Object.entries(this._cats)) cb.checked = !!cats[k];
      this._max.value = String(c.max_per_cat ?? 50);
      this._cool.value = String(c.cooldown_s ?? 30);
      this._seeded = true;
    }
    this._clearBtn.disabled = !r.sd_ready || !!r.clearing;
    this.every = r.clearing ? 2000 : Infinity;
  }

  async poll() {
    try {
      const r = await this.ws.call('crashlog.get', {});
      this._applyState(r);
    } catch (e) {
      setNote(this._note, `crashlog.get: ${e.message || e}`, true);
    }
  }

  async _save() {
    const maxPerCat = Number(this._max.value);
    const cooldownS = Number(this._cool.value);
    if (!Number.isInteger(maxPerCat) || maxPerCat < 5 || maxPerCat > 500) {
      setNote(this._note, 'Max reports per category must be 5..500', true);
      return;
    }
    if (!Number.isInteger(cooldownS) || cooldownS < 0 || cooldownS > 3600) {
      setNote(this._note, 'Cooldown must be 0..3600 seconds', true);
      return;
    }
    const categories = {};
    for (const [k, cb] of Object.entries(this._cats)) categories[k] = !!cb.checked;
    this._saveBtn.disabled = true;
    try {
      const r = await this.ws.call('crashlog.set', {
        enabled: !!this._enabled.checked,
        categories,
        max_per_cat: maxPerCat,
        cooldown_s: cooldownS,
      });
      this._dirty = false;
      this._applyState(r);
      setNote(this._note, 'Saved to cfg/crashlog.json');
    } catch (e) {
      setNote(this._note, `Save failed: ${e.message || e}`, true);
    } finally {
      this._saveBtn.disabled = false;
    }
  }

  async _writeTest() {
    this._testBtn.disabled = true;
    try {
      const r = await this.ws.call('crashlog.test', { category: 'wifi' });
      setNote(this._note, r.sd_ready
        ? `Queued test report under ${this._dir}/${r.category}/`
        : 'Queued test report (will write when SD card is ready)');
      this.soon();
    } catch (e) {
      setNote(this._note, `Test failed: ${e.message || e}`, true);
    } finally {
      this._testBtn.disabled = false;
    }
  }

  _openInEditor() {
    this.settings.close?.();
    this.app.revealPath?.(this._dir || 'sd/crash_reports');
  }

  async _clearAll() {
    if (!confirm(`Delete all saved crash & event reports under ${this._dir}/?`)) return;
    this._clearBtn.disabled = true;
    try {
      await this.ws.call('crashlog.clear', { category: 'all' });
      setNote(this._note, 'Clearing reports on SD card…');
      this.soon();
    } catch (e) {
      setNote(this._note, `Clear failed: ${e.message || e}`, true);
      this._clearBtn.disabled = false;
    }
  }
}
