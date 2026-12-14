// The packed copy of a file, when the page was loaded from pack.json
// (tools/make_pack.mjs, web/dev/pack-loader.js): a blob: URL. Otherwise, and
// for a file the pack does not have, the URL as given.
export function packedUrl(url) {
  const pack = globalThis.btgwPack;
  if (!pack || typeof document === 'undefined') return url;
  const base = new URL('./', document.baseURI).href;
  const abs = new URL(url, document.baseURI).href;
  if (!abs.startsWith(base)) return url;
  return pack.urls[abs.slice(base.length).split(/[?#]/)[0]] || url;
}
