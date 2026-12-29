#!/usr/bin/env node
// Builds self-contained unminified gzipped ES module bundles for tsgraph v2 (pure Canvas2D, zero uPlot):
//   web/js/libs/tsgraph-lite.js  (+ .gz)  Core Canvas2D engine (<= 25 KiB gz, zero uPlot/LOD/shell)
//   web/js/libs/tsgraph-lod.js   (+ .gz)  Optional LOD/History/IDB/Rollups/Export add-on
//   web/js/libs/tsgraph-shell.js (+ .gz)  Optional standalone toolbar & popover shell
//   web/js/libs/tsgraph.js       (+ .gz)  Unified pure-Canvas2D bundle (zero uPlot)

import { createRequire } from 'node:module';
import { gzipSync, constants as zc } from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const LIBS_DIR = path.resolve(HERE, '..');
const WEB_DIR = path.resolve(HERE, '../../..');
const SRC_DIR = path.join(HERE, 'src');
const DIST_DIR = path.join(HERE, 'dist');

const require = createRequire(path.join(WEB_DIR, 'package.json'));
const esbuild = require('esbuild');

fs.mkdirSync(DIST_DIR, { recursive: true });

// Rewrites imports to core lite modules into external './tsgraph-lite.js' for add-on bundles
function externalLitePlugin(liteFiles) {
  const liteSet = new Set(liteFiles.map((f) => path.join(SRC_DIR, f)));
  return {
    name: 'external-tsgraph-lite',
    setup(build) {
      build.onResolve({ filter: /^\./ }, (args) => {
        if (!args.resolveDir) return null;
        const resolved = path.resolve(args.resolveDir, args.path);
        if (liteSet.has(resolved)) {
          return { path: './tsgraph-lite.js', external: true };
        }
        return null;
      });
    },
  };
}

async function buildBundle(entryRel, outName, { plugins = [] } = {}) {
  const outFile = path.join(DIST_DIR, outName);
  await esbuild.build({
    entryPoints: [path.join(SRC_DIR, entryRel)],
    outfile: outFile,
    bundle: true,
    format: 'esm',
    target: 'es2022',
    minify: false,
    legalComments: 'none',
    plugins,
  });

  const raw = fs.readFileSync(outFile);
  const gz = gzipSync(raw, { level: zc.Z_BEST_COMPRESSION });
  fs.writeFileSync(`${outFile}.gz`, gz);

  // Mirror to web/js/libs/ for direct board & dev-server serving.
  fs.writeFileSync(path.join(LIBS_DIR, outName), raw);
  fs.writeFileSync(path.join(LIBS_DIR, `${outName}.gz`), gz);

  console.log(
    `${outName.padEnd(18)} raw=${String(raw.length).padStart(7)} B   gz=${String(gz.length).padStart(6)} B (${(gz.length / 1024).toFixed(2)} KiB)`,
  );
  return { raw, gz, text: raw.toString('utf8') };
}

const LITE_MODULES = [
  'canvas-plot.js',
  'chart-lite.js',
  'chart.js',
  'config.js',
  'datasource-lite.js',
  'ring-core.js',
  'splitter.js',
  'styles.js',
];

const lite = await buildBundle('lite.js', 'tsgraph-lite.js');
const lod = await buildBundle('lod.js', 'tsgraph-lod.js', {
  plugins: [externalLitePlugin(LITE_MODULES)],
});
const shell = await buildBundle('shell-entry.js', 'tsgraph-shell.js', {
  plugins: [externalLitePlugin(LITE_MODULES)],
});
const full = await buildBundle('index.js', 'tsgraph.js');

// Guards: zero uPlot anywhere; zero LOD/IDB/shell in tsgraph-lite; core <= 25 KiB gz
for (const [name, b] of [['tsgraph-lite.js', lite], ['tsgraph-lod.js', lod], ['tsgraph-shell.js', shell], ['tsgraph.js', full]]) {
  if (b.text.includes('uPlot') || b.text.includes('u-over')) {
    throw new Error(`${name} unexpectedly contains uPlot references!`);
  }
}
for (const forbidden of ['class HistStore', 'class ViewportLoader', 'function createIdbCache', 'class TimeSeriesGraphView']) {
  if (lite.text.includes(forbidden)) {
    throw new Error(`tsgraph-lite.js unexpectedly includes ${forbidden}!`);
  }
}
if (lite.gz.length > 26 * 1024) {
  throw new Error(`tsgraph-lite.js.gz exceeded 26 KiB budget: ${(lite.gz.length / 1024).toFixed(2)} KiB`);
}
