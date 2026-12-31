#!/usr/bin/env node
// Builds self-contained unminified gzipped ES module bundles for js/pexui/usb_meter/:
//   dist/index.js   + dist/index.js.gz   (Core: Hub, Readout, USB-PD, Trigger, Flasher — ZERO tsgraph!)
//   dist/graph.js   + dist/graph.js.gz   (Lazy: Meter Graph, LOD HistStore/ViewportLoader, LogDialog -> ../../libs/tsgraph.js)
//   dist/sqlite.js  + dist/sqlite.js.gz  (Lazy: SQLite capture reader)
//
// Marks BTGW core singletons (../../controls/*, ../../splitter.js, ../../toast.js,
// ../../fs.js, ../../modals/dialog.js) and the lazy ./graph.js & ./sqlite.js chunks
// as external so board_import.js links them cleanly against the live BTGW host page.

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
const GRAPH_DEPS_STUB = path.join(HERE, 'src', 'graph-deps-stub.js');

const require = createRequire(path.join(WEB_DIR, 'package.json'));
const esbuild = require('esbuild');

function btgwExternalPlugin({
  externalSqlite = false,
  externalGraph = false,
  externalLogDialog = false,
  stubGraphDeps = false,
  externalTsgraph = true,
} = {}) {
  return {
    name: 'btgw-externals',
    setup(build) {
      build.onResolve({ filter: /.*/ }, (args) => {
        if (!args.resolveDir) return null;
        if (externalSqlite && (args.path === './sqlite-bundle.js' || args.path.endsWith('/sqlite-bundle.js'))) {
          return { path: './sqlite.js', external: true };
        }
        if (externalGraph && (args.path === './graph-bundle.js' || args.path.endsWith('/graph-bundle.js'))) {
          return { path: './graph.js', external: true };
        }
        if (externalLogDialog && (args.path === './log-dialog-bundle.js' || args.path.endsWith('/log-dialog-bundle.js'))) {
          return { path: './log-dialog.js', external: true };
        }
        if (stubGraphDeps && (args.path === './graph-deps.js' || args.path.endsWith('/graph-deps.js'))) {
          return { path: GRAPH_DEPS_STUB };
        }
        if (args.path.startsWith('.') || args.path.startsWith('/')) {
          const resolved = path.resolve(args.resolveDir, args.path);
          const tsgraphDir = path.join(WEB_JS_DIR, 'libs', 'tsgraph');
          const tsgraphFile = path.join(WEB_JS_DIR, 'libs', 'tsgraph.js');
          if (resolved === tsgraphFile || resolved.startsWith(tsgraphDir + path.sep)) {
            if (externalTsgraph) {
              return { path: '../../libs/tsgraph.js', external: true };
            }
            // Allow bundling tiny zero-uPlot primitives (ring.js) inline in index.js
            return null;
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
await buildBundle('src/index.js', 'index.js', {
  externalSqlite: true,
  externalGraph: true,
  externalLogDialog: true,
  stubGraphDeps: true,
  externalTsgraph: false,
});
await buildBundle('src/graph-bundle.js', 'graph.js', {
  externalSqlite: false,
  externalGraph: false,
  externalLogDialog: true,
  stubGraphDeps: false,
  externalTsgraph: true,
});
await buildBundle('src/log-dialog-bundle.js', 'log-dialog.js', {
  externalSqlite: false,
  externalGraph: false,
  externalLogDialog: false,
  stubGraphDeps: false,
  externalTsgraph: false,
});
await buildBundle('src/sqlite-bundle.js', 'sqlite.js', {
  externalSqlite: false,
  externalGraph: false,
  stubGraphDeps: false,
  externalTsgraph: false,
});

// Guard: verify core dist/index.js NEVER statically imports tsgraph.js or uPlot!
const coreSrc = fs.readFileSync(path.join(DIST_DIR, 'index.js'), 'utf8');
if (coreSrc.includes('libs/tsgraph.js') || coreSrc.includes('uPlot')) {
  throw new Error('dist/index.js unexpectedly references tsgraph.js or uPlot!');
}
