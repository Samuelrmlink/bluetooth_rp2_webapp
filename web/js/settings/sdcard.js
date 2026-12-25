// Settings -> SD card. Shown only when the firmware was built with one
// (sys.info lists the `sd` module). Status from GET /api/sd (every 2 s, every
// 500 ms while a format runs), the card and its filesystem, Format (with the
// cluster choices the board would accept, what the choice comes to, and a
// confirmation naming the card), and a speed bench. The files themselves are
// in the editor, under its top-level sd/ folder. docs/sd.md.
import { makeSection, kvRows, setNote, PolledSection } from './common.js';
import { sdStatus, sdFormat, sdBench, sdSetBus } from '../fs.js';
import { CLUSTERS, defaultFs, defaultCluster, derive, fmtBytes, fmtCluster, fmtDuration } from './sd-format.js';

const STATE_TEXT = {
  ok: 'ready',
  none: 'no card',
  settling: 'card inserted, settling…',
  error: 'card present but not readable — unformatted (format it below), or not answering',
  formatting: 'formatting…',
};

export function sdRows(s) {
  const c = s.card;
  const cid = c?.cid;
  const g = s.mounted ? s.geom : null;
  const fsLabel = s.mounted && s.fs && s.fs !== '-' ? String(s.fs).toUpperCase() : null;
  const clusterText = g?.cluster_bytes
    ? `${fmtCluster(g.cluster_bytes)} (${g.sectors_per_cluster} sectors/cluster · ${g.sector_bytes || 512} B/sector)`
    : null;
  const geomText = g?.clusters
    ? `${g.clusters.toLocaleString()} clusters${g.fat_sectors ? ` · FAT ${fmtBytes(g.fat_sectors * (g.sector_bytes || 512))}${g.n_fats > 1 ? ` × ${g.n_fats}` : ''}` : ''}`
    : null;
  const busBase = s.bus?.width
    ? `${s.bus.type.toUpperCase()} ${s.bus.width}-bit · ${(s.bus.clock_khz / 1000).toFixed(1)} MHz`
    : s.bus?.type?.toUpperCase();
  const busText = busBase && s.bus?.reboot_required && s.bus?.configured
    ? `${busBase} (reboot -> ${String(s.bus.configured).toUpperCase()})`
    : busBase;
  return [
    ['State', STATE_TEXT[s.state] || s.state],
    ['Card', c ? `${c.type} · ${fmtBytes(c.bytes)}` : null],
    ['Made by', cid ? `${cid.oem} "${cid.name}" rev ${cid.rev} · ${cid.date} · serial ${cid.serial}` : null],
    ['Filesystem', fsLabel],
    ['Cluster', clusterText],
    ['Geometry', geomText],
    ['Space', s.mounted ? `${fmtBytes(s.free)} free of ${fmtBytes(s.total)}` : null],
    ['Bus', busText],
  ];
}

export class SdCardSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-sd', 15000, {
      topics: ['sd.state', 'sd.progress'],
      interest: ['fs'],
    });
    const d = makeSection(this.id, 'SD card', `
      <div class="kv-list sdc-status"></div>
      <div class="dim">The card's files are in the editor, under <code>sd/</code>.</div>
      <div class="sdc-bus-wrap" hidden>
        <hr>
        <div class="row"><strong>Bus mode</strong></div>
        <div class="row"><label for="sd-bus">Interface</label>
          <select id="sd-bus">
            <option value="sdio">SDIO (4-bit PIO · faster)</option>
            <option value="spi">SPI (1-bit · saves PIO &amp; DMA)</option>
          </select></div>
        <div class="dim sdc-bus-hint">SPI frees 2 PIO state machines and 4 DMA channels. Takes effect on reboot (SPI → SDIO also requires a power cycle or reseating the card).</div>
        <div class="row">
          <button type="button" class="pane-btn sdc-bus-save">Save</button>
          <button type="button" class="pane-btn sdc-bus-reboot">Save &amp; reboot</button>
        </div>
        <div class="dim sdc-bus-note"></div>
      </div>
      <hr>
      <form class="sdc-format">
        <div class="row"><strong>Format</strong></div>
        <div class="row"><label for="sd-fs">Filesystem</label>
          <select id="sd-fs"><option value="fat32">FAT32</option><option value="exfat">exFAT</option></select></div>
        <div class="row"><label for="sd-cluster">Cluster</label><select id="sd-cluster"></select></div>
        <div class="dim sdc-derived"></div>
        <div class="row"><button type="submit" class="pane-btn sdc-format-go">Format…</button></div>
        <progress class="sdc-progress" max="100" value="0" hidden></progress>
      </form>
      <hr>
      <div class="row"><strong>Speed</strong><span class="spacer"></span>
        <button type="button" class="pane-btn sdc-bench-go">Run 10 MB bench</button></div>
      <div class="dim sdc-bench"></div>
      <div class="dim sdc-note"></div>`);
    this._d = d;
    d.hidden = true;                      // until sys.info says the module is there
    const q = (s) => d.querySelector(s);
    Object.assign(this, {
      _status: q('.sdc-status'), _form: q('.sdc-format'), _fs: q('#sd-fs'), _cluster: q('#sd-cluster'),
      _derived: q('.sdc-derived'), _go: q('.sdc-format-go'), _bar: q('.sdc-progress'), _bench: q('.sdc-bench'),
      _benchGo: q('.sdc-bench-go'), _note: q('.sdc-note'),
      _busWrap: q('.sdc-bus-wrap'), _busSel: q('#sd-bus'),
      _busSave: q('.sdc-bus-save'), _busReboot: q('.sdc-bus-reboot'), _busNote: q('.sdc-bus-note'),
    });
    this.st = null;
    this._seeded = false;
    this._fs.addEventListener('change', () => { this._fillClusters(); this._showDerived(); });
    this._cluster.addEventListener('change', () => this._showDerived());
    this._form.addEventListener('submit', (e) => { e.preventDefault(); this._format(); });
    this._benchGo.addEventListener('click', () => this._runBench());
    this._busSave.addEventListener('click', () => this._setBus(false));
    this._busReboot.addEventListener('click', () => this._setBus(true));
  }

  _fillClusters() {
    const fs = this._fs.value;
    const bytes = this.st?.card?.bytes || 0;
    const want = Number(this._cluster.value) || defaultCluster(fs, bytes);
    this._cluster.replaceChildren(...CLUSTERS[fs].map((c) => {
      const o = document.createElement('option');
      o.value = String(c);
      const d = bytes ? derive(fs, c, bytes) : { ok: true };
      o.disabled = !d.ok;
      o.textContent = `${fmtCluster(c)}${c === defaultCluster(fs, bytes) ? ' (default)' : ''}${d.ok ? '' : ' — not on this card'}`;
      return o;
    }));
    const pick = CLUSTERS[fs].includes(want) && !(bytes && !derive(fs, want, bytes).ok) ? want : defaultCluster(fs, bytes);
    this._cluster.value = String(pick);
  }

  _showDerived() {
    const bytes = this.st?.card?.bytes;
    if (!bytes) { this._derived.textContent = 'no card'; return; }
    const d = derive(this._fs.value, Number(this._cluster.value), bytes);
    this._derived.textContent = d.ok
      ? `${d.clusters.toLocaleString()} clusters · FAT ${fmtBytes(d.fatBytes)} · about ${fmtDuration(d.estSeconds)}`
      : d.why;
  }

  async _wsCallOrFallback(op, params, fallback) {
    if (this.ws && typeof this.ws.call === 'function') {
      try {
        const r = await this.ws.call(op, params);
        return { ok: true, ...r };
      } catch (e) {
        if (e?.code !== 'unknown_op') {
          return { ok: false, error: e?.message || String(e), status: e?.code === 'unknown_op' ? 404 : 500 };
        }
      }
    }
    return fallback();
  }

  async _format() {
    const c = this.st?.card;
    if (!c) { setNote(this._note, 'no card to format', true); return; }
    const fs = this._fs.value;
    const cluster = Number(this._cluster.value);
    const name = c.cid ? `${c.cid.oem} "${c.cid.name}" (${fmtBytes(c.bytes)})` : `the ${fmtBytes(c.bytes)} card`;
    if (!confirm(`Format ${name} as ${fs.toUpperCase()} with ${fmtCluster(cluster)} clusters?\n\nEverything on the card is erased.`)) return;
    const r = await this._wsCallOrFallback('sd.format', { fs, cluster }, () => sdFormat(fs, cluster));
    setNote(this._note, r.ok ? 'formatting…' : `format: ${r.error}`, !r.ok);
    this.soon();
  }

  async _runBench() {
    const r = await this._wsCallOrFallback('sd.bench', { mb: 10 }, () => sdBench(10));
    setNote(this._note, r.ok ? 'bench running…' : `bench: ${r.error}`, !r.ok);
    this.soon();
  }

  async _setBus(reboot) {
    const bus = this._busSel.value;
    const active = this.st?.bus?.type;
    if (reboot && bus !== active && !confirm(`Switch SD card bus to ${bus.toUpperCase()} and reboot the board now?`)) return;
    const r = await this._wsCallOrFallback('sd.set_bus', { bus, reboot: !!reboot }, () => sdSetBus(bus, reboot));
    if (!r.ok) {
      setNote(this._busNote, `bus mode: ${r.error}`, true);
      return;
    }
    if (r.rebooting) {
      setNote(this._busNote, `saved ${bus.toUpperCase()} — rebooting…`);
    } else if (r.reboot_required) {
      setNote(this._busNote, `saved ${bus.toUpperCase()} — reboot to apply`);
    } else {
      setNote(this._busNote, `using ${bus.toUpperCase()}`);
    }
    this.soon();
  }

  async poll() {
    const s = await this._wsCallOrFallback('sd.status', {}, () => sdStatus());
    if (!s.ok) {
      setNote(this._note, s.status === 404 ? 'this firmware has no SD card support' : `status: ${s.error}`, true);
      return;
    }
    this.st = s;
    kvRows(this._status, sdRows(s));
    const modes = Array.isArray(s.bus?.modes) ? s.bus.modes : [];
    const dual = modes.length > 1;
    this._busWrap.hidden = !dual;
    if (dual) {
      const cfg = s.bus.configured || s.bus.type || 'sdio';
      if (document.activeElement !== this._busSel) this._busSel.value = cfg;
      if (s.bus.reboot_required) {
        setNote(this._busNote, `saved ${cfg.toUpperCase()} — reboot to switch from ${(s.bus.type || '').toUpperCase()}`);
      } else if (!this._busNote.textContent.includes('rebooting')) {
        setNote(this._busNote, '');
      }
    }
    if (!this._seeded && s.card) {
      this._fs.value = s.defaults?.fs || defaultFs(s.card.bytes);
      this._seeded = true;
    }
    if (document.activeElement !== this._cluster && document.activeElement !== this._fs) this._fillClusters();
    this._showDerived();
    const f = s.format || {};
    const running = f.state === 'running';
    this._go.disabled = running || !s.card;
    this._bar.hidden = !running && f.state !== 'done';
    if (f.total) this._bar.value = Math.min(100, Math.round((100 * f.done) / f.total));
    if (running) setNote(this._note, `formatting: ${f.phase}…`);
    else if (f.state === 'done' && this._note.textContent.startsWith('formatting')) setNote(this._note, `formatted as ${f.fs}`);
    else if (f.state === 'error') setNote(this._note, `format failed: ${f.error}`, true);
    const b = s.bench || {};
    this.every = (running || b.state === 'running') ? 1000 : 15000;
    this._benchGo.disabled = b.state === 'running' || s.state !== 'ok';
    setNote(this._bench, b.state === 'running' ? `running… ${b.done_kb} KB written`
      : b.state === 'done' ? `write ${fmtBytes(b.write_kBps * 1000)}/s · read ${fmtBytes(b.read_kBps * 1000)}/s · longest card busy ${(b.card_busy_max_us / 1000).toFixed(0)} ms`
        : b.state === 'error' ? `bench failed: ${b.error}` : '', b.state === 'error');
  }
}
