// Core scoped CSS for tsgraph-lite (pure Canvas2D, zero uPlot).
export const TSGRAPH_STYLE_ID = 'tsgraph-style';
export const UPLOT_CSS = '';
let refs = 0;

export const TSGRAPH_CSS = `.tsg-root,.tsg-plot-area,.tsg-inspect-bar,.tsg-splitter{--tsg-fg:var(--fg,#e6edf3);--tsg-dim:var(--dim,#8b949e);--tsg-border:var(--border,#2b323d);--tsg-accent:var(--green,#4fd07f)}
.tsg-plot-area{display:flex;flex-direction:column;flex:1 1 auto;min-height:0;min-width:0;padding:4px 8px 6px;touch-action:none;overscroll-behavior:contain;overflow:hidden auto;position:relative}
.tsg-plot-area:focus-visible{outline:1px solid var(--tsg-accent);outline-offset:-1px}
.tsg-plot-area[data-graph-active]{outline:2px solid var(--tsg-accent);outline-offset:-2px}
.tsg-ch-picker{min-width:200px;display:flex;flex-direction:column;gap:4px}.tsg-ch-picker-head{display:flex;justify-content:space-between;padding-bottom:4px;border-bottom:1px solid var(--tsg-border);font-weight:600}
.tsg-ch-picker-list{display:flex;flex-direction:column;gap:2px;max-height:240px;overflow-y:auto}.tsg-ch-row{display:flex;align-items:center;gap:6px;padding:4px 6px;border-radius:3px;border:1px solid transparent;background:0 0;color:var(--tsg-fg);font:inherit;cursor:pointer;width:100%}
.tsg-ch-row:hover,.tsg-ch-row:focus-visible{background:#4fd07f1f;border-color:#4fd07f73;outline:0}.tsg-ch-row[aria-checked="false"]{opacity:.58}.tsg-ch-row-k{margin-left:auto;font:10px ui-monospace,monospace;color:var(--tsg-dim)}
.tsg-chart,.tsg-plot{width:100%;overflow:hidden;min-height:0;position:relative;touch-action:none}.tsg-plot,.tsg-canvas{height:100%}.tsg-canvas{display:block;width:100%}.tsg-over{position:absolute;touch-action:none;cursor:crosshair}
[hidden].tsg-chart,[hidden].tsg-splitter,[hidden].tsg-inspect-bar,[hidden].tsg-tooltip{display:none}
.tsg-splitter{--c:var(--tsg-border,#394252);--h:.5px;flex:0 0 12px;width:100%;position:relative;cursor:row-resize;touch-action:none;z-index:4;display:flex;align-items:center;justify-content:center;user-select:none;background:linear-gradient(to bottom,transparent calc(50% - var(--h)),var(--c) calc(50% - var(--h)),var(--c) calc(50% + var(--h)),transparent calc(50% + var(--h)))}
.tsg-splitter::before{content:'';position:absolute;inset:-6px 0}
.tsg-splitter::after{content:'';width:52px;height:4px;border-radius:99px;background:var(--tsg-dim,#8b949e);opacity:.72;transition:.12s}
.tsg-splitter:hover,.tsg-splitter.dragging{--c:var(--tsg-accent,#4fd07f);--h:1px}
.tsg-splitter:hover::after,.tsg-splitter.dragging::after{background:var(--tsg-accent,#4fd07f);width:76px;opacity:1}
@media(pointer:coarse){.tsg-splitter{flex:0 0 16px}.tsg-splitter::before{inset:-10px 0}.tsg-splitter::after{width:60px;opacity:.78}}
.tsg-inspect-bar{display:flex;align-items:center;gap:8px;flex-wrap:wrap;padding:4px 8px;border-bottom:1px solid var(--tsg-border);background:#14181ff5;color:var(--tsg-fg);font:11.5px/1.35 ui-monospace,monospace;flex:0 0 auto}
.tsg-inspect-time,.tsg-inspect-vals,.tsg-inspect-item,.tsg-tooltip{white-space:nowrap}
.tsg-inspect-time{font-weight:700;color:var(--tsg-accent)}.tsg-inspect-vals,.tsg-inspect-item{display:inline-flex;align-items:center;gap:4px 10px}.tsg-inspect-vals{flex-wrap:wrap;flex:1 1 auto}
.tsg-dot{width:8px;height:8px;border-radius:50%;flex:0 0 auto}.tsg-inspect-close{background:0 0;color:var(--tsg-dim);border:1px solid var(--tsg-border);border-radius:3px;padding:0 6px;cursor:pointer;font:inherit}
.tsg-tooltip{position:absolute;z-index:450;pointer-events:none;background:#12151af2;color:#e6edf3;border:1px solid #303846;border-radius:4px;padding:5px 8px;font:12px/1.45 ui-monospace,monospace;box-shadow:0 4px 16px #0008}`;

export function acquireTsGraphStyle() {
  refs++;
  if (typeof document !== 'undefined' && !document.getElementById(TSGRAPH_STYLE_ID)) document.head.appendChild(Object.assign(document.createElement('style'), { id: TSGRAPH_STYLE_ID, textContent: TSGRAPH_CSS }));
}
export function releaseTsGraphStyle() {
  if ((refs = Math.max(0, refs - 1)) === 0 && typeof document !== 'undefined') document.getElementById(TSGRAPH_STYLE_ID)?.remove();
}
