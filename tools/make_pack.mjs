#!/usr/bin/env node
// Builds the packed web app for one device: a few files instead of ~120.
//
//   index.html       the page; an inline loader replaces the stylesheet links
//                    and the module script, and carries the manifest below
//   pack.json        core: the shell, connection, Settings frame, Console
//   p/<feature>.json one per feature this device has (web/features.json),
//                    fetched after the page is up, one at a time
//
// Why: the gateway's HTTP server answers one request per connection
// (Connection: close) on a few connection slots. Unbundled, the page asks for
// ~110 modules one import level at a time, so a slow or distant link pays a
// round trip per level and the board sees a burst of connections. Each file
// on LittleFS also costs at least one 4 KB block.
//
// Modules are not bundled together. Each keeps its own scope and identity;
// only import specifiers are rewritten, from './x.js' to '@btgw/js/x.js':
//  - core modules become blob: URLs named by an import map, under both
//    '@btgw/js/x.js' and './js/x.js' -- so a file outside the pack (a PEX
//    pane, an extension) that imports '../../controls/kit.js' gets the SAME
//    instance. '@btgw/' -> './' sends anything unpacked to HTTP.
//  - a feature's modules arrive after the import map is fixed, so the loader
//    links them itself: each one's '@btgw/...' specifiers for other feature
//    modules are replaced by those modules' blob: URLs, in dependency order
//    (written here; a cycle between feature modules is an error).
//  - a dynamic import of a feature module becomes __btgwImport('js/x.js'),
//    which fetches that feature's pack first.
//  - import.meta.url becomes the file's page-relative http URL.
// Every pack is kept in IndexedDB under its hash: a reload with nothing
// changed is one request (index.html); a changed feature refetches only its
// own pack.
//
// Which features: --profile <name> (web/profiles/<name>.json), --features
// a,b,c, or --kconfig <.config|sdkconfig> (features whose kconfig symbols
// are set, plus those without any). A feature brings what it requires.
//
// --layout files writes the same selection as separate files instead: the
// tree as it is in web/ (index.html, css/, the features' js/ files) plus a
// features.json listing only the features shipped. Many small files cost
// requests and LittleFS blocks, but one change is one small upload -- the
// layout for a PC, or a board serving from an SD card. Either layout is
// read by the same page code (js/features.js).
//
// Usage: node tools/make_pack.mjs [--profile full | --features files,pex | --kconfig F] [--out web-dist]

import { createRequire } from 'node:module';
import { createHash } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { gzipSync, constants as zc } from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const WEB = path.join(REPO, 'web');
const require = createRequire(path.join(WEB, 'package.json'));
const esbuild = require('esbuild');

const SCOPE = '@btgw/';
const DYN = '__btgwdyn:';
const CSS = ['css/shell.css', 'css/app.css'];   // page stylesheets, in order
const ENTRY = 'js/app.js';
const BLOCK = 4096;                              // LittleFS block
const SHELL_API = 1;

// Unified BTGW version matching cmake/btgw_version.cmake: 2.0.<git_count * 10>.
function autoVersion(repoDir = REPO) {
  try {
    const out = execFileSync('git', ['rev-list', '--count', 'HEAD'], {
      cwd: repoDir,
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
    }).trim();
    if (/^\d+$/.test(out)) {
      const patch = Number(out) * 10;
      if (Number.isFinite(patch) && patch >= 0 && patch <= 65535) {
        return `2.0.${patch}`;
      }
    }
  } catch { /* fallback when built outside git */ }
  return '2.0.0';
}

function args() {
  const a = {
    profile: null,
    features: null,
    kconfig: null,
    out: path.join(REPO, 'web-dist'),
    quiet: false,
    layout: 'pack',
    version: null,
    updateIndex: false,
    packsIndex: null,
    hostedUrl: null,
  };
  const v = process.argv.slice(2);
  for (let i = 0; i < v.length; i++) {
    if (v[i] === '--profile') a.profile = v[++i];
    else if (v[i] === '--features') a.features = v[++i].split(',').map((s) => s.trim()).filter(Boolean);
    else if (v[i] === '--kconfig') a.kconfig = path.resolve(v[++i]);
    else if (v[i] === '--out') a.out = path.resolve(v[++i]);
    else if (v[i] === '--quiet') a.quiet = true;
    else if (v[i] === '--layout') a.layout = v[++i];
    else if (v[i] === '--version') a.version = v[++i];
    else if (v[i] === '--update-index') a.updateIndex = true;
    else if (v[i] === '--packs-index') a.packsIndex = path.resolve(v[++i]);
    else if (v[i] === '--hosted-url') a.hostedUrl = v[++i];
    else if (v[i] === '-h' || v[i] === '--help') {
      console.log('usage: make_pack.mjs [--profile <name>|<file.json>|lite | --features a,b | --kconfig <file>] [--layout pack|files] [--version <ver>] [--update-index] [--packs-index <index.json>] [--hosted-url <url>] [--out <dir>]');
      process.exit(0);
    } else throw new Error(`unknown argument ${v[i]}`);
  }
  if (!a.profile && !a.features && !a.kconfig) a.profile = 'full';
  if (a.layout !== 'pack' && a.layout !== 'files') throw new Error(`--layout is pack or files, not ${a.layout}`);
  return a;
}

function globRe(g) {
  let s = '';
  for (let i = 0; i < g.length; i++) {
    const c = g[i];
    if (c === '*' && g[i + 1] === '*') { s += '.*'; i++; if (g[i + 1] === '/') i++; }
    else if (c === '*') s += '[^/]*';
    else s += c.replace(/[.+^${}()|[\]\\?]/g, '\\$&');
  }
  return new RegExp(`^${s}$`);
}

const BOARD_LOCAL_DIRS = new Set(['js/libs', 'js/pexui', 'js/ext']);

function walk(dir, out = []) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, e.name);
    const rel = path.relative(WEB, p).split(path.sep).join('/');
    if (e.isDirectory()) {
      if (BOARD_LOCAL_DIRS.has(rel)) continue;
      walk(p, out);
    } else {
      out.push(rel);
    }
  }
  return out;
}

// Every file under js/ to exactly one feature.
function owners(table) {
  const own = new Map();
  const bad = [];
  for (const f of walk(path.join(WEB, 'js')).sort()) {
    const hits = Object.entries(table).filter(([, d]) =>
      (d.files || []).some((g) => globRe(g).test(f)) && !(d.except || []).some((g) => globRe(g).test(f))).map(([k]) => k);
    if (hits.length !== 1) bad.push(`${f}: ${hits.length ? `in ${hits.join(' and ')}` : 'in no feature'}`);
    else own.set(f, hits[0]);
  }
  if (bad.length) throw new Error(`web/features.json:\n  ${bad.join('\n  ')}`);
  return own;
}

function closure(table, ids) {
  const out = new Set(['core']);
  const add = (id) => {
    if (out.has(id)) return;
    if (!table[id]) throw new Error(`no feature "${id}" in web/features.json`);
    out.add(id);
    for (const r of table[id].requires || []) add(r);
  };
  for (const id of ids) add(id);
  return out;
}

function kconfigFeatures(table, file) {
  const text = fs.readFileSync(file, 'utf8');
  const on = new Set([...text.matchAll(/^(CONFIG_[A-Z0-9_]+)=(y|1)$/gm)].map((m) => m[1]));
  const want = Object.entries(table).filter(([id, d]) => id !== 'core' && !d.hostOnly && (!d.kconfig || d.kconfig.some((k) => on.has(k)))).map(([id]) => id);
  // A feature whose requirements were dropped goes too.
  const keep = new Set(want);
  let changed = true;
  while (changed) {
    changed = false;
    for (const id of [...keep]) {
      if ((table[id].requires || []).some((r) => r !== 'core' && !keep.has(r))) { keep.delete(id); changed = true; }
    }
  }
  return [...keep];
}

function chooseFeatures(a, table) {
  if (a.features) return { name: a.features.join('+'), ids: a.features };
  if (a.kconfig) return { name: path.basename(a.kconfig), ids: kconfigFeatures(table, a.kconfig) };
  // full: every feature a board can use. hostOnly ones (the BTGW host's own
  // sections) come only with the host profile.
  if (a.profile === 'full') return { name: 'full', ids: Object.keys(table).filter((id) => id !== 'core' && !table[id].hostOnly) };
  const file = a.profile.endsWith('.json') ? path.resolve(a.profile) : path.join(WEB, 'profiles', `${a.profile}.json`);
  const p = JSON.parse(fs.readFileSync(file, 'utf8'));
  if (p.kconfig) return { name: a.profile, ids: kconfigFeatures(table, path.resolve(path.dirname(file), p.kconfig)) };
  return { name: a.profile, ids: p.features || [] };
}

// One module: specifiers rewritten, and what it imports.
async function rewrite(rel, own, shipped, problems) {
  const me = own.get(rel);
  const deps = new Set();
  const res = await esbuild.build({
    entryPoints: [path.join(WEB, rel)],
    bundle: true,
    write: false,
    format: 'esm',
    target: 'es2022',
    charset: 'utf8',
    legalComments: 'inline',
    logLevel: 'silent',
    plugins: [{
      name: 'btgw-pack',
      setup(b) {
        b.onLoad({ filter: /\.js$/ }, (x) => {
          const src = fs.readFileSync(x.path, 'utf8')
            .replace(/\bimport\.meta\.url\b/g, `new URL(${JSON.stringify(rel)}, document.baseURI).href`);
          return { contents: src, loader: 'js' };
        });
        b.onResolve({ filter: /.*/ }, (x) => {
          if (x.kind === 'entry-point') return null;
          if (!/^\.{1,2}\//.test(x.path)) return { path: x.path, external: true };
          const target = path.relative(WEB, path.resolve(x.resolveDir, x.path)).split(path.sep).join('/');
          const owner = own.get(target);
          if (!owner) { problems.push(`${rel}: imports ${x.path}, which is not in web/js`); return { path: x.path, external: true }; }
          if (x.kind === 'dynamic-import') {
            return owner === 'core' ? { path: SCOPE + target, external: true } : { path: DYN + target, external: true };
          }
          const reach = owner === 'core' || owner === me || requiresOf(me).has(owner);
          if (!reach) problems.push(`${rel} (${me}) imports ${target} (${owner}), which ${me} does not require`);
          else if (!shipped.has(owner)) problems.push(`${rel} imports ${target}, whose feature ${owner} is not in this build`);
          if (owner !== 'core') deps.add(target);
          return { path: SCOPE + target, external: true };
        });
      },
    }],
  });
  const text = res.outputFiles[0].text
    .replace(/\bimport\((["'])__btgwdyn:([^"']+)\1\)/g, (_, q, p) => `__btgwImport(${JSON.stringify(p)})`);
  if (text.includes(DYN)) problems.push(`${rel}: a dynamic import the packer could not rewrite`);
  return { text, deps: [...deps] };
}

let TABLE = {};
function requiresOf(id) {
  const out = new Set();
  const add = (x) => { for (const r of TABLE[x]?.requires || []) if (!out.has(r)) { out.add(r); add(r); } };
  add(id);
  return out;
}

// Dependency order inside one pack; a cycle is an error.
function topo(paths, depsOf, problems, id) {
  const inPack = new Set(paths);
  const out = [];
  const state = new Map();
  const visit = (p, stack) => {
    if (state.get(p) === 2) return;
    if (state.get(p) === 1) { problems.push(`${id}: import cycle ${[...stack, p].join(' -> ')}`); return; }
    state.set(p, 1);
    for (const d of depsOf.get(p) || []) if (inPack.has(d)) visit(d, [...stack, p]);
    state.set(p, 2);
    out.push(p);
  };
  for (const p of paths) visit(p, []);
  return out;
}

const hash = (s) => createHash('sha256').update(s).digest('hex').slice(0, 16);
const gz = (buf) => gzipSync(buf, { level: zc.Z_BEST_COMPRESSION });

function page(manifest) {
  let loader = fs.readFileSync(path.join(WEB, 'dev', 'pack-loader.js'), 'utf8');
  if (!loader.includes('shellApi:')) {
    loader = loader.replace(
      'appVersion: pack.appVersion || M.appVersion || null,',
      'appVersion: pack.appVersion || M.appVersion || null,\n      shellApi: pack.shellApi || M.shellApi || 1,',
    );
  }
  let html = fs.readFileSync(path.join(WEB, 'index.html'), 'utf8');
  const before = html;
  html = html.replace(/[ \t]*<link rel="stylesheet" href="css\/[^"]+">\n/g, '');
  const json = JSON.stringify(manifest).replace(/</g, '\\u003c');
  html = html.replace(/<script type="module" src="js\/app\.js"><\/script>/,
    `<script id="btgw-manifest" type="application/json">${json}</script>\n<script>\n${loader}</script>`);
  html = html.replace('</head>', '<style id="btgw-pack-hide">body{visibility:hidden}</style>\n</head>');
  if (html === before || !html.includes('btgw-manifest')) throw new Error('index.html: did not find the tags to replace');
  return html;
}

function writeLite(a) {
  const defUrl = a.hostedUrl ? String(a.hostedUrl).trim() : '';
  const defJson = JSON.stringify(defUrl).replace(/</g, '\\u003c');
  const html = `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>BTGW Lite</title>
<style>
:root{color-scheme:dark;font:15px/1.45 system-ui,sans-serif}
body{margin:0;min-height:100vh;display:grid;place-items:center;background:#11161c;color:#e6edf3;padding:16px}
main{width:min(420px,100%);background:#19212b;border:1px solid #2b3847;border-radius:10px;padding:20px;box-sizing:border-box}
h1{margin:0 0 6px;font-size:18px}
p{margin:0 0 14px;color:#9fb0c3;font-size:13px}
code{background:#0f141a;padding:2px 6px;border-radius:4px;color:#7ee787}
label{display:block;font-size:12px;color:#9fb0c3;margin-bottom:6px}
input{width:100%;box-sizing:border-box;padding:9px 10px;border-radius:6px;border:1px solid #324254;background:#0f141a;color:#e6edf3;font:inherit;margin-bottom:12px}
.row{display:flex;gap:8px;align-items:center}
button,a.btn{flex:1;text-align:center;text-decoration:none;padding:10px 14px;border-radius:6px;border:0;background:#2f81f7;color:#fff;font:600 14px/1 system-ui,sans-serif;cursor:pointer}
a.btn[aria-disabled="true"]{opacity:.45;pointer-events:none}
#dest{margin-top:10px;font-size:12px;color:#7d8fa3;word-break:break-all}
</style>
</head>
<body>
<main>
<h1>Bluetooth Gateway</h1>
<p>Board host: <code id="bh"></code></p>
<form id="f">
<label for="u">Hosted UI URL</label>
<input id="u" type="url" placeholder="https://host:8443/" autocomplete="url" spellcheck="false">
<div class="row"><button type="submit">Open Hosted UI</button><a id="go" class="btn" href="#">Link</a></div>
</form>
<div id="dest"></div>
</main>
<script>
(function(){
var DEF=${defJson},K='btgw.hostedUrl',h=location.host||location.hostname;
document.getElementById('bh').textContent=h;
var u=document.getElementById('u'),go=document.getElementById('go'),d=document.getElementById('dest');
var saved='';try{saved=localStorage.getItem(K)||'';}catch(e){}
u.value=DEF||saved;
function target(v){v=v.trim();if(!v)return '';return v+(v.indexOf('?')>=0?'&':'?')+'host='+encodeURIComponent(h);}
function sync(){var t=target(u.value);go.href=t||'#';go.setAttribute('aria-disabled',t?'false':'true');d.textContent=t||'Enter your hosted BTGW URL above.';}
u.addEventListener('input',function(){try{localStorage.setItem(K,u.value.trim());}catch(e){}sync();});
document.getElementById('f').addEventListener('submit',function(e){e.preventDefault();var t=target(u.value);if(!t){u.focus();return;}try{localStorage.setItem(K,u.value.trim());}catch(err){}location.href=t;});
sync();
})();
</script>
</body>
</html>
`;
  for (const d of ['js', 'css', 'p']) if (fs.existsSync(path.join(a.out, d))) fs.rmSync(path.join(a.out, d), { recursive: true });
  for (const x of ['pack.json', 'pack.json.gz', 'features.json', 'features.json.gz', 'pack.manifest.json']) {
    fs.rmSync(path.join(a.out, x), { force: true });
  }
  fs.mkdirSync(a.out, { recursive: true });
  const raw = Buffer.from(html, 'utf8');
  const z = gz(raw);
  fs.writeFileSync(path.join(a.out, 'index.html'), raw);
  fs.writeFileSync(path.join(a.out, 'index.html.gz'), z);
  if (!a.quiet) {
    const kb = (n) => `${(n / 1024).toFixed(2)} KB`;
    console.log(`profile lite: standalone hosted redirect${defUrl ? ` (${defUrl})` : ''}`);
    console.log(`  ${'index.html.gz'.padEnd(24)} ${kb(raw.length).padStart(10)} raw ${kb(z.length).padStart(10)} gz`);
  }
}

function copyHostExtras(outDir) {
  // Ship shared browser libraries (js/libs/*.js + .js.gz) and standalone web apps
  // (apps/*) alongside host-profile packs so PC host servers serve tsgraph.js and
  // apps/graph-viewer/ locally even when connected to a board over BLE NUS or UART.
  const libsSrc = path.join(WEB, 'js', 'libs');
  const copied = [];
  if (fs.existsSync(libsSrc)) {
    const libsDst = path.join(outDir, 'js', 'libs');
    for (const ent of fs.readdirSync(libsSrc, { withFileTypes: true })) {
      if (!ent.isFile()) continue;
      if (!/\.(m?js|js\.gz|mjs\.gz)$/i.test(ent.name)) continue;
      fs.mkdirSync(libsDst, { recursive: true });
      const srcPath = path.join(libsSrc, ent.name);
      const dstPath = path.join(libsDst, ent.name);
      fs.copyFileSync(srcPath, dstPath);
      copied.push(`js/libs/${ent.name}`);
    }
  }
  const appsSrc = path.join(WEB, 'apps');
  if (fs.existsSync(appsSrc)) {
    const appsDst = path.join(outDir, 'apps');
    if (fs.existsSync(appsDst)) fs.rmSync(appsDst, { recursive: true });
    const copyTree = (src, dst, relPrefix) => {
      for (const ent of fs.readdirSync(src, { withFileTypes: true })) {
        const sp = path.join(src, ent.name);
        const dp = path.join(dst, ent.name);
        const rp = `${relPrefix}/${ent.name}`;
        if (ent.isDirectory()) {
          copyTree(sp, dp, rp);
        } else if (ent.isFile()) {
          fs.mkdirSync(dst, { recursive: true });
          fs.copyFileSync(sp, dp);
          copied.push(rp);
          if (/\.(html?|m?js|css|json|svg)$/i.test(ent.name) && !ent.name.endsWith('.gz')) {
            const rawBuf = fs.readFileSync(sp);
            fs.writeFileSync(`${dp}.gz`, gz(rawBuf));
            copied.push(`${rp}.gz`);
          }
        }
      }
    };
    copyTree(appsSrc, appsDst, 'apps');
  }
  return copied;
}

function updatePacksIndex(indexPath, outDir, ver, coreV, features) {
  let idx = { latest: ver, versions: {} };
  if (fs.existsSync(indexPath)) {
    try {
      const prev = JSON.parse(fs.readFileSync(indexPath, 'utf8'));
      if (prev && typeof prev === 'object' && prev.versions && typeof prev.versions === 'object') {
        idx.versions = prev.versions;
      }
    } catch { /* rewrite invalid index */ }
  }
  const rel = path.relative(path.dirname(indexPath), outDir).split(path.sep).join('/');
  const relPath = (rel && !rel.startsWith('..')) ? rel : ver;
  idx.latest = ver;
  idx.versions[ver] = {
    path: relPath,
    core: 'pack.json',
    v: coreV,
    features,
  };
  fs.mkdirSync(path.dirname(indexPath), { recursive: true });
  fs.writeFileSync(indexPath, JSON.stringify(idx, null, 2) + '\n');
}

async function main() {
  const a = args();
  if (a.profile === 'lite') return writeLite(a);
  TABLE = JSON.parse(fs.readFileSync(path.join(WEB, 'features.json'), 'utf8')).features;
  const own = owners(TABLE);
  const pick = chooseFeatures(a, TABLE);
  const shipped = closure(TABLE, pick.ids);
  const problems = [];

  const files = [...own.keys()].filter((f) => shipped.has(own.get(f)));
  if (!files.includes(ENTRY)) throw new Error(`${ENTRY} is not in core`);
  const src = new Map();
  const depsOf = new Map();
  for (const f of files) {
    if (f.endsWith('.js')) {
      const r = await rewrite(f, own, shipped, problems);
      src.set(f, r.text);
      depsOf.set(f, r.deps);
    } else {
      src.set(f, fs.readFileSync(path.join(WEB, f), 'utf8'));
    }
  }

  if (problems.length) {
    console.error(problems.join('\n'));
    process.exit(1);
  }
  const explicitVersion = !!a.version;
  const appVersion = a.version || autoVersion(REPO);

  if (a.layout === 'files') return writeFiles(a, pick, shipped, files, appVersion);

  const packs = [];   // { id, name, text }
  const coreFiles = {};
  for (const c of CSS) coreFiles[c] = fs.readFileSync(path.join(WEB, c), 'utf8');
  for (const f of files) if (own.get(f) === 'core') coreFiles[f] = src.get(f);
  const coreV = hash(JSON.stringify(coreFiles));
  const coreObj = { v: coreV, entry: ENTRY, css: CSS, files: coreFiles, appVersion, shellApi: SHELL_API };
  packs.push({ id: 'core', name: 'pack.json', v: coreV, text: JSON.stringify(coreObj) });

  const table = {};
  const fileOwner = {};
  for (const id of Object.keys(TABLE)) {
    const d = TABLE[id];
    const entry = { title: d.title, needs: d.needs, requires: d.requires, install: d.install, windows: d.windows, sections: d.sections };
    if (id === 'core' || !shipped.has(id)) { table[id] = entry; continue; }
    const mine = files.filter((f) => own.get(f) === id);
    const order = topo(mine, depsOf, problems, id);
    const mods = order.map((f) => [f, src.get(f), depsOf.get(f) || []]);
    const v = hash(JSON.stringify(mods));
    const text = JSON.stringify({ v, id, modules: mods });
    const name = `p/${id}.json`;
    packs.push({ id, name, v, text });
    for (const f of mine) fileOwner[f] = id;
    table[id] = { ...entry, pack: name, v, bytes: Buffer.byteLength(text) };
  }
  if (problems.length) {
    console.error(problems.join('\n'));
    process.exit(1);
  }

  const manifest = {
    core: { pack: 'pack.json', v: coreV, bytes: Buffer.byteLength(packs[0].text) },
    shipped: [...shipped].filter((id) => id !== 'core'),
    table,
    owner: fileOwner,
    appVersion,
    shellApi: SHELL_API,
  };
  const html = page(manifest);

  for (const d of ['js', 'css', 'p']) if (fs.existsSync(path.join(a.out, d))) fs.rmSync(path.join(a.out, d), { recursive: true });
  for (const x of ['features.json', 'features.json.gz']) fs.rmSync(path.join(a.out, x), { force: true });
  fs.mkdirSync(path.join(a.out, 'p'), { recursive: true });
  const rows = [];
  for (const [name, text] of [['index.html', html], ...packs.map((p) => [p.name, p.text])]) {
    const raw = Buffer.from(text, 'utf8');
    const z = gz(raw);
    fs.writeFileSync(path.join(a.out, name), raw);
    fs.writeFileSync(path.join(a.out, name + '.gz'), z);
    rows.push([name, raw.length, z.length]);
  }
  const extraFiles = shipped.has('host-assets') ? copyHostExtras(a.out) : [];
  const listing = rows.map(([n, , z]) => ({ path: `${n}.gz`, bytes: z }));
  const packMeta = {
    profile: pick.name,
    appVersion,
    shellApi: SHELL_API,
    features: manifest.shipped,
    files: listing,
    ...(extraFiles.length ? { hostAssets: extraFiles } : {}),
  };
  fs.writeFileSync(path.join(a.out, 'pack.manifest.json'), JSON.stringify(packMeta, null, 1) + '\n');

  let indexPath = a.packsIndex;
  if (!indexPath && (explicitVersion || a.updateIndex)) {
    const parentIndex = path.join(path.dirname(a.out), 'index.json');
    if (a.updateIndex) {
      indexPath = parentIndex;
    } else if (fs.existsSync(parentIndex)) {
      try {
        const prev = JSON.parse(fs.readFileSync(parentIndex, 'utf8'));
        if (prev && typeof prev === 'object' && prev.versions && typeof prev.versions === 'object') {
          indexPath = parentIndex;
        }
      } catch { /* ignore unrelated index.json */ }
    }
  }
  if (indexPath) {
    const ver = appVersion || path.basename(a.out);
    updatePacksIndex(indexPath, a.out, ver, coreV, manifest.shipped);
  }
  if (a.quiet) return;
  const kb = (n) => `${(n / 1024).toFixed(1)} KB`;
  const total = rows.reduce((s, r) => s + r[2], 0);
  const blocks = rows.reduce((s, r) => s + Math.ceil(r[2] / BLOCK), 0);
  console.log(`profile ${pick.name}: ${manifest.shipped.join(', ') || '(core only)'}`);
  for (const [n, r, z] of rows) console.log(`  ${(n + '.gz').padEnd(24)} ${kb(r).padStart(10)} raw ${kb(z).padStart(10)} gz`);
  console.log(`  ship ${rows.length} files, ${kb(total)} gz, about ${blocks} LittleFS blocks of 4 KB (plus directory metadata)`);
}

// The selection as separate files, each with its .gz beside it.
function writeFiles(a, pick, shipped, files, appVersion = autoVersion(REPO)) {
  const table = {};
  for (const id of shipped) table[id] = TABLE[id];
  const out = [
    ['index.html', fs.readFileSync(path.join(WEB, 'index.html'))],
    ['features.json', Buffer.from(JSON.stringify({ features: table }, null, 1) + '\n')],
    ...CSS.map((c) => [c, fs.readFileSync(path.join(WEB, c))]),
    ...files.map((f) => [f, fs.readFileSync(path.join(WEB, f))]),
  ];
  for (const d of ['js', 'css', 'p']) if (fs.existsSync(path.join(a.out, d))) fs.rmSync(path.join(a.out, d), { recursive: true });
  for (const f of ['index.html', 'pack.json', 'features.json']) for (const x of [f, f + '.gz']) fs.rmSync(path.join(a.out, x), { force: true });
  let total = 0;
  let blocks = 0;
  for (const [rel, raw] of out) {
    const dst = path.join(a.out, rel);
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    const z = gz(raw);
    fs.writeFileSync(dst, raw);
    fs.writeFileSync(dst + '.gz', z);
    total += z.length;
    blocks += Math.ceil(z.length / BLOCK);
  }
  const extraFiles = shipped.has('host-assets') ? copyHostExtras(a.out) : [];
  fs.writeFileSync(path.join(a.out, 'pack.manifest.json'), JSON.stringify({
    profile: pick.name,
    layout: 'files',
    appVersion,
    shellApi: SHELL_API,
    features: [...shipped].filter((id) => id !== 'core'),
    files: out.map(([r]) => r + '.gz'),
    ...(extraFiles.length ? { hostAssets: extraFiles } : {}),
  }, null, 1) + '\n');
  if (!a.quiet) {
    console.log(`profile ${pick.name} (files): ${[...shipped].filter((id) => id !== 'core').join(', ') || '(core only)'}`);
    console.log(`  ship ${out.length} files, ${(total / 1024).toFixed(1)} KB gz, about ${blocks} LittleFS blocks of 4 KB`);
  }
}

export { kconfigFeatures, chooseFeatures, closure, autoVersion, SHELL_API };

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((e) => { console.error(e.message || e); process.exit(1); });
}
