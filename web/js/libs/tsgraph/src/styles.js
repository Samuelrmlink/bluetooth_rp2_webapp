// Reference-counted, theme-aware scoped CSS injection for tsgraph.
// Inherits BTGW theme tokens (--bg, --fg, --border, --dim, --green) when present,
// and falls back to crisp dark/light standalone defaults outside BTGW.

import { UPLOT_CSS } from './vendor/uplot-css.js';

export const TSGRAPH_STYLE_ID = 'tsgraph-style';

let refCount = 0;

const TSGRAPH_CSS = `
.tsg-root, .tsg-plot-area, .tsg-inspect-bar {
  --tsg-bg: var(--bg, #111419);
  --tsg-panel: var(--panel, #181c23);
  --tsg-input: #1c1f24;
  --tsg-fg: var(--fg, #e6edf3);
  --tsg-dim: var(--dim, #8b949e);
  --tsg-border: var(--border, #2b323d);
  --tsg-accent: var(--green, #4fd07f);
  --tsg-danger: var(--red, #f87171);
}
.tsg-root {
  display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0;
  overflow: hidden; background: var(--tsg-bg); color: var(--tsg-fg);
  font: 12px/1.4 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  position: relative;
}
@media (prefers-color-scheme: light) {
  .tsg-root[data-theme="auto"] {
    --tsg-bg: var(--bg, #f8fafc);
    --tsg-panel: var(--panel, #ffffff);
    --tsg-input: #ffffff;
    --tsg-fg: var(--fg, #0f172a);
    --tsg-dim: var(--dim, #64748b);
    --tsg-border: var(--border, #cbd5e1);
    --tsg-accent: var(--green, #16a34a);
  }
}
.tsg-bar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 5px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-bg); flex: 0 0 auto; min-height: 32px;
}
.tsg-bar-slot { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-bar-secondary { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-spacer { flex: 1 1 auto; }
.tsg-btn {
  background: transparent; color: var(--tsg-fg); border: 1px solid var(--tsg-border);
  border-radius: 4px; padding: 3px 8px; font: inherit; cursor: pointer;
  line-height: 1.3; white-space: nowrap;
}
.tsg-btn:hover { background: rgba(255,255,255,0.06); }
.tsg-btn:disabled { opacity: 0.45; cursor: default; }
.tsg-btn.on, .tsg-btn[aria-pressed="true"] {
  color: var(--tsg-accent); border-color: rgba(79,208,127,0.45); background: rgba(79,208,127,0.12);
}
.tsg-live-btn { font-weight: 600; letter-spacing: 0.04em; }
.tsg-win-lbl { color: var(--tsg-dim); font-variant-numeric: tabular-nums; font-weight: 600; min-width: 2.5em; }
.tsg-status { color: var(--tsg-dim); font-size: 11.5px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 280px; }
.tsg-more-btn { display: none; }

/* Responsive compact mobile layout (< 640px) */
.tsg-root.tsg-mobile .tsg-bar { gap: 4px; padding: 4px 6px; }
.tsg-root.tsg-mobile .tsg-bar-secondary { display: none; }
.tsg-root.tsg-mobile .tsg-more-btn { display: inline-flex; align-items: center; }
.tsg-root.tsg-mobile .tsg-status { max-width: 120px; font-size: 11px; }
.tsg-mobile-drawer {
  display: flex; flex-wrap: wrap; align-items: center; gap: 6px;
  padding: 6px 8px; border-bottom: 1px solid var(--tsg-border);
  background: var(--tsg-panel); flex: 0 0 auto;
}
.tsg-mobile-drawer[hidden] { display: none; }

/* Popovers (standalone fallback when no external popover host is given) */
.tsg-popover {
  position: absolute; top: 36px; left: 8px; z-index: 300;
  background: var(--tsg-panel); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 6px;
  padding: 10px 12px; box-shadow: 0 10px 28px rgba(0,0,0,0.48);
  display: flex; flex-direction: column; gap: 8px;
  max-width: min(520px, calc(100% - 16px)); max-height: calc(100% - 48px);
  overflow: auto;
}
.tsg-popover[hidden] { display: none; }
.tsg-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 10px; }
.tsg-row label { display: inline-flex; align-items: center; gap: 4px; cursor: pointer; }
.tsg-chip { display: inline-flex; align-items: center; gap: 4px; font-weight: 500; }
.tsg-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; flex: 0 0 auto; }
.tsg-presets { display: inline-flex; flex-wrap: wrap; gap: 4px; }
.tsg-preset-btn { padding: 1px 6px; font-size: 11px; }
.tsg-lim-row { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.tsg-lim-lbl { min-width: 96px; font-weight: 600; white-space: nowrap; }
.tsg-lim-in {
  width: 74px; font: inherit; background: var(--tsg-input); color: var(--tsg-fg);
  border: 1px solid var(--tsg-border); border-radius: 3px; padding: 2px 6px;
}
.tsg-lim-in.is-invalid { border-color: var(--tsg-danger); background: rgba(248,113,113,0.14); }
.tsg-lim-foot { display: flex; align-items: center; gap: 8px; padding-top: 4px; border-top: 1px solid var(--tsg-border); }
.tsg-lim-err { color: var(--tsg-danger); font-size: 11px; }

/* Mobile pinned inspection strip (never covered by fingertip) */
.tsg-inspect-bar {
  display: flex; align-items: center; gap: 8px; flex-wrap: wrap;
  padding: 4px 8px; border-bottom: 1px solid var(--tsg-border);
  background: rgba(20,24,31,0.96); color: var(--tsg-fg);
  font: 11.5px/1.35 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-variant-numeric: tabular-nums; flex: 0 0 auto;
}
.tsg-inspect-bar[hidden] { display: none; }
.tsg-inspect-time { font-weight: 700; color: var(--tsg-accent); white-space: nowrap; }
.tsg-inspect-vals { display: inline-flex; flex-wrap: wrap; gap: 4px 10px; flex: 1 1 auto; }
.tsg-inspect-item { display: inline-flex; align-items: center; gap: 4px; white-space: nowrap; }
.tsg-inspect-close {
  background: transparent; color: var(--tsg-dim); border: 1px solid var(--tsg-border);
  border-radius: 3px; padding: 0 6px; cursor: pointer; font: inherit; line-height: 1.5;
}

/* Plot stack & touch-friendly draggable dividers */
.tsg-plot-area {
  display: flex; flex-direction: column; flex: 1 1 auto;
  min-height: 0; min-width: 0; padding: 4px 8px 6px;
  touch-action: none; overscroll-behavior: contain; overflow-y: auto; overflow-x: hidden;
  position: relative;
}
.tsg-plot-area:focus-visible, .tsg-plot-area[data-graph-active] {
  outline: 2px solid var(--tsg-accent, var(--green, #4fd07f));
  outline-offset: -2px;
}
.tsg-plot-area[data-graph-active] {
  box-shadow: inset 0 0 0 1px rgba(79,208,127,0.35);
}

/* Standardized keyboard-navigable Y-axis channel picker */
.tsg-ch-picker {
  display: flex; flex-direction: column; gap: 4px; min-width: 220px; max-width: 340px;
}
.tsg-ch-picker-head {
  display: flex; align-items: baseline; justify-content: space-between; gap: 8px;
  padding-bottom: 4px; border-bottom: 1px solid var(--tsg-border, var(--border, #2b323d));
}
.tsg-ch-picker-title { font-weight: 600; font-size: 12px; color: var(--tsg-fg, var(--fg, #e6edf3)); }
.tsg-ch-picker-hint { font-size: 10.5px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-ch-picker-list { display: flex; flex-direction: column; gap: 2px; max-height: 280px; overflow-y: auto; }
.tsg-ch-row {
  display: flex; align-items: center; gap: 7px; padding: 4px 6px; border-radius: 4px;
  cursor: pointer; user-select: none; border: 1px solid transparent;
}
.tsg-ch-row:hover { background: rgba(255,255,255,0.06); }
.tsg-ch-row.is-on { background: rgba(79,208,127,0.08); }
.tsg-ch-row:focus-within {
  outline: 1px solid var(--tsg-accent, var(--green, #4fd07f));
  background: rgba(79,208,127,0.14);
}
.tsg-ch-cb { margin: 0; accent-color: var(--tsg-accent, var(--green, #4fd07f)); cursor: pointer; }
.tsg-ch-lbl { flex: 1 1 auto; font-weight: 500; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.tsg-ch-unit { font-size: 11px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-ch-key {
  font: 600 10px/1.2 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  padding: 1px 4px; border: 1px solid var(--tsg-border, var(--border, #2b323d));
  border-radius: 3px; color: var(--tsg-dim, var(--dim, #8b949e));
}
.tsg-ch-picker-empty { padding: 6px; font-size: 11.5px; color: var(--tsg-dim, var(--dim, #8b949e)); }
.tsg-chart {
  width: 100%; overflow: hidden; min-height: 0;
  touch-action: none; overscroll-behavior: contain;
}
.tsg-chart[hidden], .tsg-splitter[hidden] { display: none; }
.tsg-splitter {
  flex: 0 0 12px; position: relative; cursor: row-resize; touch-action: none;
  z-index: 4; display: flex; align-items: center; justify-content: center;
  background: linear-gradient(
    to bottom,
    transparent calc(50% - 0.5px),
    var(--tsg-border, var(--border, #333b48)) calc(50% - 0.5px),
    var(--tsg-border, var(--border, #333b48)) calc(50% + 0.5px),
    transparent calc(50% + 0.5px)
  );
}
.tsg-splitter::before {
  content: ''; position: absolute; left: 0; right: 0; top: -6px; bottom: -6px;
}
.tsg-splitter::after {
  content: ''; width: 48px; height: 4px; border-radius: 999px;
  background: var(--tsg-dim, var(--dim, #8b949e)); opacity: 0.6;
  transition: background 0.12s, width 0.12s, opacity 0.12s;
}
.tsg-splitter:hover, .tsg-splitter.dragging {
  background: linear-gradient(
    to bottom,
    transparent calc(50% - 1px),
    var(--tsg-accent, var(--green, #4fd07f)) calc(50% - 1px),
    var(--tsg-accent, var(--green, #4fd07f)) calc(50% + 1px),
    transparent calc(50% + 1px)
  );
}
.tsg-splitter:hover::after, .tsg-splitter.dragging::after {
  background: var(--tsg-accent, var(--green, #4fd07f)); width: 72px; opacity: 1;
}
@media (pointer: coarse) {
  .tsg-splitter { flex: 0 0 16px; }
  .tsg-splitter::before { top: -10px; bottom: -10px; }
  .tsg-splitter::after { width: 56px; height: 4px; opacity: 0.72; }
}

/* Floating desktop tooltip */
.tsg-tooltip {
  position: absolute; z-index: 450; pointer-events: none;
  background: rgba(18,21,26,0.95); color: #e6edf3; border: 1px solid #303846;
  border-radius: 4px; padding: 5px 8px;
  font: 12px/1.45 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  white-space: nowrap; box-shadow: 0 4px 16px rgba(0,0,0,0.5);
}
.tsg-tooltip[hidden] { display: none; }
`;

export function acquireTsGraphStyle() {
  refCount++;
  if (typeof document === 'undefined' || document.getElementById(TSGRAPH_STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = TSGRAPH_STYLE_ID;
  st.textContent = `${UPLOT_CSS}\n${TSGRAPH_CSS}`;
  document.head.appendChild(st);
}

export function releaseTsGraphStyle() {
  refCount = Math.max(0, refCount - 1);
  if (refCount === 0 && typeof document !== 'undefined') {
    document.getElementById(TSGRAPH_STYLE_ID)?.remove();
  }
}

export { UPLOT_CSS };
