// Scoped CSS injection & reference-counted cleanup for the USB Meter PEX UI.

import { UPLOT_CSS as uplotCss } from './vendor/uplot-css.js';

export const STYLE_ID = 'usb-meter-style';

let refCount = 0;

const SCOPED_CSS = `
.um-pane { display: flex; flex-direction: column; height: 100%; min-height: 0; overflow: hidden; font-size: 12px; }
.um-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 5px 8px; border-bottom: 1px solid var(--border); flex: 0 0 auto; }
.um-bar select, .um-bar input[type="text"], .um-bar input[type="number"], .um-bar input[type="search"] {
  font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.um-body { flex: 1 1 auto; min-height: 0; overflow: auto; padding: 8px; display: flex; flex-direction: column; gap: 8px; }
.um-sec { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; }
.um-sec-h { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.um-sec h4 { margin: 0; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; color: var(--dim); }
.um-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.um-row label { display: inline-flex; align-items: center; gap: 4px; }
.um-row input[type="text"], .um-row input[type="number"], .um-row select {
  font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.um-spacer { flex: 1 1 auto; }
.um-badge { font-size: 10px; padding: 1px 6px; border: 1px solid var(--border); border-radius: 999px; color: var(--dim); text-transform: uppercase; }
.um-badge.ok { color: var(--green); border-color: var(--green); }
.um-badge.warn { color: var(--orange); border-color: var(--orange); }
.um-badge.err { color: var(--red); border-color: var(--red); }
.um-err { color: var(--red); font-size: 11.5px; }
.um-ok { color: var(--green); font-size: 11.5px; }
.um-warn-box { padding: 8px 10px; border: 1px solid var(--orange); border-radius: 4px; background: rgba(230,168,61,0.08); display: flex; flex-direction: column; gap: 6px; }
.um-warn-title { color: var(--orange); font-weight: 600; }

/* Hub grid: readout + controls */
.um-hub-top { display: grid; grid-template-columns: minmax(190px, 260px) 1fr; gap: 8px; align-items: stretch; }
@media (max-width: 640px) { .um-hub-top { grid-template-columns: 1fr; } }
.um-readout-card { border: 1px solid var(--border); border-radius: 4px; display: flex; flex-direction: column; overflow: hidden; min-height: 185px; background: #0a0b0d; }
.um-readout-bar { display: flex; align-items: center; gap: 6px; padding: 4px 6px; border-bottom: 1px solid var(--border); background: var(--bg); }
.um-readout-body { flex: 1 1 auto; min-height: 140px; display: flex; overflow: hidden; }
.um-readout-body[data-theme="plain"] { display: block; overflow: auto; padding: 8px 10px; background: var(--bg); }
.um-readout-body svg { width: 100%; height: 100%; display: block; }
.um-plain-values { font: 12.5px/1.65 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-variant-numeric: tabular-nums; }
.um-pv-row { display: flex; justify-content: space-between; gap: 10px; }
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
.um-km-peak { stroke: #fff; stroke-width: 1; stroke-opacity: 0.9; }
.um-km-rule { stroke: #fff; stroke-opacity: 0.25; stroke-width: 0.5; }

/* KM003C TFT SVG */
.um-km3 text { font-family: system-ui, sans-serif; font-variant-numeric: tabular-nums; fill: #fff; }
.um-km3-vbus { fill: #5fa85c; } .um-km3-vbus-fill { fill: #3f7d3d; }
.um-km3-ibus { fill: #e0625e; } .um-km3-ibus-fill { fill: #ad3f3c; }
.um-km3-pwr  { fill: #3f95e0; } .um-km3-pwr-fill  { fill: #2a6aa8; }
.um-km3-label { font-size: 11px; font-weight: 600; fill: #fff; fill-opacity: 0.78; }
.um-km3-value { font-size: 30px; font-weight: 600; }
.um-km3-dim { fill-opacity: 0.5; }
.um-km3-unit { font-size: 19px; font-weight: 600; text-anchor: end; fill-opacity: 0.9; }
.um-km3-arrow { fill: #fff; fill-rule: evenodd; fill-opacity: 0.92; }
.um-km3-foot-label { font-size: 10px; fill-opacity: 0.6; }
.um-km3-foot-value { font-size: 17px; font-weight: 600; }
.um-km3-aux { font-size: 10px; text-anchor: end; }
.um-km3-badge-text { font-size: 7px; font-weight: 700; text-anchor: middle; fill: #000; }

/* Roster & Lists */
.um-list { display: flex; flex-direction: column; border: 1px solid var(--border); border-radius: 3px; max-height: 180px; overflow: auto; }
.um-item { display: flex; align-items: center; gap: 8px; padding: 5px 8px; border-bottom: 1px solid var(--border); cursor: pointer; }
.um-item:last-child { border-bottom: none; }
.um-item:hover { background: rgba(255,255,255,0.04); }
.um-item.sel { background: rgba(79,208,127,0.12); box-shadow: inset 2px 0 0 var(--green); }
.um-mono { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-variant-numeric: tabular-nums; }

/* Graph window */
.um-plot-area { display: flex; flex-direction: column; flex: 1 1 auto; min-height: 0; min-width: 0; padding: 6px 8px; }
.um-chart { width: 100%; overflow: hidden; min-height: 0; }
.um-chart[hidden], .um-splitter-vc[hidden] { display: none; }
.um-splitter-vc { flex: 0 0 8px; position: relative; cursor: row-resize; touch-action: none; }
.um-splitter-vc::after { content: ''; position: absolute; left: 10%; right: 10%; top: 3px; height: 2px; border-radius: 1px; background: var(--border); opacity: 0.6; }
.um-splitter-vc:hover::after, .um-splitter-vc.dragging::after { background: var(--green); opacity: 1; }
.um-live-btn[aria-pressed="true"] { color: var(--green); border-color: var(--green); }
.um-tooltip {
  position: absolute; z-index: 400; pointer-events: none;
  background: rgba(17,17,19,0.94); color: var(--fg); border: 1px solid var(--border);
  border-radius: 4px; padding: 5px 8px; font: 11.5px/1.45 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  white-space: nowrap; box-shadow: 0 4px 16px rgba(0,0,0,0.5);
}
.um-tooltip[hidden] { display: none; }
.um-ch-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.um-ch-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; }

/* PD Events virtualized table */
.um-pd-wrap { flex: 1 1 auto; min-height: 0; overflow: auto; }
.um-pd-wrap:focus-visible, .um-pd-wrap[data-nav-active] { outline: 1px solid var(--green); outline-offset: -1px; }
.um-pd-table { width: 100%; border-collapse: collapse; table-layout: fixed; font: 12px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; }
.um-pd-table th, .um-pd-table td { text-align: left; padding: 2px 6px; border-bottom: 1px solid var(--border); white-space: nowrap; overflow: hidden; text-overflow: ellipsis; height: 22px; }
.um-pd-table th { position: sticky; top: 0; z-index: 2; background: var(--bg); color: var(--dim); font-weight: 600; }
.um-pd-table tbody tr:hover { background: rgba(255,255,255,0.04); }
.um-pd-table tbody tr.is-in-win { background: rgba(126,182,255,0.05); }
.um-pd-table tbody tr.is-sel { background: rgba(79,208,127,0.16); box-shadow: inset 2px 0 0 var(--green); }
.um-pd-table tbody tr.is-marked { background: rgba(230,168,61,0.14); }
.um-pd-table tbody tr.pd-reset td { color: var(--orange); }
.um-pd-table tbody tr.pd-error td { color: var(--red); }
.um-pd-table tbody tr.pd-attach td { color: var(--green); }
.um-pd-table tr.um-spacer-row td { padding: 0; border: 0; background: transparent !important; }
.um-pd-table td.is-cursor { outline: 1px solid var(--green); outline-offset: -1px; }

/* FUSB302B Registers popover */
.um-regs { display: flex; flex-direction: column; gap: 6px; min-width: 300px; max-width: 440px; }
.um-regs-title { font-weight: 600; }
.um-regs-list { max-height: 280px; overflow: auto; font: 11.5px/1.45 ui-monospace, monospace; display: flex; flex-direction: column; gap: 2px; }
.um-regs-row { display: grid; grid-template-columns: 38px 92px 36px 68px 1fr; gap: 6px; padding: 1px 0; border-bottom: 1px solid rgba(255,255,255,0.05); }

/* Trigger & Flasher */
.um-pdo-list { display: flex; flex-direction: column; gap: 4px; }
.um-pdo-row { display: flex; flex-wrap: wrap; align-items: center; gap: 8px; padding: 5px 8px; border: 1px solid var(--border); border-radius: 3px; }
.um-prog { height: 7px; background: var(--border); border-radius: 4px; overflow: hidden; width: 100%; }
.um-prog > div { height: 100%; width: 0%; background: var(--green); transition: width 0.14s linear; }
.um-dl { display: grid; grid-template-columns: auto 1fr; gap: 3px 12px; margin: 0; font-size: 12px; }
.um-dl dt { color: var(--dim); }
.um-dl dd { margin: 0; font-family: ui-monospace, monospace; word-break: break-all; }
.um-rec-grid { width: 100%; border-collapse: collapse; font: 11.5px ui-monospace, monospace; }
.um-rec-grid th, .um-rec-grid td { padding: 3px 6px; border-bottom: 1px solid var(--border); text-align: left; }
.um-rec-grid tr.sel { background: rgba(79,208,127,0.12); }
`;

export function acquireStyle() {
  refCount++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `${uplotCss}\n${SCOPED_CSS}`;
  document.head.appendChild(st);
}

export function releaseStyle() {
  refCount = Math.max(0, refCount - 1);
  if (refCount === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}
