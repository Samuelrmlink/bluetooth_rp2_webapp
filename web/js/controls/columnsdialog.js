// The Columns dialog any grid table can have: toggle visibility, reorder
// columns with one-tap ↑/↓ controls (great on mobile), and "Reset columns".
// Shared by the Scanner, GATT Events, and any future Grid consumer.
import { Dialog } from '../modals/dialog.js';
import { columnOrder } from './gridmodel.js';

export function columnsDialog(app, grid, { id, title = 'Columns' }) {
  const body = document.createElement('div');
  body.className = 'scan-dlg cols-dlg';
  const listEl = document.createElement('div');
  listEl.className = 'cd-list';
  body.appendChild(listEl);

  const act = document.createElement('div');
  act.className = 'sd-actions';
  act.innerHTML = '<button type="button" class="pane-btn cd-reset">Reset columns</button><span class="dim">Drag a column heading to move it, or use ↑/↓ here; drag its right edge to resize.</span>';
  act.querySelector('.cd-reset').addEventListener('click', () => grid.reset());
  body.appendChild(act);

  const byKey = new Map(grid.columns.map((c) => [c.key, c]));
  const renderRows = () => {
    const ordered = columnOrder(grid.columns, grid.state.order)
      .map((k) => byKey.get(k))
      .filter((c) => c && !c.pinned);
    const visKeys = grid.visible.filter((c) => !c.pinned && !c.fixed).map((c) => c.key);
    const frag = document.createDocumentFragment();
    for (const c of ordered) {
      const shown = !grid.isHidden(c.key);
      const visIdx = visKeys.indexOf(c.key);
      const row = document.createElement('div');
      row.className = `cd-row${shown ? '' : ' is-hidden'}`;
      row.dataset.col = c.key;

      const lbl = document.createElement('label');
      lbl.className = 'sd-check cd-check';
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.col = c.key;
      cb.checked = shown;
      cb.disabled = !!c.fixed || (shown && visKeys.length <= 1);
      cb.addEventListener('change', (e) => grid.setHidden(c.key, !e.target.checked));
      const name = document.createElement('span');
      name.textContent = c.label;
      lbl.append(cb, name);
      if (c.group) {
        const grp = document.createElement('span');
        grp.className = 'dim cd-tag';
        grp.textContent = c.group;
        lbl.appendChild(grp);
      }

      const up = document.createElement('button');
      up.type = 'button';
      up.className = 'pane-btn cd-move';
      up.dataset.move = '-1';
      up.textContent = '↑';
      up.title = `Move ${c.label} left`;
      up.setAttribute('aria-label', `Move ${c.label} left`);
      up.disabled = !shown || visIdx <= 0;
      up.addEventListener('click', () => grid.move(c.key, -1));

      const dn = document.createElement('button');
      dn.type = 'button';
      dn.className = 'pane-btn cd-move';
      dn.dataset.move = '1';
      dn.textContent = '↓';
      dn.title = `Move ${c.label} right`;
      dn.setAttribute('aria-label', `Move ${c.label} right`);
      dn.disabled = !shown || visIdx < 0 || visIdx >= visKeys.length - 1;
      dn.addEventListener('click', () => grid.move(c.key, 1));

      row.append(lbl, up, dn);
      frag.appendChild(row);
    }
    listEl.replaceChildren(frag);
  };

  const dlg = new Dialog({ id, title, body });
  dlg.sync = () => renderRows();
  dlg.onOpen = () => renderRows();
  renderRows();
  return app.registerDialog(dlg);
}
