// Standardized multi-group draggable & keyboard-rearrangeable block-cards control.
// Dual keyboard contract (nav.js / keys.js):
//   1. Space grab/drop: Space grabs focused card (.is-grabbed, aria-grabbed="true",
//      data-nav-editing="1"); ↑/k & ↓/j move slots across groups; ←/h & →/l jump
//      groups; Space/Enter drops; Esc cancels & restores snapshot.
//   2. Ctrl+Arrow / Ctrl+hjkl: moves focused card immediately without grabbing.

const toNodes = (v) => (!v ? [] : Array.isArray(v) ? v.filter(Boolean) : [v]);
const addCls = (el, cls) => { if (el && cls) for (const c of String(cls).split(/\s+/)) if (c) el.classList.add(c); };
const setData = (el, ds) => { if (el && ds) for (const [k, v] of Object.entries(ds)) if (v != null) el.dataset[k] = String(v); };
const mk = (tag, cls, text) => {
  const el = document.createElement(tag);
  if (cls) el.className = cls;
  if (text !== undefined) el.textContent = text;
  return el;
};

const KEY_DIRS = {
  ArrowUp: 'up', KeyK: 'up', k: 'up', K: 'up',
  ArrowDown: 'down', KeyJ: 'down', j: 'down', J: 'down',
  ArrowLeft: 'left', KeyH: 'left', h: 'left', H: 'left',
  ArrowRight: 'right', KeyL: 'right', l: 'right', L: 'right',
};
const keyDir = (e) => KEY_DIRS[e.code] || KEY_DIRS[e.key] || null;
const refreshHints = () => { if (typeof window !== 'undefined') window.__btgwApp?.keys?.refreshHint?.(); };
const INNER_CTRL = 'button, input, select, textarea, a';

export class BlockGroups {
  constructor(opts = {}) {
    this._groups = [];
    this._items = [];
    this._o = { showMoveButtons: true, emptyText: 'Drop items here', ...opts };
    this._grabbedId = null;
    this._grabSnap = null;
    this._draggingId = null;
    this._rebuilding = false;
    this._pending = null;

    this.el = opts.container || mk('div', 'bg-groups');
    this.el.classList.add('bg-groups');

    this._evs = [
      ['click', (e) => this._onClick(e)],
      ['keydown', (e) => this._onKeyDown(e)],
      ['focusout', (e) => this._onFocusOut(e)],
      ['dragstart', (e) => this._onDragStart(e)],
      ['dragover', (e) => this._onDragOver(e)],
      ['dragleave', (e) => { if (this._draggingId && !this.el.contains(e.relatedTarget)) this._clearMarks(); }],
      ['drop', (e) => this._onDrop(e)],
      ['dragend', () => { this._endDrag(); this._flushPending(); this._o.onInteractEnd?.(); }],
    ];
    for (const [ev, fn] of this._evs) this.el.addEventListener(ev, fn);
    this.setState({ groups: opts.groups || [], items: opts.items || [] });
  }

  get grabbedId() { return this._grabbedId; }
  get isDragging() { return this._draggingId !== null; }
  getItems() { return this._items.map((it) => ({ ...it })); }
  getGroupItems(groupId) { return this._items.filter((it) => it.group === groupId).map((it) => ({ ...it })); }

  _normalize(items) {
    const buckets = new Map(this._groups.map((g) => [g.id, []]));
    const fb = this._groups[0]?.id ?? '';
    for (const raw of items || []) {
      if (!raw || raw.id == null) continue;
      const gId = buckets.has(raw.group) ? raw.group : fb;
      if (buckets.has(gId)) buckets.get(gId).push({ ...raw, id: String(raw.id), group: gId });
    }
    return this._groups.flatMap((g) => buckets.get(g.id));
  }

  setState({ groups, items } = {}, { focusId, focusAction, keepGrabbed = false } = {}) {
    if (this._draggingId) { this._pending = { groups, items, focusId, focusAction, keepGrabbed }; return; }
    if (Array.isArray(groups)) this._groups = groups.map((g) => ({ ...g }));
    if (Array.isArray(items)) this._items = this._normalize(items);
    else if (Array.isArray(groups)) this._items = this._normalize(this._items);
    if (this._grabbedId) {
      const cur = this._items.find((it) => it.id === this._grabbedId);
      if (!keepGrabbed || !cur || cur.disabled) this._grabbedId = this._grabSnap = null;
    }
    this._render({ focusId, focusAction });
  }

  _findCard(id) {
    const s = String(id);
    return [...this.el.querySelectorAll('.bg-card')].find((c) => c.dataset?.bgId === s) || null;
  }

  _setGrabDom(id, on) {
    const card = this._findCard(id);
    if (!card) return null;
    card.classList.toggle('is-grabbed', on);
    if (on) { card.setAttribute('aria-grabbed', 'true'); card.setAttribute('data-nav-editing', '1'); }
    else { card.removeAttribute('aria-grabbed'); card.removeAttribute('data-nav-editing'); }
    return card;
  }

  grab(id) {
    const s = String(id);
    const item = this._items.find((it) => it.id === s);
    if (!item || item.disabled) return false;
    if (this._grabbedId && this._grabbedId !== s) this._setGrabDom(this._grabbedId, false);
    this._grabbedId = s;
    this._grabSnap = this.getItems();
    const card = this._setGrabDom(s, true);
    if (card && typeof document !== 'undefined' && document.activeElement !== card) card.focus?.({ preventScroll: true });
    refreshHints();
    return true;
  }

  drop({ cancel = false } = {}) {
    if (!this._grabbedId) return false;
    const id = this._grabbedId;
    const snap = this._grabSnap;
    const fromGroup = this._items.find((it) => it.id === id)?.group ?? '';
    this._grabbedId = this._grabSnap = null;

    if (cancel && snap) {
      const changed = snap.length !== this._items.length
        || snap.some((s, i) => s.id !== this._items[i]?.id || s.group !== this._items[i]?.group);
      this._items = this._normalize(snap);
      this._render({ focusId: id });
      if (changed && this._o.onChange) {
        const toGroup = this._items.find((it) => it.id === id)?.group ?? fromGroup;
        const toIndex = this._items.filter((it) => it.group === toGroup).findIndex((it) => it.id === id);
        this._o.onChange(this.getItems(), { movedId: id, fromGroup, toGroup, toIndex, via: 'cancel' });
      }
    } else {
      this._setGrabDom(id, false);
    }
    refreshHints();
    this._o.onInteractEnd?.();
    return true;
  }

  moveItem(id, targetGroupId, targetIndex = Infinity, { via = 'api' } = {}) {
    const s = String(id);
    const cur = this._items.find((it) => it.id === s);
    if (!cur || cur.disabled || !this._groups.some((g) => g.id === targetGroupId)) {
      return { ok: false, changed: false, items: this.getItems() };
    }
    const fromGroup = cur.group;
    const dest = this._items.filter((it) => it.group === targetGroupId && it.id !== s);
    const idx = Math.max(0, Math.min(Number.isFinite(targetIndex) ? targetIndex : dest.length, dest.length));
    if (fromGroup === targetGroupId
        && this._items.filter((it) => it.group === fromGroup).findIndex((it) => it.id === s) === idx) {
      return { ok: true, changed: false, items: this.getItems() };
    }

    if (this._o.canMove) {
      const chk = this._o.canMove({ ...cur }, targetGroupId, idx);
      if (!(chk === true || chk?.ok === true)) {
        const error = (chk && typeof chk === 'object' && chk.error) ? chk.error : '';
        this._o.onReject?.(error, { movedId: s, fromGroup, toGroup: targetGroupId, toIndex: idx, via });
        return { ok: false, changed: false, error, items: this.getItems() };
      }
    }

    const buckets = new Map(this._groups.map((g) => [g.id, []]));
    for (const it of this._items) if (it.id !== s) buckets.get(it.group).push(it);
    buckets.get(targetGroupId).splice(idx, 0, { ...cur, group: targetGroupId });
    this._items = this._groups.flatMap((g) => buckets.get(g.id));

    const focusOpts = via === 'btn-up' ? { focusId: s, focusAction: 'up' }
      : via === 'btn-down' ? { focusId: s, focusAction: 'down' }
      : (via === 'kbd-grab' || via === 'kbd-ctrl') ? { focusId: s } : {};
    this._render(focusOpts);

    const out = this.getItems();
    this._o.onChange?.(out, { movedId: s, fromGroup, toGroup: targetGroupId, toIndex: idx, via });
    return { ok: true, changed: true, items: out };
  }

  nudgeItem(id, dir, { via = 'api' } = {}) {
    const s = String(id);
    const cur = this._items.find((it) => it.id === s);
    if (!cur || cur.disabled || !dir) return { ok: false, changed: false, items: this.getItems() };
    const gi = this._groups.findIndex((g) => g.id === cur.group);
    if (gi < 0) return { ok: false, changed: false, items: this.getItems() };
    const list = this._items.filter((it) => it.group === cur.group);
    const idx = list.findIndex((it) => it.id === s);
    if (dir < 0) {
      if (idx > 0) return this.moveItem(s, cur.group, idx - 1, { via });
      if (gi > 0) return this.moveItem(s, this._groups[gi - 1].id, Infinity, { via });
    } else {
      if (idx < list.length - 1) return this.moveItem(s, cur.group, idx + 1, { via });
      if (gi < this._groups.length - 1) return this.moveItem(s, this._groups[gi + 1].id, 0, { via });
    }
    return { ok: true, changed: false, items: this.getItems() };
  }

  moveItemToAdjacentGroup(id, groupDir, { via = 'api' } = {}) {
    const s = String(id);
    const cur = this._items.find((it) => it.id === s);
    if (!cur || cur.disabled || !groupDir) return { ok: false, changed: false, items: this.getItems() };
    const gi = this._groups.findIndex((g) => g.id === cur.group);
    const tgi = gi + (groupDir < 0 ? -1 : 1);
    if (gi < 0 || tgi < 0 || tgi >= this._groups.length) return { ok: true, changed: false, items: this.getItems() };
    return this.moveItem(s, this._groups[tgi].id, groupDir < 0 ? Infinity : 0, { via });
  }

  _moveDir(id, dir, via) {
    if (dir === 'up' || dir === 'down') this.nudgeItem(id, dir === 'up' ? -1 : 1, { via });
    else this.moveItemToAdjacentGroup(id, dir === 'left' ? -1 : 1, { via });
  }

  _renderCard(item, group, gi, idx, total) {
    const o = this._o;
    const disabled = item.disabled === true;
    const card = mk('li', 'bg-card');
    addCls(card, o.cardClass);
    addCls(card, item.className);
    card.dataset.bgId = item.id;
    card.dataset.bgGroup = group.id;
    setData(card, item.dataset);
    card.setAttribute('role', 'listitem');
    if (item.title) card.title = item.title;

    if (disabled) {
      card.classList.add('is-disabled');
      card.draggable = false;
      card.setAttribute('aria-disabled', 'true');
      card.setAttribute('tabindex', '-1');
    } else {
      card.draggable = true;
      card.setAttribute('tabindex', '0');
      if (this._grabbedId === item.id) {
        card.classList.add('is-grabbed');
        card.setAttribute('aria-grabbed', 'true');
        card.setAttribute('data-nav-editing', '1');
      }
    }

    const main = mk('div', 'bg-card-main');
    const handle = mk('span', 'bg-handle', '⋮⋮');
    handle.setAttribute('aria-hidden', 'true');
    main.appendChild(handle);

    if (o.renderBadge) {
      for (const n of toNodes(o.renderBadge(item, group))) main.appendChild(n);
    } else if (typeof item.badge === 'string' && item.badge) {
      const b = mk('span', 'bg-badge', item.badge);
      addCls(b, item.badgeClass);
      main.appendChild(b);
    }

    const lbl = mk('span', 'bg-label', item.label ?? item.id);
    addCls(lbl, o.labelClass);
    lbl.title = item.title ?? item.label ?? item.id;
    main.appendChild(lbl);

    const extras = o.renderExtras?.(item, group);
    for (const n of toNodes(extras?.inline)) main.appendChild(n);

    const extraBtns = toNodes(extras?.btns);
    if (o.showMoveButtons || extraBtns.length) {
      const btns = mk('span', 'bg-btns');
      if (o.showMoveButtons) {
        const mv = (act, glyph, dis, title) => {
          const b = mk('button', 'pane-btn bg-mv', glyph);
          b.type = 'button';
          addCls(b, o.moveBtnClass);
          b.dataset.bgDo = act;
          b.disabled = dis;
          b.setAttribute('aria-label', `Move ${item.label ?? item.id} ${act}`);
          b.title = title;
          return b;
        };
        btns.append(
          mv('up', '▲', disabled || (gi === 0 && idx === 0),
            idx === 0 && gi > 0 ? `Move to ${this._groups[gi - 1].title ?? this._groups[gi - 1].id}` : 'Move up'),
          mv('down', '▼', disabled || (gi === this._groups.length - 1 && idx === total - 1),
            idx === total - 1 && gi < this._groups.length - 1
              ? `Move to ${this._groups[gi + 1].title ?? this._groups[gi + 1].id}` : 'Move down'),
        );
      }
      for (const b of extraBtns) btns.appendChild(b);
      main.appendChild(btns);
    }
    card.appendChild(main);

    const below = toNodes(extras?.below);
    if (below.length) {
      const row = mk('div', 'bg-card-opts');
      for (const n of below) row.appendChild(n);
      card.appendChild(row);
    }
    return card;
  }

  _render({ focusId, focusAction } = {}) {
    this._rebuilding = true;
    const o = this._o;
    try {
      const frag = document.createDocumentFragment?.() || null;
      if (!frag) this.el.replaceChildren();
      const root = frag || this.el;

      this._groups.forEach((group, gi) => {
        const gItems = this._items.filter((it) => it.group === group.id);
        const sec = mk('section', 'bg-group');
        addCls(sec, o.groupClass);
        addCls(sec, group.className);
        if (group.active === false) sec.classList.add('is-inactive');
        sec.dataset.bgGroup = group.id;
        setData(sec, group.dataset);
        if (group.accent) { sec.style.setProperty?.('--bg-accent', group.accent); sec.style.borderLeftColor = group.accent; }

        const head = mk('div', 'bg-group-head');
        head.append(mk('span', 'bg-group-title', group.title ?? group.id), mk('span', 'bg-group-count', String(gItems.length)));
        for (const n of toNodes(o.renderGroupHeader?.(group, gItems))) head.appendChild(n);
        sec.appendChild(head);
        if (group.desc) sec.appendChild(mk('div', 'bg-group-desc', group.desc));

        const list = mk('ol', 'bg-list');
        addCls(list, o.listClass);
        list.dataset.bgGroup = group.id;
        setData(list, group.listDataset);
        list.setAttribute('role', 'list');
        list.setAttribute('aria-label', group.title ?? group.id);

        if (!gItems.length) list.appendChild(mk('li', 'bg-empty', group.emptyText ?? o.emptyText));
        else gItems.forEach((item, idx) => list.appendChild(this._renderCard(item, group, gi, idx, gItems.length)));

        sec.appendChild(list);
        root.appendChild(sec);
      });

      if (frag) this.el.replaceChildren(frag);
      if (focusId != null) {
        const card = this._findCard(focusId);
        if (card) {
          const pref = focusAction && card.querySelector(`[data-bg-do="${focusAction}"]`);
          const tgt = focusAction
            ? ((pref && !pref.disabled) ? pref : (card.querySelector('button[data-bg-do]:not(:disabled)') || card))
            : card;
          tgt.focus?.({ preventScroll: true });
        }
      }
    } finally {
      this._rebuilding = false;
    }
  }

  _onClick(e) {
    const btn = e.target?.closest?.('button[data-bg-do]');
    if (!btn || btn.disabled) return;
    const card = btn.closest?.('.bg-card');
    if (!card || card.classList.contains('is-disabled')) return;
    const act = btn.dataset.bgDo;
    if (act === 'up' || act === 'down') this.nudgeItem(card.dataset.bgId, act === 'up' ? -1 : 1, { via: `btn-${act}` });
  }

  _onKeyDown(e) {
    const card = e.target?.closest?.('.bg-card');
    if (!card || card.classList.contains('is-disabled')) return;
    if (e.target !== card && e.target?.closest?.(INNER_CTRL)) return;
    const id = card.dataset.bgId;

    if (e.ctrlKey && !e.altKey && !e.metaKey && !e.shiftKey) {
      const dir = keyDir(e);
      if (!dir) return;
      e.preventDefault?.(); e.stopPropagation?.();
      this._moveDir(id, dir, 'kbd-ctrl');
      return;
    }
    if (e.altKey || e.ctrlKey || e.metaKey) return;

    const isSpace = e.code === 'Space' || e.key === ' ' || e.key === 'Spacebar';
    const isEnter = e.code === 'Enter' || e.code === 'NumpadEnter' || e.key === 'Enter';
    const isEsc = e.code === 'Escape' || e.key === 'Escape';

    if (this._grabbedId === id) {
      if (isSpace || isEnter || isEsc) {
        e.preventDefault?.(); e.stopPropagation?.();
        this.drop({ cancel: isEsc });
        return;
      }
      const dir = keyDir(e);
      if (dir) { e.preventDefault?.(); e.stopPropagation?.(); this._moveDir(id, dir, 'kbd-grab'); }
    } else if (isSpace && !e.shiftKey) {
      e.preventDefault?.(); e.stopPropagation?.();
      this.grab(id);
    }
  }

  _onFocusOut(e) {
    if (this._rebuilding || !this._grabbedId) return;
    const card = e.target?.closest?.('.bg-card');
    if (card && card.dataset.bgId === this._grabbedId && e.relatedTarget !== card) this.drop({ cancel: false });
  }

  _clearMarks() {
    for (const el of this.el.querySelectorAll('.drag-over, .bg-drop-before, .bg-drop-after, .bg-drop-end')) {
      el.classList.remove('drag-over', 'bg-drop-before', 'bg-drop-after', 'bg-drop-end');
    }
  }

  _endDrag() {
    this._draggingId = null;
    this._clearMarks();
    for (const n of this.el.querySelectorAll('.dragging')) n.classList.remove('dragging');
  }

  _dropTarget(groupEl, clientY) {
    const listEl = groupEl.querySelector('.bg-list');
    const cards = [...listEl.querySelectorAll('.bg-card')].filter((c) => c.dataset.bgId !== this._draggingId);
    const before = cards.find((c) => { const r = c.getBoundingClientRect(); return clientY < r.top + r.height / 2; });
    return { listEl, cards, before, index: before ? cards.indexOf(before) : cards.length };
  }

  _onDragStart(e) {
    if (e.target?.closest?.(`${INNER_CTRL}, label`)) { e.preventDefault?.(); return; }
    const card = e.target?.closest?.('.bg-card');
    if (!card || card.classList.contains('is-disabled')) { e.preventDefault?.(); return; }
    if (this._grabbedId) this.drop({ cancel: false });
    this._draggingId = card.dataset.bgId;
    card.classList.add('dragging');
    if (e.dataTransfer) { e.dataTransfer.effectAllowed = 'move'; e.dataTransfer.setData('text/plain', this._draggingId); }
  }

  _onDragOver(e) {
    if (!this._draggingId) return;
    const groupEl = e.target?.closest?.('.bg-group');
    if (!groupEl) return;
    e.preventDefault?.();
    if (e.dataTransfer) e.dataTransfer.dropEffect = 'move';
    this._clearMarks();
    groupEl.classList.add('drag-over');
    const { listEl, cards, before } = this._dropTarget(groupEl, e.clientY);
    if (before) before.classList.add('bg-drop-before');
    else if (cards.length) cards[cards.length - 1].classList.add('bg-drop-after');
    else listEl.classList.add('bg-drop-end');
  }

  _flushPending() {
    if (!this._pending) return;
    const p = this._pending;
    this._pending = null;
    this.setState({ groups: p.groups, items: p.items }, p);
  }

  _onDrop(e) {
    if (!this._draggingId) return;
    const groupEl = e.target?.closest?.('.bg-group');
    if (!groupEl) return;
    e.preventDefault?.();
    const id = this._draggingId;
    const { index } = this._dropTarget(groupEl, e.clientY);
    this._endDrag();
    const res = this.moveItem(id, groupEl.dataset.bgGroup, index, { via: 'dnd' });
    if (!res.changed) this._flushPending();
    this._o.onInteractEnd?.();
  }

  destroy() {
    for (const [ev, fn] of this._evs) this.el.removeEventListener(ev, fn);
    this._grabbedId = this._grabSnap = this._draggingId = this._pending = null;
  }
}

export const createBlockGroups = (opts) => new BlockGroups(opts);
