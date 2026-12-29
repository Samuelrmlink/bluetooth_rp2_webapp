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
| **Data Grid Core** | `web/js/controls/grid.js` + `gridmodel.js` | Boot (`app.js`) or first grid window | **≤ 6.5 KiB** *(currently ~5.8 KiB)* |
| **Toolbar Customizer** | `web/js/controls/barcustom.js` | Lazy `import()` on `Customize toolbar…` | ≤ 3.0 KiB *(0 B at boot)* |
| **Columns Dialog** | `web/js/controls/columnsdialog.js` | Lazy `import()` on demand | ≤ 1.2 KiB *(0 B at boot)* |
| **Graph Core** | `web/js/libs/tsgraph-lite.js` | Lazy `import()` only by graph windows | **≤ 25.0 KiB** *(currently 24.98 KiB)* |

**Zero-Duplication Rule**: PEX UIs (`js/pexui/*`) MUST NOT bundle their own copies of `MenuBar`, `BarCustomizer`, `Grid`, `Popover`, or inline SVG icons. They consume the boot-loaded framework via `ctx.ui` / `app.ui` (or `import { MenuBar } from '../../controls/menubar.js'`, which resolves to the already-loaded ES module singleton with 0 extra network traffic).

### 2.2 Deep Integration Into the BTGW Shell (`app.ui` & `ctx.ui`)
`app.js` creates and exposes `app.ui` (also passed on every window/PEX UI `ctx.ui`) at boot so every UI automatically inherits shell-wide services:

- **`app.ui.createMenuBar(opts)`** — Constructs a `MenuBar` wired directly to `app.popover`, `app.prefs`, `app.keys`, `app.registerDialog` (for lazy customizer), and `app.ui.icon`.
- **`app.ui.createGrid(table, opts)`** — Constructs a `Grid` wired to `app.prefs.tables`, `nav.js` keyboard navigation, and optional `MenuBar` `View → Columns` binding.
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

### 3.3 Navigation, Mobile Sheet & Touch Ergonomics
- Click/tap top-level menu button toggles it; hovering a sibling menu button while one menu is open smoothly switches menus (pointerType `mouse`).
- Full keyboard navigation: `ArrowDown`/`ArrowUp` (and `j`/`k` when not typing in an input) traverse visible enabled items; `ArrowRight`/`ArrowLeft` expand/collapse submenus or switch top-level menus; `Enter`/`Space` activate; `Escape` closes and restores focus.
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

---

## 4. Reference Menu Trees

### 4.1 Editor (First Consumer — Baseline Parity)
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

---

## 6. Standard Time-Series Graphing Component (`tsgraph`)

- Pure-Canvas2D modular engine (`js/libs/tsgraph-lite.js` ≤ 25 KiB gz + optional `tsgraph-lod.js`) loaded lazily only by windows that plot waveforms.
- Dynamic multi-plot & multi-axis registration (shared axis, multiple independent left Y-axes `[W] [A] [V] | plot`, right Y-axes, stacked lock-step plots).
- Visible draggable resize divider between stacked plots by default (persisted ratio, double-tap reset).
- Resilience guarantee: sample-rate switches, mixed-rate windows, dropped samples, and extreme zoom-in/out never erase lines; `ResizeObserver` prevents blank renders.
- Clean separation of engine and chrome: host windows wrap `tsgraph` with `MenuBar`.

---

## 7. Lifecycle, Resume & Mobile Rules

- **Background / Resume Preservation**: Transient disconnects keep PEX UIs, `MenuBar` state, `Grid` state, and charts resident in memory; reconnect catches up incrementally and offers `Update UI ↻` only when server firmware or `.btgw-assets.json` changed.
- **Local Browser Persistence (`localStorage`)**: User view and filter settings (Meter Graph channels, Computed Power / Energy Wh toggles, PD markers, Y-Axis limits, time window, independent graph layout, history tiers; USB-PD filter criteria & follow state; Scanner/Console/Hardware filters; Grid column order/widths/hidden/sort) MUST persist locally in `localStorage` so full page reloads preserve the user's configuration.
- **No Hover-Only UX**: Every menu, submenu, resize handle, and sort control works cleanly with touch, mouse, and keyboard.

---

## 8. Phased Implementation & Staging Plan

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
