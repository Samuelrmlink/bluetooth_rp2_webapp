// Scoped CSS injection & reference-counted cleanup for the USB Meter PEX UI.
// Visual tokens and rules matched against km003c_rp2_webapp/web/css/style.css.
// (tsgraph chart CSS is acquired lazily by the graph bundle when Meter Graph opens.)

export const STYLE_ID = 'usb-meter-style';

let refCount = 0;

const SCOPED_CSS = `
.um-pane { display: flex; flex-direction: column; height: 100%; min-height: 0; overflow: hidden; font-size: 12px; }
.um-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 4px 8px; border-bottom: 1px solid var(--border); flex: 0 0 auto; }
.um-bar select, .um-bar input[type="text"], .um-bar input[type="number"], .um-bar input[type="search"] {
  font: inherit; background: #1c1f24; color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.um-body { flex: 1 1 auto; min-height: 0; overflow: auto; padding: 8px; display: flex; flex-direction: column; gap: 8px; }
.um-sec { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; }
.um-sec-h { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.um-sec h4 { margin: 0; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; color: var(--dim); }
.um-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.um-row label { display: inline-flex; align-items: center; gap: 4px; }
.um-row input[type="text"], .um-row input[type="number"], .um-row select {
  font: inherit; background: #1c1f24; color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.um-spacer { flex: 1 1 auto; }
.um-badge { font-size: 10px; padding: 1px 6px; border: 1px solid var(--border); border-radius: 999px; color: var(--dim); text-transform: uppercase; }
.um-badge.ok { color: var(--green); border-color: var(--green); }
.um-badge.warn { color: var(--orange); border-color: var(--orange); }
.um-badge.err { color: var(--red); border-color: var(--red); }
.um-pd-pill { background: transparent; font-family: inherit; line-height: 1.4; padding: 2px 8px; }
.um-pd-pill:disabled { opacity: 1; cursor: default; }
.um-pd-pill.is-retry { cursor: pointer; }
.um-pd-pill.is-retry:hover { background: rgba(230,168,61,0.14); }
.um-err { color: var(--red); font-size: 11.5px; }
.um-ok { color: var(--green); font-size: 11.5px; }
.um-warn-box { padding: 8px 10px; border: 1px solid var(--orange); border-radius: 4px; background: rgba(230,168,61,0.08); display: flex; flex-direction: column; gap: 6px; }
.um-warn-title { color: var(--orange); font-weight: 600; }

/* Hub compact summary & launcher */
.um-summary-sec { background: rgba(255,255,255,0.02); }
.um-sum-title { font-weight: 600; }
.um-sum-vals { color: var(--fg); font-size: 12px; }

/* Standalone Meter Readout window & themes */
.um-readout-pane { background: #0a0b0d; }
.um-readout-pane > .um-bar { background: var(--bg); }
.um-ro-status { display: inline-flex; align-items: center; gap: 6px; padding-right: 4px; }
.um-live-pill {
  font-size: 10.5px; font-weight: 600; letter-spacing: 0.06em; padding: 2px 7px;
  border-radius: 3px; border: 1px solid var(--border); color: var(--dim); white-space: nowrap;
}
.um-live-pill[data-live="true"] {
  color: #4fd07f; border-color: rgba(79,208,127,0.35); background: rgba(79,208,127,0.12);
}
.um-live-pill[data-live="stale"] {
  color: var(--orange, #e6a83d); border-color: rgba(230,168,61,0.5); background: rgba(230,168,61,0.14);
}
.um-rec-timer {
  display: inline-flex; align-items: center; gap: 5px;
  font: 600 10.5px/1 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-variant-numeric: tabular-nums; letter-spacing: 0.04em;
  padding: 2px 7px; border-radius: 3px; border: 1px solid var(--border);
  color: var(--dim); white-space: nowrap;
}
.um-rec-timer[hidden] { display: none; }
.um-rec-timer::before {
  content: ''; width: 6px; height: 6px; border-radius: 50%; flex: 0 0 auto;
  background: currentColor;
}
.um-rec-timer[data-rec="recording"] {
  color: #f87171; border-color: rgba(248,113,113,0.4); background: rgba(248,113,113,0.12);
}
.um-rec-timer[data-rec="paused"] {
  color: var(--orange, #e6a83d); border-color: rgba(230,168,61,0.45); background: rgba(230,168,61,0.12);
}
.um-rec-timer[data-rec="paused"]::before {
  border-radius: 1px; width: 6px; height: 6px;
  background: linear-gradient(90deg, currentColor 0 2px, transparent 2px 4px, currentColor 4px 6px);
}
.um-ro-diag {
  border-bottom: 1px solid var(--border); background: #121418; padding: 6px 8px;
  display: flex; flex-direction: column; gap: 4px; flex: 0 0 auto;
}
.um-ro-diag.um-ro-diag-body {
  border-bottom: 0; background: transparent; padding: 0; gap: 6px; min-width: 0;
}
.um-ro-diag-sub { font-size: 11px; }
.um-ro-diag[hidden] { display: none; }
.um-ro-diag-pre {
  margin: 0; max-height: 240px; overflow: auto; white-space: pre-wrap; word-break: break-word;
  font: 11px/1.38 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; color: var(--fg);
  -webkit-user-select: text; user-select: text;
}
.um-diag-modal .modal { width: min(560px, 94vw); }
.um-diag-modal .um-ro-diag-pre { max-height: min(60vh, 520px); }
.um-readout-body { flex: 1 1 auto; min-height: 0; min-width: 0; display: flex; overflow: hidden; }
.um-readout-body[data-theme="plain"] { display: block; overflow: auto; padding: 10px 12px; background: var(--bg); }
.um-readout-body svg { width: 100%; height: 100%; display: block; }
.um-plain-values { font: 13px/1.75 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-variant-numeric: tabular-nums; }
.um-pv-row { display: flex; justify-content: space-between; gap: 12px; }
.um-pv-lbl { font-weight: 600; }
.um-pv-val { text-align: right; }
.um-plain-values hr { border: none; border-top: 1px solid var(--border); margin: 6px 0; }

/* KM001 OLED SVG */
.um-km-bg { fill: #000; }
.um-km001 text { fill: #fff; font-family: ui-monospace, "SF Mono", Consolas, monospace; font-variant-numeric: tabular-nums; }
.um-km-label { font-size: 7px; font-weight: 700; }
.um-km-small { font-size: 6.5px; }
.um-km-right { text-anchor: end; }
.um-km-big { font-size: 15px; text-anchor: end; }
.um-km-unit { font-size: 7px; }
.um-km-track { fill: none; stroke: #fff; stroke-opacity: 0.16; stroke-width: 0.5; }
.um-km-fill { fill: #fff; fill-opacity: 0.85; }
.um-km001 clipPath rect, .um-km3-fill { transition: width 0.22s linear; }
@media (prefers-reduced-motion: reduce) {
  .um-km001 clipPath rect, .um-km3-fill { transition: none; }
}
.um-km-peak { stroke: #fff; stroke-width: 1; stroke-opacity: 0.9; }
.um-km-rule { stroke: #fff; stroke-opacity: 0.25; stroke-width: 0.5; }

/* KM003C TFT SVG — matched to KM003C v2.0.7 LVGL dashboard with ST7789 panel gamma */
.um-km3 text { font-family: "Segoe UI", "Liberation Sans", "Helvetica Neue", Arial, system-ui, sans-serif; font-variant-numeric: tabular-nums; fill: #fff; }
.um-km3-vbus { fill: #258e42; }
.um-km3-ibus { fill: #cf3e38; }
.um-km3-pwr  { fill: #1e70c7; }
.um-km3-fill { fill: #000; fill-opacity: 0.24; }
.um-km3-glyph { fill: #fff; fill-rule: evenodd; }
.um-km3-label { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.5px; font-weight: 600; fill: #fff; letter-spacing: 0.02em; }
.um-km3-energy { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 8.5px; text-anchor: end; fill: #fff; fill-opacity: 0.88; }
.um-km3-unit { font-size: 22px; font-weight: 600; text-anchor: end; fill: #fff; }
.um-km3-arrow { fill: #fff; fill-rule: evenodd; }
.um-km3-temp-icon { fill: #fff; fill-rule: evenodd; }
.um-km3-temp { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.5px; text-anchor: end; fill: #fff; }
.um-km3-proto-bg { fill: #202020; }
.um-km3-proto-hdr { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.5px; fill: #e6ebee; }
.um-km3-proto-main { font-size: 16.5px; font-weight: 600; fill: #fff; }
.um-km3-proto-main.is-compact { font-size: 14px; }
.um-km3-proto-sub { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.2px; fill: #fff; }
.um-km3-proto-src { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.2px; fill: #e6ebee; }
.um-km3-cc-bar { fill: #001c73; stroke: #00ff73; stroke-width: 1; }
.um-km3-aux-icon { fill-rule: evenodd; }
.um-km3-aux { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 9.5px; text-anchor: end; fill: #fff; }
.um-km3-badge-text { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 7px; font-weight: 700; text-anchor: middle; fill: #000; }

/* Roster & Lists */
.um-list { display: flex; flex-direction: column; border: 1px solid var(--border); border-radius: 3px; max-height: 180px; overflow: auto; }
.um-item { display: flex; align-items: center; gap: 8px; padding: 5px 8px; border-bottom: 1px solid var(--border); cursor: pointer; }
.um-item:last-child { border-bottom: none; }
.um-item:hover { background: rgba(255,255,255,0.04); }
.um-item.sel { background: rgba(79,208,127,0.12); box-shadow: inset 2px 0 0 var(--green); }
.um-mono { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-variant-numeric: tabular-nums; }

/* Graph window */
.um-plot-wrap { position: relative; display: flex; flex-direction: column; flex: 1 1 auto; min-height: 0; min-width: 0; }
.um-plot-area { display: flex; flex-direction: column; flex: 1 1 auto; min-height: 0; min-width: 0; padding: 6px 8px; touch-action: none; overscroll-behavior: contain; }
.um-chart { width: 100%; overflow: hidden; min-height: 0; touch-action: none; overscroll-behavior: contain; }
.um-g-status-slot { font-size: 11px; padding: 0 6px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 240px; }
.um-live-corner {
  position: absolute; top: 8px; right: 12px; z-index: 6;
  display: inline-flex; align-items: center; gap: 5px;
  padding: 2px 8px; font: 600 11px/1.3 inherit; border-radius: 999px;
  border: 1px solid var(--border); background: rgba(16, 18, 22, 0.82);
  color: var(--dim); cursor: pointer; backdrop-filter: blur(4px);
  transition: border-color 0.12s, color 0.12s, background 0.12s;
}
.um-live-corner::before { content: ''; width: 6px; height: 6px; border-radius: 50%; background: currentColor; opacity: 0.7; }
.um-live-corner[aria-pressed="true"] {
  color: #4fd07f; border-color: rgba(79, 208, 127, 0.55); background: rgba(18, 36, 26, 0.88);
}
.um-live-corner[aria-pressed="true"]::before { opacity: 1; box-shadow: 0 0 6px rgba(79, 208, 127, 0.8); }
.um-live-corner:hover:not(:disabled) { border-color: var(--fg); }
.um-live-corner:disabled, .um-live-corner[hidden] { display: none; }
.um-win-slider-row { display: flex; align-items: center; gap: 6px; font-size: 11px; }
.um-win-slider-row input[type="range"] { flex: 1 1 auto; min-width: 110px; }
@media (pointer: coarse) {
  .um-live-corner { padding: 4px 10px; font-size: 12px; }
}
.um-chart[hidden], .um-splitter-vc[hidden] { display: none; }
.um-g-limits { display: flex; flex-direction: column; gap: 8px; width: 100%; min-width: 0; }
@media (min-width: 768px) { .um-g-limits { min-width: 300px; } }
.um-lim-row { display: flex; align-items: center; gap: 6px 8px; flex-wrap: wrap; padding-bottom: 6px; border-bottom: 1px solid rgba(255,255,255,0.06); }
.um-lim-row:last-of-type { border-bottom: none; padding-bottom: 0; }
.um-lim-lbl { flex: 1 0 100%; font-weight: 600; color: var(--fg); white-space: normal; line-height: 1.3; }
.um-lim-in { flex: 1 1 76px; min-width: 68px; max-width: 120px; font: inherit; background: #1c1f24; color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 4px 6px; }
@media (max-width: 767px) { .um-lim-in { font-size: 16px; padding: 6px 8px; max-width: none; } }
.um-lim-in.is-invalid { border-color: var(--red); background: rgba(255,89,77,0.12); }
.um-lim-foot { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding-top: 4px; border-top: 1px solid var(--border); }
.um-lim-err { color: var(--red); font-size: 11px; }
.um-splitter-vc { flex: 0 0 8px; position: relative; cursor: row-resize; touch-action: none; }
.um-splitter-vc::after { content: ''; position: absolute; left: 10%; right: 10%; top: 3px; height: 2px; border-radius: 1px; background: var(--border); opacity: 0.6; }
.um-splitter-vc:hover::after, .um-splitter-vc.dragging::after { background: var(--green); opacity: 1; }
.um-live-btn, .live-btn {
  background: none; border: 1px solid var(--border); border-radius: 3px; color: var(--dim);
  font: inherit; font-size: 11px; font-weight: 600; letter-spacing: 0.08em; padding: 2px 8px; cursor: pointer;
}
.um-live-btn[aria-pressed="true"], .live-btn[aria-pressed="true"] {
  color: #4fd07f; border-color: rgba(79,208,127,0.35); background: rgba(79,208,127,0.12);
}
.um-tooltip {
  position: absolute; z-index: 400; pointer-events: none;
  background: rgba(20,22,26,0.94); color: var(--fg); border: 1px solid var(--border);
  border-radius: 3px; padding: 4px 8px; font: 12px/1.45 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  white-space: nowrap; box-shadow: 0 4px 16px rgba(0,0,0,0.5);
}
.um-tooltip[hidden] { display: none; }
.um-ch-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.um-ch-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; }

/* PD Events virtualized table — matched against km003c_rp2_webapp row tints */
.um-pd-wrap { flex: 1 1 auto; min-height: 0; overflow: auto; }
.um-pd-wrap:focus-visible, .um-pd-wrap[data-nav-active] { outline: 1px solid var(--green); outline-offset: -1px; }
.um-pd-table { width: max-content; min-width: 100%; border-collapse: collapse; table-layout: fixed; font: 12px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; }
.um-pd-table.is-resizing { cursor: col-resize; -webkit-user-select: none; user-select: none; }
.um-pd-table th, .um-pd-table td { text-align: left; padding: 2px 8px; border-bottom: 1px solid var(--border); white-space: nowrap; overflow: hidden; text-overflow: ellipsis; height: 22px; }
.um-pd-table thead, .um-pd-table th { -webkit-user-select: none; user-select: none; -webkit-touch-callout: none; }
.um-pd-table th { position: sticky; top: 0; z-index: 2; background: var(--bg); color: var(--dim); font-weight: 600; padding: 0 12px 0 0; }
.um-pd-table th.um-col-spacer, .um-pd-table td.um-col-spacer { padding: 0; width: auto; }
.um-pd-table th.is-dragging { opacity: 0.45; }
.um-pd-table th.drop-before { box-shadow: inset 3px 0 0 var(--green); }
.um-pd-table th.drop-after { box-shadow: inset -3px 0 0 var(--green); }
.um-pd-table th.drop-before.drop-clipped,
.um-pd-table th.drop-after.drop-clipped { box-shadow: inset 0 -3px 0 var(--green); }
.um-col-btn {
  display: flex; align-items: center; gap: 4px; width: 100%; height: 22px;
  padding: 2px 6px; border: 0; background: none; color: inherit; font: inherit;
  text-align: left; cursor: pointer; touch-action: none;
  -webkit-user-select: none; user-select: none; -webkit-touch-callout: none;
}
.um-col-btn:hover, .um-pd-table th[aria-sort="ascending"] .um-col-btn, .um-pd-table th[aria-sort="descending"] .um-col-btn { color: var(--fg); }
.um-col-lbl { display: block; overflow: hidden; text-overflow: ellipsis; flex: 1 1 auto; min-width: 0; }
.um-col-sort { flex: 0 0 auto; font-size: 9px; color: var(--green); }
.um-pd-count-slot { font-size: 11px; padding: 0 6px; white-space: nowrap; }
.um-col-resize {
  position: absolute; top: 0; right: 0; bottom: 0; width: 9px;
  cursor: col-resize; touch-action: none; -webkit-user-select: none; user-select: none; -webkit-touch-callout: none; z-index: 3;
}
.um-col-resize::after {
  content: ''; position: absolute; top: 20%; bottom: 20%; right: 3px; width: 1px;
  background: var(--border); transition: background 0.12s, width 0.12s;
}
.um-col-resize:hover::after, .um-col-resize.is-active::after, .um-pd-table.is-resizing .um-col-resize.is-active::after {
  background: var(--green); width: 2px;
}
@media (pointer: coarse) {
  .um-col-resize { width: 18px; }
  .um-col-resize::after { right: 6px; width: 2px; }
}
.um-pd-table tbody tr.in-window td,
.um-pd-table tbody tr.is-in-win td { background: rgba(50, 70, 50, 0.35); }
.um-pd-table tbody tr.selected td,
.um-pd-table tbody tr.is-sel td { background: rgba(120, 100, 20, 0.45); }
.um-pd-table tbody tr.marked td:first-child,
.um-pd-table tbody tr.is-marked td:first-child { box-shadow: inset 3px 0 0 #8ab4ff; }
.um-pd-table tbody tr.marked:not(.selected) td,
.um-pd-table tbody tr.is-marked:not(.is-sel) td { background: rgba(80, 120, 200, 0.22); }
.um-pd-table tbody tr.pd-reset td { color: #ff7a3d; font-weight: 600; }
.um-pd-table tbody tr.pd-error td { color: var(--red); }
.um-pd-table tbody tr.pd-attach td { color: var(--green); }
.um-pd-table tbody tr.pd-tx td { color: var(--dim); }
.um-pd-table tbody tr:hover td { background: rgba(255,255,255,0.06); }
.um-pd-table tr.um-spacer-row td { padding: 0; border: 0; background: transparent !important; }
.um-pd-table td.is-cursor { outline: 1px solid var(--green); outline-offset: -1px; }

/* Manage Logs & Export Modals */
.um-log-modal { width: min(560px, calc(100vw - 24px)); }
.um-exp-modal { width: min(520px, calc(100vw - 24px)); }
.um-prof-modal { width: min(360px, calc(100vw - 28px)); }
.um-log-body, .um-exp-body, .um-prof-dlg-body { display: flex; flex-direction: column; gap: 6px; font-size: 12px; min-width: 0; }
.um-log-body .pd-check, .um-exp-body .pd-check { display: flex; align-items: center; gap: 6px; padding: 2px 0; }
.um-log-body .pd-check.um-log-inline, .um-exp-body .pd-check.um-log-inline { display: inline-flex; margin-right: 6px; }
.um-log-body .pd-check.is-disabled, .um-exp-body .pd-check.is-disabled { opacity: 0.45; cursor: not-allowed; }
.um-log-body .pd-field-row, .um-exp-body .pd-field-row { display: inline-flex; align-items: center; gap: 6px; min-width: 0; }
.um-log-body .pd-dlg-actions { display: flex; align-items: center; gap: 8px; margin-top: 4px; flex-wrap: wrap; }
.um-log-sub { margin: 6px 0 2px; font-size: 11px; color: var(--dim); text-transform: uppercase; letter-spacing: 0.04em; display: flex; align-items: center; gap: 8px; }
.um-log-row { display: flex; flex-wrap: wrap; gap: 4px 10px; }
.um-log-num { width: 6em; background: #1c1f24; color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; font: inherit; }
.um-log-status, .um-log-usage { margin: 2px 0 4px; line-height: 1.4; }
.um-log-small { padding: 2px 7px; font-size: 11px; }

/* Stored Sessions responsive table (zero horizontal scroll down to 320px phones) */
.um-sess-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-bottom: 6px; }
.um-log-sessions { max-height: 220px; overflow-y: auto; overflow-x: hidden; border: 1px solid var(--border); border-radius: 3px; }
.um-sess-empty { padding: 8px 10px; }
.um-sess-table { width: 100%; border-collapse: collapse; table-layout: fixed; font-size: 11.5px; }
.um-sess-col-rec { width: 12px; }
.um-sess-col-id { width: auto; }
.um-sess-col-dur { width: 56px; }
.um-sess-col-wh { width: 54px; }
.um-sess-col-size { width: 52px; }
.um-sess-col-act { width: 114px; }
.um-sess-table thead th {
  position: sticky; top: 0; z-index: 1; background: #16181d;
  border-bottom: 1px solid var(--border); padding: 2px 3px;
  font-size: 10.5px; font-weight: 600; color: var(--dim); text-align: left;
  white-space: nowrap; overflow: hidden;
}
.um-sess-th-dur, .um-sess-th-wh, .um-sess-th-size { text-align: right !important; }
.um-sess-sort {
  display: inline-flex; align-items: center; gap: 2px; max-width: 100%;
  background: none; border: 0; padding: 2px 0; margin: 0; font: inherit; color: inherit;
  cursor: pointer; white-space: nowrap;
}
.um-sess-sort-r { justify-content: flex-end; width: 100%; }
.um-sess-sort:hover, .um-sess-sort.is-sorted { color: var(--fg); }
.um-sess-table td { padding: 4px 3px; border-bottom: 1px solid rgba(255,255,255,0.06); vertical-align: middle; white-space: nowrap; overflow: hidden; }
.um-sess-table tr:last-child td { border-bottom: none; }
.um-sess-table tr:hover td { background: rgba(255,255,255,0.03); }
.um-sess-rec { text-align: center; padding-left: 4px !important; padding-right: 0 !important; }
.um-rec-dot {
  display: inline-block; width: 8px; height: 8px; border-radius: 50%;
  background: var(--red, #e5534b); vertical-align: middle;
  box-shadow: 0 0 0 0 rgba(229, 83, 75, 0.7);
  animation: um-rec-pulse 1.4s ease-in-out infinite;
}
@keyframes um-rec-pulse {
  0%, 100% { opacity: 1; transform: scale(1); box-shadow: 0 0 0 0 rgba(229, 83, 75, 0.65); }
  50% { opacity: 0.45; transform: scale(0.86); box-shadow: 0 0 0 4px rgba(229, 83, 75, 0); }
}
@media (prefers-reduced-motion: reduce) {
  .um-rec-dot { animation: none; }
}
.um-sess-id-wrap { display: flex; align-items: center; gap: 4px; min-width: 0; }
.um-store-ico { flex: 0 0 auto; width: 14px; height: 14px; color: var(--dim); }
.um-store-ico.um-store-sd { color: var(--fg); }
.um-sess-name { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; min-width: 0; flex: 1 1 auto; }
.um-sess-rename-wrap { display: flex; align-items: center; gap: 2px; min-width: 0; width: 100%; }
.um-sess-rename-in {
  min-width: 0; flex: 1 1 auto; width: 100%; height: 22px; padding: 1px 4px;
  font-size: 11px; color: var(--fg); background: rgba(255,255,255,0.06);
  border: 1px solid var(--accent, #58a6ff); border-radius: 3px; box-sizing: border-box;
}
.um-sess-ren-ok { color: var(--green, #3fb950); min-width: 20px; padding: 1px 3px; font-size: 11px; }
.um-sess-ren-cancel { min-width: 20px; padding: 1px 3px; font-size: 11px; }
.um-sess-dur, .um-sess-wh, .um-sess-size { text-align: right; font-size: 10.5px; color: var(--dim); }
.um-sess-act-cell { padding-right: 6px !important; text-align: right; }
.um-sess-acts { display: inline-flex; align-items: center; justify-content: flex-end; gap: 2px; flex-wrap: nowrap; }
.um-sess-act {
  display: inline-flex; align-items: center; justify-content: center;
  min-width: 22px; height: 22px; padding: 2px 3px; line-height: 1;
}
.um-sess-act svg { width: 13px; height: 13px; display: block; }
.um-sess-open { min-width: 30px; padding: 2px 6px; }
.um-sess-ren:disabled { opacity: 0.35; cursor: not-allowed; }
.um-sess-del { color: var(--red, #e5534b); }
.um-sess-del:hover:not(:disabled) { border-color: var(--red, #e5534b); color: var(--red, #e5534b); background: rgba(229, 83, 75, 0.12); }
.um-sess-del:disabled { opacity: 0.35; cursor: not-allowed; }
@media (max-width: 420px) {
  .um-sess-col-dur { width: 48px; }
  .um-sess-col-wh { width: 46px; }
  .um-sess-col-size { width: 44px; }
  .um-sess-col-act { width: 98px; }
  .um-sess-table td { padding: 4px 2px; }
  .um-sess-open { min-width: 26px; padding: 2px 4px; }
  .um-sess-act { min-width: 20px; padding: 2px 2px; }
}

/* Export CSV & USB PD Export modals */
.um-prof-add { font-weight: 700; }
.um-exp-target { padding: 4px 8px; border: 1px solid var(--border); border-radius: 3px; background: rgba(255,255,255,0.02); font-size: 11.5px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.um-exp-range-row { gap: 6px 10px; }
.um-exp-fmt-row select { max-width: 100%; }
.um-exp-pd-box { border: 1px solid var(--border); border-radius: 4px; padding: 6px 8px; display: flex; flex-direction: column; gap: 4px; background: rgba(255,255,255,0.015); }
.um-exp-pd-sub { justify-content: space-between; font-size: 11px; }
.um-exp-pd-hint { font-size: 11px; }
.um-exp-footer { display: flex; align-items: center; gap: 8px; margin-top: 6px; padding-top: 6px; border-top: 1px solid var(--border); flex-wrap: wrap; }
.um-prof-field { display: flex; flex-direction: column; gap: 4px; }
.um-prof-field input, .um-prof-field select {
  width: 100%; box-sizing: border-box; font: inherit; background: #1c1f24; color: var(--fg);
  border: 1px solid var(--border); border-radius: 3px; padding: 4px 7px;
}

/* FUSB302B Registers popover */
.um-regs { display: flex; flex-direction: column; gap: 6px; min-width: 300px; max-width: 440px; }
.um-regs-title { font-weight: 600; }
.um-regs-list { max-height: 280px; overflow: auto; font: 11.5px/1.45 ui-monospace, monospace; display: flex; flex-direction: column; gap: 2px; }
.um-regs-row { display: grid; grid-template-columns: 38px 92px 36px 68px 1fr; gap: 6px; padding: 1px 0; border-bottom: 1px solid rgba(255,255,255,0.05); }

/* Trigger & Flasher */
.um-pdo-list { display: flex; flex-direction: column; gap: 4px; }
.um-pdo-row { display: flex; flex-wrap: wrap; align-items: center; gap: 8px; padding: 5px 8px; border: 1px solid var(--border); border-radius: 3px; }
.um-prog { height: 8px; background: var(--border); border-radius: 4px; overflow: hidden; width: 100%; }
.um-prog > div { height: 100%; width: 0%; background: var(--green); transition: width 0.3s linear; }
.um-dl { display: grid; grid-template-columns: auto 1fr; gap: 3px 12px; margin: 0; font-size: 12px; }
.um-dl dt { color: var(--dim); }
.um-dl dd { margin: 0; font-family: ui-monospace, monospace; word-break: break-all; }
.um-f-drop.is-drop { outline: 2px dashed var(--green); outline-offset: -4px; }
.um-f-warn { padding: 6px 8px; border: 1px solid var(--border); border-radius: 4px; background: rgba(79,208,127,0.07); }
.um-f-changelog { grid-column: 1 / -1; white-space: pre-wrap; max-height: 8em; overflow: auto; margin-top: 4px; padding-top: 6px; border-top: 1px solid var(--border); font-size: 11.5px; }
.um-f-cloud-list { border: 1px solid var(--border); border-radius: 4px; background: #1c1f24; max-height: 220px; overflow: auto; }
.um-cloud-row { display: flex; align-items: center; gap: 8px; padding: 6px 8px; border-bottom: 1px solid var(--border); }
.um-cloud-row:last-child { border-bottom: none; }
.um-cloud-ver { font-weight: 600; min-width: 4em; }
.um-cloud-file { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.um-f-log-pre { margin: 4px 0 0; padding: 8px; border: 1px solid var(--border); border-radius: 4px; background: #15171b; max-height: 240px; overflow: auto; white-space: pre-wrap; word-break: break-word; font: 11.5px/1.35 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; }
.um-rec-grid { width: 100%; border-collapse: collapse; font: 11.5px ui-monospace, monospace; }
.um-rec-grid th, .um-rec-grid td { padding: 3px 6px; border-bottom: 1px solid var(--border); text-align: left; }
.um-rec-grid tr.sel { background: rgba(79,208,127,0.12); }
`;

export function acquireStyle() {
  refCount++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = SCOPED_CSS;
  document.head.appendChild(st);
}

export function releaseStyle() {
  refCount = Math.max(0, refCount - 1);
  if (refCount === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}
