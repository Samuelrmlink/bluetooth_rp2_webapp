import test from 'node:test';
import assert from 'node:assert/strict';
import {
  WsApi,
  TOPIC_BITS,
  TOPIC_MASK_PARKED_PEER,
  topicBitFor,
  topicMaskFromList,
  topicNamesFromMask,
} from '../../js/wsapi.js';

/* A stand-in for the browser's WebSocket: enough to drive the client's
 * correlation logic without a network or a DOM. */
class FakeWS {
  constructor() { this.sent = []; this.readyState = 1; FakeWS.last = this; }
  send(s) { this.sent.push(JSON.parse(s)); }
  close() { this.onclose?.(); }
  deliver(obj) { this.onmessage?.({ data: JSON.stringify(obj) }); }
}

/* Stub the global WebSocket and drive connect() for real, so the test
 * exercises the handlers the client actually installs rather than a
 * hand-wired subset -- the close path in particular only exists there. */
function wired({ reconnect = false } = {}) {
  globalThis.WebSocket = FakeWS;
  const api = new WsApi('ws://x/ws');
  api.timeoutMs = 300;
  if (!reconnect) api.connect = Object.assign(api.connect.bind(api), {});
  api.connect();
  const fake = FakeWS.last;
  fake.onopen();
  return { api, fake };
}

test('node is the first field, and a local call omits it', async () => {
  const { api, fake } = wired();
  const remote = api.call('fs.read', { path: 'sd/log/c5.log', offset: 0, len: 480 }, 'bluetooth-rp2-webapp');
  const sent = fake.sent[0];
  assert.equal(Object.keys(sent)[0], 'node');
  assert.equal(sent.node, 'bluetooth-rp2-webapp');
  assert.equal(sent.op, 'fs.read');
  fake.deliver({ node: 'bluetooth-rp2-webapp', id: sent.id, ok: true, result: { n: 0, eof: true } });
  assert.deepEqual(await remote, { n: 0, eof: true });
  const local = api.call('sys.info', {});
  assert.equal(fake.sent[1].node, undefined);
  assert.equal(Object.keys(fake.sent[1])[0], 'id');
  fake.deliver({ id: fake.sent[1].id, ok: true, result: {} });
  assert.deepEqual(await local, {});
});

test('a reply resolves the matching call, by id', async () => {
  const { api, fake } = wired();
  const p = api.call('sys.info');
  const sent = fake.sent[0];
  assert.equal(sent.op, 'sys.info');
  fake.deliver({ id: sent.id, ok: true, result: { firmware: 'x' } });
  assert.deepEqual(await p, { firmware: 'x' });
});

test('replies are matched to their own call, whatever order they arrive in', async () => {
  const { api, fake } = wired();
  const a = api.call('one');
  const b = api.call('two');
  fake.deliver({ id: fake.sent[1].id, ok: true, result: 2 });
  fake.deliver({ id: fake.sent[0].id, ok: true, result: 1 });
  assert.equal(await a, 1);
  assert.equal(await b, 2);
});

test('an error reply rejects with the code intact', async () => {
  const { api, fake } = wired();
  const p = api.call('nope');
  fake.deliver({ id: fake.sent[0].id, ok: false, error: { code: 'unknown_op', message: 'nope' } });
  await assert.rejects(p, (e) => e.code === 'unknown_op');
});

test('events go to listeners and never to pending calls', async () => {
  const { api, fake } = wired();
  const seen = [];
  api.on('scan.device', d => seen.push(d));
  const p = api.call('sys.info');
  fake.deliver({ evt: 'scan.device', data: { addr: 'A' } });
  fake.deliver({ id: fake.sent[0].id, ok: true, result: 'done' });
  assert.equal(await p, 'done');
  assert.deepEqual(seen, [{ addr: 'A' }]);
});

test('the wildcard listener sees the topic too', () => {
  const { api, fake } = wired();
  const seen = [];
  api.on('*', m => seen.push(m.evt));
  fake.deliver({ evt: 'log', data: {} });
  assert.deepEqual(seen, ['log']);
});

test('a peer event stays on that board and off the local listeners', () => {
  const { api, fake } = wired();
  const local = [];
  const wild = [];
  const peer = [];
  const peerWild = [];
  api.on('fs.changed', (d) => local.push(d));
  api.on('*', (m) => wild.push(m));
  const view = api.scope('ESP32C5-3844be0a31f0');
  view.on('fs.changed', (d) => peer.push(d));
  view.on('*', (m) => peerWild.push(m));
  fake.deliver({ node: 'ESP32C5-3844be0a31f0', evt: 'fs.changed', data: { path: 'lua/main.lua' } });
  fake.deliver({ evt: 'fs.changed', data: { path: 'local.lua' } });
  assert.deepEqual(local, [{ path: 'local.lua' }]);
  assert.deepEqual(wild, [{ evt: 'fs.changed', data: { path: 'local.lua' } }]);
  assert.deepEqual(peer, [{ path: 'lua/main.lua' }]);
  assert.equal(peerWild.length, 1);
  assert.equal(peerWild[0].node, 'ESP32C5-3844be0a31f0');
  assert.equal(peerWild[0].evt, 'fs.changed');
  assert.deepEqual(peerWild[0].data, { path: 'lua/main.lua' });
});

test('a scope sends node first on the page socket', async () => {
  const { api, fake } = wired();
  const view = api.scope('ESP32C5-3844be0a31f0');
  const pending = view.call('sys.info');
  const sent = fake.sent[0];
  assert.equal(Object.keys(sent)[0], 'node');
  assert.equal(sent.node, 'ESP32C5-3844be0a31f0');
  assert.equal(sent.op, 'sys.info');
  fake.deliver({ node: sent.node, id: sent.id, ok: true, result: { board: 'esp32c5' } });
  assert.deepEqual(await pending, { board: 'esp32c5' });
  view.close();
  assert.equal(api.connected, true);
});

test('a pinned socket names its board and ignores other boards', async () => {
  globalThis.WebSocket = FakeWS;
  const api = new WsApi('ws://x/ws', 'ESP32C5-3844be0a31f0');
  api.connect();
  const fake = FakeWS.last;
  fake.onopen();
  const seen = [];
  api.on('fs.changed', (d) => seen.push(d));
  const pending = api.call('sys.info');
  const sent = fake.sent[0];
  assert.equal(Object.keys(sent)[0], 'node');
  assert.equal(sent.node, 'ESP32C5-3844be0a31f0');
  fake.deliver({ evt: 'fs.changed', data: { path: 'local' } });
  fake.deliver({ node: 'other', evt: 'fs.changed', data: { path: 'other' } });
  fake.deliver({ node: 'ESP32C5-3844be0a31f0', evt: 'fs.changed', data: { path: 'peer' } });
  assert.deepEqual(seen, [{ path: 'peer' }]);
  fake.deliver({ node: sent.node, id: sent.id, ok: true, result: { board: 'esp32c5' } });
  assert.deepEqual(await pending, { board: 'esp32c5' });
});

test('a close rejects everything in flight rather than hanging', async () => {
  const { api, fake } = wired();
  const p = api.call('slow');
  api.connect = () => {};          // do not let the reconnect timer fire
  fake.close();
  await assert.rejects(p, /disconnected/);
});

test('park drops the socket and does not dial again until unpark', async () => {
  let n = 0;
  globalThis.WebSocket = class extends FakeWS {
    constructor() { super(); n++; FakeWS.last = this; }
  };
  const api = new WsApi('ws://x/ws');
  api.connect();
  FakeWS.last.onopen();
  assert.equal(api.connected, true);
  const p = api.call('slow');
  api.park();
  await assert.rejects(p, /disconnected/);
  assert.equal(api.connected, false);
  api.connect();
  assert.equal(n, 1);
  api.unpark();
  assert.equal(n, 2);
  assert.equal(FakeWS.last.readyState, 1);
});

test('park cancels a reconnect that was already scheduled', async () => {
  let n = 0;
  globalThis.WebSocket = class extends FakeWS {
    constructor() { super(); n++; FakeWS.last = this; }
  };
  const api = new WsApi('ws://x/ws');
  api._backoff = 30;
  api.connect();
  FakeWS.last.onopen();
  FakeWS.last.onclose();
  api.park();
  await new Promise((resolve) => setTimeout(resolve, 80));
  assert.equal(n, 1);
  api.unpark();
  assert.equal(n, 2);
});

test('off() removes a listener', () => {
  const { api, fake } = wired();
  let n = 0;
  const fn = () => n++;
  api.on('log', fn);
  fake.deliver({ evt: 'log', data: {} });
  api.off('log', fn);
  fake.deliver({ evt: 'log', data: {} });
  assert.equal(n, 1);
});

test('14-bit topic mask maps core prefixes matching topic_mask.h', () => {
  assert.equal(TOPIC_BITS.sys, 1 << 0);
  assert.equal(TOPIC_BITS.tel, 1 << 1);
  assert.equal(TOPIC_BITS.scan, 1 << 2);
  assert.equal(TOPIC_BITS.gatt, 1 << 3);
  assert.equal(TOPIC_BITS.security, 1 << 4);
  assert.equal(TOPIC_BITS.profile, 1 << 5);
  assert.equal(TOPIC_BITS.fs, 1 << 6);
  assert.equal(TOPIC_BITS.pex_meta, 1 << 7);
  assert.equal(TOPIC_BITS.pex, 1 << 7);
  assert.equal(TOPIC_BITS.mdns, 1 << 8);
  assert.equal(TOPIC_BITS.net, 1 << 9);
  assert.equal(TOPIC_BITS.log, 1 << 10);
  assert.equal(TOPIC_BITS.script, 1 << 11);
  assert.equal(TOPIC_BITS.classic, 1 << 12);
  assert.equal(TOPIC_BITS.gatt_raw, 1 << 13);

  assert.equal(topicBitFor('profile.anker.telemetry'), TOPIC_BITS.profile);
  assert.equal(topicBitFor('scan.device'), TOPIC_BITS.scan);
  assert.equal(topicBitFor('char.value'), TOPIC_BITS.gatt);
  assert.equal(topicBitFor('eth.state'), TOPIC_BITS.net);
  assert.equal(topicBitFor('sd.progress'), TOPIC_BITS.fs);
  assert.equal(topicBitFor('ui.added'), TOPIC_BITS.pex_meta);
  assert.equal(topicBitFor('pex.changed'), TOPIC_BITS.pex_meta);
  assert.equal(topicBitFor('classic.state'), TOPIC_BITS.classic);
  assert.equal(topicBitFor('gatt_raw'), TOPIC_BITS.gatt_raw);
  assert.equal(topicBitFor('custom.widget.evt'), 0, 'PEX module topics have no core bit (routed via pex map)');
  assert.equal(topicBitFor('usb_meter.readout'), 0);
  assert.equal(topicBitFor('mdns.peer'), TOPIC_BITS.mdns);
  assert.equal(topicBitFor('log'), TOPIC_BITS.log);
  assert.equal(topicBitFor('script.changed'), TOPIC_BITS.script);

  const mask = topicMaskFromList(['sys', 'profile', 'scan']);
  assert.deepEqual(topicNamesFromMask(mask), ['sys', 'scan', 'profile']);
});

test('passive listeners do not add topic bits; setInterest debounces sys.sub and caches unknown_op', async () => {
  const { api, fake } = wired();
  api._subDebounceMs = 20;

  // Passive listener receives events without pulling the scan domain
  const seen = [];
  api.on('scan.device', (d) => seen.push(d), { passive: true });
  fake.deliver({ evt: 'scan.device', data: { addr: 'AA' } });
  assert.deepEqual(seen, [{ addr: 'AA' }]);
  assert.equal(api.computeSubMask(), TOPIC_BITS.sys);

  // Rapid setInterest calls coalesce into a single debounced sys.sub
  api.setInterest('scanner', ['scan']);
  api.setInterest('console', ['log']);
  assert.equal(fake.sent.length, 0, 'debounced before 20 ms');

  await new Promise((r) => setTimeout(r, 40));
  assert.equal(fake.sent.length, 1);
  assert.equal(fake.sent[0].op, 'sys.sub');
  const wantMask = TOPIC_BITS.sys | TOPIC_BITS.scan | TOPIC_BITS.log;
  assert.equal(fake.sent[0].params.mask, wantMask);
  assert.deepEqual(fake.sent[0].params.topics, ['sys', 'scan', 'log']);

  // Firmware returns unknown_op -> cached per connection, no further sys.sub sent
  fake.deliver({ id: fake.sent[0].id, ok: false, error: { code: 'unknown_op', message: 'unknown' } });
  await new Promise((r) => setTimeout(r, 10));
  api.clearInterest('console');
  await new Promise((r) => setTimeout(r, 40));
  assert.equal(fake.sent.length, 1, 'unknown_op cached: no second sys.sub');
  api.close();
});

test('NodeView.park clamps peer mask to lightweight domains and unpark restores active interests', async () => {
  const { api, fake } = wired();
  api._subDebounceMs = 15;
  const view = api.scope('BoardB');
  view.on('profile.anker.telemetry', () => {});
  view.setInterest('scanner', ['scan']);
  view.setInterest('gatt', ['gatt']);
  view.setInterest('console', ['log']);

  // While parked (default), scan/gatt/log are excluded from peer_fwd mask
  assert.equal(view.parked, true);
  assert.equal(view.computeSubMask(), (TOPIC_BITS.sys | TOPIC_BITS.profile | TOPIC_BITS.pex_meta) & TOPIC_MASK_PARKED_PEER);

  // Unparking restores scan/gatt/log and sends sys.sub with node first
  view.unpark();
  await new Promise((r) => setTimeout(r, 35));
  const sub1 = fake.sent.find((m) => m.op === 'sys.sub' && m.node === 'BoardB');
  assert.ok(sub1);
  assert.equal(sub1.params.mask, TOPIC_BITS.sys | TOPIC_BITS.profile | TOPIC_BITS.pex_meta | TOPIC_BITS.scan | TOPIC_BITS.gatt | TOPIC_BITS.log);
  fake.deliver({ node: 'BoardB', id: sub1.id, ok: true, result: { mask: sub1.params.mask } });

  // Parking narrows upstream mask back down to sys | profile | pex_meta
  view.park();
  await new Promise((r) => setTimeout(r, 35));
  const subs = fake.sent.filter((m) => m.op === 'sys.sub' && m.node === 'BoardB');
  assert.equal(subs.length, 2);
  assert.equal(subs[1].params.mask, TOPIC_BITS.sys | TOPIC_BITS.profile | TOPIC_BITS.pex_meta);
  api.close();
});
