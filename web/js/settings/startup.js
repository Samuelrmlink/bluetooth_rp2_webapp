// Settings -> Startup: multi-layer drag-and-drop startup manager
// (cfg/launch.json, launch.set).
// Layers run in stage order (FW Startup -> Wi-Fi Connect -> WireGuard Connect).
// Installed PEX modules and Lua scripts that are not assigned to an active
// layer appear automatically under No Autostart; only active layers are saved
// so LAUNCH_MAX (16) slots are never consumed by disabled items.
import { makeSection, button, setNote, PolledSection } from './common.js';
import { luaShown } from './caps.js';

export const LAUNCH_MAX = 16;
export const GATE_MS_MIN = 0;
export const GATE_MS_MAX = 3600000;
export const PROBE_INTERVAL_MIN_MS = 1000;
export const PROBE_INTERVAL_MAX_MS = 300000;
export const PROBE_TIMEOUT_MIN_MS = 200;
export const PROBE_TIMEOUT_MAX_MS = 30000;

export const WIFI_DETECT_MODES = [
  { id: 'icmp', label: 'ICMP ping (when Wi-Fi connected)' },
  { id: 'link', label: 'Wi-Fi link up only' },
];

export const WG_DETECT_MODES = [
  { id: 'icmp', label: 'ICMP ping inside tunnel (when active)' },
  { id: 'handshake', label: 'WireGuard handshake only' },
  { id: 'uplink', label: 'Handshake + uplink ping' },
];

export const DEFAULT_GATES_CFG = Object.freeze({
  wifi: Object.freeze({
    detect: 'icmp',
    probe_ip: '',
    probe_interval_ms: 5000,
    probe_timeout_ms: 2000,
    up_ms: 5000,
    down_ms: 30000,
    cooldown_ms: 60000,
  }),
  wireguard: Object.freeze({
    detect: 'icmp',
    probe_ip: '',
    probe_interval_ms: 5000,
    probe_timeout_ms: 2000,
    up_ms: 5000,
    down_ms: 45000,
    cooldown_ms: 60000,
  }),
});

export const LAUNCH_LAYERS = [
  {
    id: 'boot',
    title: 'FW Startup',
    desc: 'Starts immediately on firmware boot',
    active: true,
  },
  {
    id: 'wifi',
    title: 'Wi-Fi Connect',
    desc: 'Starts once Wi-Fi is connected, disabled, or its grace window passes',
    active: true,
  },
  {
    id: 'wireguard',
    title: 'WireGuard Connect',
    desc: 'Starts once WireGuard is confirmed and uplink responds',
    active: true,
  },
  {
    id: 'none',
    title: 'No Autostart',
    desc: 'Installed modules/scripts that do not autostart — drag up into a trigger layer to enable',
    active: false,
  },
];

export const LEGACY_MESHTASTIC_LAYER = {
  id: 'meshtastic',
  title: 'Meshtastic Relay',
  desc: 'Legacy gate — held until Launch now; drag into another layer to migrate',
  active: true,
};

export const LAUNCH_WHENS = [
  { id: 'boot', label: 'FW Startup' },
  { id: 'wifi', label: 'After Wi-Fi' },
  { id: 'wireguard', label: 'After WireGuard is confirmed' },
  { id: 'meshtastic', label: 'After the Meshtastic relay' },
];

const ACTIVE_ORDER = ['boot', 'wifi', 'wireguard', 'meshtastic'];
const ALL_LAYERS = new Set([...ACTIVE_ORDER, 'none']);
const STOP_ON_LOSS_LAYERS = new Set(['wifi', 'wireguard']);
const WIFI_DETECT_SET = new Set(WIFI_DETECT_MODES.map((m) => m.id));
const WG_DETECT_SET = new Set(WG_DETECT_MODES.map((m) => m.id));
const NAME = /^[A-Za-z0-9_-]{1,32}$/;
const IPV4 = /^(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(?:\.(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)){3}$/;

const GATE_TITLES = {
  open: 'Trigger gate is open',
  waiting: 'Waiting for trigger condition',
  settling: 'Trigger detected — waiting for connect debounce',
  grace: 'Trigger lost — waiting out disconnect timeout',
  skipped: 'Startup skipped on this boot',
};

const STOP_ON_LOSS_TITLE = 'Automatically stop and unload this module if the trigger stays disconnected past its disconnect timeout, and restart it after reconnect + cooldown.';

const FIELD_BOUNDS = {
  probe_interval_ms: [PROBE_INTERVAL_MIN_MS, PROBE_INTERVAL_MAX_MS],
  probe_timeout_ms: [PROBE_TIMEOUT_MIN_MS, PROBE_TIMEOUT_MAX_MS],
  up_ms: [GATE_MS_MIN, GATE_MS_MAX],
  down_ms: [GATE_MS_MIN, GATE_MS_MAX],
  cooldown_ms: [GATE_MS_MIN, GATE_MS_MAX],
};

export function entryKey(entry) {
  return `${entry.kind}:${entry.name}`;
}

export function supportsStopOnLoss(layerId) {
  return STOP_ON_LOSS_LAYERS.has(layerId);
}

export function defaultGatesCfg() {
  return {
    wifi: { ...DEFAULT_GATES_CFG.wifi },
    wireguard: { ...DEFAULT_GATES_CFG.wireguard },
  };
}

export function isValidProbeIp(ip) {
  if (ip === undefined || ip === null) return true;
  const s = String(ip).trim();
  return s === '' || IPV4.test(s);
}

export function clampGateMs(val, fallback, min = GATE_MS_MIN, max = GATE_MS_MAX) {
  if (typeof val !== 'number' || !Number.isFinite(val)) return fallback;
  return Math.max(min, Math.min(max, Math.round(val)));
}

export function secToMs(sec, fallbackMs, min = GATE_MS_MIN, max = GATE_MS_MAX) {
  if (sec === '' || sec === null || sec === undefined) return fallbackMs;
  const n = typeof sec === 'string' ? Number(sec.trim()) : Number(sec);
  if (!Number.isFinite(n)) return fallbackMs;
  return clampGateMs(n * 1000, fallbackMs, min, max);
}

export function msToSec(ms, fallbackMs = 0, min = GATE_MS_MIN, max = GATE_MS_MAX) {
  return clampGateMs(ms, fallbackMs, min, max) / 1000;
}

export function validateGatesCfg(cfg) {
  if (!cfg || typeof cfg !== 'object') return { ok: true };
  if (cfg.wifi && !isValidProbeIp(cfg.wifi.probe_ip)) {
    return { ok: false, error: 'Wi-Fi ICMP target IP must be empty or a valid IPv4 address (e.g. 1.1.1.1).' };
  }
  if (cfg.wireguard && !isValidProbeIp(cfg.wireguard.probe_ip)) {
    return { ok: false, error: 'WireGuard ICMP target IP must be empty or a valid IPv4 address (e.g. 10.9.0.1).' };
  }
  return { ok: true };
}

export function normalizeGatesCfg(raw) {
  const w = raw && typeof raw.wifi === 'object' && raw.wifi !== null ? raw.wifi : {};
  const wg = raw && typeof raw.wireguard === 'object' && raw.wireguard !== null ? raw.wireguard : {};

  const wifiDetect = WIFI_DETECT_SET.has(w.detect) ? w.detect : DEFAULT_GATES_CFG.wifi.detect;
  let wgDetect = DEFAULT_GATES_CFG.wireguard.detect;
  if (WG_DETECT_SET.has(wg.detect)) {
    wgDetect = wg.detect;
  } else if (typeof wg.require_ping === 'boolean') {
    wgDetect = wg.require_ping ? 'uplink' : 'handshake';
  }

  const wifiIp = typeof w.probe_ip === 'string' ? w.probe_ip.trim() : '';
  const wgIp = typeof wg.probe_ip === 'string' ? wg.probe_ip.trim() : '';

  return {
    wifi: {
      detect: wifiDetect,
      probe_ip: isValidProbeIp(wifiIp) ? wifiIp : '',
      probe_interval_ms: clampGateMs(
        w.probe_interval_ms, DEFAULT_GATES_CFG.wifi.probe_interval_ms, PROBE_INTERVAL_MIN_MS, PROBE_INTERVAL_MAX_MS,
      ),
      probe_timeout_ms: clampGateMs(
        w.probe_timeout_ms, DEFAULT_GATES_CFG.wifi.probe_timeout_ms, PROBE_TIMEOUT_MIN_MS, PROBE_TIMEOUT_MAX_MS,
      ),
      up_ms: clampGateMs(w.up_ms, DEFAULT_GATES_CFG.wifi.up_ms),
      down_ms: clampGateMs(w.down_ms, DEFAULT_GATES_CFG.wifi.down_ms),
      cooldown_ms: clampGateMs(w.cooldown_ms, DEFAULT_GATES_CFG.wifi.cooldown_ms),
    },
    wireguard: {
      detect: wgDetect,
      probe_ip: isValidProbeIp(wgIp) ? wgIp : '',
      probe_interval_ms: clampGateMs(
        wg.probe_interval_ms, DEFAULT_GATES_CFG.wireguard.probe_interval_ms, PROBE_INTERVAL_MIN_MS, PROBE_INTERVAL_MAX_MS,
      ),
      probe_timeout_ms: clampGateMs(
        wg.probe_timeout_ms, DEFAULT_GATES_CFG.wireguard.probe_timeout_ms, PROBE_TIMEOUT_MIN_MS, PROBE_TIMEOUT_MAX_MS,
      ),
      up_ms: clampGateMs(wg.up_ms, DEFAULT_GATES_CFG.wireguard.up_ms),
      down_ms: clampGateMs(wg.down_ms, DEFAULT_GATES_CFG.wireguard.down_ms),
      cooldown_ms: clampGateMs(wg.cooldown_ms, DEFAULT_GATES_CFG.wireguard.cooldown_ms),
    },
  };
}

export function visibleLayers(entries) {
  const hasMeshtastic = Array.isArray(entries) && entries.some((e) => e.when === 'meshtastic');
  if (!hasMeshtastic) return LAUNCH_LAYERS;
  return [
    LAUNCH_LAYERS[0],
    LAUNCH_LAYERS[1],
    LAUNCH_LAYERS[2],
    LEGACY_MESHTASTIC_LAYER,
    LAUNCH_LAYERS[3],
  ];
}

export function whenNote(when) {
  if (when === 'boot') {
    return 'Starts immediately on firmware boot.';
  }
  if (when === 'none') {
    return 'Does not autostart. Drag into a trigger layer above to enable.';
  }
  if (when === 'wireguard') {
    return 'The list waits until WireGuard is confirmed and an uplink ping has come back. It does not time out. Launch now starts it on this boot.';
  }
  if (when === 'meshtastic') {
    return 'The Meshtastic relay is not implemented, so the list stays held. Launch now starts it on this boot.';
  }
  return 'The list waits until Wi-Fi is up, turned off, or its grace window has passed.';
}

// Per-layer gate state for live firmware feedback:
// 'open' | 'waiting' | 'settling' | 'grace' | 'skipped' | null.
// Distinguishes raw vs debounced state when `st.gates_raw` is present, and
// falls back cleanly when talking to older firmware without `st.gates`.
export function layerGateState(st, layerId) {
  if (layerId === 'none' || !st || st.error) return null;
  if (st.phase === 'skipped') return 'skipped';
  if (st.gates && typeof st.gates === 'object' && Object.prototype.hasOwnProperty.call(st.gates, layerId)) {
    const debounced = Boolean(st.gates[layerId]);
    if (st.gates_raw && typeof st.gates_raw === 'object'
        && Object.prototype.hasOwnProperty.call(st.gates_raw, layerId)) {
      const raw = Boolean(st.gates_raw[layerId]);
      if (raw && !debounced) return 'settling';
      if (!raw && debounced) return 'grace';
      return debounced ? 'open' : 'waiting';
    }
    return debounced ? 'open' : 'waiting';
  }
  // Legacy firmware fallback (single `st.gate` + `st.when`).
  if (layerId === 'boot') return 'open';
  if (st.when === layerId) return st.gate ? 'open' : 'waiting';
  if (layerId === 'wifi' && st.when === 'wireguard' && st.gate) return 'open';
  return null;
}

export function layerGateRttMs(st, layerId) {
  if (!st || st.error || !st.gates_raw || typeof st.gates_raw !== 'object') return null;
  const rtt = st.gates_raw[`${layerId}_rtt_ms`];
  if (typeof rtt !== 'number' || !Number.isFinite(rtt) || rtt < 0) return null;
  return Math.round(rtt);
}

export function formatGatePillText(state, rttMs) {
  if (!state) return '';
  if (state !== 'skipped' && typeof rttMs === 'number' && Number.isFinite(rttMs) && rttMs >= 0) {
    return `${state} · ${Math.round(rttMs)} ms`;
  }
  return state;
}

export function bootSummary(st) {
  if (!st || st.error) return 'This firmware has no startup list yet.';
  if (st.phase === 'skipped') {
    if (st.reason === 'watchdog') return 'This boot followed a watchdog reset. Nothing was started.';
    if (st.reason === 'safe') return 'This boot is safe mode, from a second reset before the first one had settled. Nothing was started.';
    return 'Nothing was started.';
  }
  if (st.phase === 'waiting') {
    if (st.gates && typeof st.gates === 'object') {
      const entries = Array.isArray(st.entries) ? st.entries : [];
      const started = entries.filter((e) => e.started === true).length;
      const waitingGates = [];
      for (const layer of ACTIVE_ORDER) {
        const hasPending = entries.some(
          (e) => normalizeEntryWhen(e, st.when || 'wifi') === layer && e.started !== true,
        );
        if (hasPending && st.gates[layer] === false) waitingGates.push(layer);
      }
      if (waitingGates.length) {
        const names = waitingGates.map((g) => (
          g === 'wireguard' ? 'WireGuard (uplink ping)'
            : g === 'wifi' ? 'Wi-Fi'
            : g === 'meshtastic' ? 'Meshtastic (not implemented)'
            : g
        ));
        const prefix = started > 0 && st.count ? `Started ${started} of ${st.count}. ` : '';
        return `${prefix}Waiting on ${names.join(' and ')}.`;
      }
    }
    if (st.when === 'boot') return 'Starting on firmware boot.';
    if (st.when === 'meshtastic') return 'Held. The Meshtastic relay is not implemented. Launch now starts this list on this boot.';
    if (st.when === 'wireguard') return 'Waiting until WireGuard is confirmed and an uplink ping has come back.';
    if (st.when === 'wifi') return 'Waiting until Wi-Fi is up, turned off, or its grace window has passed.';
    return `Waiting. "${st.when}" is not a gate this firmware knows.`;
  }
  if (st.phase === 'running') {
    return `Started ${st.index} of ${st.count}. The next one waits until this connection and its negotiation have finished. A device that never connects gives up the wait after about a minute.`;
  }
  if (st.phase === 'done') return st.count ? 'The list has been started.' : 'The list is empty.';
  return '';
}

export function normalizeEntryWhen(entry, defaultWhen = 'wifi') {
  if (!entry || entry.enabled === false || entry.when === 'none') return 'none';
  if (typeof entry.when === 'string' && ALL_LAYERS.has(entry.when)) return entry.when;
  if (typeof defaultWhen === 'string' && ALL_LAYERS.has(defaultWhen) && defaultWhen !== 'none') {
    return defaultWhen;
  }
  return 'wifi';
}

export function normalizeStatusEntries(st) {
  if (!st || !Array.isArray(st.entries)) return [];
  const defaultWhen = st.when || 'wifi';
  const seen = new Set();
  const out = [];
  for (const raw of st.entries) {
    if (!raw || !raw.name || !NAME.test(raw.name)) continue;
    const kind = raw.kind === 'lua' ? 'lua' : 'pex';
    const key = `${kind}:${raw.name}`;
    if (seen.has(key)) continue;
    seen.add(key);
    const when = normalizeEntryWhen(raw, defaultWhen);
    out.push({
      kind,
      name: raw.name,
      when,
      enabled: when !== 'none',
      stop_on_loss: supportsStopOnLoss(when) && raw.stop_on_loss === true,
      started: typeof raw.started === 'boolean' ? raw.started : undefined,
      installed: true,
    });
  }
  return out;
}

// Merge saved/working entries with installed PEX modules & Lua scripts.
// Installed items not yet in `entries` are appended under `none` (No Autostart).
// Existing entries not present in `installed` are flagged `installed: false`.
export function mergeInstalledEntries(entries, installed) {
  const base = Array.isArray(entries) ? entries : [];
  if (!Array.isArray(installed)) {
    return base.map((e) => ({
      ...e,
      stop_on_loss: supportsStopOnLoss(e.when) && !!e.stop_on_loss,
      installed: e.installed !== false,
    }));
  }
  const instSet = new Set(installed.map(entryKey));
  const seen = new Set();
  const out = [];
  for (const e of base) {
    const key = entryKey(e);
    if (seen.has(key)) continue;
    seen.add(key);
    out.push({
      ...e,
      stop_on_loss: supportsStopOnLoss(e.when) && !!e.stop_on_loss,
      installed: instSet.has(key),
    });
  }
  for (const item of installed) {
    const key = entryKey(item);
    if (seen.has(key)) continue;
    seen.add(key);
    out.push({
      kind: item.kind,
      name: item.name,
      when: 'none',
      enabled: false,
      stop_on_loss: false,
      installed: true,
    });
  }
  return out;
}

export function groupByLayer(entries) {
  const groups = { boot: [], wifi: [], wireguard: [], meshtastic: [], none: [] };
  for (const e of entries || []) {
    const layer = ALL_LAYERS.has(e.when) ? e.when : 'wifi';
    groups[layer].push(e);
  }
  return groups;
}

function flattenGroups(groups) {
  return [
    ...groups.boot,
    ...groups.wifi,
    ...groups.wireguard,
    ...groups.meshtastic,
    ...groups.none,
  ];
}

// Move `key` into `targetLayer` at `insertIndex` (index among the target layer's
// other items, after removing `key` from its previous slot).
// Preserves `stop_on_loss` between `wifi` and `wireguard`; clears it on `boot` / `none`.
export function moveEntryToLayer(entries, key, targetLayer, insertIndex = Infinity) {
  if (!ALL_LAYERS.has(targetLayer)) return { entries, changed: false };
  const cur = entries.find((e) => entryKey(e) === key);
  if (!cur) return { entries, changed: false };

  const activeCount = entries.filter((e) => e.when !== 'none').length;
  if (cur.when === 'none' && targetLayer !== 'none' && activeCount >= LAUNCH_MAX) {
    return { entries, changed: false, error: `At most ${LAUNCH_MAX} autostart entries are allowed.` };
  }

  const groups = groupByLayer(entries);
  const srcList = groups[cur.when];
  const srcIdx = srcList.indexOf(cur);
  if (srcIdx >= 0) srcList.splice(srcIdx, 1);

  const moved = {
    ...cur,
    when: targetLayer,
    enabled: targetLayer !== 'none',
    stop_on_loss: supportsStopOnLoss(targetLayer) ? !!cur.stop_on_loss : false,
  };
  const destList = groups[targetLayer];
  const idx = Math.max(0, Math.min(Number.isFinite(insertIndex) ? insertIndex : destList.length, destList.length));
  destList.splice(idx, 0, moved);

  const next = flattenGroups(groups);
  const changed = next.length !== entries.length || next.some((e, i) => (
    entryKey(e) !== entryKey(entries[i])
    || e.when !== entries[i].when
    || !!e.stop_on_loss !== !!entries[i].stop_on_loss
  ));
  return { entries: changed ? next : entries, changed };
}

export function setEntryStopOnLoss(entries, key, enabled) {
  let changed = false;
  const next = (entries || []).map((e) => {
    if (entryKey(e) !== key) return e;
    const val = supportsStopOnLoss(e.when) ? !!enabled : false;
    if (!!e.stop_on_loss === val) return e;
    changed = true;
    return { ...e, stop_on_loss: val };
  });
  return { entries: changed ? next : entries, changed };
}

// Move an entry up (`dir < 0`) or down (`dir > 0`), crossing layer boundaries
// when reaching the top or bottom of its current layer.
export function nudgeEntry(entries, key, dir) {
  const layers = visibleLayers(entries);
  const groups = groupByLayer(entries);
  const li = layers.findIndex((l) => groups[l.id].some((e) => entryKey(e) === key));
  if (li < 0) return { entries, changed: false };

  const layerId = layers[li].id;
  const list = groups[layerId];
  const idx = list.findIndex((e) => entryKey(e) === key);

  if (dir < 0) {
    if (idx > 0) return moveEntryToLayer(entries, key, layerId, idx - 1);
    if (li > 0) return moveEntryToLayer(entries, key, layers[li - 1].id, Infinity);
    return { entries, changed: false };
  }
  if (dir > 0) {
    if (idx < list.length - 1) return moveEntryToLayer(entries, key, layerId, idx + 1);
    if (li < layers.length - 1) return moveEntryToLayer(entries, key, layers[li + 1].id, 0);
    return { entries, changed: false };
  }
  return { entries, changed: false };
}

export function removeEntryByKey(entries, key) {
  return (entries || []).filter((e) => entryKey(e) !== key);
}

// Serialize only active layers (boot -> wifi -> wireguard -> meshtastic) for
// `launch.set`. `No Autostart` items are omitted so LAUNCH_MAX (16) is never
// wasted on disabled modules. Validates and includes `gates_cfg` when provided.
export function buildSavePayload(entries, gatesCfg) {
  const groups = groupByLayer(entries);
  const active = [];
  for (const layer of ACTIVE_ORDER) {
    for (const e of groups[layer]) {
      active.push({
        kind: e.kind,
        name: e.name,
        when: layer,
        enabled: true,
        stop_on_loss: supportsStopOnLoss(layer) ? !!e.stop_on_loss : false,
      });
    }
  }
  if (active.length > LAUNCH_MAX) {
    return { error: `At most ${LAUNCH_MAX} autostart entries can be saved.` };
  }
  if (gatesCfg !== undefined && gatesCfg !== null) {
    const check = validateGatesCfg(gatesCfg);
    if (!check.ok) return { error: check.error };
  }
  const nonBoot = new Set(active.map((e) => e.when).filter((w) => w !== 'boot'));
  const when = nonBoot.size === 1 ? [...nonBoot][0] : 'wifi';
  const payload = { when, entries: active };
  if (gatesCfg !== undefined && gatesCfg !== null) {
    payload.gates_cfg = normalizeGatesCfg(gatesCfg);
  }
  return { payload };
}

// Legacy list helpers kept exported for compatibility.
export function moveEntry(entries, index, dir) {
  const j = index + dir;
  if (index < 0 || index >= entries.length || j < 0 || j >= entries.length) return entries;
  const next = entries.slice();
  const [row] = next.splice(index, 1);
  next.splice(j, 0, row);
  return next;
}

export function removeEntry(entries, index) {
  if (index < 0 || index >= entries.length) return entries;
  return entries.filter((_, i) => i !== index);
}

// PEX modules from pex.installed, plus Lua scripts only when this board
// runs them. `files` is that board's lua/ listing. A board without the
// script module must not be offered another board's scripts.
export function startupChoices(info, installed, files) {
  const rows = [];
  for (const m of installed || []) {
    if (m?.name && NAME.test(m.name)) rows.push({ kind: 'pex', name: m.name });
  }
  if (!luaShown(info)) return rows;
  for (const f of files || []) {
    if (f.dir || !/^[^/]+\.lua(\.gz)?$/i.test(f.name || '')) continue;
    const name = f.name.replace(/\.lua(\.gz)?$/i, '');
    if (NAME.test(name)) rows.push({ kind: 'lua', name });
  }
  return rows;
}

// A new row, or { error }. The same name once, whatever its kind.
export function addEntry(entries, kind, name, when = 'wifi') {
  if (kind !== 'pex' && kind !== 'lua') return { error: 'Pick a PEX app or a Lua script.' };
  if (!NAME.test(name || '')) return { error: 'The name is letters, digits, underscore or dash.' };
  if (entries.some((e) => e.name === name)) return { error: `${name} is already in the list.` };
  if (entries.length >= LAUNCH_MAX) return { error: `The list holds ${LAUNCH_MAX} entries.` };
  const layer = ALL_LAYERS.has(when) ? when : 'wifi';
  return {
    entries: entries.concat([{
      kind,
      name,
      when: layer,
      enabled: layer !== 'none',
      stop_on_loss: false,
    }]),
  };
}

export class StartupSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-startup', 5000);
    this._errBackoff = 0;
    const wifiOpts = WIFI_DETECT_MODES.map((m) => `<option value="${m.id}">${m.label}</option>`).join('');
    const wgOpts = WG_DETECT_MODES.map((m) => `<option value="${m.id}">${m.label}</option>`).join('');
    const d = makeSection(this.id, 'Startup', `
      <div class="launch-sum"></div>
      <div class="dim launch-note"></div>
      <div class="row launch-actions"></div>
      <div class="launch-layers"></div>
      <details class="launch-gates-cfg">
        <summary>Trigger detection &amp; timeouts</summary>
        <div class="launch-gates-body">
          <div class="launch-gate-group" data-gate="wifi">
            <div class="launch-gate-group-title">Wi-Fi Connect</div>
            <div class="launch-gate-fields">
              <label class="launch-gate-field launch-gate-wide">
                <span>Detection</span>
                <select data-gate="wifi" data-field="detect">${wifiOpts}</select>
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wifi">
                <span>ICMP target IP</span>
                <input type="text" inputmode="decimal" spellcheck="false" autocomplete="off" placeholder="Auto (Wi-Fi gateway)" data-gate="wifi" data-field="probe_ip">
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wifi">
                <span>Ping interval (s)</span>
                <input type="number" min="1" max="300" step="1" data-gate="wifi" data-field="probe_interval_ms">
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wifi">
                <span>Ping timeout (s)</span>
                <input type="number" min="0.2" max="30" step="0.1" data-gate="wifi" data-field="probe_timeout_ms">
              </label>
              <label class="launch-gate-field">
                <span>Connect debounce (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wifi" data-field="up_ms">
              </label>
              <label class="launch-gate-field">
                <span>Disconnect timeout (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wifi" data-field="down_ms">
              </label>
              <label class="launch-gate-field">
                <span>Restart cooldown (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wifi" data-field="cooldown_ms">
              </label>
            </div>
          </div>
          <div class="launch-gate-group" data-gate="wireguard">
            <div class="launch-gate-group-title">WireGuard Connect</div>
            <div class="launch-gate-fields">
              <label class="launch-gate-field launch-gate-wide">
                <span>Detection</span>
                <select data-gate="wireguard" data-field="detect">${wgOpts}</select>
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wireguard">
                <span>ICMP target IP</span>
                <input type="text" inputmode="decimal" spellcheck="false" autocomplete="off" placeholder="Auto (tunnel probe IP)" data-gate="wireguard" data-field="probe_ip">
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wireguard">
                <span>Ping interval (s)</span>
                <input type="number" min="1" max="300" step="1" data-gate="wireguard" data-field="probe_interval_ms">
              </label>
              <label class="launch-gate-field launch-gate-icmp" data-icmp-gate="wireguard">
                <span>Ping timeout (s)</span>
                <input type="number" min="0.2" max="30" step="0.1" data-gate="wireguard" data-field="probe_timeout_ms">
              </label>
              <label class="launch-gate-field">
                <span>Connect debounce (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wireguard" data-field="up_ms">
              </label>
              <label class="launch-gate-field">
                <span>Disconnect timeout (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wireguard" data-field="down_ms">
              </label>
              <label class="launch-gate-field">
                <span>Restart cooldown (s)</span>
                <input type="number" min="0" max="3600" step="1" data-gate="wireguard" data-field="cooldown_ms">
              </label>
            </div>
          </div>
          <div class="launch-gates-err err"></div>
          <div class="launch-gates-actions"></div>
        </div>
      </details>
      <div class="dim launch-foot">Saving writes cfg/launch.json and takes effect on the next reboot. Active trigger layers hold up to ${LAUNCH_MAX} entries total.</div>`);
    this._sum = d.querySelector('.launch-sum');
    this._note = d.querySelector('.launch-note');
    this._layersEl = d.querySelector('.launch-layers');
    this._gatesCfgEl = d.querySelector('.launch-gates-cfg');
    this._gatesErrEl = d.querySelector('.launch-gates-err');

    this._entries = [];
    this._gatesCfg = defaultGatesCfg();
    this._installed = null;
    this._status = null;
    this._dirty = false;
    this._got = false;
    this._info = null;
    this._loadGen = 0;
    this._dragging = null;
    this._pendingPaint = false;
    this._lastSig = '';

    const acts = d.querySelector('.launch-actions');
    this._saveBtn = button('Save', () => this.save());
    this._saveBtn.classList.add('launch-save');
    this._nowBtn = button('Launch now', () => this.now());
    this._nowBtn.classList.add('launch-now');
    this._dirtyBadge = document.createElement('span');
    this._dirtyBadge.className = 'launch-dirty';
    this._dirtyBadge.textContent = 'Unsaved changes';
    this._dirtyBadge.hidden = true;
    acts.append(this._saveBtn, this._nowBtn, this._dirtyBadge);

    const gateActs = d.querySelector('.launch-gates-actions');
    this._resetGatesBtn = button('Reset defaults', () => this._resetGatesCfg());
    this._resetGatesBtn.classList.add('launch-gates-reset');
    gateActs.append(this._resetGatesBtn);

    this._bindInteractions();
    this._bindGatesCfg();
    this._paintGatesCfg();
    this._paint();
  }

  onConnect() {
    this._got = false;
    this._errBackoff = 0;
    this.every = 5000;
    this._loadGen += 1;
    this._installed = null;
    this.soon();
  }

  // The device changed. Drop the previous board's rows and installed cache.
  onDevice(info) {
    this._info = info;
    this._got = false;
    this._errBackoff = 0;
    this.every = 5000;
    this._dirty = false;
    this._status = null;
    this._installed = null;
    this._entries = [];
    this._gatesCfg = defaultGatesCfg();
    this._dragging = null;
    this._pendingPaint = false;
    this._lastSig = '';
    this._loadGen += 1;
    setNote(this._note, '');
    this._paintGatesCfg();
    this._paint();
    this.soon();
  }

  _startedMap() {
    const map = new Map();
    if (this._status && Array.isArray(this._status.entries)) {
      for (const e of this._status.entries) {
        if (e?.name && typeof e.started === 'boolean') {
          map.set(`${e.kind === 'lua' ? 'lua' : 'pex'}:${e.name}`, e.started);
        }
      }
    }
    return map;
  }

  _updateDirtyUI() {
    this._saveBtn.classList.toggle('is-dirty', this._dirty);
    this._dirtyBadge.hidden = !this._dirty;
  }

  _syncIcmpVisibility() {
    for (const gate of ['wifi', 'wireguard']) {
      const showIcmp = this._gatesCfg[gate]?.detect === 'icmp';
      for (const row of this._gatesCfgEl.querySelectorAll(`[data-icmp-gate="${gate}"]`)) {
        row.hidden = !showIcmp;
        const ctrl = row.querySelector('input, select');
        if (ctrl) ctrl.disabled = !showIcmp;
      }
    }
  }

  _updateGateValidationUI() {
    const check = validateGatesCfg(this._gatesCfg);
    this._gatesErrEl.textContent = check.ok ? '' : check.error;
    for (const gate of ['wifi', 'wireguard']) {
      const ipInput = this._gatesCfgEl.querySelector(`input[data-gate="${gate}"][data-field="probe_ip"]`);
      if (ipInput) {
        ipInput.classList.toggle('is-invalid', !isValidProbeIp(this._gatesCfg[gate]?.probe_ip));
      }
    }
  }

  _paintGatesCfg() {
    for (const ctrl of this._gatesCfgEl.querySelectorAll('[data-gate][data-field]')) {
      const gate = ctrl.dataset.gate;
      const field = ctrl.dataset.field;
      const cfg = this._gatesCfg[gate];
      if (!cfg) continue;
      if (field === 'detect' || field === 'probe_ip') {
        ctrl.value = cfg[field] ?? '';
      } else {
        const [min, max] = FIELD_BOUNDS[field] || [GATE_MS_MIN, GATE_MS_MAX];
        ctrl.value = String(msToSec(cfg[field], DEFAULT_GATES_CFG[gate][field], min, max));
      }
    }
    this._syncIcmpVisibility();
    this._updateGateValidationUI();
  }

  _resetGatesCfg() {
    this._gatesCfg = defaultGatesCfg();
    this._dirty = true;
    this._paintGatesCfg();
    this._updateDirtyUI();
    setNote(this._note, '');
  }

  _bindGatesCfg() {
    const apply = (ctrl, normalizeInput) => {
      const gate = ctrl.dataset.gate;
      const field = ctrl.dataset.field;
      if (!gate || !field || !this._gatesCfg[gate]) return;
      if (field === 'detect') {
        this._gatesCfg[gate].detect = ctrl.value;
        this._syncIcmpVisibility();
      } else if (field === 'probe_ip') {
        this._gatesCfg[gate].probe_ip = normalizeInput ? ctrl.value.trim() : ctrl.value;
        if (normalizeInput) ctrl.value = this._gatesCfg[gate].probe_ip;
        this._updateGateValidationUI();
      } else {
        const [min, max] = FIELD_BOUNDS[field] || [GATE_MS_MIN, GATE_MS_MAX];
        const ms = secToMs(ctrl.value, DEFAULT_GATES_CFG[gate][field], min, max);
        this._gatesCfg[gate][field] = ms;
        if (normalizeInput) {
          ctrl.value = String(msToSec(ms, DEFAULT_GATES_CFG[gate][field], min, max));
        }
      }
      this._dirty = true;
      this._updateDirtyUI();
    };
    this._gatesCfgEl.addEventListener('input', (e) => {
      const ctrl = e.target.closest?.('input[data-gate][data-field]');
      if (!ctrl) return;
      apply(ctrl, false);
    });
    this._gatesCfgEl.addEventListener('change', (e) => {
      const ctrl = e.target.closest?.('[data-gate][data-field]');
      if (!ctrl) return;
      apply(ctrl, true);
    });
  }

  _renderSignature(layers, groups, startedMap) {
    const parts = [];
    for (const l of layers) {
      const gate = layerGateState(this._status, l.id) || '';
      const rtt = layerGateRttMs(this._status, l.id);
      parts.push(`L:${l.id}:${gate}:${rtt ?? ''}`);
      for (const e of groups[l.id]) {
        const key = entryKey(e);
        const st = l.active ? startedMap.get(key) : '';
        parts.push(`${key}:${e.installed === false ? '0' : '1'}:${e.stop_on_loss ? '1' : '0'}:${st === undefined ? '' : st}`);
      }
    }
    return parts.join('|');
  }

  _schedulePaint(focusTarget = null) {
    this._updateDirtyUI();
    if (this._dragging) {
      this._pendingPaint = true;
      return;
    }
    this._paint(focusTarget);
  }

  _paint(focusTarget = null) {
    this._pendingPaint = false;
    this._updateDirtyUI();

    const layers = visibleLayers(this._entries);
    const groups = groupByLayer(this._entries);
    const startedMap = this._startedMap();
    const sig = this._renderSignature(layers, groups, startedMap);
    if (!focusTarget && sig === this._lastSig) return;
    this._lastSig = sig;

    const frag = document.createDocumentFragment();
    layers.forEach((layer, li) => {
      const items = groups[layer.id];
      const sec = document.createElement('section');
      sec.className = 'launch-layer';
      sec.dataset.layer = layer.id;

      const head = document.createElement('div');
      head.className = 'launch-layer-head';

      const title = document.createElement('span');
      title.className = 'launch-layer-title';
      title.textContent = layer.title;

      const count = document.createElement('span');
      count.className = 'launch-layer-count';
      count.textContent = String(items.length);

      head.append(title, count);

      const gate = layerGateState(this._status, layer.id);
      if (gate) {
        const rtt = layerGateRttMs(this._status, layer.id);
        const pill = document.createElement('span');
        pill.className = `launch-gate is-${gate}`;
        pill.textContent = formatGatePillText(gate, rtt);
        if (GATE_TITLES[gate]) {
          pill.title = rtt !== null ? `${GATE_TITLES[gate]} (last ICMP RTT: ${rtt} ms)` : GATE_TITLES[gate];
        }
        head.append(pill);
      }

      const desc = document.createElement('div');
      desc.className = 'launch-layer-desc';
      desc.textContent = layer.desc;

      const list = document.createElement('ol');
      list.className = 'launch-list';
      list.dataset.layer = layer.id;
      list.setAttribute('aria-label', layer.title);

      if (!items.length) {
        const empty = document.createElement('li');
        empty.className = 'launch-empty';
        empty.textContent = layer.active
          ? 'Drop modules or scripts here'
          : (this._installed === null ? 'Discovering installed modules…' : 'All installed modules are set to autostart');
        list.append(empty);
      } else {
        const showStopOnLoss = supportsStopOnLoss(layer.id);
        items.forEach((e, idx) => {
          const key = entryKey(e);
          const liEl = document.createElement('li');
          liEl.className = 'launch-card';
          liEl.draggable = true;
          liEl.dataset.key = key;
          liEl.dataset.kind = e.kind;
          liEl.dataset.name = e.name;
          liEl.dataset.layer = layer.id;

          const mainRow = document.createElement('div');
          mainRow.className = 'launch-card-main';

          const handle = document.createElement('span');
          handle.className = 'launch-handle';
          handle.setAttribute('aria-hidden', 'true');
          handle.textContent = '⋮⋮';

          const kind = document.createElement('span');
          kind.className = `launch-kind launch-kind-${e.kind === 'lua' ? 'lua' : 'pex'}`;
          kind.textContent = e.kind === 'lua' ? 'Lua' : 'PEX';

          const name = document.createElement('span');
          name.className = 'launch-name';
          name.textContent = e.name;
          name.title = e.name;

          mainRow.append(handle, kind, name);

          if (this._installed !== null && e.installed === false) {
            const miss = document.createElement('span');
            miss.className = 'launch-missing';
            miss.textContent = '(not installed)';
            mainRow.append(miss);
          }

          if (layer.active) {
            const started = startedMap.get(key);
            if (started === true || started === false) {
              const pill = document.createElement('span');
              pill.className = `launch-pill ${started ? 'is-started' : 'is-waiting'}`;
              pill.textContent = started ? 'started' : 'waiting';
              mainRow.append(pill);
            }
          }

          const btns = document.createElement('span');
          btns.className = 'launch-btns';

          const upDisabled = li === 0 && idx === 0;
          const upBtn = document.createElement('button');
          upBtn.type = 'button';
          upBtn.className = 'pane-btn launch-mv';
          upBtn.dataset.do = 'up';
          upBtn.disabled = upDisabled;
          upBtn.textContent = '▲';
          upBtn.setAttribute('aria-label', `Move ${e.name} up`);
          upBtn.title = idx === 0 && li > 0 ? `Move to ${layers[li - 1].title}` : 'Move up';

          const downDisabled = li === layers.length - 1 && idx === items.length - 1;
          const downBtn = document.createElement('button');
          downBtn.type = 'button';
          downBtn.className = 'pane-btn launch-mv';
          downBtn.dataset.do = 'down';
          downBtn.disabled = downDisabled;
          downBtn.textContent = '▼';
          downBtn.setAttribute('aria-label', `Move ${e.name} down`);
          downBtn.title = idx === items.length - 1 && li < layers.length - 1
            ? `Move to ${layers[li + 1].title}`
            : 'Move down';

          btns.append(upBtn, downBtn);

          if (this._installed !== null && e.installed === false) {
            const rmBtn = document.createElement('button');
            rmBtn.type = 'button';
            rmBtn.className = 'pane-btn launch-mv launch-rm';
            rmBtn.dataset.do = 'remove';
            rmBtn.textContent = '✕';
            rmBtn.setAttribute('aria-label', `Remove ${e.name}`);
            rmBtn.title = 'Remove uninstalled entry';
            btns.append(rmBtn);
          }

          mainRow.append(btns);
          liEl.append(mainRow);

          if (showStopOnLoss) {
            const optsRow = document.createElement('div');
            optsRow.className = 'launch-card-opts';
            const lbl = document.createElement('label');
            lbl.className = 'launch-drop-opt';
            lbl.title = STOP_ON_LOSS_TITLE;
            const chk = document.createElement('input');
            chk.type = 'checkbox';
            chk.className = 'launch-stop-loss';
            chk.checked = e.stop_on_loss === true;
            const txt = document.createElement('span');
            txt.textContent = 'Unload on drop';
            lbl.append(chk, txt);
            optsRow.append(lbl);
            liEl.append(optsRow);
          }

          list.append(liEl);
        });
      }

      sec.append(head, desc, list);
      frag.append(sec);
    });

    this._layersEl.replaceChildren(frag);

    if (focusTarget?.key) {
      const card = [...this._layersEl.querySelectorAll('.launch-card')]
        .find((c) => c.dataset.key === focusTarget.key);
      if (card) {
        const preferred = card.querySelector(`[data-do="${focusTarget.action}"]`);
        const target = preferred && !preferred.disabled
          ? preferred
          : card.querySelector('button:not(:disabled)');
        target?.focus();
      }
    }
  }

  _clearDragMarks() {
    for (const el of this._layersEl.querySelectorAll('.drag-over, .launch-drop-before, .launch-drop-after, .launch-drop-end')) {
      el.classList.remove('drag-over', 'launch-drop-before', 'launch-drop-after', 'launch-drop-end');
    }
  }

  _dropTarget(layerEl, clientY) {
    const listEl = layerEl.querySelector('.launch-list');
    const cards = [...listEl.querySelectorAll('.launch-card')]
      .filter((c) => c.dataset.key !== this._dragging);
    const before = cards.find((c) => {
      const rect = c.getBoundingClientRect();
      return clientY < rect.top + rect.height / 2;
    });
    const index = before ? cards.indexOf(before) : cards.length;
    return { listEl, cards, before, index };
  }

  _bindInteractions() {
    // Per-card "Unload on drop" toggle
    this._layersEl.addEventListener('change', (e) => {
      const chk = e.target.closest?.('input.launch-stop-loss');
      if (!chk) return;
      const card = chk.closest('.launch-card');
      if (!card) return;
      const res = setEntryStopOnLoss(this._entries, card.dataset.key, chk.checked);
      if (res.changed) {
        this._entries = res.entries;
        this._dirty = true;
        this._lastSig = this._renderSignature(
          visibleLayers(this._entries),
          groupByLayer(this._entries),
          this._startedMap(),
        );
        this._updateDirtyUI();
      }
    });

    // Accessible click buttons (▲ / ▼ / ✕)
    this._layersEl.addEventListener('click', (e) => {
      const btn = e.target.closest('button[data-do]');
      if (!btn || btn.disabled) return;
      const card = btn.closest('.launch-card');
      if (!card) return;
      const key = card.dataset.key;
      const action = btn.dataset.do;
      if (action === 'remove') {
        this._entries = removeEntryByKey(this._entries, key);
        this._dirty = true;
        setNote(this._note, '');
        this._paint();
        return;
      }
      const dir = action === 'up' ? -1 : 1;
      const res = nudgeEntry(this._entries, key, dir);
      if (res.error) {
        setNote(this._note, res.error, true);
        return;
      }
      if (res.changed) {
        this._entries = res.entries;
        this._dirty = true;
        setNote(this._note, '');
        this._paint({ key, action });
      }
    });

    // HTML5 Drag-and-Drop across and within layers
    this._layersEl.addEventListener('dragstart', (e) => {
      if (e.target.closest?.('button, input, label, select')) {
        e.preventDefault();
        return;
      }
      const card = e.target.closest?.('.launch-card');
      if (!card) return;
      this._dragging = card.dataset.key;
      card.classList.add('dragging');
      if (e.dataTransfer) {
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/plain', this._dragging);
      }
    });

    this._layersEl.addEventListener('dragover', (e) => {
      if (!this._dragging) return;
      const layerEl = e.target.closest?.('.launch-layer');
      if (!layerEl) return;
      e.preventDefault();
      if (e.dataTransfer) e.dataTransfer.dropEffect = 'move';
      this._clearDragMarks();
      layerEl.classList.add('drag-over');
      const { listEl, cards, before } = this._dropTarget(layerEl, e.clientY);
      if (before) before.classList.add('launch-drop-before');
      else if (cards.length) cards[cards.length - 1].classList.add('launch-drop-after');
      else listEl.classList.add('launch-drop-end');
    });

    this._layersEl.addEventListener('dragleave', (e) => {
      if (!this._dragging) return;
      if (!this._layersEl.contains(e.relatedTarget)) {
        this._clearDragMarks();
      }
    });

    this._layersEl.addEventListener('drop', (e) => {
      if (!this._dragging) return;
      const layerEl = e.target.closest?.('.launch-layer');
      if (!layerEl) return;
      e.preventDefault();
      const key = this._dragging;
      const targetLayer = layerEl.dataset.layer;
      const { index } = this._dropTarget(layerEl, e.clientY);
      this._dragging = null;
      this._clearDragMarks();
      for (const n of this._layersEl.querySelectorAll('.dragging')) n.classList.remove('dragging');

      const res = moveEntryToLayer(this._entries, key, targetLayer, index);
      if (res.error) {
        setNote(this._note, res.error, true);
        if (this._pendingPaint) this._paint();
        return;
      }
      if (res.changed) {
        this._entries = res.entries;
        this._dirty = true;
        setNote(this._note, '');
        this._paint();
      } else if (this._pendingPaint) {
        this._paint();
      }
    });

    this._layersEl.addEventListener('dragend', () => {
      this._dragging = null;
      this._clearDragMarks();
      for (const n of this._layersEl.querySelectorAll('.dragging')) n.classList.remove('dragging');
      if (this._pendingPaint) this._paint();
    });
  }

  async _loadInstalled() {
    const gen = this._loadGen;
    const showLua = luaShown(this._info);
    const instP = this.ws.call('pex.installed').catch(() => null);
    const luaP = showLua
      ? import('../fs.js').then((fs) => fs.list('lua')).catch(() => null)
      : Promise.resolve(null);
    const [inst, lua] = await Promise.all([instP, luaP]);
    if (gen !== this._loadGen) return;
    if (!inst && (!showLua || !lua)) return;
    this._installed = startupChoices(this._info, inst?.modules, lua?.files);
    this._entries = mergeInstalledEntries(this._entries, this._installed);
    this._schedulePaint();
  }

  async save() {
    this._updateGateValidationUI();
    const built = buildSavePayload(this._entries, this._gatesCfg);
    if (built.error) {
      setNote(this._note, built.error, true);
      if (this._gatesErrEl.textContent) this._gatesCfgEl.open = true;
      return;
    }
    try {
      await this.ws.call('launch.set', built.payload);
      this._dirty = false;
      this._entries = this._entries.filter((e) => e.when !== 'none' || e.installed !== false);
      setNote(this._note, 'Saved. The list starts on the next reboot.');
      this._lastSig = '';
      this._paint();
      this.soon();
    } catch (e) {
      setNote(this._note, e.message, true);
    }
  }

  async now() {
    try {
      const r = await this.ws.call('launch.now');
      setNote(this._note, r.started ? 'Starting the list on this boot.'
        : r.reason === 'done' ? 'The list has already been started this boot.'
        : r.reason === 'watchdog' ? 'This boot followed a watchdog reset, so the list stays idle.'
        : r.reason === 'safe' ? 'This boot is safe mode, so the list stays idle.'
        : 'The list stays idle.');
    } catch (e) {
      setNote(this._note, e.message, true);
    }
    this.soon();
  }

  async poll() {
    const st = await this.ws.call('launch.status').catch((e) => ({
      error: e.message,
      unknownOp: e?.code === 'unknown_op' || e?.code === 'unsupported' || /unknown_op|unknown op/i.test(String(e?.message || '')),
    }));
    this._sum.textContent = bootSummary(st);
    if (st.error) {
      if (st.unknownOp) {
        this.every = Infinity;
      } else {
        const steps = [5000, 10000, 30000, 60000];
        this.every = steps[Math.min(this._errBackoff || 0, steps.length - 1)];
        this._errBackoff = (this._errBackoff || 0) + 1;
      }
      return;
    }
    this._errBackoff = 0;
    this._status = st;
    // Post-boot once done or skipped, stop polling; still refreshes on expand + save/now.
    this.every = (st.phase === 'done' || st.phase === 'skipped') ? Infinity : 5000;
    if (!this._dirty && !this._got && Array.isArray(st.entries)) {
      const normalized = normalizeStatusEntries(st);
      this._entries = mergeInstalledEntries(normalized, this._installed);
      this._gatesCfg = normalizeGatesCfg(st.gates_cfg);
      this._paintGatesCfg();
      this._got = true;
      if (st.source === 'fallback') {
        setNote(this._note, 'This boot is using the previous autostart files. Saving writes cfg/launch.json.');
      }
    }
    this._schedulePaint();
    if (this._installed === null) this._loadInstalled().catch(() => {});
  }
}
