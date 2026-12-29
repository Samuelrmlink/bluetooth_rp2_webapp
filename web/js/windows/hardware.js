// The Hardware window: the pin broker's map, the ADC channels, PIO state, and
// an I2C bus scan -- the gateway's own GPIO, as opposed to the devices it talks to.
// Conforms to docs/PEX_UI_STANDARDS.md using the shared boot-loaded MenuBar with
// per-section visibility toggles under View (all supported sections visible by default).

import { adcRows, i2cForm, pinClass, pinTitle, summarise, fmtVolts, fmtCelsius, fmtI2cResults, pioView, pioProgLine } from '../hw.js';
import { MenuBar } from '../controls/menubar.js';

const POLL_MS = 5000;
const POLL_SLOW_MS = 12000;
const PIO_COLORS = ['#4fd07f', '#7eb6ff', '#e0b45c', '#d07adf', '#5ec8c8', '#e07a62'];

export const HW_SECTIONS = [
  { id: 'gpio', cls: '.hw-s-pins', label: 'Pins' },
  { id: 'pio',  cls: '.hw-s-pio',  label: 'PIO' },
  { id: 'adc',  cls: '.hw-s-adc',  label: 'ADC' },
  { id: 'i2c',  cls: '.hw-s-i2c',  label: 'I2C Scan' },
];

export class HardwareWindow {
  constructor(el, ctx) {
    this.app = ctx.app;
    this.ws = ctx.ws;
    this._el = el;
    this._scope = ctx.scope || '';
    this.pins = [];
    this.selected = null;
    this._timer = 0;
    this._autoRefresh = true;
    this._hasAdcReadAll = null;

    const savedHidden = this.app?.prefs?.hwHiddenSections;
    this._hiddenSections = new Set(Array.isArray(savedHidden) ? savedHidden : []);

    this.caps = undefined; // io.caps: undefined not asked yet, null not reported
    el.innerHTML = `
      <div class="hw-bar-host"></div>
      <div class="hw-body">
        <div class="dim hw-note" hidden></div>
        <section class="hw-s-pins" hidden><h4>Pins</h4><div class="hw-pins"></div><div class="hw-detail dim">Select a pin.</div></section>
        <section class="hw-s-pio" hidden><h4>PIO</h4><div class="hw-pio dim">…</div></section>
        <section class="hw-s-adc" hidden><h4>ADC</h4><div class="hw-adc kv-list"></div></section>
        <section class="hw-s-i2c" hidden><h4>I2C scan</h4>
          <form class="hw-i2c-form">
            <label>bus <input class="h-bus" type="number" min="0"></label>
            <label>sda <input class="h-sda" type="number" min="0"></label>
            <label>scl <input class="h-scl" type="number" min="0"></label>
            <button type="submit" class="pane-btn">Scan</button>
          </form>
          <div class="dim hw-i2c-note"></div><div class="hw-i2c"></div>
        </section>
      </div>`;

    this._barHost = el.querySelector('.hw-bar-host');
    this._note = el.querySelector('.hw-note');
    this._sum = document.createElement('span');
    this._sum.className = 'dim h-sum';
    this._sum.style.cssText = 'font-size:11px;padding:0 6px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;';
    this._grid = el.querySelector('.hw-pins');
    this._detail = el.querySelector('.hw-detail');
    this._pio = el.querySelector('.hw-pio');
    this._adc = el.querySelector('.hw-adc');
    this._i2c = el.querySelector('.hw-i2c');
    this._i2cNote = el.querySelector('.hw-i2c-note');
    this._f = { bus: el.querySelector('.h-bus'), sda: el.querySelector('.h-sda'), scl: el.querySelector('.h-scl') };

    this._initMenuBar();
    el.querySelector('.hw-i2c-form').addEventListener('submit', (e) => { e.preventDefault(); this.scanI2c(); });
  }

  _initMenuBar() {
    const id = this._scope ? `hardware${this._scope}` : 'hardware';
    const menus = [
      {
        id: 'data',
        label: 'Data',
        items: [
          { act: 'refresh', label: 'Refresh Now' },
          { act: 'auto-refresh', label: 'Auto-Refresh', check: true, keepOpen: true },
        ],
      },
      {
        id: 'view',
        label: 'View',
        items: [
          { group: 'Sections' },
          ...HW_SECTIONS.map((s) => ({
            act: `sec:${s.id}`,
            label: s.label,
            check: true,
            keepOpen: true,
            noPin: true,
          })),
          '-',
          { act: 'sec-all', label: 'Show All Sections', keepOpen: true, noPin: true },
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
    ];
    const opts = {
      id,
      prefKey: this._scope ? null : 'hwBar',
      menus,
      slots: { summary: this._sum },
      slotMeta: [{ id: 'slot:summary', label: 'Board summary', face: 'Summary' }],
      defaultLayout: { left: ['m:data', 'm:view'], center: [], right: ['slot:summary'] },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._menuStates(),
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.replaceChildren(this.menuBar.el);
    this.menuBar.sync();
  }

  _menuStates() {
    const m = new Map();
    m.set('auto-refresh', { checked: this._autoRefresh });
    for (const s of HW_SECTIONS) {
      const supported = this.caps === undefined ? true : !!this.caps?.[s.id];
      m.set(`sec:${s.id}`, {
        checked: !this._hiddenSections.has(s.id),
        disabled: !supported,
        hidden: this.caps !== undefined && !supported,
      });
    }
    m.set('sec-all', { disabled: this._hiddenSections.size === 0 });
    return m;
  }

  _persistSections() {
    if (!this._scope && this.app?.setPref) {
      this.app.setPref('hwHiddenSections', [...this._hiddenSections]);
    }
  }

  _applySectionVisibility() {
    for (const s of HW_SECTIONS) {
      const el = this._el.querySelector(s.cls);
      if (!el) continue;
      const supported = !!this.caps?.[s.id];
      el.hidden = !supported || this._hiddenSections.has(s.id);
    }
    this.menuBar?.sync();
  }

  _sectionVisible(id) {
    return !!this.caps?.[id] && !this._hiddenSections.has(id);
  }

  _onMenuAction(act) {
    if (act === 'refresh') { this.refresh(); return; }
    if (act === 'auto-refresh') {
      this._autoRefresh = !this._autoRefresh;
      this._syncTimer();
      this.menuBar?.sync();
      return;
    }
    if (act === 'sec-all') {
      this._hiddenSections.clear();
      this._persistSections();
      this._applySectionVisibility();
      this.refresh();
      return;
    }
    if (act.startsWith('sec:')) {
      const id = act.slice(4);
      const wasHidden = this._hiddenSections.has(id);
      if (wasHidden) this._hiddenSections.delete(id);
      else this._hiddenSections.add(id);
      this._persistSections();
      this._applySectionVisibility();
      if (wasHidden && this.ws?.connected && this.caps?.[id]) {
        if (id === 'gpio') this.refreshPins();
        else if (id === 'pio') this.refreshPio();
        else if (id === 'adc') this.refreshAdc();
      }
    }
  }

  _pollIntervalMs() {
    const t = this.ws?.transport;
    return (t === 'ble' || t === 'serial' || this.ws?._node) ? POLL_SLOW_MS : POLL_MS;
  }

  _syncTimer() {
    clearInterval(this._timer);
    this._timer = 0;
    if (this._shown && this._autoRefresh) {
      this._timer = setInterval(() => this.refresh(), this._pollIntervalMs());
      this._timer.unref?.();
    }
  }

  onShow() {
    this._shown = true;
    this.refresh();
    this._syncTimer();
  }

  onHide() {
    this._shown = false;
    this.menuBar?.close();
    clearInterval(this._timer);
    this._timer = 0;
  }

  dispose() {
    this.onHide();
    this.menuBar?.destroy();
  }

  onConnect() {
    this.caps = undefined;
    this._hasAdcReadAll = null;
    if (this._shown) this.refresh();
  }

  async refresh() {
    if (!this.ws.connected) return;
    if (this.caps === undefined) await this.loadCaps();
    const c = this.caps;
    if (!c) return;
    if (this._sectionVisible('gpio')) this.refreshPins();
    if (this._sectionVisible('adc')) this.refreshAdc();
    if (this._sectionVisible('pio')) this.refreshPio();
  }

  async loadCaps() {
    let caps = null;
    let why = '';
    try {
      caps = await this.ws.call('io.caps');
    } catch (e) {
      why = e.code === 'unknown_op' || /unknown_op/.test(e.message)
        ? 'This firmware does not report its I/O (no io.caps); update it to use this window.'
        : `io.caps: ${e.message}`;
    }
    this.caps = caps;
    this._applySectionVisibility();
    this._note.hidden = !!caps;
    this._note.textContent = why;
    if (!caps) { this._sum.textContent = ''; return; }
    const form = i2cForm(caps);
    if (form) {
      for (const k of ['bus', 'sda', 'scl']) {
        this._f[k].max = String(form[k].max);
        if (this._f[k].value === '') this._f[k].value = String(form[k].value);
      }
    }
    this._sum.textContent = [caps.mcu, caps.board].filter(Boolean).join(' · ');
  }

  async refreshPins() {
    try {
      this.pins = (await this.ws.call('pins.map')).pins || [];
    } catch (e) {
      this._sum.textContent = `pins.map: ${e.message}`;
      return;
    }
    const s = summarise(this.pins);
    const who = [this.caps?.mcu, this.caps?.board].filter(Boolean).join(' · ');
    this._sum.textContent = `${who ? `${who} · ` : ''}${s.total} pins · ${s.free} free · ${s.claimed} claimed · ${s.reserved} reserved`;
    this._grid.replaceChildren(...this.pins.map((p) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'pin';
      b.dataset.state = pinClass(p);
      b.title = pinTitle(p);
      b.textContent = p.pin;
      if (p.pin === this.selected) b.setAttribute('aria-pressed', 'true');
      if (p.state === 'reserved') b.disabled = true;
      else b.addEventListener('click', () => { this.selected = p.pin; this.refreshPins(); });
      return b;
    }));
    this._renderDetail();
  }

  _renderDetail() {
    const p = this.pins.find((x) => x.pin === this.selected);
    if (!p) { this._detail.textContent = 'Select a pin.'; return; }
    const line = document.createElement('span');
    line.textContent = `${pinTitle(p)}  `;
    const acts = [
      ['Read', async () => {
        const r = await this.ws.call('gpio.get', { pin: p.pin });
        line.textContent = `GPIO ${p.pin} reads ${r.value ? 'high' : 'low'}  `;
      }],
      ['Set high', () => this.ws.call('gpio.set', { pin: p.pin, value: true })],
      ['Set low', () => this.ws.call('gpio.set', { pin: p.pin, value: false })],
      ['Release', () => this.ws.call('pins.release', { pin: p.pin }).then(() => this.refreshPins())],
    ];
    this._detail.replaceChildren(line, ...acts.map(([label, fn]) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'pane-btn';
      b.textContent = label;
      b.addEventListener('click', () => Promise.resolve(fn()).catch((e) => { line.textContent = `GPIO ${p.pin}: ${e.message}  `; }));
      return b;
    }));
  }

  async refreshPio() {
    let view;
    try {
      view = pioView(await this.ws.call('pio.status'));
    } catch (e) {
      this._pio.textContent = `pio.status: ${e.message}`;
      return;
    }
    const owners = [];
    for (const b of view.blocks) {
      for (const p of b.programs) if (!owners.includes(p.owner)) owners.push(p.owner);
    }
    const head = document.createElement('div');
    head.textContent = view.summary;
    const kids = [head];
    for (const b of view.blocks) kids.push(this._pioBlock(b, owners));
    this._pio.replaceChildren(...kids);
  }

  _pioBlock(b, owners) {
    const box = document.createElement('div');
    box.className = 'hw-pio-block';
    const title = document.createElement('div');
    const base = b.gpio_base < 0 ? 'base unset' : `base ${b.gpio_base}`;
    title.textContent = `PIO ${b.pio} · ${base} · ${b.instr_used} used · ${b.instr_free} free · map 0x${b.instr_map.toString(16).padStart(8, '0')}`;
    const map = document.createElement('div');
    map.className = 'hw-pio-map';
    b.cells.forEach((c, i) => {
      if (i && i % 8 === 0) {
        const gap = document.createElement('span');
        gap.className = 'hw-pio-gap';
        map.appendChild(gap);
      }
      const cell = document.createElement('span');
      cell.className = 'hw-pio-cell' + (c.prot ? ' prot' : '');
      cell.title = c.taken ? `word ${c.word} · ${c.owner}${c.prot ? ' · protected' : ''}` : `word ${c.word} free`;
      if (c.taken) {
        const slot = owners.indexOf(c.owner);
        cell.style.background = PIO_COLORS[(slot < 0 ? 0 : slot) % PIO_COLORS.length];
      }
      map.appendChild(cell);
    });
    const sms = document.createElement('div');
    sms.textContent = b.sms.map((s) => (s.free ? `SM ${s.sm} free` : `SM ${s.sm} ${s.owners.join('+') || 'taken'}`)).join(' · ');
    const irq = document.createElement('div');
    const flags = b.irq.length
      ? b.irq.map((f) => (f.owners.length ? `IRQ ${f.flag} ${f.owners.join('+')}` : `IRQ ${f.flag}`)).join(', ')
      : 'IRQ flags free';
    const cpu = b.irq_lines.length ? b.irq_lines.map((l) => `CPU IRQ ${l}`).join(', ') : 'CPU IRQ lines free';
    irq.textContent = `${flags} · ${cpu}`;
    const progs = document.createElement('div');
    progs.className = 'hw-pio-progs';
    if (!b.programs.length) {
      const empty = document.createElement('div');
      empty.textContent = 'no program loaded';
      progs.appendChild(empty);
    } else {
      for (const p of b.programs) {
        const line = document.createElement('div');
        line.className = 'hw-pio-prog';
        line.textContent = pioProgLine(p);
        progs.appendChild(line);
      }
    }
    box.append(title, map, sms, irq, progs);
    return box;
  }

  async refreshAdc() {
    const rows = adcRows(this.caps);
    let batchMap = null;
    if (this._hasAdcReadAll !== false && rows.some((c) => !c.reserved)) {
      try {
        const res = await this.ws.call('adc.read_all', {});
        const list = Array.isArray(res) ? res : (res?.channels || res?.readings || null);
        if (Array.isArray(list)) {
          batchMap = new Map();
          for (const item of list) {
            if (!item || typeof item !== 'object') continue;
            const ch = item.channel ?? item.ch;
            if (ch != null) batchMap.set(Number(ch), item);
          }
          this._hasAdcReadAll = true;
        }
      } catch (e) {
        if (e?.code === 'unknown_op' || e?.code === 'unsupported' || /unknown_op|unknown op/i.test(String(e?.message || ''))) {
          this._hasAdcReadAll = false;
        }
      }
    }
    const frag = document.createDocumentFragment();
    for (const c of rows) {
      const k = document.createElement('div');
      k.className = 'k';
      k.textContent = c.name;
      const v = document.createElement('div');
      v.className = 'v';
      if (c.reserved) {
        k.classList.add('dim');
        v.className = 'v dim';
        v.textContent = `reserved: ${c.reserved}`;
      } else {
        try {
          const r = batchMap?.get(Number(c.ch)) || await this.ws.call('adc.read', { channel: c.ch });
          if (r?.error) {
            v.textContent = String(r.error);
          } else {
            v.textContent = c.temp ? `${fmtCelsius(r.celsius)}   ${fmtVolts(r.volts)}` : `${fmtVolts(r.volts)}   raw ${r.raw}`;
          }
        } catch (e) {
          v.textContent = e.message;
        }
      }
      frag.append(k, v);
    }
    this._adc.replaceChildren(frag);
  }

  async scanI2c() {
    this._i2cNote.textContent = 'scanning…';
    try {
      const r = await this.ws.call('i2c.scan', {
        id: Number(this._f.bus.value), sda: Number(this._f.sda.value), scl: Number(this._f.scl.value),
      });
      const { list, note } = fmtI2cResults(r.found);
      this._i2cNote.textContent = `bus ${r.bus} · sda ${r.sda} · scl ${r.scl} — ${note}`;
      this._i2c.replaceChildren(...list.map((d) => {
        const s = document.createElement('span');
        s.className = 'addr';
        s.textContent = d.hex;
        return s;
      }));
    } catch (e) {
      this._i2cNote.textContent = e.message;
      this._i2c.replaceChildren();
    }
  }
}
