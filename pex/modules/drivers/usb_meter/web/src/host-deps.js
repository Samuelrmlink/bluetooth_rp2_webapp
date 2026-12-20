// Re-exports BTGW core UI singletons.
//
// In Node unit tests, these resolve directly to the repository's real web/js/*
// modules. When bundled by build.mjs for js/pexui/usb_meter/index.js, esbuild
// rewrites every web/js/* import to external '../../...' so board_import.js
// binds the exact live BTGW core singletons (shared dialogs, popovers, fs.js).

export { openCellMenu, copyWithToast } from '../../../../../../web/js/controls/cellmenu.js';
export { askConfirm } from '../../../../../../web/js/controls/confirm.js';
export { makeSplitter, clamp } from '../../../../../../web/js/splitter.js';
export { toast } from '../../../../../../web/js/toast.js';
export * as btgwFs from '../../../../../../web/js/fs.js';
export { Dialog } from '../../../../../../web/js/modals/dialog.js';
