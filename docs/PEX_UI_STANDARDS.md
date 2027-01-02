# BTGW UI & PEX UI Standardization Guide

> **Status**: Living draft (v0.4) — defines a **lightweight, boot-loaded, deeply integrated BTGW UI Framework** anchored on the **Editor UI top menu bar** (`web/js/editor/menus.js` + `barcustom.js`) and core `Grid` (`web/js/controls/grid.js`).

This document defines the architecture, size budgets, shell integration, top menu bar, data grid, graphing chrome, and lifecycle rules for **all BTGW windows and PEX UIs** (`js/pexui/*`).

---

## 1. Core Design Principles

1. **Lightweight, Boot-Loaded, Deeply Integrated Framework**
   - The BTGW UI Framework is **not** an afterthought or a heavy external bundle — it is one of the **first things loaded with the base webapp shell** (`app.js`) and is deeply wired into `app.popover`, `app.keys` / `nav.js`, `app.prefs`, `#icon-sprite`, and the window lifecycle (`onShow` / `onHide` / `dispose`).
   - Because it is already resident in browser memory at boot, every core window and every PEX UI gets standardized menus, popovers, toolbar customization, and spreadsheet grids at **zero extra transfer cost** (critical over low-bandwidth BLE NUS, USB Serial, and WireGuard/LAN peer proxies).
2. **Started From the Editor UI Top Menu Bar**
   - The Editor's top bar ([`web/js/editor/menus.js`](../web/js/editor/menus.js), [`web/js/editor/barcustom.js`](../web/js/editor/barcustom.js), and [`web/js/popover.js`](../web/js/popover.js)) is our baseline interaction and visual standard.
   - Extracting it into `web/js/controls/menubar.js` and migrating the Editor onto it first guarantees zero regression and proves the framework on our most complex window.
3. **No Cluttered Button Rows, Zero Duplicate Controls (With Targeted Viewport Shortcut Exceptions)**
   - Do **not** hardcode rows of action buttons across a window's top bar. Every action belongs in **one canonical place** in the menu hierarchy.
   - Users who want one-tap toolbar buttons pin them via **`View → Customize toolbar…`** (backed by one shared action state map so menu rows and pinned buttons never drift).
   - **Targeted Viewport Overlay Exceptions**: Where a single high-frequency control dramatically improves usability without cluttering the top bar, a window may place a compact overlay shortcut directly in a corner of its main viewport (for example, a small **`Live`** right-edge-lock button tucked in a corner of a graph viewport). Every such overlay shortcut MUST mirror its canonical menu item (`View → Follow Live`) and stay 100% state-synchronized with it.
4. **Predictable Top-Level Menu Categories**
   - **`File`** — New, Open, Import, Export, Download, Save, Upload, Clear/Reset session data
   - **`Data`** *(when the window streams or selects a live data source)* — Source/Meter selection, Sample Rate selection, Start / Pause sampling
   - **`View`** — Follow live, Channels, Show section (markers, limits, time window, filters, columns), Independent Graphs / Layout toggles, **`Customize toolbar…`** *(always reachable)*
   - **`Logging`** *(when recording / historical queries apply)* — Start / Pause / Resume / Stop / Restart recording *(destructive restarts require confirm dialog)*, Reset counters (e.g., `Reset Wh`), Fetch Backlog, Manage Logs & Browser Cache
   - **Domain Menu(s)** *(only when needed — e.g., `PEX`, `Lua`, `Device`, `Trigger`)* — Hardware/protocol actions
   - **`Help`** *(optional — only include when a window has substantial keyboard/reference docs; omit on compact windows like Readout and Meter Graph)*

---

## 2. Core UI Framework Architecture, Budgets & Deep Shell Integration

### 2.1 Load Priority & Strict Gzipped Size Budgets
The framework is split into a **tiny boot-resident core** (loaded with `app.js` on initial page load) and **lazy-on-demand secondary dialogs** (0 bytes at boot):

| Layer | Module(s) | Load Timing | Max Budget (gzipped) |
|---|---|---|---|
| **Shell Core CSS** | `.btgw-bar`, `.btgw-menu`, `.btgw-grid` rules in `css/shell.css` / `css/app.css` | First paint (`<head>`) | Included in base CSS |
| **Icon Sprite** | `#icon-sprite` inline `<svg>` in `index.html` | First paint (`<body>`) | Already inline (0 extra reqs) |
| **Popover Host** | `web/js/popover.js` | Boot (`app.js`) | ≤ 3.0 KiB *(currently 2.5 KiB)* |
| **MenuBar Core** | `web/js/controls/menubar.js` + `ui.js` | Boot (`app.js`) | **≤ 5.5 KiB** *(unminified gz, zero deps)* |
| **Block-Groups Core** | `web/js/controls/blockgroups.js` | Boot (`app.js` via `ui.js`) | **≤ 5.5 KiB** *(unminified gz, currently ~5.1 KiB, zero deps)* |
| **Switch, Segmented, Stepper & Timer** | `web/js/controls/switches.js` + `segmented.js` + `stepper.js` + `timer.js` | Boot (`app.js` via `ui.js`) | **≤ 10.5 KiB** *(combined unminified gz, ~3.5 KiB minified in pack)* |
| **Data Grid Core** | `web/js/controls/grid.js` + `gridmodel.js` | Boot (`app.js`) or first grid window | **≤ 6.5 KiB** *(currently ~5.8 KiB)* |
| **Toolbar Customizer** | `web/js/controls/barcustom.js` | Lazy `import()` on `Customize toolbar…` | ≤ 3.0 KiB *(0 B at boot)* |
| **Columns Dialog** | `web/js/controls/columnsdialog.js` | Lazy `import()` on demand | ≤ 1.2 KiB *(0 B at boot)* |
| **Graph Core** | `web/js/libs/tsgraph-lite.js` | Lazy `import()` only by graph windows | **≤ 25.0 KiB** *(currently 24.98 KiB)* |

**Zero-Duplication Rule**: PEX UIs (`js/pexui/*`) MUST NOT bundle their own copies of `MenuBar`, `BarCustomizer`, `Grid`, `Popover`, or inline SVG icons. They consume the boot-loaded framework via `ctx.ui` / `app.ui` (or `import { MenuBar } from '../../controls/menubar.js'`, which resolves to the already-loaded ES module singleton with 0 extra network traffic).

### 2.2 Deep Integration Into the BTGW Shell (`app.ui` & `ctx.ui`)
`app.js` creates and exposes `app.ui` (also passed on every window/PEX UI `ctx.ui`) at boot so every UI automatically inherits shell-wide services:

- **`app.ui.createMenuBar(opts)`** — Constructs a `MenuBar` wired directly to `app.popover`, `app.prefs`, `app.keys`, `app.registerDialog` (for lazy customizer), and `app.ui.icon`.
- **`app.ui.createGrid(table, opts)`** — Constructs a `Grid` wired to `app.prefs.tables`, `nav.js` keyboard navigation, and optional `MenuBar` `View → Columns` binding.
- **`app.ui.createBlockGroups(opts)`** — Constructs a `BlockGroups` multi-group draggable & keyboard-rearrangeable card control (`web/js/controls/blockgroups.js`) integrated with `nav.js` / `keys.js`.
- **`app.ui.createSwitch(opts)`** — Constructs a standardized On/Off `ToggleSwitch` (`web/js/controls/switches.js`, `pill` or `track` variant).
- **`app.ui.createSegmented(opts)`** — Constructs a sliding `SegmentedControl` radio bar (`web/js/controls/segmented.js`, 4 styles, per-option tones, Browse-vs-Edit keyboard contract).
- **`app.ui.createStepper(opts)`** — Constructs an increment/decrement `Stepper` (`web/js/controls/stepper.js`, `compact` or `pill` variant, hold-to-repeat with single commit on release, direct numeric typing, Browse-vs-Edit keyboard contract).
- **`app.ui.createTimer(opts)`** — Constructs a `hh:mm:ss` duration/countdown `TimerControl` (`web/js/controls/timer.js`, configurable dec/inc step buttons, click-to-edit hidden manual input, local 1 s countdown, hold-to-repeat, Browse-vs-Edit keyboard contract).
- **`app.ui.createDialog(opts)`** — Constructs and registers a floating/sheet `Dialog` (`web/js/modals/dialog.js`) with automatic z-index stacking and optional `headerExtra` header control slot.
- **`app.ui.registerHints(contextId, hintsOrFn, opts?)`** — Registers contextual keyboard navigation instructions for a window or sub-context so the bottom `#keyhint` bar displays them **only while the user's navigation is inside that app/context** (`app.ui.unregisterHints(id)` / `app.ui.refreshHints()`).
- **`app.ui.confirm({ title, message, ok, danger })`** — Keyboard-friendly confirmation dialog (`H/L/←→` between Cancel & Confirm, `Space`/`Enter` press, `Esc` cancel; never browser `window.confirm`).
- **`app.ui.icon(id)`** — Renders `<svg class="btgw-ico" aria-hidden="true"><use href="#i-${id}"/></svg>` from the boot-inline `#icon-sprite`.
- **Automatic Popover & Focus Integration**:
  - Opening any `MenuBar` dropdown uses the single viewport-anchored `app.popover` on `document.body`, so `app.getContext()` automatically enters `'popover'` mode (Esc closes cleanly, `hjkl`/Arrows navigate inside the menu, layout/tile changes dismiss cleanly).
  - Moving a window to `#pane-park` (`onHide`) or disposing it (`dispose`) automatically closes any popover owned by that window's `MenuBar` and cleans up listeners.
- **Unified Preference Persistence**:
  - `prefs.bars[windowId]` stores each window's 3-zone toolbar layout (automatically migrating Editor's legacy `prefs.edBar`).
  - `prefs.tables[tableId]` stores each grid's column widths, order, hidden columns, and active sort.
- **Unified Keyboard Shortcut Awareness**:
  - `MenuBar` action `keys` metadata displays in menu rows and bar tooltips AND can feed directly into a window's `Help → Shortcuts` listing so shortcut docs never drift from reality.

---

## 3. Standard Top Menu Bar Specification (`web/js/controls/menubar.js`)

Extracted directly from the Editor's menu bar and generalized for every core window and PEX UI.

### 3.1 Bar Layout & Three Zones
Every standardized window top bar uses the Editor's three-zone layout (`.btgw-bar`, `.btgw-zone[data-zone="left|center|right"]`):

| Zone | Typical Contents |
|---|---|
| **`left`** | Optional context picker slot (e.g. `[Meter ▾]`), menu words (`File`, `View`, `Logging`, domain menu, `Help`), optional pinned quick-toggle icons |
| **`center`** | Empty by default (collapses); when non-empty, bar switches to 3-column grid (`.btgw-bar-centered`) to keep center items truly centered |
| **`right`** | Compact live status/context slots (e.g. Editor's `"2 files selected ▾"`, Meter Graph's `Live` pill + `"10 SPS · 240 pts"`, USB-PD's `"124 events"`) |

- A clean visual gap separates menu words (`.btgw-m`) from adjacent action buttons or slots (`.btgw-a`, `.btgw-slot`).
- On narrow/mobile viewports, menus remain accessible without horizontal button overflow, and dropdowns clamp to viewport height with smooth scrolling.

### 3.2 Declarative Menu & Action Table
A window defines its menus once as plain data:

```js
const menus = [
  {
    id: 'file',
    label: 'File',
    title: 'Import, export, and session actions',
    items: [
      { act: 'open',   label: 'Open capture…', icon: 'upload' },
      { act: 'export', label: 'Export CSV…',   icon: 'download', short: 'Export', keys: 'Ctrl+E' },
      '-',
      { act: 'clear',  label: 'Clear buffer',  danger: true },
    ],
  },
  {
    id: 'view',
    label: 'View',
    title: 'Layout, filters, columns, and toolbar',
    items: [
      { act: 'live', label: 'Follow live', check: true, keys: 'L', short: 'Live' },
      { group: 'Layout' },
      { act: 'layout-combined', label: 'Combined V & I', radio: 'layout', value: 'combined' },
      { act: 'layout-split',    label: 'Split V & I',    radio: 'layout', value: 'split' },
      '-',
      { sub: 'columns', label: 'Columns', open: false, items: [
        { act: 'col-time', label: 'Time', check: true, keepOpen: true },
        { act: 'col-sop',  label: 'SOP',  check: true, keepOpen: true },
        '-',
        { act: 'col-reset', label: 'Reset columns' },
      ] },
      '-',
      { act: 'custombar', label: 'Customize toolbar…' },
    ],
  },
  { id: 'help', label: 'Help', items: [{ act: 'help', label: 'Shortcuts & gestures', keys: 'Alt+/' }] },
];
```

#### Supported Menu Item Types
1. **Action**: `{ act, label, short?, icon?, keys?, danger?, title? }`
   - Closes popover and invokes `onAction(act, btn)`. `short` is used if pinned to the bar without an icon.
2. **Toggle (`check: true`)**: `{ act, label, check: true, keepOpen?, keys?, short?, icon? }`
   - Renders with a 12×12 tickbox (`.mi-tick`) highlighted in `--green` with `✓` when active (`is-on`, `aria-checked="true"`).
   - **Label never mutates** between on/off states.
   - `keepOpen: true` keeps the menu open for multi-toggle sections (e.g., Channels, Filters, Columns) while syncing checkmarks in place.
3. **Choice (`radio: '<group>'`)**: `{ act, label, radio, value?, keepOpen?, keys?, short? }`
   - Renders with a radio indicator (`role="menuitemradio"`, `aria-checked`) for mutually exclusive options (sample rate, layout mode, time window).
4. **Section Header**: `{ group: 'Section Name' }` — uppercase dimmed group label.
5. **Separator**: `'-'` — auto-collapsed via `tidySeparators()` whenever neighboring items are hidden.
6. **Collapsible Submenu**: `{ sub, label, icon?, open?, items: [...] }` — inline expandable submenu (`.btgw-sub` / `.btgw-sub-items` with `▸`/`▾` chevron, left border rail, `app.popover.reposition()`). Touch, mouse, and keyboard friendly — **no hover-only flyouts**.
7. **Embedded Control Row** *(optional)*: `{ widget: '<id>', render(el) }` — lets compact inputs (Filter search box, Y-axis Min/Max) live neatly inside a `View` submenu instead of cluttering the top bar.

### 3.3 Keyboard Navigation, Mobile Sheet & Touch Ergonomics
- **Pointer / Hover**: Click/tap a top-level menu button toggles it (`aria-expanded="true|false"`); hovering a sibling menu button while one menu is open smoothly switches menus (`pointerType === 'mouse'`).
- **Full Keyboard Navigation Contract (Shared by All `MenuBar` Windows & PEX UIs)**:
  - **Jump to Window Menu Bar (`Alt+U` / `F10`)**: Pressing `Alt+U` or `F10` from anywhere inside an active window focuses the first visible top-level menu button (`.ed-m`) in that window's `[role="menubar"]` (falling back to the first control in `.um-bar` / `.pane-bar` for legacy bars). Pressing `Alt+U` / `F10` again returns focus to where you were in the window. While focused on a closed `.ed-m` button, `Space` (or `Enter`) opens the dropdown, and `h`/`l`/`j`/`k`/arrows move across bar/page controls without accidentally opening menus.
  - **Capture-Phase Integration**: `MenuBar` passes an `onKey` handler into `app.popover.toggle(...)`, which `app.keys` invokes via `app.popover.handleKey(e)` ahead of generic `nav.js` spatial movement whenever `context === 'popover'`. Every core window (including **Editor**, **Console**, **Scanner**, **GATT**, **Hardware**) and every **PEX UI** using `app.ui.createMenuBar` inherits this behavior automatically with zero per-window code.
  - **Top-Level Menu Switching (Respecting User Layout)**: While any menu is open, **`ArrowRight` / `l`** opens the next visible top-level menu to the right and **`ArrowLeft` / `h`** opens the previous visible top-level menu to the left, wrapping cleanly across all visible zones (`left` → `center` → `right`, including dynamically registered menus and excluding hidden/disabled/parked menus). Because traversal reads the live DOM order of visible `.ed-m` buttons, user toolbar customizations (`View → Customize toolbar…`) are always honored.
  - **Item Traversal & Focus Hygiene**: Opening or switching to a menu automatically focuses its first visible, enabled control (never hidden or disabled buttons). **`ArrowDown` / `j`** and **`ArrowUp` / `k`** wrap through visible enabled menu items and embedded `.mi-widget` controls; **`Home`** / **`End`** jump to the first / last item; **`Space` / `Enter`** activates; **`Escape`** closes the menu and restores focus to its top-level menu button.
  - **Inline Collapsible Submenus**: When focus is on a collapsible submenu toggle (`[data-sub-toggle]`), **`ArrowRight` / `l`** expands it if collapsed and **`ArrowLeft` / `h`** collapses it if expanded; otherwise left/right switches to the adjacent top-level menu. Embedded `<input>`, `<select>`, and `<textarea>` controls follow the **Browse vs Edit Mode** rules in §3.3.1 so `j`/`k`/arrows keep navigating the menu until the user enters Edit Mode (`Space` or digits on numeric fields), and `Esc` exits Edit Mode back to the field before a second `Esc` closes the menu.

#### 3.3.1 Form Field & Interactive Control Keyboard Contract (Browse vs Edit Mode)
To allow full `h`/`j`/`k`/`l` and arrow-key navigation across any window, modal, or menu without trapping focus or accidentally modifying values, all form fields and interactive controls MUST distinguish **Browse (Selected) Mode** from **Edit / Adjust Mode** (`[data-nav-editing]`):

- **General Rule (Never Trap `h`/`j`/`k`/`l` or Arrows)**:
  - Keyboard navigation onto any field focuses it in **Browse Mode** (no `[data-nav-editing]` attribute). Moving focus away (`focusout`) always exits Edit Mode. Direct pointer click/tap on a text or numeric field enters Edit Mode immediately for mouse/touch ergonomics.
  - **Never bind `j`/`k` (or `↑`/`↓`) to value stepping or option selection while in Browse Mode** — require **`Space`** to enter the control first, and **`Space`** or **`Esc`** to exit while keeping the control selected/focused.
  - *(Exception)*: Dedicated full-pane code editors (such as the Vim code editor registering `keys.ownEscape` / `[data-nav-always-edit]`) and single-field filter overlays (Help) retain their dedicated editor key handling.

| Control Type | Browse Mode *(selected via `hjkl` / arrows / `Tab`)* | Enter Edit / Adjust Mode | Inside Edit / Adjust Mode | Exit *(keeps control selected)* |
|---|---|---|---|---|
| **String textbox** (`text`, `search`, `url`, `email`, `password`, `tel`, `<textarea>`) | `h`/`j`/`k`/`l` & arrows navigate page; plain typing is ignored (does NOT insert characters) | **`Space`** *(consumed; does not insert a space)* | Normal text entry | **`Esc`** |
| **Numerical field** (`type="number"`, `inputmode="numeric\|decimal"`, `[data-nav-numeric]`) | `h`/`j`/`k`/`l` & arrows navigate page; non-numeric letters are ignored; **digits (`0`–`9`, `.`, `-`)** clear the current value and start multi-digit entry directly | **`Space`** *(Adjust Mode)* or **`0`–`9` / `.` / `-`** *(clears value & enters multi-digit Typing Mode)* | In **Adjust Mode**: `j`/`↓` steps down, `k`/`↑` steps up, and pressing any digit clears the value and switches to multi-digit **Typing Mode**. In **Typing Mode**: only numeric keys (`0`–`9`, `.`, `-`, Backspace/Delete/cursor keys) are accepted | **`Space`** / **`Enter`** *(commit)* or **`Esc`** |
| **Dropdown box & dropdown-style menu** (`<select>`, custom `.btgw-dd`, `MenuBar` `.ed-m` triggers) | `h`/`j`/`k`/`l` & arrows navigate page/bar; does NOT open or change option | **`Space`** *(or `Enter`)* | `j`/`k` & `↓`/`↑` move through options | **`Space`** *(commit/select)* or **`Esc`** *(cancel)* |
| **Range slider / numeric stepper** (`type="range"`) | `h`/`j`/`k`/`l` & arrows navigate page without changing value | **`Space`** | `h`/`j`/`←`/`↓` step down, `l`/`k`/`→`/`↑` step up | **`Space`** or **`Esc`** |

- **Visual Distinction & Hints**: Controls in Edit/Adjust Mode (`[data-nav-editing]`) MUST display a distinct active border/outline compared to Browse-Mode focus, and the bottom keyhint bar MUST reflect the active mode (`Space` edit / `0-9` type vs `Esc` done / `j/k` step).
- **Open Dropdown Stability (Never Close on Tap/Swipe Inside)**:
  - Tapping non-action areas inside an open dropdown or menu (headers, group labels, separators, disabled items, padding, filter chips) or swiping/scrolling inside it MUST NOT close the menu.
  - Pointer movements `≥ 8 px` inside an open dropdown/menu suppress trailing clicks so swiping/scrolling across items never accidentally activates or dismisses them.
  - Viewport `resize` events (such as mobile browser URL-bar collapse/expand during swipes) reposition instead of closing an open menu.
- **Narrow Phone Sheet Presentation (Matching Settings Modal)**:
  - On narrow phone viewports (`max-width: 767px`, matching the Settings modal breakpoint), all dropdown menus (`MenuBar` popovers `#pane-popover` and `<select>` / window pickers `#dropdown`) MUST open as a bottom modal sheet: dimmed backdrop, top `.sheet-grab` drag pill + title header + `×` close button, swipe-down to snap/dismiss via `makeSheet`, internal smooth scrolling (`overscroll-behavior: contain`), and clean-tap backdrop dismissal.
  - Selecting an option inside a narrow-phone topbar menu sheet (`#pane-popover`) applies the selection/action immediately while **keeping the sheet open** until explicitly dismissed by swiping down, tapping `×`, or tapping the backdrop (automatically closing only if the action opens a full modal dialog on top). **Exception**: the narrow-phone window selector sheet (`#dropdown` for `.pane-pick`) dismisses immediately after selecting a window so the chosen window is shown right away.
  - Narrow-phone sheets expand to top-anchored full screen (`top: 6vh`) when swiped up on the grabber/header or when focusing an input field so the iOS on-screen keyboard never obscures what the user is typing.
  - **Adaptive Toggle Detail Panels (`app.ui.createAdaptivePanel`)**: When a menu checkbox reveals printed diagnostics or an inspector detail panel (for example, `View → USB & Meter Diagnostics`):
    - On narrow phone viewports (`<= 767px`), the detail output MUST render **inline directly below its tickbox** inside the open bottom sheet (`.mi-detail`), keeping the sheet open so the user sees the output immediately and can collapse it by unticking.
    - On wider viewports (`>= 768px` — desktop, tablet, unfolded Galaxy Fold), ticking the item opens the detail output in a **separate floating draggable modal** (`Dialog`) with a title bar and `×` close button (closing the modal unchecks the menu item).
  - On wider screens (`>= 768px` — Galaxy Fold unfolded, iPad, tablets, Desktop PC), dropdown menus keep their standard anchored popup presentation while retaining full swipe-safe / tap-safe behavior.
  - Coarse pointers (`pointer: coarse`): touch-friendly row height (`min-height: 36px`).
- **Window Picker Hygiene**: The window selection dropdown starts directly with real window entries/groups and MUST omit any blank `'choose…'` placeholder item.

### 3.4 Bar Slots, Dynamic Menus & Extension Points
- **Slots (`slots`)**: Non-action widgets (Editor's `"2 files selected ▾"`, Meter selector `[KM003C ▾]`, Live status pill, event count) register by slot ID so they sit cleanly in `left`/`center`/`right` and optionally participate in toolbar customization.
- **Dynamic Menus**: `bar.registerMenu(spec)` / `bar.unregisterMenu(id)` for runtime contextual menus.
- **Menu Extensions**: `bar.registerMenuItems(menuId, ownerId, items, onAction)` / `bar.unregisterMenuItems(menuId, ownerId)` for PEX modules/extensions appending sections into an existing menu.

### 3.5 Lazy Toolbar Customization (`web/js/controls/barcustom.js`)
Any `MenuBar` with `customizable: true` wires `View → Customize toolbar…` (and right-click on the bar) to dynamically `import('./barcustom.js')` on first open:
- 3-zone customizer (`Left` / `Center` / `Right`) with drag-and-drop + keyboard/touch arrows (`↑ ↓ ← → ✕`), grouped item picker, instant live apply, and `Reset to default`.
- `fixed: ['m:view']` ensures the user can never remove the `View` menu holding `Customize toolbar…`.

### 3.6 Target Library API
```js
const bar = app.ui.createMenuBar({
  id: 'usb_meter.pd',
  menus,
  slots: {
    meter: meterSelectEl,
    count: countReadoutEl,
  },
  defaultLayout: {
    left: ['slot:meter', 'm:file', 'm:view', 'm:logging', 'm:device', 'm:help'],
    center: [],
    right: ['slot:count'],
  },
  fixed: ['m:view'],
  customizable: true,
  getStates: () => stateMap,     // Map<act, { disabled, hidden, checked, label, title }>
  onAction: (act, el) => { ... },
});

// Mount bar.el into window header; call bar.sync() on state changes; bar.destroy() on dispose.
```

### 3.7 Contextual Keyboard Hints Registration (`app.ui.registerHints`)
Every PEX UI and core window with keyboard interactions SHOULD register its own bottom-bar hint items via `app.ui.registerHints(contextId, hintsOrFn, opts)` instead of mutating `keys.js`:

```js
// Simple per-window registration (contextId === window paneId):
const disposeHints = app.ui.registerHints('usb_meter.graph', [
  { keys: 'H/J/K/L', label: 'controls' },
  { keys: 'Space', label: 'press / toggle' },
  { keys: 'Alt+,', label: 'channels' },
  { keys: 'Wheel / Drag', label: 'zoom & pan' },
  { keys: 'Alt+HJKL', label: 'focus window' },
]);

// Dynamic sub-context registration (e.g. Editor's PEX Partition tab):
const disposePartHints = app.ui.registerHints('editor-pexpart', () => [
  { keys: 'J / K / ↑↓', label: 'modules & buttons' },
  { keys: 'Space / Enter', label: isRunning ? `stop ${mod}` : `start ${mod}` },
  { keys: 'F5 / Shift+F5', label: 'start / stop' },
  { keys: 'Alt+HJKL', label: 'focus window' },
], { inherit: 'editor' });
```

- **Strict Active-App Scoping**: Registered hints are displayed in `#keyhint` **only when the user's navigation is inside that window/context**. Switching to another tile, focusing the top bar (`Alt+0`), opening Settings (`Alt+I`), Operations (`Alt+A`), a popover menu, or a confirm dialog immediately replaces the hint bar with that target's own hints.
- **Pane-ID Auto-Matching**: When `contextId` matches the window's `paneId` (passed to `app.addWindow(paneId, ...)`), the shell activates those hints automatically whenever the pane is focused—no custom `context()` method is required. For sub-views inside a window (such as Editor's `'editor-pexpart'`), return the sub-context ID from `win.context()` and call `app.ui.refreshHints()` on view/state transitions.
- **Inheritance & Cleanup**: `workspaceLike` defaults to `true` (so global `Alt+HJKL`, `Alt+N`, `Alt+0`, `Alt+A`, `Alt+I`, `?` bindings stay active), and `{ inherit: '<parent>' }` inherits a parent context's bindings. `registerHints()` returns a `dispose()` function, and `app.removeWindow(paneId)` automatically unregisters hints registered under `paneId`.
- **Interactive Tables & Confirmations**: Tables representing selectable items (such as the Editor's **PEX Partition** installed/loaded module tables) MUST make rows focusable (`tabindex="0"`), preserve keyboard focus across live re-renders, sync selection on `focusin`, and use `app.ui.confirm(...)` for state-changing actions like `Space`/`Enter` start/stop or uninstall.

---

## 4. Reference Menu Trees

### 4.1 Editor (First Consumer — Baseline Parity)
- **Implementation**: Consumes the shared boot-loaded `app.ui.createMenuBar` ([`web/js/controls/menubar.js`](../web/js/controls/menubar.js)) directly in [`web/js/windows/editor.js`](../web/js/windows/editor.js), so all standard `MenuBar` keyboard navigation, mobile sheet presentation, and toolbar customization rules apply automatically.
- **PEX Partition Tab (`pex://partition`)**: All installed and loaded module rows are keyboard-focusable (`j`/`k`/arrows move across header buttons and module tables while preserving focus across live refreshes), `Space`/`Enter` on a module row opens a keyboard-friendly `app.ui.confirm` Start/Stop dialog, and contextual hints are registered dynamically via `app.ui.registerHints('editor-pexpart', ..., { inherit: 'editor' })`.
- **Bar**: `[sidebar]` `File` `PEX` `Lua` `View` `Help` · *(right: `n files selected ▾`)*
- Preserves all current menus, dynamic menus, `registerPexMenuItems`, and existing `edBar` layouts.

### 4.2 USB-PD Analyzer (`usb_meter.pd`)
- **Top Bar**: `File` `Data` `View` `Logging` `Device` · *(right: compact event count)*
- **`File`**: Import PD CSV…, Export (CSV / TSV / JSON)…, Clear Buffer
- **`Data`**: `Source ▸` *(collapsible submenu: radio list of connected meters & local captures)*
- **`View`**: `Follow Live` *(check)*, `Filter ▸` *(collapsible submenu: Only matching, PD Messages / PHY Events / USB Traffic checks, Advanced Filter…, Clear Filter)*, `Columns ▸` *(grouped visibility checkboxes + `Reset Columns`)*, `Reset Sort Order`, `Customize toolbar…`
- **`Logging`**: Fetch Backlog from SD/Ring, Manage Logs & Browser Cache…
- **`Device`**: FUSB302B PHY Registers…
- **Grid Header Compliance**: Resizable columns (drag handle + dblclick reset + `Shift+H/L`), drag-to-reorder headers (`drop-before`/`drop-after` + `Shift+ArrowLeft/Right`), hide/show columns (last-column guard), and tap/click column titlebar sort (`asc ▴` → `desc ▾` → default, numeric & natural-text aware with `aria-sort`).

### 4.3 USB Meter Graph (`usb_meter.graph`)
- **Top Bar**: `File` `Data` `View` `Logging` · *(right: compact status e.g. `KM003C · 10 SPS · 10s`)*
- **Viewport Overlay Shortcut (Exception)**: Small **`Live`** pill button tucked in a corner of the graph viewport toggling right-edge live lock (strictly synced with `View → Follow Live`).
- **`File`**: Open Local Capture…, Export CSV…
- **`Data`**:
  - `Meter ▸` *(collapsible submenu: radio list of connected meters & local captures)*
  - `Sample Rate ▸` *(collapsible submenu: radio list `2 / 10 / 50 / 1000 SPS`)*
  - `Start Sampling` / `Pause Sampling`
- **`View`**:
  - `Follow Live` *(check — canonical action for corner `Live` button)*
  - `Channels ▸` *(collapsible submenu with `keepOpen: true` tickboxes: VBUS, IBUS, D+, D-, CC1, CC2, Computed Power (W), Total Computed Energy (Wh))*
  - **Show** *(section)*: `PD Markers` *(check)*, `Y-Axis Limits…`, `Time Window ▸` *(compact range slider with span readout)*, `History Detail ▸` *(Stream high-res on zoom + resolution tier tickboxes)*
  - **Independent Graphs** *(section)*:
    - `Separate Voltage / Current Graphs` *(check)*
    - `Computed Power (W) on Own Graph` *(check — disabled/greyed out when unticked in `Channels`)*
    - `Total Computed Energy (Wh) on Own Graph` *(check — disabled/greyed out when unticked in `Channels`)*
    - `Multi-Y-Axis Left Legends` *(check — toggles persistent color-coded left-side multi-Y-axis scales; when off, multi-metric values are read cleanly on hover)*
  - `Customize toolbar…`
- **`Logging`**: `Start / Pause / Resume Recording`, `Stop & Save Recording`, `Restart Recording…` *(confirm dialog)*, `Reset Wh…` *(confirm dialog)*, `Manage Logs & Browser Cache…`

### 4.4 USB Meter Readout (`usb_meter.readout`)
- **Top Bar**: `Data` `View` `Logging` · *(right: compact recording elapsed timer + `LIVE <sps> SPS` / `IDLE` pill)*
- **`Data`**:
  - `Meter ▸` *(collapsible submenu: radio list of connected meters; selecting a meter immediately updates `Sample Rate ▸` to that meter's supported rates and current rate)*
  - `Sample Rate ▸` *(collapsible submenu: radio items strictly bound to the selected meter's `devId` — changing sample rate MUST NEVER apply to an unselected meter, even if client and server state are out of sync)*
  - `Start Sampling` / `Pause Sampling`
  - `Reset Wh…` *(confirm dialog, stashed under `Data`)*
- **`View`**: `Theme ▸` *(KM003C TFT / KM001 OLED / Plain List)*, `USB & Meter Diagnostics` *(check)*, `Customize toolbar…`
- **`Logging`** *(shared canonical Logging menu with Meter Graph; opens `LogDialog` directly without downloading Meter Graph or `tsgraph`)*:
  - `Start / Pause / Resume Recording`, `Stop & Save Recording`, `Restart Recording…` *(confirm dialog)*, `Manage Logs & Browser Cache…`

---

## 5. Standard Spreadsheet / Data Grid Component (`web/js/controls/grid.js`)

Every UI displaying tabular rows and columns (USB-PD Analyzer, KM003C PD Sniffer, BLE Scanner, GATT Events, Recorder Logs, SD Sessions, Device Tables) MUST use the standard Data Grid (`app.ui.createGrid` / `web/js/controls/grid.js`):

1. **Resizable Columns**: Visible right-edge drag handle on every column header (accent highlight on hover/drag, wide coarse-pointer hit area), live `<col>` resize with `setPointerCapture`, trailing spacer column + horizontal overflow scroll, double-click/tap reset, keyboard `Shift+H`/`Shift+L`.
2. **Rearrangable Columns**: Drag any non-pinned column header horizontally past `6 px` with clear drop-edge indicator (`drop-before` / `drop-after`, plus `drop-clipped` when the target edge is off-screen) and `touch-action: none` + immediate pointer capture on `pointerdown` so touch devices (including iOS Safari) never hijack column drags for table scrolling or text selection; dragging past a wide neighbor whose far edge lies off-screen snaps into the next position over via visible-clamped thresholds / edge snap and smoothly auto-pans horizontally when held near the container edge; plus keyboard header reorder and one-tap `↑`/`↓` reorder controls inside `ColumnsDialog`.
3. **Toggleable Column Visibility**: Auto-generates `View → Columns` submenu items via `grid.columnsMenuSpec()` so hiding/showing columns and `Reset Columns` work identically in every table window; never hides the last visible column.
4. **Tap/Click Titlebar Sorting**: Cycles **Ascending (`▴`) → Descending (`▾`) → Default** with `aria-sort`, numeric-aware natural sorting, and stable tie-breaking.
5. **Optional Row Virtualization**: High-rate tables (e.g., USB-PD Analyzer with thousands of live packets) enable virtualized `<tbody>` rendering on top of the exact same `Grid` header, resize, reorder, visibility, sort, and persistence engine.
6. **Persistence**: Widths, order, hidden list, and sort persist per table ID in `prefs.tables[id]`.

### 5.1 Compact Modal Tables (Narrow-Phone Safe & Sortable)
For compact tables embedded inside floating/bottom-sheet modals where horizontal scrolling would harm mobile ergonomics (e.g., **Manage Logs → Stored Sessions**):
- **Zero Horizontal Scroll**: Use `table-layout: fixed; width: 100%` with explicit compact column widths and `text-overflow: ellipsis` on flexible identifier columns so layouts fit cleanly down to `320 px` viewports.
- **Sticky Sortable Column Headers**: Include a sticky `<thead>` with `<button type="button">` header controls (`data-sort="<key>"`) on sortable columns (e.g., Name, Length, Wh, Size) with `aria-sort="ascending" | "descending" | "none"` on the enclosing `<th scope="col">`.
- **Sort Cycle & Stability**: Clicking or activating a header button with `Enter`/`Space` cycles **Ascending (`▴`) → Descending (`▾`) → Default** using numeric-aware natural collation for text columns, placing unknown/empty numeric values cleanly at the end, and preserving stable original row indices/IDs so row action buttons (Open / Rename / Export / Delete) always target the exact underlying item.
- **Inline Quick Rename**: Inactive stored items support quick in-place renaming via a compact pencil button (or double-clicking the name) that replaces the name cell with an inline text input + confirm (`✓`) / cancel (`✕`) controls (`Enter` commits, `Escape` cancels and restores focus). Active/recording rows disable Rename and Delete.

### 5.2 Operations Progress Integration (`app.ui.startJob`)
Long-running transfers and exports (such as SD/live CSV/TSV/JSON exports) SHOULD register an operation via `app.ui.startJob(title, { onAbort })` (which lazily ensures `#jobs-dlg` and the `#jobs-btn` toolbar ring exist, even before Editor is opened):
- Report incremental progress via `job.set(line, fraction, { indeterminate })` (`0..0.99`, or `indeterminate: true` when total length is unknown), settle with `job.done(line)` / `job.fail(err)` / `job.aborted()`, and honor `onAbort` so clicking **Abort** inside the Operations dialog immediately cancels the export cleanly.
- **Operations Card Row Anatomy (`.jobs-row`)**:
  - **Wrapping Title & Controls**: Top line shows the operation title/filename (`.jobs-line`, `11.5px`, wrapping cleanly via `overflow-wrap: anywhere` — never clipping long filenames) alongside compact trailing `Abort` / `×` buttons.
  - **Sub-line Progress Description**: Status/progress detail (`.jobs-tail`, `10.5px`, wrapping cleanly) sits on its own dedicated line directly below the title so descriptions (e.g., `PD 450 events`, `15,200 rows · Done`) never clip or collide with the dismiss button.
  - **Progress Bar & Indeterminate Travelling Dots**: A compact progress bar (`.jobs-bar`) appears at the bottom of an active row **only after the operation has been running for more than 1 second** (`>= 1000 ms`) — filling smoothly (`0%–100%`) when progress is known, and showing animated travelling dots (`.jobs-bar.is-indeterminate`) when total duration/count is unknown (respecting `prefers-reduced-motion`). Quick operations (`< 1 s`) and completed/terminal rows (`done`, `error`, `aborted`) omit `.jobs-bar` so the modal stays compact and calm.
  - **State Highlighting**: Completed entries (`.jobs-row.is-done`) are distinctly highlighted with a green accent border, subtle green card tint, and green status text; errors use orange accent/tint; aborted entries stay muted.
  - **Auto-Open & Auto-Dismiss Settings**: Settings → **UI & Transfers** provides user preferences for auto-opening the Operations modal when an operation starts (`opsAutoOpenStart`), when an operation finishes (`opsAutoOpenFinish`), and auto-dismissing the modal after a configurable delay (`opsAutoDismiss` / `opsAutoDismissSec`) once all tasks settle. Auto-dismiss applies **only** when the modal opened automatically; a modal opened manually by the user (`Alt+A` or topbar ring click) MUST NOT auto-dismiss.
- **Scroll-Box Focus-Ring Clearance**: Any scrollable list, table, or modal container (`overflow: auto` / `overflow: hidden`, including `.jobs-list` and `.um-log-sessions`) containing keyboard-focusable controls MUST provide at least `4px–6px` of inner padding on edges adjacent to controls (especially trailing action buttons such as Dismiss `×`, Abort, or Delete) so the standard `2px` `var(--green)` `body[data-kbd] :focus-visible` ring + `1px` `outline-offset` is never clipped by the scroll viewport.

---

## 6. Standard Time-Series Graphing Component (`tsgraph`)

- Pure-Canvas2D modular engine (`web/js/libs/tsgraph` / `js/libs/tsgraph-lite.js` ≤ 25 KiB gz + optional `tsgraph-lod.js`) loaded lazily only by windows that plot waveforms.
- Dynamic multi-plot & multi-axis registration (shared axis, multiple independent left Y-axes `[W] [A] [V] | plot`, right Y-axes, stacked lock-step plots).
- Visible draggable resize divider between stacked plots by default (persisted ratio, double-tap reset).
- Resilience guarantee: sample-rate switches, mixed-rate windows, dropped samples, and extreme zoom-in/out never erase lines; `ResizeObserver` prevents blank renders.
- Clean separation of engine and chrome: host windows wrap `tsgraph` with `MenuBar`.

### 6.1 Standardized Graphing Keyboard Navigation & Y-Axis Channel Management
Every graphing PEX UI and built-in chart window MUST use the shared `tsgraph` keyboard & channel controller (`attachGraphKeyboard`, `openChannelPicker`, `standardGraphHints` exported from `web/js/libs/tsgraph/src/index.js`) so zooming, panning, live-follow, and Y-axis channel toggling behave identically across all graphs:

| Keybind | Scope | Action |
|---|---|---|
| **`+` / `=`** | Graph window *(not typing)* | Zoom in (narrow time window) |
| **`-`** | Graph window *(not typing)* | Zoom out (widen time window) |
| **`[` / `]`** | Graph window *(not typing)* | Pan backward / forward in time *(automatically exits Follow Live when panning left; re-locks at live edge)* |
| **`Space` / `Enter`** | Focused plot viewport (`tabindex="0"`) | Enter / toggle interactive plot navigation mode (`[data-graph-active]`) |
| **`←` / `→` / `h` / `l`** | Interactive plot mode (`[data-graph-active]`) | Pan backward / forward (`Shift+` = fast 50% window jump) |
| **`↑` / `↓` / `k` / `j`** | Interactive plot mode (`[data-graph-active]`) | Zoom in / zoom out |
| **`f` / `End`** | Graph window *(not typing)* | Jump to live edge and enable **Follow Live** |
| **`0` / `r`** | Graph window *(not typing)* | Reset Y-axis auto-fit / clear manual Y-axis locks |
| **`y`** | Graph window *(not typing)* | Open standardized **Y-Axis Channels** add/remove picker (`j`/`k`/`↑↓` navigate, `Space`/`Enter` toggle channel on/off without closing, `Esc` close & restore focus) |
| **`1` … `9`** | Graph window *(not typing)* | Quick-toggle Y-axis channel #1…#9 directly |
| **`Esc`** | Interactive plot mode or Channel picker | Exit plot navigation mode or close Channel picker and restore focus |
| **`Alt+U` / `F10`** | Any window | Jump to / from the window's menu bar |

- **Panning & Live-Edge Invariants**:
  - `getLiveEdgeX()` MUST compute the true latest data timestamp from the underlying `DataSource` (`getLiveRing()`, `getBounds().endUs`, or live-head timestamp relative to `t0Us`) — NEVER solely from the viewport-clipped rendered series (`_lastSeries.xs`). When scrolled into history, panning right (`]` / `l` / `→`) MUST advance incrementally by the configured pan fraction instead of jumping straight to the live end.
  - `panFraction(fraction, opts)` MUST only re-lock **Follow Live** when `fraction > 0`, `opts.canFollowLive !== false`, `opts.reLockAtLiveEdge !== false`, and the new right edge reaches or crosses the true live edge (`xMax + span * fraction >= getLiveEdgeX()`). Historical/offline captures (`canFollowLive === false`) MUST never enter Follow Live on right-pan.
  - Explicit **Follow Live** (`f` / `End`) MUST immediately position `[xMin, xMax]` at `[liveEdgeX - windowSeconds, liveEdgeX]` and re-enable live tracking.
- **Standard Y-Axis Channel Programmatic API**: Every `tsgraph` chart/controller exposes `listChannels()`, `setChannelVisible(id, visible)`, `toggleChannel(id)`, `openChannelPicker(anchor)`, and `standardGraphHints(opts)` so host windows can wire `app.ui.registerHints(...)` and `View → Channels ▸` to the exact same channel state.
- **No Text-Input Hijacking**: All plain-key graph shortcuts MUST ignore events while focus is inside `<input>`, `<textarea>`, `<select>`, or `[contenteditable]`, and MUST ignore events when `Alt`, `Ctrl`, or `Meta` is held.

---

## 7. Standard Modal Patterns, Primary Actions & Draggable Block-Groups

### 7.1 Prominent Primary Action Button (`.btn-primary`)
- Use **`.btn-primary`** (standalone or combined as `.pane-btn.btn-primary`) for the single primary call-to-action in a modal or form footer (e.g., **Export**, **Save**, **Apply**, **Create**).
- Renders a solid high-contrast accent fill (`var(--green)` background with dark `#0b140e` bold text, distinct hover/active/focus-visible/disabled states) so the primary action is immediately scannable on dark surfaces.
- **Rules**:
  - Place at most **one** `.btn-primary` per action bar or modal.
  - Secondary actions (Cancel, Reset, Browse) stay plain `.pane-btn`.
  - Destructive confirmation actions continue to use `.cf-danger` via `app.ui.confirm({ danger: true })`.

### 7.2 Collapsible Modal Sections (`<details class="sect">`)
- Multi-part configuration dialogs (Export, Settings, Device Config) MUST organize option groups using native collapsible `<details class="sect">` sections matching Settings:
  ```html
  <details class="sect" open>
    <summary>Section Title</summary>
    <div class="sect-body">…</div>
  </details>
  ```
- Requires zero JS for collapse state, uses the uniform `▸`/`▾` marker from `shell.css`, and automatically inherits `nav.js` `l`/`→` expand and `h`/`←` collapse navigation.

### 7.3 Modal Header Selector (`.dlg-header-ctrl`) & Stacked Dialogs (`Dialog`)
- **Header Control Slot (`headerExtra`)**: Pass `headerExtra` to `app.ui.createDialog({ id, title, body, headerExtra })` (or `new Dialog(...)`) to insert a compact selector/action control inside `.modal-header` right before `.modal-close` — matching Settings' mDNS device picker position (`#settings-device`).
  - Wrap the selector and optional `+` create button in `<div class="dlg-header-ctrl"><select ...></select><button type="button" class="pane-btn" title="New…">+</button></div>`.
  - Add `data-nav-include` to header controls that should be reachable via plain `hjkl`/arrow navigation (otherwise `.modal-header` controls stay out of the body walk like the close button).
  - Use `dlg.setTitle(text)` to update the header title and `aria-label` dynamically.
- **Stacked Dialogs**:
  - Base `.modal-overlay` sits at `z-index: 1000`, and `Dialog.open()` stamps `z-index: 1000 + openedAt` on each open call so child modals (e.g., Create Preset, `app.ui.confirm`) always stack cleanly above parent modals while `#help-modal` (`1900`), `.pane-popover` (`1950`), `.dropdown` (`2000`), and `.toast` (`2100`) stay visible above dialogs.
  - Closing a stacked child modal automatically restores focus to the trigger control inside the parent modal (or falls back to the topmost remaining open dialog's panel if the trigger was detached).

### 7.4 Standardized Draggable Block-Groups (`web/js/controls/blockgroups.js`)
Use **`app.ui.createBlockGroups(opts)`** (or `BlockGroups` / `createBlockGroups` from `web/js/controls/blockgroups.js`) whenever a UI lets users order items across one or more buckets/layers (for example, **Settings → Startup** trigger layers, or **Export** selected columns vs unused columns).

- **Visual Anatomy**:
  - Root `.bg-groups` contains one `.bg-group` per bucket (optional left `accent` border, `.bg-group-head` with `.bg-group-title`, `.bg-group-count`, and optional `renderGroupHeader(group, groupItems)` extras such as Startup's gate pill; optional `.bg-group-desc`; `.bg-list` with `.bg-empty` placeholder when empty).
  - Each item renders as `.bg-card` (`role="listitem"`) with drag handle `.bg-handle` (`⋮⋮`), optional badge (**NO badge is rendered unless `item.badge` or `renderBadge(item)` is provided**), `.bg-label`, optional `renderExtras(item, group)` (`{ inline?, btns?, below? }`), and optional compact `▲`/`▼` move buttons (`showMoveButtons`, default `true`).
  - **Disabled / Greyed Items**: Items with `disabled: true` render with `.is-disabled`, `draggable="false"`, `aria-disabled="true"`, `tabindex="-1"`, and cannot be dragged, grabbed, or moved.
- **Pointer Drag-and-Drop**:
  - HTML5 drag-and-drop across and within groups with exact midpoint insertion (`.bg-drop-before`, `.bg-drop-after`, `.bg-drop-end`, `.bg-group.drag-over`). Drags starting on nested `button, input, label, select, textarea, a` are ignored so inner controls work naturally.
- **Dual Keyboard Contract (Integrated with `nav.js` & `keys.js`)**:
  - Non-disabled `.bg-card` items are focusable (`tabindex="0"`).

| Method | Keys | Action |
|---|---|---|
| **Method 1 — `Space` grab/drop** | **`Space`** on focused card | Enters grab mode (`.is-grabbed`, `aria-grabbed="true"`, `data-nav-editing="1"` so `nav.js` does not steal `hjkl`/arrows) and saves a pre-grab snapshot |
| *(while grabbed)* | **`↑` / `k`**, **`↓` / `j`** | Move card up / down one slot, seamlessly crossing adjacent group boundaries |
| *(while grabbed)* | **`←` / `h`**, **`→` / `l`** | Jump card directly to previous / next group |
| *(while grabbed)* | **`Space` / `Enter`** | Drop card in its new position |
| *(while grabbed)* | **`Esc`** | Cancel grab and restore pre-grab order *(stops propagation so the parent modal stays open)* |
| **Method 2 — `Ctrl` + nav** | **`Ctrl+↑/k`**, **`Ctrl+↓/j`**, **`Ctrl+←/h`**, **`Ctrl+→/l`** | Immediately move the focused card (even when not grabbed) and keep focus on the moved card |

- **Validation (`canMove`)**: Supply `canMove(item, targetGroupId, targetIndex)` returning `{ ok: true } | { ok: false, error?: string }` (paired with optional `onReject(error, meta)`) to enforce capacity or invariant limits (e.g., Startup's `LAUNCH_MAX = 16`).

### 7.5 On/Off Toggle Switch (`app.ui.createSwitch`)
Use **`app.ui.createSwitch(opts)`** (`ToggleSwitch` from `web/js/controls/switches.js`, or `kind: 'switch'` in `web/js/controls/kit.js`) for binary On/Off device or feature controls:

- **API**: `createSwitch({ checked = false, onLabel = 'On', offLabel = 'Off', variant = 'pill' | 'track' | 'inset' | 'square', size = 'xs' | 'sm' | 'md' | 'lg', showLabel, tone = 'ok' | 'accent' | 'warn' | 'danger', ariaLabel = '', disabled = false, onChange = (nextBool) => {} })` → `{ el, set(val), get(), setDisabled(d), setPending(p), destroy() }`.
- **Visual Styles (`data-sw-variant`)**:
  - `variant: 'pill'` *(default)* — Classic button-style On/Off pill toggle (`On` / `Off`, crisp active highlight). Use where a button feel is desired (e.g., Display On/Off).
  - `variant: 'track'` — Smooth animated rounded capsule track + circular sliding thumb (`cubic-bezier(.22, 1, .36, 1)`); optional external `On`/`Off` text (`showLabel: true` by default; pass `showLabel: false` for bare track in compact rows).
  - `variant: 'inset'` — Recessed hardware-style animated pill track with `ON` / `OFF` labels tucked directly inside the track opposite the sliding thumb (default `showLabel: false` — ideal for primary outputs like AC / DC Output).
  - `variant: 'square'` — Compact industrial rounded-rectangle toggle switch with rectangular sliding thumb (default `showLabel: false` — ideal for tight toolbars and instrument panels).
- **Four Sizes (`data-sw-size`)**:
  - `'xs'` (`26×14 px` track) — Ultra-compact for dense tables & tight UIs.
  - `'sm'` (`34×18 px` track) — Compact secondary settings switches.
  - `'md'` *(default, `42×22 px` track / `52×22 px` inset)* — Standard primary switches.
  - `'lg'` (`52×26 px` track) — Prominent touch-friendly master switches.
- **Unknown & Pending States**: Calling `set(null)` or `set(undefined)` centers the sliding thumb with a dashed track (or `'—'` on `pill`) and `aria-checked="false"` (`.is-unknown`); `setPending(true)` dims the switch with `aria-busy="true"`.
- **Keyboard & Confirmation Revert Pattern**:
  - Single focus stop (`role="switch"`). Clicking or pressing **`Space`** / **`Enter`** toggles immediately and invokes `onChange(nextBool)` while leaving `hjkl`/arrows free for `nav.js`.
  - When a state change requires user confirmation (for example, turning **AC Output Off**), call `app.ui.confirm(...)` inside `onChange(nextBool)` and invoke `sw.set(prev)` if cancelled to cleanly revert the switch.

### 7.6 Sliding Segmented Control (`app.ui.createSegmented`)
Use **`app.ui.createSegmented(opts)`** (`SegmentedControl` from `web/js/controls/segmented.js`, or `kind: 'segmented'` in `web/js/controls/kit.js`) for compact 2–6 option mode selectors (such as Light Mode `Off | Low | Mid | High | SOS`, Charge Mode, or Display Brightness):

- **API**: `createSegmented({ options, value, style = 'pill', ariaLabel = '', disabled = false, onChange = (value, opt) => {} })` → `{ el, set(value), get(), setDisabled(d), setStyle(style), layout(), destroy() }`.
  - Each option in `options` may be `{ value, label, tone?: 'default'|'accent'|'ok'|'warn'|'danger', color?: string, disabled?: boolean }` or a `[value, label]` tuple; `onChange(value, opt)` always passes back the original typed `opt.value`.
- **Integrated Radio Bar & Sliding Thumb**:
  - Renders `<div class="btgw-seg" role="radiogroup" tabindex="0">` containing a single animated `<span class="btgw-seg-thumb" aria-hidden="true">` beneath `<button class="btgw-seg-opt" role="radio" tabindex="-1">` segments.
  - Uses wrapping flex layout (`flex-wrap: wrap; max-width: 100%; box-sizing: border-box`) and `layout()` tracks the active segment's `offsetLeft`, `offsetTop`, `offsetWidth`, and `offsetHeight` (via `ResizeObserver` when available, with percentage fallback before layout) so the highlight thumb glides smoothly between options and text never extends outside the control border on narrow screens (animations disabled under `@media (prefers-reduced-motion: reduce)`).
- **Four Library Styles (`data-seg-style`)**:
  - **`pill`** *(default)* — Rounded capsule bar with an elevated pill thumb.
  - **`inset`** — Recessed dark trough with a softly raised inner thumb.
  - **`underline`** — Flat tab-like bar with a glowing bottom indicator bar.
  - **`outline`** — Transparent bordered bar with a crisp stroked sliding frame.
- **Per-Option Semantic Tones (`data-seg-tone`) & Custom Color**:
  - Selecting an option updates `data-seg-tone` on the root so the sliding thumb transitions to match the option's meaning: `default` (neutral), `accent` (`var(--accent, #56b4e9)`), `ok` (`var(--green)`), `warn` (`var(--orange)`), or `danger` (`var(--red)` — e.g., **SOS**). Setting `color` on an option overrides the thumb color via `--seg-custom`.
- **Browse-vs-Edit Keyboard Contract (`nav.js` / `keys.js`)**:
  - **Browse Mode** *(default)*: Root `.btgw-seg` is a single focus stop (`tabindex="0"`, inner options `tabindex="-1"`). Plain `h`/`j`/`k`/`l` and arrow keys are NOT consumed so `nav.js` navigates freely across the page.
  - **Enter Edit Mode**: Pressing **`Space`** or **`Enter`** sets `data-nav-editing="select"` (cyan active outline; `nav.js` and `keys.js` yield plain keys and `Esc`) and snapshots the pre-edit value.
  - **Slide / Commit / Cancel**: While in Edit Mode, **`←`/`h`** and **`→`/`l`** (plus **`Home`/`End`**) slide live across enabled options; **`Space`/`Enter`** commits (`onChange` if changed) and clears `data-nav-editing`; **`Esc`** reverts to the pre-edit value and clears `data-nav-editing`; `blur`/`focusout` exits Edit Mode cleanly.
  - **Pointer Click/Tap**: Clicking or tapping any enabled segment immediately selects it, clears any pending edit mode, and invokes `onChange(opt.value, opt)`.

### 7.7 Increment Stepper (`app.ui.createStepper`)
Use **`app.ui.createStepper(opts)`** (`Stepper` from `web/js/controls/stepper.js`, or `kind: 'stepper'` in `web/js/controls/kit.js`) for stepped numeric limits and thresholds (such as AC Charge Limit `100–1300 W` by `50 W`, voltage/current limits, or threshold settings):

- **API**: `createStepper({ value = null, min = -Infinity, max = Infinity, step = 1, coarseStep = null, showCoarse = false, unit = '', digits = null, variant = 'compact' | 'pill', ariaLabel = '', disabled = false, holdRepeat = true, onChange = (value) => {} })` → `{ el, set(val), get(), setDisabled(d), setPending(p), setBounds({ min, max, step }), destroy() }`.
- **DOM & Variants**:
  - Renders `<div class="btgw-step" role="spinbutton" tabindex="0" aria-valuemin="..." aria-valuemax="..." aria-valuenow="..." aria-valuetext="..." data-step-variant="compact|pill">` with touch-friendly `−` / `+` buttons (`tabindex="-1"`, automatically disabled at `min`/`max`), optional coarse `«` / `»` buttons (`showCoarse && coarseStep`), and a tabular-nums `.btgw-step-val` display (`'—'` when `null`).
  - `variant: 'compact'` *(default)* — Crisp bordered stepper with divided buttons; `variant: 'pill'` — Rounded pill housing with circular buttons.
- **Pointer Hold-to-Repeat & Single-Commit-on-Release**:
  - Single tap/click on `−`/`+` (or `«`/`»`) clamps and snaps cleanly (handling floating-point precision) and invokes `onChange(nextVal)` on release.
  - When `holdRepeat: true` *(default)*, holding `pointerdown` steps once immediately, waits **`380 ms`**, then repeats every **`95 ms`** visually without spamming BLE/RPC writes, invoking **`onChange(finalVal)` once** on `pointerup` / `pointercancel`.
- **Browse-vs-Edit Keyboard Contract & Direct Numeric Entry (`nav.js` / `keys.js`)**:
  - **Browse Mode** *(default)*: Root `.btgw-step` is a single focus stop (`tabindex="0"`). Plain `h`/`j`/`k`/`l` and arrow keys pass through untouched so `nav.js` moves freely across the page.
  - **Adjust Mode (`data-nav-editing="adjust"`)**: Pressing **`Space`** or **`Enter`** enters Adjust Mode and snapshots the pre-edit value. **`k`/`↑`/`l`/`→`** increment (`+step`, or `+coarseStep`/`+step*5` with **`Shift`**), **`j`/`↓`/`h`/`←`** decrement, **`Home`**→`min`, **`End`**→`max`. **`Space`/`Enter`** commits (`onChange` if changed); **`Esc`** or `focusout` reverts and exits.
  - **Direct Numeric Typing (`data-nav-editing="typing"`)**: Pressing **`0`–`9`** (or **`-`** / **`.`** when allowed by `min`/`step`/`digits`) in Browse or Adjust Mode enters Typing Mode, collects multi-digit entry (with **`Backspace`**), and clamps, snaps, and commits on **`Space`/`Enter`** (or reverts on **`Esc`** / `focusout`).

### 7.8 Duration / Countdown Timer (`app.ui.createTimer`)
Use **`app.ui.createTimer(opts)`** (`TimerControl` from `web/js/controls/timer.js`, or `kind: 'timer'` in `web/js/controls/kit.js`) for shutoff timers, auto-off countdowns, and stepped duration controls (such as AC Timer, 12v Timer, and per-port USB-C timers):

- **API**: `createTimer({ value = null, min = 0, max = 86400, step = 900, coarseStep = 3600, showCoarse, stepLabel, coarseLabel, steps, absolute = false, showClear = true, countdown = true, autoTick = true, holdRepeat = true, variant = 'compact' | 'pill' | 'mini', ariaLabel = '', disabled = false, onChange = (seconds) => {}, onInvalid = (raw, reason) => {} })` → `{ el, set(secs), get(), tick(), openEdit(seed?), setDisabled(d), setPending(p), destroy() }`.
- **Variants (`data-tmr-variant`)**:
  - **`compact`** *(default)* — Full bordered timer with fine + coarse buttons (`−1h`, `−15m` | `hh:mm:ss` | `+15m`, `+1h`, `×`).
  - **`pill`** — Rounded capsule housing for full timer rows.
  - **`mini`** — Space-saving minified timer for dense cards (e.g., per-port USB-C cards on Prime 160W). Defaults `showCoarse` to `false` and uses compact `−` / `+` buttons flanking the zero-padded `hh:mm:ss` readout + `×` clear (`~130–145 px` total), while preserving click-to-edit manual duration input, live 1 s countdown, hold-to-repeat, and full Browse-vs-Edit keyboard navigation (`Shift` still steps by `coarseStep`).
- **Small-Screen Containment**: All composite controls (`.btgw-seg`, `.btgw-tmr`, `.btgw-step`, `.btgw-sw`) and legacy `.dev-controls` rows MUST size with `box-sizing: border-box; max-width: 100%` and wrap or stack cleanly in narrow panes (`320 px`+) so labels and option text never extend outside control borders.
- **Zero-Padded `hh:mm:ss` Display & Hidden Click-to-Edit Input**:
  - Renders `<div class="btgw-tmr" role="spinbutton" tabindex="0">` displaying live remaining duration as tabular-nums **`hh:mm:ss`** (e.g., `01:30:00`, muted `00:00:00` when `.is-off`, `--:--:--` when unknown, green highlight when `.is-active`), flanked by configurable decrease/increase buttons (default `−1h`, `−15m` | `hh:mm:ss` | `+15m`, `+1h`, `×`) or `absolute: true` preset buttons.
  - The manual `<input type="text" class="btgw-tmr-input" hidden>` stays hidden during normal viewing. Clicking or tapping the `hh:mm:ss` display reveals and focuses the inline input in place (accepting `hh:mm:ss`, `h:mm`, `90m`, `1h30m`, bare minutes, `0`, or `off`), committing on **`Enter`** / blur and cancelling on **`Esc`**.
- **Local Countdown & Hold-to-Repeat**:
  - When `countdown: true` *(default)*, `set(secs)` anchors a local 1-second clock so the displayed `hh:mm:ss` ticks smoothly between telemetry samples and relative step buttons adjust from live remaining seconds.
  - Holding a relative step button steps visually (`380 ms` delay, `95 ms` repeat) and invokes `onChange(finalSeconds)` once on release.
- **Browse-vs-Edit Keyboard Contract (`nav.js` / `keys.js`)**:
  - **Browse Mode** *(default)*: Single focus stop (`tabindex="0"`); all inner buttons and the hidden input use `tabindex="-1"`. Plain `h`/`j`/`k`/`l` and arrow keys pass through untouched to `nav.js`.
  - **Adjust Mode (`data-nav-editing="adjust"`)**: Pressing **`Space`** or **`Enter`** enters Adjust Mode. **`k`/`↑`/`l`/`→`** increase (`+step`, or `+coarseStep` with **`Shift`**); **`j`/`↓`/`h`/`←`** decrease; **`Home`/`0`/`Backspace`/`Delete`** clear to `min`; **`End`** jumps to `max`; **`Space`/`Enter`** commits; **`Esc`** reverts.
  - **Direct Manual Entry (`data-nav-editing="typing"`)**: Pressing **`0`–`9`** or **`E`** in Browse Mode (or **`1`–`9`**, **`:`**, **`E`** in Adjust Mode) opens the inline `<input data-nav-own-edit="1">`. **`Enter`** parses, clamps, commits, hides the input, and restores focus to `.btgw-tmr`; **`Esc`** discards and restores focus without closing any parent modal.

---

## 8. Lifecycle, Resume & Mobile Rules

- **Background / Resume Preservation**: Transient disconnects keep PEX UIs, `MenuBar` state, `Grid` state, and charts resident in memory; reconnect catches up incrementally and offers `Update UI ↻` only when server firmware or `.btgw-assets.json` changed.
- **Local Browser Persistence (`localStorage`)**: User view and filter settings (Meter Graph channels, Computed Power / Energy Wh toggles, PD markers, Y-Axis limits, time window, independent graph layout, history tiers; USB-PD filter criteria & follow state; Scanner/Console/Hardware filters; Grid column order/widths/hidden/sort) MUST persist locally in `localStorage` so full page reloads preserve the user's configuration.
- **No Hover-Only UX**: Every menu, submenu, resize handle, and sort control works cleanly with touch, mouse, and keyboard.

---

## 9. Phased Implementation & Staging Plan

> **Staging Target**: During rapid development, deploy and test builds **only on Adafruit Fruit Jam (`10.255.255.32`)**. Do not push rapid-iteration UI framework changes to other fleet boards until validated end-to-end on Fruit Jam.

1. **Phase 1 — Standardize & Commit Spec**: Lock down this specification (`docs/PEX_UI_STANDARDS.md`).
2. **Phase 2 — Core UI Framework (`app.ui` + `menubar.js` + lazy `barcustom.js`)**:
   - Extract `web/js/controls/menubar.js` (≤ 4.5 KiB gz) + `web/js/controls/barcustom.js` (lazy) + `.btgw-bar` / `.btgw-menu` CSS into the base shell.
   - Deeply integrate `app.ui` into `app.js` (`app.ui.createMenuBar`, `app.ui.createGrid`, `app.ui.icon`, popover/focus/lifecycle/prefs wiring).
   - Migrate the **Editor** onto `app.ui.createMenuBar` first and verify 100% feature & unit-test parity.
3. **Phase 3 — Upgrade `Grid` (`web/js/controls/grid.js`)**:
   - Add optional row virtualization + `grid.columnsMenuSpec()` helper for one-line `View → Columns` integration in `MenuBar`.
4. **Phase 4 — Migrate Flagship PEX UIs**:
   - Migrate **USB Meter Graph** (replacing its crowded toolbar with `MenuBar`) and **USB-PD Analyzer** + **KM003C PD Sniffer** (full `MenuBar` + `Grid` resize/reorder/hide/sort).
5. **Phase 5 — Roll Out to Remaining Core & PEX Windows**: BLE Scanner, GATT Events, Recorder, Anker, and future PEX UIs.
