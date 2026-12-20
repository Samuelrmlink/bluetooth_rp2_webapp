/**
 * Live-reload handler for `ui.reload` events from BTGW firmware and PEX modules.
 *
 * Updates PEX panes (`js/pexui/<name>/`), extensions (`js/ext/<name>/`),
 * optional feature packs (`p/<feat>.json`), stylesheets/images, and notifies
 * the user non-destructively when core web assets (`pack.json` / `index.html`)
 * change — preserving active WebSocket / BLE links, layout, and window state.
 */
import { clearBoardModuleCache, boardAssetUrl, normalizeRelPath } from './board_import.js';
import { reloadExtension } from './extensions.js';
import { readText, isBleFs, getTargetHost } from './fs.js';
import { toast } from './toast.js';

function stripGz(p) {
  const s = normalizeRelPath(p);
  return s.endsWith('.gz') ? s.slice(0, -3) : s;
}

function withRev(url, rev) {
  try {
    const u = new URL(url, typeof document !== 'undefined' && document.baseURI ? document.baseURI : location.href);
    u.searchParams.set('v', String(rev));
    return u.href;
  } catch {
    const base = String(url).split('?')[0];
    return `${base}?v=${encodeURIComponent(String(rev))}`;
  }
}

function pathMatchesUrl(urlStr, normPath) {
  if (!urlStr || !normPath) return false;
  try {
    const u = new URL(urlStr, typeof document !== 'undefined' && document.baseURI ? document.baseURI : location.href);
    const p = normalizeRelPath(u.pathname);
    return p === normPath || p.endsWith('/' + normPath);
  } catch {
    return String(urlStr).includes(normPath);
  }
}

export async function reloadCssAndAssets(path, rev, {
  readTextFn = readText,
  boardAssetUrlFn = boardAssetUrl,
  fetchFn = typeof fetch === 'function' ? fetch : null,
} = {}) {
  const norm = path ? stripGz(path) : '';
  const stamp = rev || Date.now();
  clearBoardModuleCache(norm);
  if (typeof document === 'undefined' || typeof document.querySelectorAll !== 'function') return 0;

  let updated = 0;
  const isCss = !norm || norm.endsWith('.css');

  if (isCss) {
    // 1. Packed inline <style data-pack="css/...">
    for (const st of [...document.querySelectorAll('style[data-pack]')]) {
      const sp = normalizeRelPath(st.dataset.pack || '');
      if (norm && sp !== norm) continue;
      try {
        if (isBleFs() || getTargetHost()) {
          const r = await readTextFn(sp);
          if (r?.ok) { st.textContent = r.text; updated++; }
        } else if (fetchFn) {
          const r = await fetchFn(withRev(sp, stamp), { cache: 'no-store' });
          if (r?.ok) { st.textContent = await r.text(); updated++; }
        }
      } catch {}
    }

    // 2. Linked <link rel="stylesheet">
    for (const link of [...document.querySelectorAll('link[rel="stylesheet"]')]) {
      const href = link.getAttribute('href') || link.href || '';
      const boardPath = link.dataset?.boardPath ? normalizeRelPath(link.dataset.boardPath) : '';
      if (norm) {
        if (boardPath !== norm && !pathMatchesUrl(href, norm)) continue;
      } else if (/^(data:|blob:)/i.test(href) && !boardPath) {
        continue;
      }
      try {
        const target = boardPath || norm;
        if (target && (isBleFs() || getTargetHost())) {
          link.href = await boardAssetUrlFn(target, { rev: stamp });
        } else {
          link.href = withRev(href, stamp);
        }
        updated++;
      } catch {}
    }
  }

  // 3. Images matching the updated path
  if (norm && !norm.endsWith('.css')) {
    for (const img of [...document.querySelectorAll('img')]) {
      const boardPath = img.dataset?.boardPath ? normalizeRelPath(img.dataset.boardPath) : '';
      const src = img.getAttribute('src') || img.src || '';
      if (boardPath !== norm && !pathMatchesUrl(src, norm)) continue;
      try {
        if (isBleFs() || getTargetHost()) {
          img.src = await boardAssetUrlFn(norm, { rev: stamp });
        } else {
          img.src = withRev(src, stamp);
        }
        updated++;
      } catch {}
    }
  }

  return updated;
}

export function startLiveReload(app, {
  on = null,
  reloadExtensionFn = reloadExtension,
  toastFn = toast,
  readTextFn = readText,
  boardAssetUrlFn = boardAssetUrl,
  fetchFn = typeof fetch === 'function' ? fetch : null,
  debounceMs = 150,
} = {}) {
  const doOn = on || ((topic, fn) => app.ws?.on?.(topic, fn));
  const timers = new Map();
  let lastRev = 0;

  async function apply(ev) {
    if (!ev || typeof ev !== 'object') return { scope: 'none', count: 0 };
    const scope = String(ev.scope || 'all');
    const id = typeof ev.id === 'string' ? ev.id : '';
    const path = typeof ev.path === 'string' ? ev.path : '';
    const rev = Number(ev.rev) > 0 ? Number(ev.rev) : Date.now();
    if (Number(ev.rev) > lastRev) lastRev = Number(ev.rev);

    const emitCustom = () => {
      try {
        if (typeof window !== 'undefined' && typeof CustomEvent === 'function') {
          window.dispatchEvent(new CustomEvent('btgw:ui-reload', { detail: { scope, id, path, rev, reason: ev.reason || '' } }));
        }
      } catch {}
    };

    try {
      if (scope === 'pexui') {
        const list = (await app.pexUi?.reload?.({ id, path, rev })) || [];
        emitCustom();
        if (list.length) toastFn(`Reloaded ${list.join(', ')}`);
        return { scope, reloaded: list };
      }

      if (scope === 'ext') {
        const list = (await reloadExtensionFn(app, id || null, { rev })) || [];
        emitCustom();
        if (list.length) toastFn(`Reloaded extension ${list.join(', ')}`);
        return { scope, reloaded: list };
      }

      if (scope === 'feature') {
        let ok = false;
        if (id && app.features?.has?.(id)) {
          ok = !!(await app.features.reload(id, app, rev));
          const title = app.features.table?.[id]?.title || id;
          app.log?.('app', `feature reloaded: ${id}`);
          toastFn(`Reloaded ${title}`);
        }
        emitCustom();
        return { scope, reloaded: ok ? [id] : [] };
      }

      if (scope === 'asset') {
        const n = await reloadCssAndAssets(path, rev, { readTextFn, boardAssetUrlFn, fetchFn });
        emitCustom();
        if (n > 0) {
          app.log?.('app', `asset reloaded: ${path || 'stylesheets'} (${n})`);
          toastFn(`Reloaded ${path || 'stylesheets'}`);
        }
        return { scope, count: n };
      }

      if (scope === 'core') {
        app.log?.('app', `core web assets updated (${path || 'pack'}) — click Reload UI when ready`);
        app.notifyCoreUpdate?.({ scope, id, path, rev, reason: ev.reason || '' });
        toastFn('Web app updated — click Reload UI when ready', 3200);
        emitCustom();
        return { scope, deferred: true };
      }

      if (scope === 'all') {
        const pex = (await app.pexUi?.reload?.({ rev })) || [];
        const ext = (await reloadExtensionFn(app, null, { rev })) || [];
        const css = await reloadCssAndAssets('', rev, { readTextFn, boardAssetUrlFn, fetchFn });
        emitCustom();
        const total = pex.length + ext.length + css;
        if (total > 0) toastFn('Reloaded live web assets');
        return { scope, pex, ext, css };
      }
    } catch (e) {
      app.log?.('!', `ui.reload (${scope}): ${e?.message || e}`);
    }
    return { scope, count: 0 };
  }

  function handle(ev) {
    if (!ev || typeof ev !== 'object') return Promise.resolve();
    const key = `${ev.scope || 'all'}:${ev.id || ev.path || ''}`;
    if (debounceMs <= 0) return apply(ev);
    const prev = timers.get(key);
    if (prev) clearTimeout(prev);
    return new Promise((resolve) => {
      const t = setTimeout(() => {
        timers.delete(key);
        apply(ev).then(resolve, () => resolve());
      }, debounceMs);
      timers.set(key, t);
    });
  }

  function clearTimers() {
    for (const t of timers.values()) clearTimeout(t);
    timers.clear();
  }

  doOn('ui.reload', (d) => { handle(d); });
  doOn('_close', () => clearTimers());

  return { handle, apply, clearTimers, get lastRev() { return lastRev; } };
}
