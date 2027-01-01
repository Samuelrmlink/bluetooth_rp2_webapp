// Keyboard control: one table of bindings that drives the key handler, the
// help overlay and the context banner alike, so the three can never
// disagree about what a key does.
//
// Mod is Alt. It is the one modifier a browser mostly leaves to the page:
// Ctrl and Meta combos are the browser's own (new tab, find, print...),
// and Alt+letter is free everywhere except Firefox on Linux/Windows, where
// Alt+H / Alt+S and friends open the menu bar. That is stated in the help
// overlay rather than fought; the arrows and Enter work there too.
//
// Ctrl is used by exactly one family of bindings, the special resize, and
// only ever together with Alt. Ctrl+- / Ctrl+= is the browser's zoom, so
// those are preventDefault'ed in the capture phase like everything else
// here; the numpad forms are bound as well, for a window manager that
// claims the main ones first.
//
// Letters match on e.code (KeyH...), not e.key: on macOS Alt+letter types a
// dead or special character (Alt+H = ˙) and e.key would never match. The
// punctuation keys match on e.code for the same reason, with the numpad
// equivalents accepted. `?` is the exception — it is Shift+Slash on a US
// layout and somewhere else on most others, so it matches on e.key.
//
// Contexts. Which bindings apply depends on where you are:
//   dropdown   our <select> popup is open (it takes every key)
//   help       the shortcut overlay is up (Esc / ? close it)
//   drag       a pane is being dragged (Esc cancels)
//   split-move Alt+Shift+S is HELD: the direction keys pick the window to
//              split with
//   split-side it has been released: one direction picks which half of that
//              window the pane takes
//   settings   the Settings panel is open and focus is in it or nowhere
//   popover    a pane's own settings panel is open (js/popover.js)
//   workspace  everything else
// `always` bindings apply in every context.
//
// One binding arms rather than acts, and it is the only two-phase gesture
// here: Alt+Shift+S held puts the keyboard in the 'split-move' context,
// where the direction keys walk a highlighted target; releasing Alt moves it
// to 'split-side', where one direction says which half of that window to
// take and commits. Both are contexts rather than special cases so the
// banner and the help overlay describe them the way they describe
// everything else.
//
// There is no timeout on either. Phase one ends when Alt comes up, which is
// a real event rather than a guess; phase two ends on the next keystroke,
// with the banner saying so meanwhile. Phase one swallows keys it does not
// know instead of cancelling, because the chord is still held down and a
// stray press (including the auto-repeat of the S that started it) should
// not throw the gesture away.
//
// Two layers of keys. Alt+key acts on windows: focus, move, split, close.
// Plain h/j/k/l and the arrows act INSIDE the focused window — the tile's
// header buttons and its pane's fields, the Settings panel's controls —
// through nav.js, and Space/Enter on a <select> open the dropdown popup
// (dropdown.js). Plain keys are never handled while a text field has
// focus — you are typing — except that Esc leaves the field first, so a
// second Esc reaches the app. Mod combos are handled everywhere; the one
// native thing lost is Alt+Down opening a <select>.

import {
  Nav, isTextField, isNumericField, isRangeField, isFieldEditing, handleFieldKey, stepSelect,
} from './nav.js';
import { Dropdown } from './dropdown.js';

const IS_MAC = /Mac|iPhone|iPad/.test(navigator.platform || '');

// Display strings use the key names people see. Combos are what the matcher
// reads: Mod / Shift plus an e.code, or the literal '?'.
export const BINDINGS = [
  // Workspace: focus
  { id: 'focus-left', group: 'Windows', keys: 'Alt+H / Alt+←', combos: ['Mod+KeyH', 'Mod+ArrowLeft'], when: 'workspace', label: 'Focus the window to the left (in tabbed view: the previous tab)' },
  { id: 'focus-down', group: 'Windows', keys: 'Alt+J / Alt+↓', combos: ['Mod+KeyJ', 'Mod+ArrowDown'], when: 'workspace', label: 'Focus the window below' },
  { id: 'focus-up', group: 'Windows', keys: 'Alt+K / Alt+↑', combos: ['Mod+KeyK', 'Mod+ArrowUp'], when: 'workspace', label: 'Focus the window above' },
  { id: 'focus-right', group: 'Windows', keys: 'Alt+L / Alt+→', combos: ['Mod+KeyL', 'Mod+ArrowRight'], when: 'workspace', label: 'Focus the window to the right (in tabbed view: the next tab)' },
  { id: 'cycle-next', group: 'Windows', keys: 'Alt+N', combos: ['Mod+KeyN'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Next window (tiled) / next tab (tabbed), and Settings when open' },
  { id: 'cycle-prev', group: 'Windows', keys: 'Alt+Shift+N', combos: ['Mod+Shift+KeyN'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Previous window (tiled) / previous tab (tabbed)' },
  // Alt+1..9. One row in the help overlay for all nine: the other eight are
  // real bindings the matcher needs, but a table listing them one per line
  // would say the same thing nine times, and a binding with no `group` is
  // not rendered (see modals/help.js).
  ...Array.from({ length: 9 }, (_, i) => ({
    id: `tab-${i + 1}`,
    ...(i === 0
      ? { group: 'Windows', keys: 'Alt+1 … Alt+9', label: 'Focus that tab (tiled: that tile, in tree order)' }
      : {}),
    combos: [`Mod+Digit${i + 1}`, `Mod+Numpad${i + 1}`],
    when: 'workspace',
  })),
  // Workspace: arrange
  { id: 'move-left', group: 'Arrange', keys: 'Alt+Shift+H / Alt+Shift+←', combos: ['Mod+Shift+KeyH', 'Mod+Shift+ArrowLeft'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Swap with the pane to the left (nudge a floating window)' },
  { id: 'move-down', group: 'Arrange', keys: 'Alt+Shift+J / Alt+Shift+↓', combos: ['Mod+Shift+KeyJ', 'Mod+Shift+ArrowDown'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Swap with the pane below (nudge a floating window)' },
  { id: 'move-up', group: 'Arrange', keys: 'Alt+Shift+K / Alt+Shift+↑', combos: ['Mod+Shift+KeyK', 'Mod+Shift+ArrowUp'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Swap with the pane above (nudge a floating window)' },
  { id: 'move-right', group: 'Arrange', keys: 'Alt+Shift+L / Alt+Shift+→', combos: ['Mod+Shift+KeyL', 'Mod+Shift+ArrowRight'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Swap with the pane to the right (nudge a floating window)' },
  { id: 'split-move-arm', group: 'Arrange', keys: 'Alt+Shift+S (hold)', combos: ['Mod+Shift+KeyS'], when: 'workspace', label: 'Move the pane INTO another window, sharing its room rather than swapping. Hold and pick the window with the direction keys; release, and the direction keys move it between that window\u2019s halves; Enter settles it' },
  // Phase one, while the chord is held. Alt+direction is accepted as well as
  // Alt+Shift+direction: Shift is easy to let go of a moment early, and
  // nothing else in this context wants those keys.
  { id: 'split-pick-left', combos: ['Mod+Shift+KeyH', 'Mod+Shift+ArrowLeft', 'Mod+KeyH', 'Mod+ArrowLeft'], when: 'split-move' },
  { id: 'split-pick-down', combos: ['Mod+Shift+KeyJ', 'Mod+Shift+ArrowDown', 'Mod+KeyJ', 'Mod+ArrowDown'], when: 'split-move' },
  { id: 'split-pick-up', combos: ['Mod+Shift+KeyK', 'Mod+Shift+ArrowUp', 'Mod+KeyK', 'Mod+ArrowUp'], when: 'split-move' },
  { id: 'split-pick-right', combos: ['Mod+Shift+KeyL', 'Mod+Shift+ArrowRight', 'Mod+KeyL', 'Mod+ArrowRight'], when: 'split-move' },
  // Phase two, after the release.
  { id: 'split-side-left', combos: ['KeyH', 'ArrowLeft'], when: 'split-side' },
  { id: 'split-side-down', combos: ['KeyJ', 'ArrowDown'], when: 'split-side' },
  { id: 'split-side-up', combos: ['KeyK', 'ArrowUp'], when: 'split-side' },
  { id: 'split-side-right', combos: ['KeyL', 'ArrowRight'], when: 'split-side' },
  { id: 'split-confirm', combos: ['Enter', 'NumpadEnter', 'Space'], when: 'split-side' },
  { id: 'shrink-x', group: 'Arrange', keys: 'Alt+-', combos: ['Mod+Minus', 'Mod+NumpadSubtract'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Move the nearest vertical split left (a floating window: narrower)' },
  { id: 'grow-x', group: 'Arrange', keys: 'Alt+=', combos: ['Mod+Equal', 'Mod+NumpadAdd'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Move the nearest vertical split right (a floating window: wider)' },
  { id: 'shrink-y', group: 'Arrange', keys: 'Alt+Shift+-', combos: ['Mod+Shift+Minus', 'Mod+Shift+NumpadSubtract'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Move the nearest horizontal split up (a floating window: shorter)' },
  { id: 'grow-y', group: 'Arrange', keys: 'Alt+Shift+=', combos: ['Mod+Shift+Equal', 'Mod+Shift+NumpadAdd'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Move the nearest horizontal split down (a floating window: taller)' },
  { id: 'edge-out-x', group: 'Arrange', keys: 'Alt+Ctrl+=', combos: ['Mod+Ctrl+Equal', 'Mod+Ctrl+NumpadAdd'], when: 'workspace', label: 'Push this pane\u2019s right edge out past the next border, taking the room from the window beyond it \u2014 this pane alone gets wider. Once per border; refused where the ordinary resize already does it' },
  { id: 'edge-in-x', group: 'Arrange', keys: 'Alt+Ctrl+-', combos: ['Mod+Ctrl+Minus', 'Mod+Ctrl+NumpadSubtract'], when: 'workspace', label: 'Pull that right edge back in, giving the room back' },
  { id: 'edge-out-y', group: 'Arrange', keys: 'Alt+Ctrl+Shift+=', combos: ['Mod+Ctrl+Shift+Equal', 'Mod+Ctrl+Shift+NumpadAdd'], when: 'workspace', label: 'The same downwards: this pane alone gets taller' },
  { id: 'edge-in-y', group: 'Arrange', keys: 'Alt+Ctrl+Shift+-', combos: ['Mod+Ctrl+Shift+Minus', 'Mod+Ctrl+Shift+NumpadSubtract'], when: 'workspace', label: 'Pull that bottom edge back in' },
  { id: 'split-h', group: 'Arrange', keys: 'Alt+Enter', combos: ['Mod+Enter', 'Mod+NumpadEnter'], when: 'workspace', label: 'Split horizontally (new tile to the right)' },
  { id: 'split-v', group: 'Arrange', keys: 'Alt+Shift+Enter', combos: ['Mod+Shift+Enter', 'Mod+Shift+NumpadEnter'], when: 'workspace', label: 'Split vertically (new tile below)' },
  { id: 'float', group: 'Arrange', keys: 'Alt+T', combos: ['Mod+KeyT'], when: 'workspace', label: 'Float the active tile / tile the active floating window' },
  { id: 'close', group: 'Arrange', keys: 'Alt+W', combos: ['Mod+KeyW'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Close the active window' },
  { id: 'pick-pane', group: 'Arrange', keys: 'Alt+P', combos: ['Mod+KeyP'], when: 'workspace', label: 'Focus the pane picker of the active tile' },
  { id: 'swap-splits', group: 'Arrange', keys: 'Alt+R', combos: ['Mod+KeyR'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Swap every split at once: side by side becomes top/bottom and back' },
  { id: 'toggle-tabs', group: 'Arrange', keys: 'Alt+Shift+T', combos: ['Mod+Shift+KeyT'], when: ['workspace', 'settings', 'jobs', 'popover'], label: 'Tabbed view: one pane at a time, with a tab bar' },
  { id: 'pane-settings', group: 'Arrange', keys: 'Alt+,', combos: ['Mod+Comma'], when: ['workspace', 'popover'], label: "Open the active pane's own settings (its gear)" },
  // Inside a window: plain keys, handled by nav.js / dropdown.js. Listed
  // here for the help overlay; `combos` is empty because the handler for
  // them is not a table lookup.
  { id: 'nav', group: 'Inside a window', keys: 'H / J / K / L / arrows', combos: [], when: 'workspace', label: 'Move between the controls of the focused window or panel (header buttons, fields, Settings)' },
  { id: 'nav-select', group: 'Inside a window', keys: 'Tab / Shift+Tab on a dropdown', combos: [], when: 'workspace', label: 'Next / previous value without opening it' },
  { id: 'nav-open', group: 'Inside a window', keys: 'Space / Enter', combos: [], when: 'workspace', label: 'Toggle a checkbox, press a button, open a dropdown list (J/K to move, Enter to pick, Esc to cancel)' },
  { id: 'nav-list', group: 'Inside a window', keys: 'Space on a list', combos: [], when: 'workspace', label: 'Enter the event list: J/K move the selection, G bottom, gg top, Esc leaves it' },
  { id: 'nav-section', group: 'Inside a window', keys: 'L / H on a heading', combos: [], when: 'workspace', label: 'Expand / collapse a Settings section' },
  { id: 'nav-esc', group: 'Inside a window', keys: 'Esc in a text field', combos: [], when: 'workspace', label: 'Leave the field' },
  // Everywhere
  { id: 'settings', group: 'Everywhere', keys: 'Alt+I / Alt+S', combos: ['Mod+KeyI', 'Mod+KeyS'], when: 'always', label: 'Open / close Settings' },
  { id: 'operations', group: 'Everywhere', keys: 'Alt+A', combos: ['Mod+KeyA'], when: 'always', label: 'Show / hide the Operations modal' },
  { id: 'menubar', group: 'Everywhere', keys: 'Alt+U / F10', combos: ['Mod+KeyU', 'F10'], when: 'workspace', label: "Focus / leave the active window's menu bar (H/L or arrows between menus, Space/Enter/↓ to open, Esc to return)" },
  { id: 'toolbar', group: 'Everywhere', keys: 'Alt+0 / Alt+M', combos: ['Mod+Digit0', 'Mod+Numpad0', 'Mod+KeyM'], when: 'always', label: 'Focus / leave the top bar (H/L or arrows to move, Space/Enter to press, Esc to return)' },
  { id: 'jobs-clear', group: 'Everywhere', keys: 'c (in Operations)', combos: ['KeyC'], when: 'jobs', label: 'Clear finished operations' },
  // The editor's own. Context 'editor' is the workspace with the Editor
  // window active (see WORKSPACE_LIKE below), so these act only there: F5
  // still reloads the page from any other window. They are listed in the
  // EDITOR's help (editor/help.js), under `section`, not in the main list,
  // which carries one row pointing there.
  // Deliberately the main list's keys: help is for where you are.
  { id: 'editor-help', group: 'Editor', section: 'Help', overrides: 'help', keys: 'Alt+/ / ?', combos: ['Mod+Slash', '?'], when: ['editor', 'editor-files'], label: 'This list: the editor\'s own keys (also the ? button in its toolbar). From any other window, Alt+/ is the main list' },
  { id: 'editor-save', group: 'Editor', section: 'Save and run', keys: 'Ctrl+S', combos: ['Ctrl+KeyS'], when: 'editor', label: 'Save the file to the device (a .gz file is saved compressed; a web file keeps the old one as .bak)' },
  { id: 'editor-run', group: 'Editor', section: 'Save and run', keys: 'F5', combos: ['F5'], when: 'editor', label: 'Run: a Lua script from the buffer (a draft, nothing written to flash), or the PEX app when a .pex file is open' },
  { id: 'editor-stop', group: 'Editor', section: 'Save and run', keys: 'Shift+F5', combos: ['Shift+F5'], when: 'editor', label: 'Stop the Lua script, or the PEX app when a .pex file is open' },
  { id: 'editor-undo', group: 'Editor', section: 'Editing', keys: 'Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y', combos: [], when: 'editor', label: 'Undo / redo (each tab keeps its own history)' },
  { id: 'editor-tab-key', group: 'Editor', section: 'Editing', keys: 'Tab', combos: [], when: 'editor', label: 'Insert two spaces (Tab is text inside the editor)' },
  { id: 'editor-esc', group: 'Editor', section: 'Editing', keys: 'Esc', combos: [], when: 'editor', label: 'Leave the text (vim: insert → normal first, then leave); after that Alt+H J K L move between windows' },
  { id: 'editor-vim-toggle', group: 'Editor', section: 'Editing', keys: 'VIM button', combos: [], when: 'editor', label: 'Vim keys on / off (off: the text behaves like any text box; also Settings → UI)' },
  { id: 'editor-search-files', group: 'Editor', section: 'Search in files', keys: 'Ctrl+Shift+F', combos: ['Ctrl+Shift+KeyF'], when: ['editor', 'editor-files'], label: 'Search every file (or one folder): the sidebar\'s Search tab, filled with the selected text. Match case, whole word and regex are its Aa / ab / .* buttons; .gz files are searched as the text they hold; cache/ ota/ var/ only when named' },
  { id: 'editor-search-next', group: 'Editor', section: 'Search in files', keys: 'F4 / Shift+F4', combos: ['F4'], when: ['editor', 'editor-files'], label: 'The next / previous result: its file opened, the match selected' },
  // (listed with the row above: F4 / Shift+F4)
  { id: 'editor-search-prev', group: 'Editor', section: 'Search in files', hidden: true, keys: 'Shift+F4', combos: ['Shift+F4'], when: ['editor', 'editor-files'], label: 'The previous result' },
  { id: 'editor-search-list', group: 'Editor', section: 'Search in files', keys: 'j / k, Enter', combos: [], when: 'editor', label: 'In the results: move, open the one under the cursor (or click it); a file\'s heading folds its matches' },
  { id: 'editor-sidebar', group: 'Editor', section: 'Files', keys: 'Alt+B', combos: ['Mod+KeyB'], when: 'editor', label: 'Show / hide the file sidebar' },
  { id: 'editor-to-files', group: 'Editor', section: 'Files', keys: 'Ctrl+H', combos: ['Ctrl+KeyH'], when: 'editor', label: 'Move to the file list (opens the sidebar if it is shut)' },
  { id: 'editor-to-text', group: 'Editor', section: 'Files', keys: 'Ctrl+L', combos: ['Ctrl+KeyL'], when: 'editor', label: 'Move back into the text' },
  { id: 'editor-files', group: 'Editor', section: 'Files', keys: 'j / k, l, h', combos: [], when: 'editor', label: 'In the file list: move, open or expand, collapse' },
  { id: 'editor-file-menu', group: 'Editor', section: 'Files', keys: 'm  /  Shift+F10  /  Menu key', combos: [], when: 'editor-files', label: 'In the file list: the file\'s or folder\'s menu (Open, Start / Stop, Rename, Delete, Download, Download as .tar, Store compressed…) — also right-click, a long press, or ⋯ on a touch screen' },
  // Tabs and the split. Alt+[ ] \\ O Q: keys nothing else binds, and none the
  // browser keeps for itself (Ctrl+Tab, Ctrl+W, Ctrl+PageUp cannot be had).
  { id: 'editor-tab-next', group: 'Editor', section: 'Tabs and split', keys: 'Alt+]', combos: ['Mod+BracketRight'], when: 'editor', label: 'Next tab (in the focused half of a split)' },
  { id: 'editor-tab-prev', group: 'Editor', section: 'Tabs and split', keys: 'Alt+[', combos: ['Mod+BracketLeft'], when: 'editor', label: 'Previous tab' },
  { id: 'editor-tab-right', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+]', combos: ['Mod+Shift+BracketRight'], when: 'editor', label: 'Move the tab one place right' },
  { id: 'editor-tab-left', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+[', combos: ['Mod+Shift+BracketLeft'], when: 'editor', label: 'Move the tab one place left' },
  { id: 'editor-tab-close', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Q', combos: ['Mod+KeyQ'], when: 'editor', label: 'Close the tab (asks first if it has unsaved changes) — also its ×, or a middle-click' },
  { id: 'editor-split', group: 'Editor', section: 'Tabs and split', keys: 'Alt+\\', combos: ['Mod+Backslash'], when: 'editor', label: 'Split the editor: the file in a second half (again: back to one, the tabs joined) — also the split button' },
  { id: 'editor-split-flip', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+\\', combos: ['Mod+Shift+Backslash'], when: 'editor', label: 'Split side by side ↔ one above the other' },
  { id: 'editor-other', group: 'Editor', section: 'Tabs and split', keys: 'Alt+O', combos: ['Mod+KeyO'], when: 'editor', label: 'Move to the other half of the split (or click into it)' },
  { id: 'editor-to-other', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+O', combos: ['Mod+Shift+KeyO'], when: 'editor', label: 'Move the tab to the other half (splitting if need be)' },
  { id: 'editor-split-grow', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+.  (Alt+>)', combos: ['Mod+Shift+Period'], when: 'editor', label: 'Make the focused half bigger (vim\'s Ctrl+W > — Ctrl+W itself is the browser\'s); works from inside the text, vim or not' },
  { id: 'editor-split-shrink', group: 'Editor', section: 'Tabs and split', keys: 'Alt+Shift+,  (Alt+<)', combos: ['Mod+Shift+Comma'], when: 'editor', label: 'Make the focused half smaller' },
  { id: 'editor-split-even', group: 'Editor', section: 'Tabs and split', keys: 'Alt+.', combos: ['Mod+Period'], when: 'editor', label: 'Even halves (also: double-click the line between them)' },
  { id: 'editor-split-mouse', group: 'Editor', section: 'Tabs and split', keys: 'drag the line', combos: [], when: 'editor', label: 'Drag the line between the halves to resize them (a finger works too)' },
  { id: 'editor-files-split', group: 'Editor', section: 'Files', keys: 's  /  i', combos: [], when: 'editor-files', label: 'In the file list: open the selected file in a split, side by side / stacked' },
  { id: 'editor-dnd-tab', group: 'Editor', section: 'Drag and drop', keys: 'drag a tab', combos: [], when: 'editor', label: 'Along its row: rearranged. Onto the other half\'s tabs or text: moved there. Onto an edge of the text (left, right, top, bottom): splits the editor there' },
  { id: 'editor-dnd-split', group: 'Editor', section: 'Drag and drop', keys: 'drag a file row', combos: [], when: 'editor', label: 'Onto the tabs: opened at that place. Onto the text: opened there, or at an edge, in a new split on that side' },
  { id: 'editor-dnd-in', group: 'Editor', section: 'Drag and drop', keys: 'drop files', combos: [], when: 'editor', label: 'Files or folders from the computer: onto a folder row, uploaded into it; onto a file row, beside it. Asks before replacing anything' },
  { id: 'editor-dnd-tar', group: 'Editor', section: 'Drag and drop', keys: 'drop a .tar', combos: [], when: 'editor', label: 'Extracted where it is dropped, after a preview of what is added and overwritten' },
  { id: 'editor-dnd-move', group: 'Editor', section: 'Drag and drop', keys: 'drag a row', combos: [], when: 'editor', label: 'Onto a folder row: moved there. Out of the browser: saved to the computer (a folder as .tar; Chrome / Edge). Mouse only — on a touch screen a long press is the menu' },
  // Vim, in normal mode (editor/vim.js). No combos: the editor's own key
  // handler takes these inside the text; listed so help can find them.
  { id: 'vim-modes', group: 'Editor', section: 'Vim', keys: 'i a I A o O  /  v V  /  Esc', combos: [], when: 'editor', label: 'Insert (before, after, line start, line end, new line below / above) / visual, visual line / back to normal' },
  { id: 'vim-motions', group: 'Editor', section: 'Vim', keys: 'h j k l  w b e  0 ^ $  gg G', combos: [], when: 'editor', label: 'Move (with counts: 3j, 2w); :12 and :$ go to a line' },
  { id: 'vim-operators', group: 'Editor', section: 'Vim', keys: 'd c y + motion,  dd cc yy  D C Y  x X  J', combos: [], when: 'editor', label: 'Delete / change / yank; whole lines; to the end of the line; a character; join lines' },
  { id: 'vim-paste-undo', group: 'Editor', section: 'Vim', keys: 'p P  u  Ctrl+R', combos: [], when: 'editor', label: 'Paste after / before; undo; redo' },
  { id: 'vim-visual', group: 'Editor', section: 'Vim', keys: 'v  V, then y d c p P', combos: [], when: 'editor', label: 'Select characters / lines (or drag with the mouse or a finger), then yank, delete, change, or paste over' },
  { id: 'vim-clipboard', group: 'Editor', section: 'Vim', keys: 'y  /  Ctrl+V', combos: [], when: 'editor', label: 'A yank also copies to the system clipboard; paste (Ctrl+V or the phone\'s Paste) in normal mode inserts like p' },
  { id: 'vim-search', group: 'Editor', section: 'Vim', keys: '/text  ?text', combos: [], when: 'editor', label: 'Search forward / backward — every match highlighted' },
  { id: 'vim-search-next', group: 'Editor', section: 'Vim', keys: 'n  N', combos: [], when: 'editor', label: 'Next / previous match (wraps)' },
  { id: 'vim-search-word', group: 'Editor', section: 'Vim', keys: '*  #', combos: [], when: 'editor', label: 'Search for the word under the cursor, forward / backward' },
  { id: 'vim-noh', group: 'Editor', section: 'Vim', keys: ':noh', combos: [], when: 'editor', label: 'Clear the search highlight' },
  { id: 'vim-write', group: 'Editor', section: 'Vim', keys: ':w  :w path', combos: [], when: 'editor', label: 'Save / write a copy to another file (and stay on this one)' },
  { id: 'vim-quit', group: 'Editor', section: 'Vim', keys: ':q  :q!  ZQ', combos: [], when: 'editor', label: 'Close the tab (refused with unsaved changes) / close it, discarding them' },
  { id: 'vim-wq', group: 'Editor', section: 'Vim', keys: ':wq  :x  ZZ', combos: [], when: 'editor', label: 'Save and close the tab (:x and ZZ only write if modified)' },
  { id: 'vim-edit', group: 'Editor', section: 'Vim', keys: ':e path  :e!', combos: [], when: 'editor', label: 'Open a file in a tab (a new one if missing) / revert to what is on the device' },
  { id: 'vim-tabs', group: 'Editor', section: 'Vim', keys: 'gt  gT  3gt', combos: [], when: 'editor', label: 'Next / previous tab / tab 3' },
  { id: 'vim-tab-ex', group: 'Editor', section: 'Vim', keys: ':tabnew path  :tabc  :sp path  :vs path  :only', combos: [], when: 'editor', label: 'Open in a new tab / close the tab / split (stacked, side by side) / back to one half' },
  { id: 'vim-resize', group: 'Editor', section: 'Vim', keys: ':resize ±N  :vertical resize ±N', combos: [], when: 'editor', label: 'The focused half\'s height in lines (stacked) / width in columns (side by side); +N / -N change it; no number: as big as allowed' },
  { id: 'vim-grep', group: 'Editor', section: 'Vim', keys: ':grep text [folder]  :grep /regex/  :cn  :cp', combos: [], when: 'editor', label: 'Search in files (the Search tab shows them all) and go to the first match / the next / the previous' },
  { id: 'vim-run', group: 'Editor', section: 'Vim', keys: ':run  :stop', combos: [], when: 'editor', label: 'Run the buffer as a draft / stop the script (F5 / Shift+F5)' },
  // The Scanner's: 'scanner' (the window), 'scanner-head' / 'scanner-table'
  // (the table's cursor on the header / a row), 'scanner-filter' (a text box
  // in the Filter dialog).
  { id: 'scanner-filter', group: 'Scanner', keys: '/  or  f', combos: ['Slash', 'KeyF'], when: ['scanner', 'scanner-table', 'scanner-head'], label: 'Open the Filter dialog (filters apply as you type, scanning or not)' },
  { id: 'scanner-columns', group: 'Scanner', keys: 'c', combos: ['KeyC'], when: ['scanner', 'scanner-table', 'scanner-head'], label: 'Open the Columns dialog: choose which advertisement fields are shown' },
  { id: 'scanner-clear', group: 'Scanner', keys: 'Shift+X', combos: ['Shift+KeyX'], when: ['scanner', 'scanner-table', 'scanner-head'], label: 'Clear the list (connected devices stay; the rest return as they advertise)' },
  { id: 'scanner-filter-next', group: 'Scanner', keys: 'Alt+N in a filter box', combos: ['Mod+KeyN'], when: 'scanner-filter', label: 'Next filter box' },
  { id: 'scanner-filter-prev', group: 'Scanner', keys: 'Alt+Shift+N in a filter box', combos: ['Mod+Shift+KeyN'], when: 'scanner-filter', label: 'Previous filter box' },
  { id: 'table-enter', group: 'Scanner', keys: 'Space / Enter on a table', combos: [], when: 'scanner', label: 'Into the table (any table): a cell cursor; Esc leaves' },
  { id: 'table-move', group: 'Scanner', keys: 'h j k l / arrows', combos: [], when: ['scanner-table', 'scanner-head'], label: 'Table: move between cells (the header is the top row); gg / G first / last row' },
  { id: 'table-sort', group: 'Scanner', keys: 'a  /  d', combos: [], when: ['scanner-table', 'scanner-head'], label: 'Table: sort the cursor\'s column ascending / descending (Enter on a heading cycles)' },
  { id: 'table-reorder', group: 'Scanner', keys: 'Shift+H / Shift+L on the header', combos: [], when: 'scanner-head', label: 'Table: move the column left / right (or drag its heading)' },
  { id: 'table-resize', group: 'Scanner', keys: 'Shift+H / Shift+L on a row', combos: [], when: 'scanner-table', label: 'Table: narrow / widen the column (or drag a heading\'s edge; double-click resets)' },
  { id: 'table-menu', group: 'Scanner', keys: 'Enter / Space on a cell', combos: [], when: 'scanner-table', label: 'Its menu: Connect, Show in GATT, Filter by, the whole value (tap to copy). On the Connect column: connect' },
  // The GATT window's tree (context 'gatt'; 'gatt-panel' inside an open panel).
  { id: 'gatt-move', group: 'GATT', keys: 'j / k, gg / G', combos: [], when: 'gatt', label: 'In the tree: move between services and characteristics' },
  { id: 'gatt-open', group: 'GATT', keys: 'Enter / Space', combos: [], when: 'gatt', label: 'Open or close a characteristic\'s panel (or a service)' },
  { id: 'gatt-into', group: 'GATT', keys: 'l / →', combos: [], when: 'gatt', label: 'Into an open panel\'s controls (opens it first if closed); h / ← closes, or goes to the service' },
  { id: 'gatt-back', group: 'GATT', keys: 'Esc in a panel', combos: [], when: 'gatt-panel', label: 'Back to the characteristic\'s row' },
  { id: 'gatt-uuid', group: 'GATT', keys: 'click a 128-bit UUID', combos: [], when: 'gatt', label: 'Show it whole, with Copy (or turn on UUID-128 in the bar)' },
  { id: 'gatt-events-split', group: 'GATT', keys: 'Events button', combos: [], when: 'gatt', label: 'Tabbed view: GATT Events beside or below the tree, with a resize handle' },
  // GATT Events (its own window, or inside GATT in tabbed view): the Scanner's
  // table keys, plus a search.
  { id: 'events-search', group: 'GATT Events', keys: '/', combos: ['Slash'], when: ['events', 'events-table', 'events-head'], label: 'Search the events (opens the Search dialog with the box selected)' },
  { id: 'events-next', group: 'GATT Events', keys: 'n', combos: ['KeyN'], when: ['events', 'events-table', 'events-head'], label: 'Next match (moves the table\'s cell cursor there; wraps)' },
  { id: 'events-prev', group: 'GATT Events', keys: 'Shift+N', combos: ['Shift+KeyN'], when: ['events', 'events-table', 'events-head'], label: 'Previous match' },
  { id: 'events-columns', group: 'GATT Events', keys: 'c', combos: ['KeyC'], when: ['events', 'events-table', 'events-head'], label: 'Open the Columns dialog (address, UUID, raw hex, …)' },
  { id: 'events-search-box', group: 'GATT Events', keys: 'Enter / Shift+Enter in the box', combos: [], when: 'settings', label: 'Search dialog: next / previous match (or its ◀ Prev / Next ▶ buttons)' },
  { id: 'events-table', group: 'GATT Events', keys: 'Space, then h j k l, a d, Shift+H/L, Enter', combos: [], when: ['events', 'events-table', 'events-head'], label: 'The table: as in the Scanner — move between cells, sort, move / resize columns, the cell menu (copy, search for this)' },
  { id: 'help', group: 'Everywhere', keys: '?', combos: ['?', 'Mod+Slash'], when: 'always', label: 'Show / hide this list' },
  // No combos: typing is not a binding, it goes to the filter box. Listed so
  // that the one place people look for what the keys do says so.
  { id: 'help-filter', group: 'Everywhere', keys: 'type', combos: [], when: 'help', label: 'While this list is open: filter it by any part of a key or of what it does' },
  { id: 'escape', group: 'Everywhere', keys: 'Esc', combos: ['Escape'], when: ['settings', 'jobs', 'confirm', 'toolbar', 'help', 'drag', 'popover'], label: "Close Settings, Operations, a pane's settings or this list; leave the top bar; cancel a drag" },
];

export const EDITOR_SECTIONS = ['Help', 'Save and run', 'Editing', 'Files', 'Search in files', 'Tabs and split', 'Drag and drop', 'Vim'];
export const GROUPS = ['Windows', 'Arrange', 'Inside a window', 'Editor', 'Scanner', 'GATT', 'GATT Events', 'Everywhere'];

// The banner's contents per context: short, and only what applies now.
// `tiled` marks entries that make no sense in tabs mode.
export const HINTS = {
  editor: [
    { keys: 'Ctrl+S', label: 'save' },
    { keys: 'F5', label: 'run' },
    { keys: 'Ctrl+H/L', label: 'files / text' },
    { keys: 'Alt+[ ]', label: 'tabs' },
    { keys: 'Alt+\\', label: 'split' },
    { keys: 'Alt+/', label: 'editor keys' },
    { keys: '/', label: 'search' },
    { keys: ':', label: 'command' },
    { keys: 'Esc', label: 'leave the text' },
    { keys: 'Alt+HJKL', label: 'focus window' },
  ],
  workspace: [
    { keys: 'HJKL', label: 'controls' },
    { keys: 'Space', label: 'press / open' },
    { keys: 'Alt+HJKL', label: 'focus window' },
    { keys: 'Alt+N', label: 'next window' },
    { keys: 'Alt+1…9', label: 'tab' },
    { keys: 'Alt+Shift+HJKL', label: 'swap', tiled: true },
    { keys: 'Alt+Shift+S', label: 'split-move', tiled: true },
    { keys: 'Alt+-/=', label: 'move split', tiled: true },
    { keys: 'Alt+Ctrl+-/=', label: 'edge out / in', tiled: true },
    { keys: 'Alt+Enter', label: 'split', tiled: true },
    { keys: 'Alt+R', label: 'swap splits', tiled: true },
    { keys: 'Alt+Shift+T', label: 'tabs' },
    { keys: 'Alt+P', label: 'pick pane', tiled: true },
    { keys: 'Alt+T', label: 'float', tiled: true },
    { keys: 'Alt+W', label: 'close', tiled: true },
    { keys: 'Alt+U / F10', label: 'menu bar' },
    { keys: 'Alt+0', label: 'top bar' },
    { keys: 'Alt+A', label: 'operations' },
    { keys: 'Alt+I / S', label: 'settings' },
    { keys: '?', label: 'help' },
  ],
  toolbar: [
    { keys: 'H / L / arrows', label: 'top bar buttons' },
    { keys: 'Space / Enter', label: 'press' },
    { keys: 'Alt+I', label: 'settings' },
    { keys: 'Alt+A', label: 'operations' },
    { keys: 'Esc', label: 'back to window' },
  ],
  jobs: [
    { keys: 'J / K / arrows', label: 'buttons & minimize' },
    { keys: 'Space / Enter', label: 'press' },
    { keys: 'c', label: 'clear done' },
    { keys: 'Alt+Shift+HJKL', label: 'move panel' },
    { keys: 'Alt+A / Esc', label: 'minimize' },
  ],
  'split-move': [
    { keys: 'Alt+Shift+HJKL', label: 'pick the window to split with' },
    { keys: 'release Alt', label: 'then choose which half' },
    { keys: 'Esc', label: 'cancel' },
  ],
  'split-side': [
    { keys: 'HJKL / arrows', label: 'which half of it the pane takes' },
    { keys: 'Enter', label: 'settle it there' },
    { keys: 'Esc', label: 'cancel' },
  ],
  settings: [
    { keys: 'HJKL', label: 'controls' },
    { keys: 'L / H', label: 'expand / collapse' },
    { keys: 'Space', label: 'press / open' },
    { keys: 'Alt+N', label: 'next window' },
    { keys: 'Alt+Shift+HJKL', label: 'move panel' },
    { keys: 'Esc', label: 'close' },
  ],
  popover: [
    { keys: 'J / K / ↑↓', label: 'items' },
    { keys: 'H / L / ←→', label: 'menus / controls' },
    { keys: 'Space / Enter', label: 'select' },
    { keys: 'Esc', label: 'close' },
  ],
  confirm: [
    { keys: 'H / L / ←→', label: 'Cancel / Confirm' },
    { keys: 'Space / Enter', label: 'press' },
    { keys: 'Esc', label: 'cancel' },
  ],
  help: [
    { keys: 'type', label: 'filter' },
    { keys: '\u2191 / \u2193', label: 'scroll' },
    { keys: 'Esc', label: 'clear, then close' },
  ],
  drag: [{ keys: 'Esc', label: 'cancel' }],
  dropdown: [{ keys: 'J / K', label: 'move' }, { keys: 'Space / Enter', label: 'pick' }, { keys: 'Esc', label: 'cancel' }],
};

// The Scanner is the workspace plus a way into its filters; inside one,
// Alt+N means the next box.
HINTS.events = [{ keys: '/', label: 'search' }, { keys: 'n/N', label: 'match' }, { keys: 'c', label: 'columns' }, { keys: 'Space', label: 'table' }, ...HINTS.workspace];
HINTS.gatt = [
  { keys: 'Space', label: 'into the tree' },
  { keys: 'J/K', label: 'move' },
  { keys: 'Enter', label: 'open / close' },
  { keys: 'L', label: 'into the panel' },
  { keys: 'Alt+HJKL', label: 'focus window' },
  { keys: 'Alt+N', label: 'next window' },
];
HINTS['gatt-panel'] = [
  { keys: 'HJKL', label: 'controls' },
  { keys: 'Space', label: 'press' },
  { keys: 'Esc', label: 'back to the row' },
  { keys: 'Alt+HJKL', label: 'focus window' },
];
HINTS['editor-files'] = [
  { keys: 'j/k', label: 'move' }, { keys: 'l', label: 'open' }, { keys: 'h', label: 'collapse' },
  { keys: 'm', label: 'menu' }, { keys: 'Ctrl+L', label: 'text' }, ...HINTS.workspace,
];
HINTS.scanner = [{ keys: '/', label: 'filter' }, { keys: 'c', label: 'columns' }, { keys: 'Space', label: 'table' }, ...HINTS.workspace];
HINTS['scanner-table'] = [
  { keys: 'HJKL', label: 'cell' },
  { keys: 'Enter', label: 'menu' },
  { keys: 'a/d', label: 'sort' },
  { keys: 'Shift+H/L', label: 'width' },
  { keys: '/', label: 'filter' },
  { keys: 'Esc', label: 'leave' },
];
HINTS['scanner-head'] = [
  { keys: 'H/L', label: 'column' },
  { keys: 'Enter', label: 'sort' },
  { keys: 'a/d', label: 'asc / desc' },
  { keys: 'Shift+H/L', label: 'move column' },
  { keys: 'J', label: 'rows' },
  { keys: 'Esc', label: 'leave' },
];
// The table keys are the Scanner's; n / N find.
HINTS['events-table'] = [...HINTS['scanner-table'].filter((h) => h.keys !== '/'), { keys: 'n/N', label: 'match' }, { keys: '/', label: 'search' }];
HINTS['events-head'] = HINTS['scanner-head'];
HINTS['scanner-filter'] = [
  { keys: 'Alt+N', label: 'next filter' },
  { keys: 'Alt+Shift+N', label: 'previous filter' },
  { keys: 'Esc', label: 'leave the box (again: close)' },
];

// 'Mod+Shift+KeyH' -> { mod, shift, code }; '?' -> { key: '?' }; 'Escape' -> code.
export function parseCombo(s) {
  if (s === '?') return { key: '?' };
  const parts = s.split('+');
  const code = parts.pop();
  return {
    mod: parts.includes('Mod'),
    shift: parts.includes('Shift'),
    ctrl: parts.includes('Ctrl'),
    code,
  };
}

export function matches(e, combo) {
  const c = typeof combo === 'string' ? parseCombo(combo) : combo;
  if (e.metaKey) return false;
  if (c.key !== undefined) return e.key === c.key && !e.altKey && !e.ctrlKey;
  // Exact, both ways: a binding without Ctrl must not fire with Ctrl held,
  // or adding the first Ctrl binding would quietly double every other one.
  if (e.ctrlKey !== !!c.ctrl) return false;
  if (e.altKey !== !!c.mod) return false;
  if (e.shiftKey !== !!c.shift) return false;
  return e.code === c.code;
}

// Contexts that are the workspace with something extra: every workspace
// binding (Alt+hjkl and the rest) applies in them too, plus their own.
// ('scanner-filter' is a box in a dialog, not the workspace: only its own keys.)
const WORKSPACE_LIKE = new Set(['toolbar', 'editor', 'editor-files', 'scanner', 'scanner-table', 'scanner-head', 'gatt', 'gatt-panel', 'events', 'events-table', 'events-head']);

// A context that is another one plus more: everything bound there applies
// here too (the editor's file list is still the editor -- Ctrl+S, Alt+B).
const INHERITS = { 'editor-files': 'editor' };

// Dynamic context hints registered at runtime by PEX UIs and windows (via
// app.ui.registerHints / keys.registerHints). Stored separately from static
// HINTS so unloading a PEX UI leaves zero residue.
const CUSTOM_HINTS = new Map();       // contextId -> Array|{keys,label} | () => Array
const CUSTOM_WORKSPACE = new Set();   // contextIds added as workspace-like
const CUSTOM_INHERITS = new Map();    // contextId -> parentContextId

export function registerContextHints(contextId, hints, { inherit = null, workspaceLike = true } = {}) {
  if (!contextId || (typeof hints !== 'function' && !Array.isArray(hints))) return () => {};
  CUSTOM_HINTS.set(contextId, hints);
  if (workspaceLike) CUSTOM_WORKSPACE.add(contextId);
  else CUSTOM_WORKSPACE.delete(contextId);
  if (inherit) CUSTOM_INHERITS.set(contextId, inherit);
  else CUSTOM_INHERITS.delete(contextId);
  return () => unregisterContextHints(contextId);
}

export function unregisterContextHints(contextId) {
  const had = CUSTOM_HINTS.delete(contextId);
  CUSTOM_WORKSPACE.delete(contextId);
  CUSTOM_INHERITS.delete(contextId);
  return had;
}

export function hasContextHints(contextId) {
  return CUSTOM_HINTS.has(contextId);
}

function resolveHints(context) {
  const dyn = CUSTOM_HINTS.get(context);
  if (dyn !== undefined) {
    try {
      const list = typeof dyn === 'function' ? dyn() : dyn;
      return Array.isArray(list) ? list : [];
    } catch {
      return [];
    }
  }
  return HINTS[context] || [];
}

function applies(b, context) {
  const w = Array.isArray(b.when) ? b.when : [b.when];
  const parent = INHERITS[context] || CUSTOM_INHERITS.get(context);
  return w.includes('always') || w.includes(context) || (parent && w.includes(parent)) ||
    ((WORKSPACE_LIKE.has(context) || CUSTOM_WORKSPACE.has(context)) && w.includes('workspace'));
}

// A context's own bindings come before the workspace's it inherits, so one
// may take over a workspace key while it lasts (Alt+N in a Scanner filter
// box steps between the boxes, not the windows).
export function bindingsFor(context) {
  const own = (b) => (Array.isArray(b.when) ? b.when : [b.when]).includes(context);
  const all = BINDINGS.filter((b) => applies(b, context));
  return [...all.filter(own), ...all.filter((b) => !own(b))];
}

// Pressing a modifier is not "some other key" — it must not end an armed
// prefix on its way to the key it modifies.
const MODIFIER_KEYS = new Set(['Alt', 'Shift', 'Control', 'Meta', 'CapsLock']);

const KBD_KEY = 'btgw.kbd';

export class Keys {
  /*
    actions:     { [binding id]: (e) => void }
    getContext:  () => 'workspace' | 'settings' | 'help' | 'drag'
    getNavRoots: () => [element...] — what plain h/j/k/l navigate within
    isTabs:      () => boolean — hides the tiled-only hints
    hintEl:      the banner element
  */
  constructor({ actions, getContext, getNavRoots, onPopoverKey, isTabs, hintEl }) {
    this._actions = actions;
    this._escOwners = new WeakMap();    // text field -> (e) => took it?
    this._getContext = getContext;
    this._onPopoverKey = onPopoverKey || null;
    // An armed context that owns the keyboard ahead of everything but the
    // dropdown. `sticky` ones last until something ends them (a key released,
    // Esc); the rest own exactly the next keystroke.
    this._pending = null;
    this._pendingSticky = false;
    // Whether releasing Alt is what ends this one (a chord being held) or
    // whether it lasts until one of its own keys ends it.
    this._pendingAltUp = false;
    // Called when an armed context ends without having acted.
    this._onDisarm = null;
    this._isTabs = isTabs || (() => false);
    this._hint = hintEl;
    this._lastHint = null;
    this.dropdown = new Dropdown();
    this.nav = new Nav({ getRoots: getNavRoots || (() => []) });

    // A returning keyboard user gets the banner from the first paint; a
    // touch-only session never sets the flag and never sees it.
    let seen = false;
    try {
      seen = window.localStorage.getItem(KBD_KEY) === '1';
    } catch {
      seen = false;
    }
    if (seen) document.body.dataset.kbd = '1';

    // Capture phase, on the window: uPlot and the panels stop propagation of
    // some events on their own elements, and a shortcut must not depend on
    // which element happened to have focus.
    window.addEventListener('keydown', (e) => this._onKey(e), true);
    window.addEventListener('keyup', (e) => this._onKeyUp(e), true);
    // A gesture held with Alt can outlive the page's focus — Alt alone opens
    // the menu bar on some platforms — and a keyup that never arrives would
    // strand it armed.
    window.addEventListener('blur', () => {
      if (this._pendingAltUp) this.disarm();
    });
    document.addEventListener('focusin', () => this.refreshHint());
    document.addEventListener('focusout', () => queueMicrotask(() => this.refreshHint()));
    this.refreshHint();
  }

  get keyboardUser() {
    return document.body.dataset.kbd === '1';
  }

  _markKeyboardUser() {
    if (this.keyboardUser) return;
    document.body.dataset.kbd = '1';
    try {
      window.localStorage.setItem(KBD_KEY, '1');
    } catch {
      // Not persisting is fine; the banner still shows this session.
    }
    this.refreshHint();
  }

  // The context, with the dropdown popup on top of everything and an armed
  // prefix just under it.
  context() {
    if (this.dropdown.isOpen) return 'dropdown';
    return this._pending || this._getContext();
  }

  // Arm a context. The banner changes to say what the next key will do,
  // which is the whole reason this is a context rather than a flag.
  // `sticky` keeps it armed across keystrokes — for a gesture held down,
  // where the end is a key coming up rather than a key going down.
  arm(context, { sticky = false, altUp = false, onDisarm = null } = {}) {
    this._pending = context;
    this._pendingSticky = sticky;
    this._pendingAltUp = altUp;
    this._onDisarm = onDisarm;
    this.refreshHint();
  }

  // Ends an armed context. `acted` means a binding of its own ran, so the
  // caller has already done whatever the gesture was for and needs no
  // cleanup.
  disarm(acted = false) {
    if (!this._pending) return false;
    const cb = this._onDisarm;
    this._pending = null;
    this._pendingSticky = false;
    this._pendingAltUp = false;
    this._onDisarm = null;
    if (!acted) cb?.();
    this.refreshHint();
    return true;
  }

  // The end of a held gesture is a key coming up, not going down. Alt is the
  // one that matters: phase one's keys are Alt(+Shift)+direction, so the
  // chord is over when Alt is released, whatever happened to Shift or to the
  // letter that started it.
  _onKeyUp(e) {
    if (!this._pendingAltUp || e.key !== 'Alt') return;
    const cb = this._onDisarm;
    this._pending = null;
    this._pendingSticky = false;
    this._pendingAltUp = false;
    this._onDisarm = null;
    cb?.(true);
    this.refreshHint();
  }

  _onKey(e) {
    if (e.defaultPrevented || e.isComposing) return;
    const ae0 = document.activeElement;
    const escOwned = this._escOwners.has(ae0);
    const helpCtx = this.context() === 'help';
    // Ctrl+Alt counts too, now that the special resize uses it.
    const isAlt = e.altKey && !e.metaKey && e.key !== 'Alt';
    if (e.key === 'Tab' || e.key === '?' || isAlt) this._markKeyboardUser();

    // The dropdown popup owns the keyboard while it is up; an Alt combo
    // closes it and goes on to do its own thing.
    if (this.dropdown.isOpen) {
      if (isAlt) {
        this.dropdown.close(false);
      } else {
        if (this.dropdown.handleKey(e)) {
          e.preventDefault();
          e.stopPropagation();
        }
        this.refreshHint();
        return;
      }
    }

    // Browse-vs-Edit Mode on standard form fields (textboxes, numeric inputs, sliders).
    // Full-pane editors (ownEscape), composite inline inputs (data-nav-own-edit), and Help filter keep direct typing semantics.
    const ownEdit = !!ae0?.hasAttribute?.('data-nav-own-edit');
    if (!escOwned && !helpCtx && !isAlt && !ownEdit && (isTextField(ae0) || isRangeField(ae0))) {
      const fRes = handleFieldKey(e, ae0);
      if (fRes) {
        e.preventDefault();
        e.stopPropagation();
        this._markKeyboardUser();
        this.refreshHint();
        return;
      }
    }

    const typing = isTextField(ae0) && (isFieldEditing(ae0) || ownEdit || escOwned || helpCtx);

    // Esc in a text field leaves the field; the next Esc reaches the app.
    if (typing) {
      if (ownEdit && !isAlt) return;
      // A text field may own Esc for as long as it means something inside
      // it: the editor's vim layer drops from insert to normal mode on Esc,
      // and only a SECOND Esc (in normal mode) should leave the field. The
      // owner says whether it took the key; if not, the rules below apply.
      const escOwner = e.key === 'Escape' && this._escOwners.get(document.activeElement);
      if (escOwner && escOwner(e)) {
        e.preventDefault();
        e.stopPropagation();
        this.refreshHint();
        return;
      }
      // Esc in a text field leaves the field; the next Esc reaches the app.
      // Not in the help overlay: there the field is a filter over the list
      // it sits above, nothing else is focusable, and Esc means "clear it,
      // then close" — which is the app's business, so the key goes through.
      if (e.key === 'Escape' && this.context() !== 'help') {
        document.activeElement.blur();
        e.preventDefault();
        this.refreshHint();
        return;
      }
      // Ctrl-combos and function keys reach the bindings from inside a text
      // field ONLY when one is bound in this context -- Ctrl+S saves and F5
      // runs in the editor, while Ctrl+C/V/Z and every unbound key stay the
      // browser's, untouched.
      const shortcut = (e.ctrlKey || /^F\d{1,2}$/.test(e.key)) &&
        bindingsFor(this.context()).some((b) => b.combos.some((c) => matches(e, c)));
      if (e.key !== 'Escape' && !isAlt && !shortcut) return;
    }

    // Non-text interactive controls in edit/grab mode (e.g. a Space-grabbed
    // BlockGroups card) own plain keys and Escape until they clear data-nav-editing,
    // so Escape drops/cancels the grab instead of closing the parent modal.
    if (!typing && !isAlt && !e.metaKey && isFieldEditing(ae0) && !isTextField(ae0) && !isRangeField(ae0)) {
      return;
    }

    // Tab / Shift+Tab on a <select> step its value in place: the direction
    // keys are for moving on, and the native dropdown is a window we cannot
    // see into. Leaving a <select> is h/j/k/l like everything else.
    const activeSelect = document.activeElement?.tagName === 'SELECT'
      ? document.activeElement
      : document.activeElement?._select || null;
    if (e.key === 'Tab' && !e.altKey && !e.ctrlKey && !e.metaKey && activeSelect) {
      stepSelect(activeSelect, e.shiftKey ? -1 : 1);
      e.preventDefault();
      e.stopPropagation();
      this.refreshHint();
      return;
    }

    // An armed context owns the keyboard — except a bare modifier, which is
    // just a finger still on its way to the real key.
    if (this._pending && !MODIFIER_KEYS.has(e.key)) {
      const armed = this._pending;
      const sticky = this._pendingSticky;
      let ran = false;
      for (const b of bindingsFor(armed)) {
        if (!b.combos.some((c) => matches(e, c))) continue;
        const fn = this._actions[b.id];
        if (!fn) continue;
        if (!sticky) this.disarm(true);
        fn(e, b);
        ran = true;
        break;
      }
      if (ran || (sticky && e.key !== 'Escape')) {
        // A sticky gesture swallows what it does not know rather than
        // cancelling on it: the chord is still held, and the auto-repeat of
        // the key that started it arrives here every few tens of ms.
        e.preventDefault();
        e.stopPropagation();
        this.refreshHint();
        return;
      }
      // Not one of its keys: the mode is off and the key goes on to mean
      // whatever it normally means (so Esc simply cancels).
      this.disarm();
    }

    const context = this.context();
    let handled = false;
    for (const b of bindingsFor(context)) {
      if (!b.combos.some((c) => matches(e, c))) continue;
      const fn = this._actions[b.id];
      if (!fn) continue;
      fn(e, b);
      handled = true;
      break;
    }
    // Plain keys inside the focused window: h/j/k/l and arrows move between
    // controls, Space/Enter on a <select> open the popup, lists take their
    // own keys (Shift is allowed through for G). Outside text fields only
    // (already returned above).
    const plain = !e.altKey && !e.ctrlKey && !e.metaKey;
    // Never the in-window navigation from inside a text field: a key that
    // got this far there was a bound shortcut, not a direction.
    if (!handled && plain && context !== 'drag' && !typing) {
      const ae = document.activeElement;
      const aeSel = ae?.tagName === 'SELECT' ? ae : ae?._select || null;
      if ((e.code === 'Space' || e.code === 'Enter') && !e.shiftKey && aeSel) {
        handled = this.dropdown.open(aeSel);
      } else if (context === 'popover' && this._onPopoverKey?.(e)) {
        handled = true;
        this._markKeyboardUser();
      } else if (this.nav.handle(e)) {
        handled = true;
        this._markKeyboardUser();
      }
    }

    // Alt+arrows navigate history / scroll in some browsers; a miss must not
    // fling the page back. Other unmatched Alt combos are left alone (the
    // Firefox menu bar, accesskeys).
    if (handled || (isAlt && e.code.startsWith('Arrow'))) e.preventDefault();
    if (handled) {
      e.stopPropagation();
      this.refreshHint();
    }
  }

  // Lets a text field take Esc before the "Esc leaves the field" rule.
  // `fn(e)` returns true when it used the key.
  ownEscape(el, fn) {
    this._escOwners.set(el, fn);
  }

  // Register contextual hints for a window or PEX UI sub-context.
  // Returns a disposer that removes them and refreshes the hint bar.
  registerHints(contextId, hints, opts) {
    const off = registerContextHints(contextId, hints, opts);
    this.refreshHint();
    return () => { off(); this.refreshHint(); };
  }

  unregisterHints(contextId) {
    if (unregisterContextHints(contextId)) this.refreshHint();
  }

  hasHints(contextId) {
    return hasContextHints(contextId);
  }

  // Rebuilds the banner for the current context. Cheap enough to call from
  // every focus change and layout pass: it compares the text it would
  // render and touches the DOM only when that changed.
  refreshHint() {
    if (!this._hint) return;
    const context = this.context();
    const tabs = this._isTabs();
    const ae = document.activeElement;
    let items = null;
    if (ae && !this._escOwners.has(ae) && context !== 'help' && context !== 'dropdown' && context !== 'drag') {
      const em = ae.getAttribute?.('data-nav-editing') || '';
      if (isNumericField(ae)) {
        items = em === 'adjust'
          ? [{ keys: 'j/k', label: 'step' }, { keys: '0-9', label: 'type' }, { keys: 'Space / Esc', label: 'done' }]
          : em
            ? [{ keys: '0-9', label: 'digits' }, { keys: 'Space / Enter / Esc', label: 'done' }]
            : [{ keys: '0-9', label: 'type' }, { keys: 'Space', label: 'adjust' }, { keys: 'h j k l', label: 'move' }];
      } else if (isRangeField(ae)) {
        items = em
          ? [{ keys: 'h j k l', label: 'adjust' }, { keys: 'Space / Esc', label: 'done' }]
          : [{ keys: 'Space', label: 'adjust' }, { keys: 'h j k l', label: 'move' }];
      } else if (ae.classList?.contains('btgw-tmr-input')) {
        items = [{ keys: 'hh:mm:ss / 90m / 1h30m', label: 'type' }, { keys: 'Enter', label: 'apply' }, { keys: 'Esc', label: 'cancel' }];
      } else if (ae.classList?.contains('btgw-tmr')) {
        items = em === 'adjust'
          ? [{ keys: 'h j k l', label: 'step (Shift coarse)' }, { keys: '0', label: 'clear' }, { keys: 'E / 1-9', label: 'type' }, { keys: 'Space / Esc', label: 'apply / cancel' }]
          : [{ keys: 'Space', label: 'adjust' }, { keys: '0-9 / E', label: 'type time' }, { keys: 'h j k l', label: 'move' }];
      } else if (ae.classList?.contains('btgw-step')) {
        items = em === 'adjust'
          ? [{ keys: 'h j k l', label: 'step (Shift coarse)' }, { keys: '0-9', label: 'type' }, { keys: 'Space / Esc', label: 'apply / cancel' }]
          : em
            ? [{ keys: '0-9', label: 'digits' }, { keys: 'Space / Enter / Esc', label: 'apply / cancel' }]
            : [{ keys: 'Space', label: 'adjust' }, { keys: '0-9', label: 'type' }, { keys: 'h j k l', label: 'move' }];
      } else if (ae.classList?.contains('btgw-seg')) {
        items = em
          ? [{ keys: 'h/l ←/→', label: 'slide' }, { keys: 'Space / Enter', label: 'apply' }, { keys: 'Esc', label: 'cancel' }]
          : [{ keys: 'Space', label: 'select option' }, { keys: 'h j k l', label: 'move' }];
      } else if (isTextField(ae)) {
        items = em
          ? [{ keys: 'Esc', label: 'done editing' }]
          : [{ keys: 'Space', label: 'edit text' }, { keys: 'h j k l', label: 'move' }];
      } else if (ae.tagName === 'SELECT' || ae._select) {
        items = [{ keys: 'Space', label: 'open dropdown' }, { keys: 'h j k l', label: 'move' }];
      } else if (ae.classList?.contains('bg-card')) {
        items = em
          ? [{ keys: 'h j k l / arrows', label: 'move card' }, { keys: 'Space / Enter', label: 'drop' }, { keys: 'Esc', label: 'cancel' }]
          : [{ keys: 'Space', label: 'grab' }, { keys: 'Ctrl+h j k l', label: 'move' }, { keys: 'h j k l', label: 'navigate' }];
      }
    }
    if (!items) items = resolveHints(context).filter((h) => h && !(h.tiled && tabs));
    const show = this.keyboardUser && items.length > 0;
    const sig = show ? `${context}|${tabs}|${items.map((h) => `${h.keys}:${h.label}`).join('\0')}` : '';
    if (sig === this._lastHint) return;
    this._lastHint = sig;
    this._hint.hidden = !show;
    if (!show) return;
    const frag = document.createDocumentFragment();
    for (const h of items) {
      const span = document.createElement('span');
      span.className = 'hint';
      const kbd = document.createElement('kbd');
      kbd.textContent = h.keys;
      span.append(kbd, ` ${h.label}`);
      frag.appendChild(span);
    }
    this._hint.replaceChildren(frag);
  }
}

export { IS_MAC };
