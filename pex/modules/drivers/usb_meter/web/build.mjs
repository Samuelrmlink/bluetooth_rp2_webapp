#!/usr/bin/env node
// Builds self-contained gzipped ES module bundles for js/pexui/usb_meter/:
//   dist/index.js   + dist/index.js.gz
//   dist/sqlite.js  + dist/sqlite.js.gz
//
// Marks BTGW core singletons (../../controls/*, ../../splitter.js, ../../toast.js,
// ../../fs.js, ../../modals/dialog.js) and the lazy ./sqlite.js chunk as external
// so board_import.js links them cleanly against the live BTGW host page.

import { createRequire } from 'node:module';
import { gzipSync, constants as zc } from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, '../../../../..');
const WEB_DIR = path.join(REPO, 'web');
const WEB_JS_DIR = path.join(WEB_DIR, 'js');
const DIST_DIR = path.join(HERE, 'dist');

const require = createRequire(path.join(WEB_DIR, 'package.json'));
const esbuild = require('esbuild');

function btgwExternalPlugin({ externalSqlite = false } = {}) {
  return {
    name: 'btgw-externals',
    setup(build) {
      build.onResolve({ filter: /.*/ }, (args) => {
        if (!args.resolveDir) return null;
        if (externalSqlite && (args.path === './sqlite-bundle.js' || args.path.endsWith('/sqlite-bundle.js'))) {
          return { path: './sqlite.js', external: true };
        }
        if (args.path.startsWith('.') || args.path.startsWith('/')) {
          const resolved = path.resolve(args.resolveDir, args.path);
          const tsgraphDir = path.join(WEB_JS_DIR, 'libs', 'tsgraph');
          const tsgraphFile = path.join(WEB_JS_DIR, 'libs', 'tsgraph.js');
          if (resolved === tsgraphFile || resolved.startsWith(tsgraphDir + path.sep)) {
            return { path: '../../libs/tsgraph.js', external: true };
          }
          if (resolved.startsWith(WEB_JS_DIR + path.sep)) {
            const rel = path.relative(WEB_JS_DIR, resolved).split(path.sep).join('/');
            return { path: `../../${rel}`, external: true };
          }
        }
        return null;
      });
    },
  };
}

function writeGzip(jsPath) {
  const raw = fs.readFileSync(jsPath);
  const gz = gzipSync(raw, { level: zc.Z_BEST_COMPRESSION });
  const gzPath = `${jsPath}.gz`;
  fs.writeFileSync(gzPath, gz);
  return { rawBytes: raw.length, gzBytes: gz.length, gzPath };
}

async function buildBundle(entry, outName, opts = {}) {
  const outFile = path.join(DIST_DIR, outName);
  await esbuild.build({
    entryPoints: [path.join(HERE, entry)],
    outfile: outFile,
    bundle: true,
    format: 'esm',
    target: 'es2020',
    minify: false,
    legalComments: 'none',
    plugins: [btgwExternalPlugin(opts)],
  });
  const stats = writeGzip(outFile);
  console.log(
    `${outName.padEnd(12)} raw=${String(stats.rawBytes).padStart(7)} B   gz=${String(stats.gzBytes).padStart(6)} B (${(stats.gzBytes / 1024).toFixed(1)} KiB)`,
  );
  return stats;
}

fs.mkdirSync(DIST_DIR, { recursive: true });
await buildBundle('src/index.js', 'index.js', { externalSqlite: true });
await buildBundle('src/sqlite-bundle.js', 'sqlite.js', { externalSqlite: false });
