// Syntax highlighting for the editor: text in, escaped HTML with <span>s out.
//
// Lua's highlighter is the lua feature's (js/lua/highlight.js), registered
// when that feature loads; JSON's is here, as every board has config files.
//
// A single pass over the WHOLE text, not line by line. Lua's long strings
// and block comments ([[ ... ]], --[==[ ... ]==]) span lines, and a
// line-at-a-time highlighter has to carry "inside a long comment" state from
// line to line and invalidate it correctly on every edit; one pass over the
// text has no such state to get wrong. Files here are small (a Lua draft is
// capped at 32 KB by the firmware), so the whole pass costs a few ms and
// runs at most once a frame.
//
// DOM-free, so it is unit-tested directly (tests/unit/highlight.test.js).

export const esc = (s) => s.replace(/[&<>]/g, (c) => (c === '&' ? '&amp;' : c === '<' ? '&lt;' : '&gt;'));
export const span = (cls, s) => `<span class="tk-${cls}">${esc(s)}</span>`;

// Highlighters another feature brings (js/lua/highlight.js registers 'lua').
// A language with none registered shows as plain text until one arrives;
// onHighlighter tells the editor to repaint then.
const extra = new Map();
const added = new Set();
export function registerHighlighter(lang, fn) {
  extra.set(lang, fn);
  for (const cb of added) cb(lang);
}
export function onHighlighter(cb) { added.add(cb); return () => added.delete(cb); }

export function highlightJson(t) {
  let out = '';
  let i = 0;
  const n = t.length;
  while (i < n) {
    const c = t[i];
    if (c === '"') {
      let j = i + 1;
      while (j < n && t[j] !== '"' && t[j] !== '\n') j += t[j] === '\\' ? 2 : 1;
      if (t[j] === '"') j++;
      // a key is a string followed (after spaces) by a colon
      let k = j;
      while (k < n && (t[k] === ' ' || t[k] === '\t')) k++;
      out += span(t[k] === ':' ? 'key' : 'str', t.slice(i, j));
      i = j;
      continue;
    }
    const m = /^(-?\d+(\.\d+)?([eE][+-]?\d+)?|true|false|null)/.exec(t.slice(i, i + 40));
    if (m && (i === 0 || !/[A-Za-z0-9_]/.test(t[i - 1]))) {
      out += span(/\d/.test(m[0][m[0].length - 1]) ? 'num' : 'lit', m[0]);
      i += m[0].length;
      continue;
    }
    let j = i + 1;
    while (j < n && !/["0-9tfn-]/.test(t[j])) j++;
    out += esc(t.slice(i, j));
    i = j;
  }
  return out;
}

export function languageOf(path) {
  path = String(path).replace(/\.gz$/i, '');      // a compressed file is its contents' language
  if (/\.lua$/i.test(path)) return 'lua';
  if (/\.json$/i.test(path)) return 'json';
  return 'text';
}

export function highlight(text, lang) {
  if (lang === 'json') return highlightJson(text);
  const fn = extra.get(lang);
  if (fn) return fn(text);
  return esc(text);
}
