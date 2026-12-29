// Lightweight boot-loaded BTGW UI Framework facade exposed on `app.ui`.
// Gives every core window and PEX UI zero-overhead access to standardized
// MenuBar, Grid, confirm dialogs, and inline sprite icons.

import { MenuBar } from './menubar.js';
import { Grid } from './grid.js';
import { askConfirm } from './confirm.js';

export function iconHtml(id) {
  return `<svg class="btgw-ico" aria-hidden="true"><use href="#i-${id}" xlink:href="#i-${id}"/></svg>`;
}

export function createUiKit(app) {
  return {
    MenuBar,
    Grid,
    icon: iconHtml,
    createMenuBar: (opts) => new MenuBar(app, { icon: iconHtml, ...opts }),
    createGrid: (table, opts) => new Grid(table, opts),
    confirm: (opts) => askConfirm(app, opts),
  };
}
