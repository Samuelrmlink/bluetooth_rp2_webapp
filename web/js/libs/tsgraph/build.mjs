#!/usr/bin/env node
// Builds self-contained gzipped ES module bundle for tsgraph:
//   web/js/libs/tsgraph/dist/tsgraph.js    + tsgraph.js.gz
// and copies it to:
//   web/js/libs/tsgraph.js                 + tsgraph.js.gz

import { createRequire } from 'node:module';
import { gzipSync, constants as zc } from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const LIBS_DIR = path.resolve(HERE, '..');
const WEB_DIR = path.resolve(HERE, '../../..');
const DIST_DIR = path.join(HERE, 'dist');

const require = createRequire(path.join(WEB_DIR, 'package.json'));
const esbuild = require('esbuild');

fs.mkdirSync(DIST_DIR, { recursive: true });
const outFile = path.join(DIST_DIR, 'tsgraph.js');

await esbuild.build({
  entryPoints: [path.join(HERE, 'src/index.js')],
  outfile: outFile,
  bundle: true,
  format: 'esm',
  target: 'es2022',
  minify: false,
  legalComments: 'none',
});

const raw = fs.readFileSync(outFile);
const gz = gzipSync(raw, { level: zc.Z_BEST_COMPRESSION });
const gzFile = `${outFile}.gz`;
fs.writeFileSync(gzFile, gz);

// Mirror to web/js/libs/tsgraph.js(.gz) for direct board & dev-server serving.
fs.writeFileSync(path.join(LIBS_DIR, 'tsgraph.js'), raw);
fs.writeFileSync(path.join(LIBS_DIR, 'tsgraph.js.gz'), gz);

console.log(
  `tsgraph.js   raw=${String(raw.length).padStart(7)} B   gz=${String(gz.length).padStart(6)} B (${(gz.length / 1024).toFixed(1)} KiB)`,
);
