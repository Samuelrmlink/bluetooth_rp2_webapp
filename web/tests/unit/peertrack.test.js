import { test } from 'node:test';
import assert from 'node:assert/strict';
import { applyPeerMap, peerAddrs } from '../../js/windows/peertrack.js';

const c5 = {
  name: 'ESP32C5-3844be0a31f0',
  event: 'up',
  ip: '192.168.1.219',
  ips: ['192.168.1.219'],
  port: 80,
  board: 'esp32c5',
  assets: 1,
  self: false,
};

test('addresses keep the primary first and fill in from ip', () => {
  assert.deepEqual(peerAddrs({ ips: ['10.0.0.2', '10.0.0.1'], ip: '10.0.0.9' }), ['10.0.0.2', '10.0.0.1', '10.0.0.9']);
  assert.deepEqual(peerAddrs({ ip: '10.0.0.1', ips: ['10.0.0.1'] }), ['10.0.0.1']);
  assert.deepEqual(peerAddrs({ ip: '10.0.0.1' }), ['10.0.0.1']);
  assert.deepEqual(peerAddrs({ ips: [] }), []);
});

test('an up with an address is added, and one with none is not', () => {
  const up = applyPeerMap({}, c5, 1000);
  assert.deepEqual(up.added, [c5.name]);
  assert.equal(up.peers[c5.name].ip, '192.168.1.219');
  const bare = applyPeerMap({}, { event: 'up', name: 'btgw-2', ip: '', ips: [] }, 1000);
  assert.deepEqual(bare.added, []);
  assert.deepEqual(bare.peers, {});
});

test('this board is ignored', () => {
  const r = applyPeerMap({}, { ...c5, self: true }, 1000);
  assert.deepEqual(r.peers, {});
  assert.deepEqual(r.added, []);
});

test('a second address is an update and stays on the same name', () => {
  const first = applyPeerMap({}, c5, 1000).peers;
  const again = applyPeerMap(first, {
    ...c5,
    event: 'update',
    ip: '192.168.1.219',
    ips: ['192.168.1.219', '192.168.8.20'],
  }, 2000);
  assert.deepEqual(again.added, []);
  assert.deepEqual(again.updated, [c5.name]);
  assert.deepEqual(again.peers[c5.name].ips, ['192.168.1.219', '192.168.8.20']);
  assert.equal(Object.keys(again.peers).length, 1);
});

test('the same addresses are not an update', () => {
  const first = applyPeerMap({}, c5, 1000).peers;
  const again = applyPeerMap(first, { ...c5, event: 'update' }, 2000);
  assert.deepEqual(again.added, []);
  assert.deepEqual(again.updated, []);
  assert.equal(again.peers[c5.name].ip, '192.168.1.219');
});

test('down removes the board', () => {
  const first = applyPeerMap({}, c5, 1000).peers;
  const gone = applyPeerMap(first, { event: 'down', name: c5.name }, 3000);
  assert.deepEqual(gone.dropped, [c5.name]);
  assert.equal(gone.peers[c5.name], undefined);
  assert.deepEqual(applyPeerMap(first, c5, 1000).peers, first);
});

test('a snapshot drops a board it no longer lists', () => {
  const other = { ...c5, name: 'btgw-2', ip: '192.168.1.50', ips: ['192.168.1.50'] };
  const both = applyPeerMap({}, { peers: [c5, other] }, 1000).peers;
  const left = applyPeerMap(both, { peers: [other] }, 2000);
  assert.deepEqual(left.dropped, [c5.name]);
  assert.deepEqual(Object.keys(left.peers), [other.name]);
});

test('a new primary address is an update of the same board', () => {
  const first = applyPeerMap({}, c5, 1000).peers;
  const moved = applyPeerMap(first, {
    ...c5,
    event: 'update',
    ip: '192.168.1.220',
    ips: ['192.168.1.220'],
  }, 4000);
  assert.deepEqual(moved.updated, [c5.name]);
  assert.deepEqual(moved.added, []);
  assert.equal(moved.peers[c5.name].ip, '192.168.1.220');
});

test('an update that arrives before any up still adds the board once it has an address', () => {
  const late = applyPeerMap({}, { ...c5, event: 'update' }, 1000);
  assert.deepEqual(late.added, [c5.name]);
});
