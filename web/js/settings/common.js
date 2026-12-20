// Shared bits for Settings sections: the <details> shell, key/value rows,
// and polling that runs only while a section is actually on screen.

export function makeSection(id, title, bodyHtml) {
  const d = document.createElement('details');
  d.className = 'sect';
  d.id = id;
  d.innerHTML = `<summary>${title}</summary><div class="sect-body">${bodyHtml}</div>`;
  document.getElementById('settings-body').appendChild(d);
  return d;
}

// Rows of label/value, as text -- values come off the air or the device.
export function kvRows(el, rows) {
  const frag = document.createDocumentFragment();
  for (const [k, v] of rows) {
    const kd = document.createElement('div');
    kd.className = 'k';
    kd.textContent = k;
    const vd = document.createElement('div');
    vd.className = 'v';
    vd.textContent = v ?? '—';
    frag.append(kd, vd);
  }
  el.replaceChildren(frag);
}

// A status line. `bad` draws it in red; a later ordinary note clears that.
export function setNote(el, text, bad) {
  if (!el) return;
  el.textContent = text || '';
  el.classList.toggle('err', !!bad && !!text);
}

export function button(label, onClick) {
  const b = document.createElement('button');
  b.type = 'button';
  b.className = 'pane-btn';
  b.textContent = label;
  b.addEventListener('click', onClick);
  return b;
}

// A section base: `poll()` runs on open and every `every` ms while the
// section is expanded in an open Settings panel, never otherwise.
// Static sections pass `Infinity` (fetch once on expand + after user mutation
// via `soon()`). Live sections pass `{ topics, interest }` to react to push
// events and declare visibility-gated topic interests.
export class PolledSection {
  constructor(app, settings, id, every, opts = {}) {
    this.app = app;
    this.settings = settings;
    this.id = id;
    this.every = every;
    this._pushTopics = Array.isArray(opts.topics) ? opts.topics : [];
    this._interestTopics = Array.isArray(opts.interest) ? opts.interest : [];
    this._last = -Infinity;
    this._busy = false;
    this._wasVisible = false;
    this._boundWs = null;
    this._pushOffs = [];
  }

  // The board Settings is aimed at. Local uses the page socket. A remote
  // board uses its own, opened when that board is picked.
  get ws() {
    return this.app.settingsSocket();
  }

  _effectiveEvery() {
    if (!Number.isFinite(this.every)) return Infinity;
    const t = this.ws?.transport;
    return (t === 'ble' || t === 'serial' || this.ws?._node)
      ? Math.max(this.every, this.every * 2)
      : this.every;
  }

  _bindPush() {
    this._unbindPush();
    const sock = this.ws;
    if (!sock) return;
    this._boundWs = sock;
    if (this._interestTopics.length) {
      sock.setInterest?.(`sect:${this.id}`, this._interestTopics);
    }
    for (const topic of this._pushTopics) {
      const off = sock.on?.(topic, (data) => {
        if (typeof this.onPush === 'function') this.onPush(topic, data);
        this.soon();
      }, { passive: true });
      if (typeof off === 'function') this._pushOffs.push(off);
    }
  }

  _unbindPush() {
    for (const off of this._pushOffs) {
      try { off(); } catch {}
    }
    this._pushOffs.length = 0;
    if (this._boundWs && this._interestTopics.length) {
      this._boundWs.clearInterest?.(`sect:${this.id}`);
    }
    this._boundWs = null;
  }

  _onSectionShow() {
    this._last = -Infinity;
    this._bindPush();
  }

  _onSectionHide() {
    this._unbindPush();
  }

  render(t) {
    const vis = this.settings.sectionVisible(this.id);
    if (!vis) {
      if (this._wasVisible) {
        this._wasVisible = false;
        this._onSectionHide();
      }
      return;
    }
    if (!this._wasVisible) {
      this._wasVisible = true;
      this._onSectionShow();
    } else if (this._boundWs !== this.ws) {
      this._bindPush();
    }
    if (this._busy || !this.ws.connected) return;
    if (t - this._last < this._effectiveEvery()) return;
    this._last = t;
    this._busy = true;
    Promise.resolve(this.poll()).catch(() => {}).finally(() => { this._busy = false; });
  }

  onModalClose() {
    if (this._wasVisible) {
      this._wasVisible = false;
      this._onSectionHide();
    }
  }

  dispose() {
    this._wasVisible = false;
    this._unbindPush();
  }

  // After an action, show its effect without waiting out the interval.
  soon() { this._last = -Infinity; }
}
