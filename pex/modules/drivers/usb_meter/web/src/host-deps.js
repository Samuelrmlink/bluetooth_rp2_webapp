// Re-exports BTGW core UI singletons.
//
// In Node unit tests, these resolve directly to the repository's real web/js/*
// modules. When bundled by build.mjs for js/pexui/usb_meter/index.js, esbuild
// rewrites every web/js/* import to external '../../...' so board_import.js
// binds the exact live BTGW core singletons (shared dialogs, popovers, fs.js).

export { openCellMenu, copyWithToast } from '../../../../../../web/js/controls/cellmenu.js';
export { askConfirm } from '../../../../../../web/js/controls/confirm.js';
export { BlockGroups, createBlockGroups } from '../../../../../../web/js/controls/blockgroups.js';
export { makeSplitter, clamp } from '../../../../../../web/js/splitter.js';
export { toast } from '../../../../../../web/js/toast.js';
export * as btgwFs from '../../../../../../web/js/fs.js';
export { Dialog } from '../../../../../../web/js/modals/dialog.js';
export { guardTapOnlySelect } from '../../../../../../web/js/modals/settings.js';

/**
 * Updates a <select>'s <option> list in place without closing an open native
 * dropdown: skips DOM mutations while focused, updates labels in place when
 * values are unchanged, and only calls replaceChildren() when the option list
 * actually changes.
 */
export function syncSelectOptions(sel, items, selectedValue) {
  if (!sel) return;
  if (typeof document !== 'undefined' && document.activeElement === sel) return;
  const list = Array.isArray(items) ? items : [];
  const opts = sel.options || [];
  let sameValues = opts.length === list.length;
  if (sameValues) {
    for (let i = 0; i < list.length; i++) {
      if (String(opts[i].value) !== String(list[i].value)) {
        sameValues = false;
        break;
      }
    }
  }
  if (sameValues) {
    for (let i = 0; i < list.length; i++) {
      const lbl = String(list[i].label ?? '');
      if (opts[i].textContent !== lbl) opts[i].textContent = lbl;
    }
  } else {
    sel.replaceChildren(...list.map((it) => {
      const o = document.createElement('option');
      o.value = String(it.value);
      o.textContent = String(it.label ?? '');
      return o;
    }));
  }
  if (selectedValue !== undefined && selectedValue !== null) {
    const want = String(selectedValue);
    if (sel.value !== want) sel.value = want;
  }
}
