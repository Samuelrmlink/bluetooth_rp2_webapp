import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  LAUNCH_MAX,
  LAUNCH_LAYERS,
  DEFAULT_GATES_CFG,
  GATE_MS_MAX,
  PROBE_INTERVAL_MIN_MS,
  PROBE_INTERVAL_MAX_MS,
  PROBE_TIMEOUT_MIN_MS,
  PROBE_TIMEOUT_MAX_MS,
  WIFI_DETECT_MODES,
  WG_DETECT_MODES,
  defaultGatesCfg,
  isValidProbeIp,
  validateGatesCfg,
  clampGateMs,
  secToMs,
  msToSec,
  normalizeGatesCfg,
  bootSummary,
  whenNote,
  layerGateState,
  layerGateRttMs,
  formatGatePillText,
  visibleLayers,
  entryKey,
  supportsStopOnLoss,
  normalizeEntryWhen,
  normalizeStatusEntries,
  mergeInstalledEntries,
  groupByLayer,
  moveEntryToLayer,
  setEntryStopOnLoss,
  nudgeEntry,
  removeEntryByKey,
  buildSavePayload,
  moveEntry,
  addEntry,
  removeEntry,
  startupChoices,
} from '../../js/settings/startup.js';

test('boot summary names the skip and the gates', () => {
  assert.match(bootSummary(null), /no startup list/);
  assert.match(bootSummary({ phase: 'skipped', reason: 'watchdog' }), /watchdog/);
  assert.match(bootSummary({ phase: 'skipped', reason: 'safe' }), /safe mode/);
  assert.match(bootSummary({ phase: 'waiting', when: 'wifi' }), /Wi-Fi/);
  assert.match(bootSummary({ phase: 'waiting', when: 'wireguard' }), /uplink ping/);
  assert.match(bootSummary({ phase: 'waiting', when: 'meshtastic' }), /not implemented/);
  assert.match(bootSummary({ phase: 'running', index: 1, count: 3 }), /Started 1 of 3/);
  assert.match(bootSummary({ phase: 'running', index: 1, count: 3 }), /negotiation/);
  assert.match(bootSummary({ phase: 'running', index: 1, count: 3 }), /about a minute/);
  assert.equal(bootSummary({ phase: 'done', count: 0 }), 'The list is empty.');
});

test('boot summary describes multi-layer progress when st.gates is present', () => {
  const st = {
    when: 'wifi',
    phase: 'waiting',
    gates: { boot: true, wifi: true, wireguard: false },
    index: 1,
    count: 3,
    entries: [
      { kind: 'pex', name: 'swd_efr32mg21', when: 'boot', enabled: true, started: true },
      { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, started: false },
      { kind: 'pex', name: 'pinecil', when: 'wireguard', enabled: true, started: false },
    ],
  };
  const sum = bootSummary(st);
  assert.match(sum, /Started 1 of 3/);
  assert.match(sum, /WireGuard/);
});

test('meshtastic is stored as a gate that is not met', () => {
  assert.match(whenNote('meshtastic'), /not implemented/);
  assert.match(whenNote('wireguard'), /does not time out/);
  assert.match(whenNote('wifi'), /grace window/);
  assert.match(whenNote('boot'), /firmware boot/);
});

test('layerGateState uses st.gates, distinguishes gates_raw settling/grace, and falls back on legacy firmware', () => {
  const modern = {
    phase: 'waiting',
    when: 'wifi',
    gate: true,
    gates: { boot: true, wifi: true, wireguard: false },
  };
  assert.equal(layerGateState(modern, 'boot'), 'open');
  assert.equal(layerGateState(modern, 'wifi'), 'open');
  assert.equal(layerGateState(modern, 'wireguard'), 'waiting');
  assert.equal(layerGateState(modern, 'none'), null);

  // Raw vs debounced transitions (settling & grace)
  const debouncing = {
    phase: 'waiting',
    gates: { boot: true, wifi: false, wireguard: true },
    gates_raw: { boot: true, wifi: true, wireguard: false, wifi_rtt_ms: 4, wireguard_rtt_ms: -1 },
  };
  assert.equal(layerGateState(debouncing, 'boot'), 'open');
  assert.equal(layerGateState(debouncing, 'wifi'), 'settling');
  assert.equal(layerGateState(debouncing, 'wireguard'), 'grace');

  const bothDown = {
    phase: 'waiting',
    gates: { boot: true, wifi: false, wireguard: false },
    gates_raw: { boot: true, wifi: false, wireguard: false },
  };
  assert.equal(layerGateState(bothDown, 'wifi'), 'waiting');
  assert.equal(layerGateState(bothDown, 'wireguard'), 'waiting');

  assert.equal(layerGateState({ phase: 'skipped', reason: 'watchdog', gates: { boot: true } }, 'boot'), 'skipped');
  assert.equal(layerGateState(null, 'wifi'), null);

  // Legacy firmware without st.gates
  const legacyWifiWaiting = { phase: 'waiting', when: 'wifi', gate: false };
  assert.equal(layerGateState(legacyWifiWaiting, 'boot'), 'open');
  assert.equal(layerGateState(legacyWifiWaiting, 'wifi'), 'waiting');
  assert.equal(layerGateState(legacyWifiWaiting, 'wireguard'), null);

  const legacyWgOpen = { phase: 'done', when: 'wireguard', gate: true };
  assert.equal(layerGateState(legacyWgOpen, 'boot'), 'open');
  assert.equal(layerGateState(legacyWgOpen, 'wifi'), 'open');
  assert.equal(layerGateState(legacyWgOpen, 'wireguard'), 'open');
});

test('layerGateRttMs and formatGatePillText display live ICMP RTT when non-negative', () => {
  const st = {
    phase: 'done',
    gates: { boot: true, wifi: true, wireguard: true },
    gates_raw: { boot: true, wifi: true, wireguard: true, wifi_rtt_ms: 4, wireguard_rtt_ms: 23.6 },
  };
  assert.equal(layerGateRttMs(st, 'wifi'), 4);
  assert.equal(layerGateRttMs(st, 'wireguard'), 24);
  assert.equal(layerGateRttMs(st, 'boot'), null);

  assert.equal(formatGatePillText('open', 4), 'open · 4 ms');
  assert.equal(formatGatePillText('settling', 0), 'settling · 0 ms');
  assert.equal(formatGatePillText('waiting', null), 'waiting');
  assert.equal(formatGatePillText('waiting', -1), 'waiting');
  assert.equal(formatGatePillText('skipped', 4), 'skipped');

  assert.equal(layerGateRttMs({ gates_raw: { wifi_rtt_ms: -1 } }, 'wifi'), null);
  assert.equal(layerGateRttMs(null, 'wifi'), null);
});

test('a board without Lua is not offered another board\'s scripts', () => {
  const files = [{ name: 'pinecil.lua' }, { name: 'note.lua.gz' }, { name: 'skip.txt' }, { dir: true, name: 'profiles' }];
  const installed = [{ name: 'anker' }];
  const c5 = { modules: ['fs', 'wifi', 'pex', 'ota', 'launch'] };
  assert.deepEqual(startupChoices(c5, installed, files), [{ kind: 'pex', name: 'anker' }]);
  assert.deepEqual(startupChoices(c5, [], files), []);
  const pico = { modules: ['script', 'pex'] };
  assert.deepEqual(startupChoices(pico, installed, files), [
    { kind: 'pex', name: 'anker' },
    { kind: 'lua', name: 'pinecil' },
    { kind: 'lua', name: 'note' },
  ]);
});

test('legacy launch.status entries without .when or stop_on_loss are normalized cleanly', () => {
  const legacy = {
    when: 'wireguard',
    entries: [
      { kind: 'pex', name: 'anker', enabled: true },
      { kind: 'pex', name: 'rl78_tool0', enabled: false },
      { kind: 'lua', name: 'pinecil' },
    ],
  };
  const norm = normalizeStatusEntries(legacy);
  assert.deepEqual(norm.map((e) => [e.kind, e.name, e.when, e.enabled, e.stop_on_loss]), [
    ['pex', 'anker', 'wireguard', true, false],
    ['pex', 'rl78_tool0', 'none', false, false],
    ['lua', 'pinecil', 'wireguard', true, false],
  ]);

  assert.equal(normalizeEntryWhen({ kind: 'pex', name: 'x' }), 'wifi');
  assert.equal(normalizeEntryWhen({ kind: 'pex', name: 'x', enabled: false, when: 'boot' }), 'none');
});

test('multi-layer launch.status preserves per-entry when, started, and stop_on_loss', () => {
  const st = {
    when: 'wifi',
    entries: [
      { kind: 'pex', name: 'swd_efr32mg21', when: 'boot', enabled: true, started: true, stop_on_loss: true },
      { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, started: false, stop_on_loss: true },
      { kind: 'pex', name: 'pinecil', when: 'wireguard', enabled: true, started: false, stop_on_loss: false },
    ],
  };
  const norm = normalizeStatusEntries(st);
  // boot cannot use stop_on_loss, wifi keeps true, wireguard keeps false
  assert.deepEqual(norm.map((e) => [e.name, e.when, e.started, e.stop_on_loss]), [
    ['swd_efr32mg21', 'boot', true, false],
    ['anker', 'wifi', false, true],
    ['pinecil', 'wireguard', false, false],
  ]);
});

test('stop_on_loss is preserved across wifi <-> wireguard and cleared on boot/none', () => {
  assert.equal(supportsStopOnLoss('wifi'), true);
  assert.equal(supportsStopOnLoss('wireguard'), true);
  assert.equal(supportsStopOnLoss('boot'), false);
  assert.equal(supportsStopOnLoss('none'), false);

  let entries = [
    { kind: 'pex', name: 'swd', when: 'boot', enabled: true, stop_on_loss: false },
    { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, stop_on_loss: false },
  ];

  // Toggle stop_on_loss on wifi card succeeds; on boot card stays false
  let res = setEntryStopOnLoss(entries, 'pex:anker', true);
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.equal(groupByLayer(entries).wifi[0].stop_on_loss, true);

  res = setEntryStopOnLoss(entries, 'pex:swd', true);
  assert.equal(res.changed, false);
  assert.equal(groupByLayer(entries).boot[0].stop_on_loss, false);

  // Dragging wifi -> wireguard preserves stop_on_loss: true
  res = moveEntryToLayer(entries, 'pex:anker', 'wireguard');
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.equal(groupByLayer(entries).wireguard[0].stop_on_loss, true);

  // Dragging wireguard -> wifi preserves stop_on_loss: true
  res = moveEntryToLayer(entries, 'pex:anker', 'wifi');
  entries = res.entries;
  assert.equal(groupByLayer(entries).wifi[0].stop_on_loss, true);

  // Moving to boot clears stop_on_loss to false
  res = moveEntryToLayer(entries, 'pex:anker', 'boot');
  entries = res.entries;
  assert.equal(groupByLayer(entries).boot.find((e) => e.name === 'anker').stop_on_loss, false);

  // Re-enable on wireguard, then move to none -> clears stop_on_loss to false
  entries = moveEntryToLayer(entries, 'pex:anker', 'wireguard').entries;
  entries = setEntryStopOnLoss(entries, 'pex:anker', true).entries;
  assert.equal(groupByLayer(entries).wireguard[0].stop_on_loss, true);
  entries = moveEntryToLayer(entries, 'pex:anker', 'none').entries;
  assert.equal(groupByLayer(entries).none[0].stop_on_loss, false);
});

test('gates_cfg defaults, ICMP fields, normalization, validation, and seconds<->ms conversion', () => {
  assert.deepEqual(WIFI_DETECT_MODES.map((m) => m.id), ['icmp', 'link']);
  assert.deepEqual(WG_DETECT_MODES.map((m) => m.id), ['icmp', 'handshake', 'uplink']);

  const def = defaultGatesCfg();
  assert.deepEqual(def, {
    wifi: {
      detect: 'icmp',
      probe_ip: '',
      probe_interval_ms: 5000,
      probe_timeout_ms: 2000,
      up_ms: 5000,
      down_ms: 30000,
      cooldown_ms: 60000,
    },
    wireguard: {
      detect: 'icmp',
      probe_ip: '',
      probe_interval_ms: 5000,
      probe_timeout_ms: 2000,
      up_ms: 5000,
      down_ms: 45000,
      cooldown_ms: 60000,
    },
  });

  // Missing / legacy null falls back to defaults
  assert.deepEqual(normalizeGatesCfg(undefined), DEFAULT_GATES_CFG);
  assert.deepEqual(normalizeGatesCfg(null), DEFAULT_GATES_CFG);

  // Legacy wireguard.require_ping maps to handshake/uplink when detect is absent
  assert.equal(normalizeGatesCfg({ wireguard: { require_ping: false } }).wireguard.detect, 'handshake');
  assert.equal(normalizeGatesCfg({ wireguard: { require_ping: true } }).wireguard.detect, 'uplink');

  // Partial & out-of-range inputs are normalized and clamped to field bounds
  const norm = normalizeGatesCfg({
    wifi: {
      detect: 'link',
      probe_ip: ' 1.1.1.1 ',
      probe_interval_ms: 100,
      probe_timeout_ms: 999999,
      up_ms: -500,
      down_ms: 99999999,
      cooldown_ms: Number.NaN,
    },
    wireguard: {
      detect: 'bogus',
      probe_ip: 'not-an-ip',
      probe_interval_ms: 500000,
      probe_timeout_ms: 50,
      up_ms: 2500.4,
    },
  });
  assert.deepEqual(norm, {
    wifi: {
      detect: 'link',
      probe_ip: '1.1.1.1',
      probe_interval_ms: PROBE_INTERVAL_MIN_MS,
      probe_timeout_ms: PROBE_TIMEOUT_MAX_MS,
      up_ms: 0,
      down_ms: GATE_MS_MAX,
      cooldown_ms: 60000,
    },
    wireguard: {
      detect: 'icmp',
      probe_ip: '',
      probe_interval_ms: PROBE_INTERVAL_MAX_MS,
      probe_timeout_ms: PROBE_TIMEOUT_MIN_MS,
      up_ms: 2500,
      down_ms: 45000,
      cooldown_ms: 60000,
    },
  });

  // IPv4 probe_ip validation
  assert.equal(isValidProbeIp(''), true);
  assert.equal(isValidProbeIp('   '), true);
  assert.equal(isValidProbeIp('1.1.1.1'), true);
  assert.equal(isValidProbeIp('10.9.0.1'), true);
  assert.equal(isValidProbeIp('0.0.0.0'), true);
  assert.equal(isValidProbeIp('255.255.255.255'), true);
  assert.equal(isValidProbeIp('256.1.1.1'), false);
  assert.equal(isValidProbeIp('1.2.3'), false);
  assert.equal(isValidProbeIp('1.2.3.4.5'), false);
  assert.equal(isValidProbeIp('example.com'), false);

  assert.equal(validateGatesCfg(def).ok, true);
  assert.match(validateGatesCfg({ wifi: { probe_ip: '999.0.0.1' }, wireguard: { probe_ip: '' } }).error, /Wi-Fi/);
  assert.match(validateGatesCfg({ wifi: { probe_ip: '1.1.1.1' }, wireguard: { probe_ip: 'bad' } }).error, /WireGuard/);

  // Seconds <-> ms helpers
  assert.equal(secToMs('5', 1000), 5000);
  assert.equal(secToMs('0.2', 2000, PROBE_TIMEOUT_MIN_MS, PROBE_TIMEOUT_MAX_MS), 200);
  assert.equal(secToMs('0.05', 2000, PROBE_TIMEOUT_MIN_MS, PROBE_TIMEOUT_MAX_MS), PROBE_TIMEOUT_MIN_MS);
  assert.equal(secToMs('45', 1000), 45000);
  assert.equal(secToMs('0', 5000), 0);
  assert.equal(secToMs('-10', 5000), 0);
  assert.equal(secToMs('99999', 5000), GATE_MS_MAX);
  assert.equal(secToMs('', 5000), 5000);
  assert.equal(secToMs('abc', 5000), 5000);
  assert.equal(msToSec(45000), 45);
  assert.equal(msToSec(2500), 2.5);
  assert.equal(clampGateMs(undefined, 12000), 12000);
});

test('visibleLayers shows 4 standard layers and adds meshtastic only when present', () => {
  assert.deepEqual(LAUNCH_LAYERS.map((l) => l.id), ['boot', 'wifi', 'wireguard', 'none']);
  assert.deepEqual(visibleLayers([]).map((l) => l.id), ['boot', 'wifi', 'wireguard', 'none']);
  assert.deepEqual(
    visibleLayers([{ kind: 'pex', name: 'relay', when: 'meshtastic' }]).map((l) => l.id),
    ['boot', 'wifi', 'wireguard', 'meshtastic', 'none'],
  );
});

test('mergeInstalledEntries auto-populates No Autostart and flags missing entries', () => {
  const saved = [
    { kind: 'pex', name: 'swd_efr32mg21', when: 'boot', enabled: true, installed: true },
    { kind: 'pex', name: 'old_removed', when: 'wifi', enabled: true, stop_on_loss: true, installed: true },
  ];
  const installed = [
    { kind: 'pex', name: 'swd_efr32mg21' },
    { kind: 'pex', name: 'anker' },
    { kind: 'lua', name: 'pinecil' },
  ];

  // Before installed finishes loading (null), nothing is falsely flagged missing
  const beforeLoad = mergeInstalledEntries(saved, null);
  assert.equal(beforeLoad.every((e) => e.installed === true), true);

  const merged = mergeInstalledEntries(saved, installed);
  const groups = groupByLayer(merged);
  assert.deepEqual(groups.boot.map((e) => [e.name, e.installed]), [['swd_efr32mg21', true]]);
  assert.deepEqual(groups.wifi.map((e) => [e.name, e.installed, e.stop_on_loss]), [['old_removed', false, true]]);
  assert.deepEqual(groups.wireguard, []);
  assert.deepEqual(groups.none.map((e) => [e.kind, e.name, e.enabled, e.installed, e.stop_on_loss]), [
    ['pex', 'anker', false, true, false],
    ['lua', 'pinecil', false, true, false],
  ]);

  // Removing the uninstalled entry drops only that entry
  const cleaned = removeEntryByKey(merged, 'pex:old_removed');
  assert.equal(cleaned.some((e) => e.name === 'old_removed'), false);
  assert.equal(cleaned.length, 3);
});

test('moveEntryToLayer moves across layers and reorders precisely within a layer', () => {
  let entries = [
    { kind: 'pex', name: 'a', when: 'boot', enabled: true },
    { kind: 'pex', name: 'b', when: 'wifi', enabled: true },
    { kind: 'pex', name: 'c', when: 'wifi', enabled: true },
    { kind: 'pex', name: 'd', when: 'wifi', enabled: true },
    { kind: 'pex', name: 'e', when: 'none', enabled: false },
  ];

  // Drag 'e' from No Autostart into WireGuard
  let res = moveEntryToLayer(entries, 'pex:e', 'wireguard');
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.deepEqual(groupByLayer(entries).wireguard.map((x) => x.name), ['e']);
  assert.equal(groupByLayer(entries).wireguard[0].enabled, true);
  assert.deepEqual(groupByLayer(entries).none, []);

  // Reorder within wifi: move 'b' (idx 0) after 'c' (insertIndex 1 among ['c', 'd'])
  res = moveEntryToLayer(entries, 'pex:b', 'wifi', 1);
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((x) => x.name), ['c', 'b', 'd']);

  // Move 'd' to top of wifi (insertIndex 0)
  res = moveEntryToLayer(entries, 'pex:d', 'wifi', 0);
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((x) => x.name), ['d', 'c', 'b']);

  // No-op drop back into the exact same slot reports changed: false
  res = moveEntryToLayer(entries, 'pex:d', 'wifi', 0);
  assert.equal(res.changed, false);

  // Move 'a' from boot down to No Autostart
  res = moveEntryToLayer(entries, 'pex:a', 'none');
  assert.equal(res.changed, true);
  entries = res.entries;
  assert.deepEqual(groupByLayer(entries).boot, []);
  assert.deepEqual(groupByLayer(entries).none.map((x) => [x.name, x.enabled]), [['a', false]]);
});

test('moveEntryToLayer enforces LAUNCH_MAX (16) active entries', () => {
  const entries = [];
  for (let i = 0; i < LAUNCH_MAX; i += 1) {
    entries.push({ kind: 'pex', name: `m${i}`, when: 'wifi', enabled: true });
  }
  entries.push({ kind: 'pex', name: 'extra', when: 'none', enabled: false });

  // Moving 17th item from none -> boot is rejected
  const blocked = moveEntryToLayer(entries, 'pex:extra', 'boot');
  assert.equal(blocked.changed, false);
  assert.match(blocked.error, /16/);

  // Moving an already-active item from wifi -> boot is allowed
  const moved = moveEntryToLayer(entries, 'pex:m0', 'boot');
  assert.equal(moved.changed, true);
  assert.equal(groupByLayer(moved.entries).boot[0].name, 'm0');
});

test('nudgeEntry reorders within a layer and crosses layer boundaries', () => {
  let entries = [
    { kind: 'pex', name: 'a', when: 'wifi', enabled: true },
    { kind: 'pex', name: 'b', when: 'wifi', enabled: true },
    { kind: 'pex', name: 'c', when: 'none', enabled: false },
  ];

  // Nudge 'c' up from none -> wireguard -> bottom of wifi -> above 'b' -> above 'a' -> boot
  let r = nudgeEntry(entries, 'pex:c', -1);
  assert.equal(r.changed, true);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wireguard.map((e) => e.name), ['c']);

  r = nudgeEntry(entries, 'pex:c', -1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((e) => e.name), ['a', 'b', 'c']);

  r = nudgeEntry(entries, 'pex:c', -1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((e) => e.name), ['a', 'c', 'b']);

  r = nudgeEntry(entries, 'pex:c', -1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((e) => e.name), ['c', 'a', 'b']);

  r = nudgeEntry(entries, 'pex:c', -1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).boot.map((e) => e.name), ['c']);

  // Already at top of topmost layer -> no-op
  r = nudgeEntry(entries, 'pex:c', -1);
  assert.equal(r.changed, false);

  // Nudge 'c' back down: boot -> top of wifi
  r = nudgeEntry(entries, 'pex:c', 1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wifi.map((e) => e.name), ['c', 'a', 'b']);
  assert.equal(entryKey(groupByLayer(entries).wifi[0]), 'pex:c');

  // Nudge 'b' down: bottom of wifi -> wireguard -> none -> no-op
  r = nudgeEntry(entries, 'pex:b', 1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).wireguard.map((e) => e.name), ['b']);

  r = nudgeEntry(entries, 'pex:b', 1);
  entries = r.entries;
  assert.deepEqual(groupByLayer(entries).none.map((e) => e.name), ['b']);

  r = nudgeEntry(entries, 'pex:b', 1);
  assert.equal(r.changed, false);
});

test('buildSavePayload saves active layers with stop_on_loss and ICMP gates_cfg, validating probe_ip', () => {
  const entries = [
    { kind: 'pex', name: 'idle1', when: 'none', enabled: false, stop_on_loss: true },
    { kind: 'pex', name: 'pinecil', when: 'wireguard', enabled: true, stop_on_loss: true },
    { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, stop_on_loss: false },
    { kind: 'pex', name: 'swd_efr32mg21', when: 'boot', enabled: true, stop_on_loss: true },
    { kind: 'lua', name: 'idle2', when: 'none', enabled: false },
  ];
  const cfg = {
    wifi: {
      detect: 'icmp',
      probe_ip: '1.1.1.1',
      probe_interval_ms: 10000,
      probe_timeout_ms: 1500,
      up_ms: 3000,
      down_ms: 20000,
      cooldown_ms: 45000,
    },
    wireguard: {
      detect: 'icmp',
      probe_ip: '10.9.0.1',
      probe_interval_ms: 5000,
      probe_timeout_ms: 2000,
      up_ms: 4000,
      down_ms: 60000,
      cooldown_ms: 90000,
    },
  };

  const { payload, error } = buildSavePayload(entries, cfg);
  assert.equal(error, undefined);
  assert.deepEqual(payload, {
    when: 'wifi',
    entries: [
      { kind: 'pex', name: 'swd_efr32mg21', when: 'boot', enabled: true, stop_on_loss: false },
      { kind: 'pex', name: 'anker', when: 'wifi', enabled: true, stop_on_loss: false },
      { kind: 'pex', name: 'pinecil', when: 'wireguard', enabled: true, stop_on_loss: true },
    ],
    gates_cfg: cfg,
  });

  // Invalid probe_ip blocks save with a clear error
  const badIp = buildSavePayload(entries, {
    wifi: { ...cfg.wifi, probe_ip: '300.1.2.3' },
    wireguard: cfg.wireguard,
  });
  assert.match(badIp.error, /Wi-Fi ICMP target IP/);

  // Many No Autostart entries do NOT consume LAUNCH_MAX slots
  const manyIdle = [];
  for (let i = 0; i < 20; i += 1) {
    manyIdle.push({ kind: 'pex', name: `idle_${i}`, when: 'none', enabled: false });
  }
  manyIdle.push({ kind: 'pex', name: 'wg_only', when: 'wireguard', enabled: true, stop_on_loss: true });
  const wgSave = buildSavePayload(manyIdle);
  assert.equal(wgSave.error, undefined);
  assert.deepEqual(wgSave.payload, {
    when: 'wireguard',
    entries: [{ kind: 'pex', name: 'wg_only', when: 'wireguard', enabled: true, stop_on_loss: true }],
  });

  // Exceeding 16 active entries returns an error
  const tooMany = Array.from({ length: 17 }, (_, i) => ({
    kind: 'pex', name: `a${i}`, when: 'wifi', enabled: true,
  }));
  assert.match(buildSavePayload(tooMany).error, /16/);
});

test('the list moves, refuses a second copy of a name, and drops a row', () => {
  const rows = [
    { kind: 'pex', name: 'sample', enabled: true },
    { kind: 'lua', name: 'pinecil', enabled: true },
  ];
  assert.deepEqual(moveEntry(rows, 1, -1).map((e) => e.name), ['pinecil', 'sample']);
  assert.equal(moveEntry(rows, 0, -1), rows);
  const added = addEntry(rows, 'lua', 'pinecil');
  assert.match(added.error, /already/);
  const ok = addEntry(rows, 'pex', 'demo');
  assert.equal(ok.entries.length, 3);
  assert.equal(ok.entries[2].enabled, true);
  assert.match(addEntry(rows, 'pex', '../x').error, /letters/);
  assert.deepEqual(removeEntry(rows, 0).map((e) => e.name), ['pinecil']);
});
