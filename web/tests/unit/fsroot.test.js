import { test } from 'node:test';
import assert from 'node:assert/strict';

// fs.js reads location when it loads: a page's, here.
globalThis.location = new URL('http://gw.local/');
const { absentAtRoot, list } = await import('../../js/fs.js');

// One root listing answers "is there a js/ or apps/ folder at all" for the
// startup scans, so a packed device is not asked for folders it lacks.
test('absentAtRoot shares one fresh root listing', async () => {
  const got = [];
  const real = globalThis.fetch;
  globalThis.fetch = async (url) => {
    got.push(String(url));
    return new Response(JSON.stringify({ files: [{ name: 'pex', dir: true }, { name: 'index.html.gz', size: 9 }] }), { status: 200 });
  };
  try {
    const root = list('');
    assert.equal(await absentAtRoot('js/ext'), true);
    assert.equal(await absentAtRoot('apps'), true);
    assert.equal(await absentAtRoot('pex/x'), false);
    assert.equal((await root).ok, true);
    assert.equal(got.length, 1);
  } finally {
    globalThis.fetch = real;
  }
});
