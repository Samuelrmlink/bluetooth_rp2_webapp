import test from 'node:test';
import assert from 'node:assert/strict';
import { gzipSync } from 'node:zlib';

import { encodeTar, parseTar, isGzipBytes, maybeGunzip } from '../js/tar.js';
import { HttpWsTransport, deployTarArchive } from '../js/transports.js';

function b64ToBytes(b64) {
  return new Uint8Array(Buffer.from(b64, 'base64'));
}

test('ustar encode/parse round-trip including nested paths, zero-byte files, and .tar.gz', async () => {
  const longPath = 'js/pexui/' + 'a'.repeat(55) + '/' + 'b'.repeat(55) + '.js';
  const tar = encodeTar([
    { name: 'index.html', data: '<h1>Hello BTGW</h1>' },
    { name: longPath, data: 'export const x = 42;' },
    { name: 'empty.txt', data: '' },
  ]);

  const gz = new Uint8Array(gzipSync(tar));
  assert.equal(isGzipBytes(gz), true);
  assert.equal(isGzipBytes(tar), false);

  const inflated = await maybeGunzip(gz);
  assert.deepEqual(inflated, tar);

  const parsed = parseTar(inflated);
  assert.equal(parsed.files.length, 3);
  assert.equal(parsed.files[0].path, 'index.html');
  assert.equal(new TextDecoder().decode(parsed.files[0].data), '<h1>Hello BTGW</h1>');
  assert.equal(parsed.files[1].path, longPath);
  assert.equal(parsed.files[2].path, 'empty.txt');
  assert.equal(parsed.files[2].data.length, 0);
});

test('deployTarArchive uses native fs.untar.* when firmware supports it', async () => {
  const tar = encodeTar([
    { name: 'cfg/hostname.json', data: '{"name":"test-node"}' },
    { name: 'index.html', data: '<html>ok</html>' },
  ]);
  const gz = new Uint8Array(gzipSync(tar));

  const chunks = [];
  let beginParams = null;
  let ended = false;
  const mockTransport = {
    kind: 'serial',
    rpc: { maxChunkBytes: 360 },
    async call(op, params) {
      if (op === 'fs.untar.begin') {
        beginParams = params;
        return { max_chunk: 480, allow_cfg: params.allow_cfg };
      }
      if (op === 'fs.untar.chunk') {
        chunks.push(b64ToBytes(params.data));
        return { fed: b64ToBytes(params.data).length, files: 1, bytes: 20 };
      }
      if (op === 'fs.untar.end') {
        ended = true;
        return { done: true, files: 2, bytes: 36 };
      }
      throw new Error(`Unexpected op ${op}`);
    },
  };

  const res = await deployTarArchive(mockTransport, gz, { label: 'test.tar.gz', allowCfg: true });
  assert.equal(res.mode, 'rpc-untar');
  assert.equal(beginParams.allow_cfg, true);
  assert.equal(ended, true);

  // Reassemble chunks and verify exact tar match
  const totalLen = chunks.reduce((n, c) => n + c.length, 0);
  const reassembled = new Uint8Array(totalLen);
  let off = 0;
  for (const c of chunks) { reassembled.set(c, off); off += c.length; }
  assert.deepEqual(reassembled, tar);
});

test('deployTarArchive seamlessly falls back to chunked fs.write on older firmware', async () => {
  const bigBody = 'BTGW-DATA-'.repeat(100); // 1000 bytes -> spans multiple 360-byte chunks
  const tar = encodeTar([
    { name: 'js/app.js', data: bigBody },
    { name: 'empty.txt', data: '' },
  ]);

  const files = new Map();
  const mockLegacyTransport = {
    kind: 'ble',
    rpc: { maxChunkBytes: 360 },
    async call(op, params) {
      if (op === 'fs.untar.begin') {
        const err = new Error('unknown op');
        err.code = 'unknown_op';
        throw err;
      }
      if (op === 'fs.write') {
        const chunk = b64ToBytes(params.data || '');
        const prev = params.truncate ? new Uint8Array(0) : (files.get(params.path) || new Uint8Array(0));
        const next = new Uint8Array(Math.max(prev.length, params.offset + chunk.length));
        next.set(prev, 0);
        next.set(chunk, params.offset);
        files.set(params.path, next);
        return { path: params.path, offset: params.offset, size: next.length, n: chunk.length };
      }
      throw new Error(`Unexpected op ${op}`);
    },
  };

  const res = await deployTarArchive(mockLegacyTransport, tar, { label: 'web.tar' });
  assert.equal(res.mode, 'rpc-fs-write');
  assert.equal(res.files, 2);
  assert.equal(new TextDecoder().decode(files.get('js/app.js')), bigBody);
  assert.equal(files.get('empty.txt').length, 0);
});

test('deployTarArchive over HTTP uses POST /api/fs/tar for web assets and PUT /api/fs for cfg/', async () => {
  const requests = [];
  const mockFetch = async (url, init) => {
    requests.push({ url, method: init.method, len: init.body?.length || 0 });
    return {
      ok: true,
      status: 200,
      async json() { return { ok: true, files: 1, bytes: 10 }; },
    };
  };

  const http = new HttpWsTransport({ host: '192.168.8.1', fetchImpl: mockFetch });

  const webTar = encodeTar([{ name: 'index.html.gz', data: 'fakegz' }]);
  const r1 = await deployTarArchive(http, webTar, { label: 'web.tar' });
  assert.equal(r1.mode, 'http-untar');
  assert.equal(requests[0].method, 'POST');
  assert.equal(requests[0].url, 'http://192.168.8.1/api/fs/tar');

  const cfgTar = encodeTar([
    { name: 'cfg/hostname.json', data: '{"name":"lab"}' },
    { name: 'cfg/wifi.json', data: '{"mode":"auto","nets":[]}' },
  ]);
  const r2 = await deployTarArchive(http, cfgTar, { label: 'btgw-config.tar', allowCfg: true });
  assert.equal(r2.mode, 'http-put');
  assert.equal(requests[1].method, 'PUT');
  assert.equal(requests[1].url, 'http://192.168.8.1/api/fs/cfg/hostname.json');
  assert.equal(requests[2].url, 'http://192.168.8.1/api/fs/cfg/wifi.json');
});
