#!/usr/bin/env node
/**
 * Builds the complete static site for BTGW Web Installer + Hosted PC Web App:
 *   <out>/          -> web_installer/ (Bootloader flasher, streaming TAR, live config)
 *   <out>/app/      -> Hosted PC BTGW Web App (`tools/make_pack.mjs --profile host`)
 *   <out>/releases/ -> Optional mirrored GitHub release binaries & releases.json
 *                      (when `--mirror-releases` is passed; eliminates GitHub CORS blocks!)
 *
 * Usage:
 *   node web_installer/build_site.mjs [--out _site] [--mirror-releases] [--repo owner/name] [--limit 2]
 */
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');
const INSTALLER_DIR = __dirname;

function parseArgs(argv) {
  const opts = {
    out: path.join(REPO_ROOT, '_site'),
    mirrorReleases: false,
    repo: 'Samuelrmlink/bluetooth_rp2_webapp',
    limit: 2,
    skipApp: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--out' && argv[i + 1]) opts.out = path.resolve(argv[++i]);
    else if (a === '--mirror-releases') opts.mirrorReleases = true;
    else if (a === '--repo' && argv[i + 1]) opts.repo = argv[++i];
    else if (a === '--limit' && argv[i + 1]) opts.limit = Math.max(1, Number(argv[++i]) || 2);
    else if (a === '--skip-app') opts.skipApp = true;
    else if (a === '-h' || a === '--help') {
      console.log('Usage: node web_installer/build_site.mjs [--out _site] [--mirror-releases] [--repo owner/name] [--limit 2]');
      process.exit(0);
    }
  }
  return opts;
}

function copyDir(src, dst, skipNames = new Set()) {
  fs.mkdirSync(dst, { recursive: true });
  for (const ent of fs.readdirSync(src, { withFileTypes: true })) {
    if (skipNames.has(ent.name)) continue;
    const s = path.join(src, ent.name);
    const d = path.join(dst, ent.name);
    if (ent.isDirectory()) copyDir(s, d, skipNames);
    else if (ent.isFile()) fs.copyFileSync(s, d);
  }
}

function ensureHostedMeta(indexHtmlPath) {
  let html = fs.readFileSync(indexHtmlPath, 'utf8');
  let inject = '';
  if (!/name=["']btgw-hosted["']/i.test(html)) {
    inject += '\n  <meta name="btgw-hosted" content="1">';
  }
  if (!html.includes("location.pathname.endsWith('/')")) {
    inject += "\n  <script>if (!location.pathname.endsWith('/') && !location.pathname.endsWith('.html')) { location.replace(location.pathname + '/' + location.search + location.hash); }</script>";
  }
  if (inject) {
    html = html.replace(/<head([^>]*)>/i, `<head$1>${inject}`);
    fs.writeFileSync(indexHtmlPath, html, 'utf8');
  }
}

async function mirrorReleases(outDir, repo, limit) {
  const relDir = path.join(outDir, 'releases');
  fs.mkdirSync(relDir, { recursive: true });
  const headers = {
    Accept: 'application/vnd.github+json',
    'User-Agent': 'btgw-web-installer-builder',
  };
  if (process.env.GITHUB_TOKEN) {
    headers.Authorization = `Bearer ${process.env.GITHUB_TOKEN}`;
  }
  const apiUrl = `https://api.github.com/repos/${repo}/releases?per_page=${limit}`;
  console.log(`Fetching releases from ${apiUrl}...`);
  const resp = await fetch(apiUrl, { headers });
  if (!resp.ok) {
    throw new Error(`GitHub API returned HTTP ${resp.status}`);
  }
  const rawReleases = await resp.json();
  const manifest = [];

  for (const rel of rawReleases) {
    if (rel.draft) continue;
    const tag = String(rel.tag_name || 'unknown');
    const safeTag = tag.replace(/[^A-Za-z0-9._-]/g, '_');
    const tagDir = path.join(relDir, safeTag);
    fs.mkdirSync(tagDir, { recursive: true });

    const assetsOut = [];
    for (const a of rel.assets || []) {
      const name = String(a.name || '');
      if (!/(\.ota\.tar|\.ota\.mcuboot\.bin|-factory\.uf2|-factory\.bin|\.(uf2|bin|tar\.gz|tar))$/i.test(name)) {
        continue;
      }
      const dstFile = path.join(tagDir, name);
      console.log(`  mirroring ${tag}/${name} (${((a.size || 0) / 1024).toFixed(1)} KB)...`);
      const dl = await fetch(a.browser_download_url, { headers });
      if (!dl.ok) {
        console.warn(`  warning: failed to download ${name} (HTTP ${dl.status}), keeping upstream URL`);
        assetsOut.push({ name, size: a.size, url: a.browser_download_url });
        continue;
      }
      const buf = Buffer.from(await dl.arrayBuffer());
      fs.writeFileSync(dstFile, buf);
      assetsOut.push({
        name,
        size: buf.length,
        url: `./${safeTag}/${encodeURIComponent(name)}`,
      });
    }

    if (assetsOut.length > 0) {
      manifest.push({
        tag_name: tag,
        name: rel.name || tag,
        published_at: rel.published_at || '',
        prerelease: !!rel.prerelease,
        html_url: rel.html_url || '',
        assets: assetsOut,
      });
    }
  }

  fs.writeFileSync(path.join(relDir, 'releases.json'), JSON.stringify(manifest, null, 2) + '\n');
  console.log(`Wrote ${manifest.length} mirrored release(s) to ${path.join(relDir, 'releases.json')}`);
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  if (fs.existsSync(opts.out)) {
    fs.rmSync(opts.out, { recursive: true, force: true });
  }
  fs.mkdirSync(opts.out, { recursive: true });

  // 1. Copy Web Installer static assets (including wasm/ if built) to <out>/
  copyDir(INSTALLER_DIR, opts.out, new Set(['tests', 'build_site.mjs', 'node_modules', 'package.json']));
  const wasmSrc = path.join(INSTALLER_DIR, 'wasm');
  if (fs.existsSync(wasmSrc)) {
    copyDir(wasmSrc, path.join(opts.out, 'wasm'));
    console.log(`Copied LittleFS WASM assets -> ${path.join(opts.out, 'wasm')}`);
  }
  // GitHub Pages .nojekyll ensures underscored/dotted paths work without Jekyll interference
  fs.writeFileSync(path.join(opts.out, '.nojekyll'), '');
  console.log(`Copied web_installer/ -> ${opts.out}`);

  // 2. Build Hosted PC BTGW Web App into <out>/app/
  if (!opts.skipApp) {
    const appOut = path.join(opts.out, 'app');
    const makePack = path.join(REPO_ROOT, 'tools', 'make_pack.mjs');
    console.log(`Building Hosted PC Web App -> ${appOut}...`);
    execFileSync(process.execPath, [makePack, '--profile', 'host', '--out', appOut], {
      cwd: REPO_ROOT,
      stdio: 'inherit',
    });
    ensureHostedMeta(path.join(appOut, 'index.html'));
    console.log(`Injected hosted-mode meta into ${path.join(appOut, 'index.html')}`);
  }

  // 3. Optional release mirror into <out>/releases/
  if (opts.mirrorReleases) {
    await mirrorReleases(opts.out, opts.repo, opts.limit);
  }

  console.log(`\nSite build complete: ${opts.out}`);
}

main().catch((e) => {
  console.error(e?.message || e);
  process.exit(1);
});
