/**
 * BTGW Release Feed Loader & Asset Downloader.
 *
 * Supports:
 *   1. Local same-origin mirror `./releases/releases.json` (deployed by GitHub Pages
 *      workflow to completely avoid objects.githubusercontent.com CORS blocks!)
 *   2. Direct GitHub Releases API (`Samuelrmlink/bluetooth_rp2_webapp`)
 *   3. Custom manifest JSON URL / CORS proxy mirror
 *   4. Local file drag-and-drop / file picker overrides
 */

import { matchReleaseAssets } from './boards.js';

export const DEFAULT_GITHUB_REPO = 'Samuelrmlink/bluetooth_rp2_webapp';
export const DEFAULT_GITHUB_API = `https://api.github.com/repos/${DEFAULT_GITHUB_REPO}/releases?per_page=15`;
export const DEFAULT_MIRROR_MANIFEST = './releases/releases.json';

/**
 * Match all release assets for a board, including BTGW-OTA v1 `.ota.tar`,
 * `.ota.mcuboot.bin`, and `-factory.uf2` / `-factory.bin` provisioning images.
 */
export function matchBoardAssets(boardOrId, release) {
  return matchReleaseAssets(boardOrId, release);
}

function normalizeRelease(raw, baseUrl = null) {
  const assets = (Array.isArray(raw.assets) ? raw.assets : []).map((a) => {
    let url = a.browser_download_url || a.url || '';
    if (url && baseUrl && !/^https?:\/\//i.test(url)) {
      try {
        url = new URL(url, baseUrl).href;
      } catch {}
    }
    return {
      name: String(a.name || ''),
      size: Number(a.size || 0),
      url,
      sha256: a.sha256 || null,
    };
  });
  return {
    tag: String(raw.tag_name || raw.tag || raw.version || 'unknown'),
    name: String(raw.name || raw.tag_name || raw.tag || 'Release'),
    publishedAt: raw.published_at || raw.date || '',
    prerelease: !!raw.prerelease,
    htmlUrl: raw.html_url || '',
    assets,
  };
}

/**
 * Load release listings: tries local mirror first (unless customUrl or skipMirror),
 * then falls back to GitHub Releases API.
 */
export async function fetchReleases({
  customManifestUrl = '',
  preferMirror = true,
  fetchImpl = null,
} = {}) {
  const doFetch = fetchImpl || globalThis.fetch?.bind(globalThis);
  const attempts = [];

  if (customManifestUrl && customManifestUrl.trim()) {
    attempts.push({ source: 'custom', url: customManifestUrl.trim() });
  } else {
    if (preferMirror && typeof globalThis.location !== 'undefined') {
      attempts.push({ source: 'mirror', url: new URL(DEFAULT_MIRROR_MANIFEST, globalThis.location.href).href });
    }
    attempts.push({ source: 'github', url: DEFAULT_GITHUB_API });
  }

  let lastErr = null;
  for (const a of attempts) {
    try {
      const resp = await doFetch(a.url, { headers: { Accept: 'application/json' } });
      if (!resp.ok) {
        throw new Error(`HTTP ${resp.status} from ${a.url}`);
      }
      const data = await resp.json();
      const list = Array.isArray(data) ? data : (Array.isArray(data?.releases) ? data.releases : []);
      const releases = list.map((r) => normalizeRelease(r, a.url)).filter((r) => r.assets.length > 0);
      if (releases.length > 0) {
        return { source: a.source, url: a.url, releases };
      }
      lastErr = new Error(`No releases with assets found at ${a.url}`);
    } catch (e) {
      lastErr = e;
    }
  }
  throw lastErr || new Error('Failed to load release list');
}

/**
 * Download an asset URL into a Uint8Array with live progress callbacks and
 * helpful CORS error guidance if GitHub CDN blocks cross-origin fetches.
 */
export async function downloadAssetBytes(asset, { corsPrefix = '', onProgress = null, fetchImpl = null } = {}) {
  const doFetch = fetchImpl || globalThis.fetch?.bind(globalThis);
  if (!asset || !asset.url) throw new Error('Asset has no download URL');

  const prefix = String(corsPrefix || '').trim();
  const url = prefix && /^https?:\/\//i.test(asset.url)
    ? `${prefix}${encodeURIComponent(asset.url)}`
    : asset.url;

  let resp;
  try {
    resp = await doFetch(url);
  } catch (e) {
    const isGh = /github\.com|githubusercontent\.com/i.test(asset.url);
    throw new Error(
      isGh
        ? `Browser blocked cross-origin download of ${asset.name} from GitHub Releases (CORS). ` +
          `Use the GitHub Pages mirrored site, set a CORS mirror URL, or download ${asset.name} manually and drag-and-drop it below.`
        : `Failed to download ${asset.name}: ${e?.message || e}`,
    );
  }

  if (!resp.ok) {
    throw new Error(`Download failed for ${asset.name}: HTTP ${resp.status}`);
  }

  const total = Number(resp.headers?.get('content-length') || asset.size || 0);
  if (!resp.body || typeof resp.body.getReader !== 'function') {
    const buf = new Uint8Array(await resp.arrayBuffer());
    if (onProgress) onProgress({ doneBytes: buf.length, totalBytes: buf.length, pct: 100 });
    return buf;
  }

  const reader = resp.body.getReader();
  const chunks = [];
  let loaded = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    loaded += value.length;
    if (onProgress) {
      onProgress({
        doneBytes: loaded,
        totalBytes: total || loaded,
        pct: total > 0 ? Math.min(100, (loaded / total) * 100) : 0,
      });
    }
  }

  const out = new Uint8Array(loaded);
  let off = 0;
  for (const c of chunks) { out.set(c, off); off += c.length; }
  return out;
}
