import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  inferModuleCandidates,
  splitScopedWindowId,
  queryBoardWindows,
  queryAllWindows,
  startWindowBackend,
} from '../../js/winquery.js';

test('inferModuleCandidates matches exact id, underscore prefixes, and final suffix', () => {
  assert.deepEqual(inferModuleCandidates('usb_meter_km003c'), ['usb_meter_km003c', 'usb_meter', 'usb', 'km003c']);
  assert.deepEqual(inferModuleCandidates('anker_a1761'), ['anker_a1761', 'anker', 'a1761']);
  assert.deepEqual(inferModuleCandidates('rm_mode'), ['rm_mode', 'rm', 'mode']);
  assert.deepEqual(inferModuleCandidates(''), []);
});

test('splitScopedWindowId distinguishes local, peer, and MAC-scoped device ids', () => {
  assert.deepEqual(splitScopedWindowId('anker_a1761'), { baseId: 'anker_a1761', board: 'local' });
  assert.deepEqual(splitScopedWindowId('anker_a1761@btgw-fruitjam'), { baseId: 'anker_a1761', board: 'btgw-fruitjam' });
  assert.deepEqual(splitScopedWindowId('anker-pps.controls@E8EECCB6897E'), { baseId: 'anker-pps.controls@E8EECCB6897E', board: 'local' });
  assert.deepEqual(splitScopedWindowId('anker-pps.controls@E8EECCB6897E@pico2'), { baseId: 'anker-pps.controls@E8EECCB6897E', board: 'pico2' });
});

test('queryBoardWindows uses native ui.query RPC when supported', async () => {
  const calls = [];
  const wsCall = async (op, params) => {
    calls.push([op, params]);
    if (op === 'ui.query') {
      return {
        windows: [
          { id: 'anker_a1761', title: 'SOLIX C1000', entry: 'js/pexui/anker_a1761/index.js', module: 'anker', registered: true, ui_present: true, backend: 'running', can_start: false },
          { id: 'rm_mode', title: 'rm_mode', entry: 'js/pexui/rm_mode/index.js', module: 'rm_mode', registered: false, ui_present: true, backend: 'installed', can_start: true },
        ],
      };
    }
    throw Object.assign(new Error('unexpected op'), { code: 'unknown_op' });
  };

  const rows = await queryBoardWindows(wsCall, { board: 'local' });
  assert.equal(calls.length, 1);
  assert.equal(calls[0][0], 'ui.query');
  assert.equal(rows.length, 2);
  assert.equal(rows[0].backend, 'running');
  assert.equal(rows[0].category, 'Anker');
  assert.equal(rows[1].backend, 'installed');
  assert.equal(rows[1].canStart, true);
});

test('queryBoardWindows falls back seamlessly on older firmware without ui.query', async () => {
  const wsCall = async (op) => {
    if (op === 'ui.query') throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
    if (op === 'ui.list') return { ui: [{ id: 'anker_pair', title: 'Anker Pairing', entry: 'js/pexui/anker_pair/index.js', module: 'anker' }] };
    if (op === 'pex.list') return { modules: [{ name: 'anker', state: 'running' }] };
    if (op === 'pex.installed') return { modules: [{ name: 'anker' }, { name: 'rm_mode' }, { name: 'swd_efr32mg21' }] };
    if (op === 'fs.list') {
      return {
        entries: [
          { name: 'anker_pair', dir: true },
          { name: 'rm_mode', dir: true },
          { name: 'swd_rtt', dir: true },
          { name: 'orphan_ui', dir: true },
        ],
      };
    }
    return {};
  };

  const rows = await queryBoardWindows(wsCall, { board: 'pico2' });
  const byId = new Map(rows.map((r) => [r.baseId, r]));
  assert.equal(byId.get('anker_pair').backend, 'running');
  assert.equal(byId.get('anker_pair').id, 'anker_pair@pico2');
  assert.equal(byId.get('rm_mode').backend, 'installed');
  assert.equal(byId.get('rm_mode').canStart, true);
  assert.equal(byId.get('swd_rtt').module, 'swd_efr32mg21');
  assert.equal(byId.get('swd_rtt').backend, 'installed');
  assert.equal(byId.get('orphan_ui').backend, 'missing');
  assert.equal(byId.get('orphan_ui').canStart, false);
});

test('queryAllWindows + startWindowBackend span local and LAN peer boards and report missing backends cleanly', async () => {
  const peerCalls = [];
  let peerSynced = 0;
  let localAnkerState = 'installed';

  const makePeerSession = (name) => ({
    held: 0,
    acquire() { this.held++; },
    release() { this.held = Math.max(0, this.held - 1); },
    uiHost: { async sync() { peerSynced++; } },
    ws: {
      connected: true,
      async call(op, params) {
        peerCalls.push([name, op, params]);
        if (op === 'ui.query') {
          return {
            windows: [
              { id: 'usb_meter_km003c', title: 'KM003C', module: 'km003c', registered: false, ui_present: true, backend: 'installed', can_start: true },
              { id: 'ghost_panel', title: 'ghost_panel', module: 'ghost', registered: false, ui_present: true, backend: 'missing', can_start: false },
            ],
          };
        }
        if (op === 'pex.load' || op === 'pex.start') return { ok: true };
        throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
      },
    },
  });

  const localCalls = [];
  const app = {
    windows: new Map([
      ['console', { def: { id: 'console', title: 'Console', group: 'Tools' } }],
    ]),
    pexUi: { async sync() {} },
    ws: {
      connected: true,
      async call(op, params) {
        localCalls.push([op, params]);
        if (op === 'ui.query') {
          return {
            windows: [
              { id: 'anker_pair', title: 'Anker Pairing', module: 'anker', registered: localAnkerState === 'running', ui_present: true, backend: localAnkerState, can_start: localAnkerState !== 'running' },
            ],
          };
        }
        if (op === 'pex.load') { localAnkerState = 'loaded'; return { ok: true }; }
        if (op === 'pex.start') { localAnkerState = 'running'; return { ok: true }; }
        return {};
      },
    },
    peers: {
      peers: new Map([['fruitjam', { session: makePeerSession('fruitjam') }]]),
    },
  };

  // Query across local + LAN peers
  const q = await queryAllWindows(app, { includePeers: true, includeStopped: true });
  assert.deepEqual(q.boardsQueried, ['local', 'fruitjam']);
  assert.ok(q.windows.some((w) => w.id === 'console' && w.backend === 'builtin'));
  assert.ok(q.windows.some((w) => w.id === 'anker_pair' && w.backend === 'installed' && w.canStart));
  assert.ok(q.windows.some((w) => w.id === 'usb_meter_km003c@fruitjam' && w.backend === 'installed' && w.canStart));
  assert.ok(q.windows.some((w) => w.id === 'ghost_panel@fruitjam' && w.backend === 'missing' && !w.canStart));

  // Start stopped PEX backend on LAN peer board by scoped window id
  const rPeer = await startWindowBackend(app, 'usb_meter_km003c@fruitjam');
  assert.equal(rPeer.ok, true);
  assert.equal(rPeer.started, true);
  assert.equal(rPeer.board, 'fruitjam');
  assert.equal(rPeer.module, 'km003c');
  assert.equal(peerSynced, 1);
  assert.ok(peerCalls.some(([, op, p]) => op === 'pex.load' && p.name === 'km003c'));
  assert.ok(peerCalls.some(([, op, p]) => op === 'pex.start' && p.name === 'km003c'));

  // Missing backend returns structured backend_missing without throwing
  const rMiss = await startWindowBackend(app, 'ghost_panel@fruitjam');
  assert.equal(rMiss.ok, false);
  assert.equal(rMiss.error, 'backend_missing');

  // Start local stopped backend
  const rLocal = await startWindowBackend(app, 'anker_pair');
  assert.equal(rLocal.ok, true);
  assert.equal(localAnkerState, 'running');
});
