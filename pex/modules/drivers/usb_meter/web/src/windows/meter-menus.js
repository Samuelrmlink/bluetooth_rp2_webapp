// Shared Data & Logging menu builders and multi-meter-safe action handlers
// used by both UsbMeterReadoutWindow and UsbMeterGraphWindow so both windows
// expose identical MenuBar semantics without duplicating logic.

import { askConfirm } from '../../../../../../../web/js/controls/confirm.js';
import { toast } from '../host-deps.js';

export function sourceDisplayLabel(s) {
  if (!s) return '(none)';
  if (s.kind === 'meter') {
    return `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`;
  }
  return `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`;
}

export function buildDataMenuSpec({ includeResetWh = false } = {}) {
  const items = [
    { sub: 'meters', label: 'Meter', open: false, items: [] },
    { sub: 'rates', label: 'Sample Rate', open: false, items: [] },
    '-',
    { act: 'stream-start', label: 'Start Sampling', icon: 'run', short: 'Start' },
    { act: 'stream-pause', label: 'Pause Sampling', icon: 'stop', short: 'Pause' },
  ];
  if (includeResetWh) {
    items.push('-', { act: 'reset-wh', label: 'Reset Wh…', danger: true, short: 'Reset Wh' });
  }
  return {
    id: 'data',
    label: 'Data',
    title: 'Meter selection, sample rate, and streaming control',
    items,
  };
}

export function buildLoggingMenuSpec({ includeResetWh = false } = {}) {
  const items = [
    { act: 'rec-toggle', label: 'Start Recording', icon: 'run', short: 'Rec' },
    { act: 'rec-stop', label: 'Stop & Save Recording', icon: 'stop', short: 'Stop Rec' },
    { act: 'rec-restart', label: 'Restart Recording…', danger: true, short: 'Restart Rec' },
  ];
  if (includeResetWh) {
    items.push('-', { act: 'reset-wh', label: 'Reset Wh…', danger: true, short: 'Reset Wh' });
  }
  items.push('-', { act: 'open-log', label: 'Manage Logs & Browser Cache…', short: 'Logs' });
  return {
    id: 'logging',
    label: 'Logging',
    title: 'SD card recording, restart, and log manager',
    items,
  };
}

export function buildMetersSubmenuItems(store, cur, { metersOnly = false } = {}) {
  const sources = (store.allSources() || []).filter((s) => !metersOnly || s.kind === 'meter');
  if (!sources.length) {
    return [{ act: 'src:none', label: 'No meters connected', disabled: true }];
  }
  return sources.map((s) => ({
    act: `src:${s.id}`,
    label: sourceDisplayLabel(s),
    radio: 'meter',
    checked: cur?.id === s.id,
  }));
}

// Each rate item encodes the exact target meter devId (`rate:<devId>:<sps>`) so
// selecting a rate ALWAYS targets the meter selected in the UI — never another
// meter, even when client & server state are temporarily out of sync.
export function buildRatesSubmenuItems(cur) {
  const usable = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);
  const devId = usable ? cur.devId : 0;
  const rates = usable && cur.desc.rates?.length ? cur.desc.rates : [2, 10, 50, 1000];
  return rates.map((r) => ({
    act: `rate:${devId}:${r}`,
    label: `${r} SPS`,
    radio: 'rate',
    checked: usable && Number(cur.desc.sps) === Number(r),
    disabled: !usable,
  }));
}

export function parseRateAction(act) {
  if (typeof act !== 'string' || !act.startsWith('rate:')) return null;
  const parts = act.slice(5).split(':');
  if (parts.length === 2) {
    const devId = Number(parts[0]);
    const sps = Number(parts[1]);
    if (Number.isFinite(devId) && devId > 0 && Number.isFinite(sps) && sps > 0) return { devId, sps };
    return null;
  }
  const sps = Number(parts[0]);
  return Number.isFinite(sps) && sps > 0 ? { devId: 0, sps } : null;
}

export function populateSharedMeterStates(states, store, cur) {
  const isMeter = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);
  const streaming = isMeter && !!cur.desc.streaming;
  const rs = isMeter ? (cur.desc.recState || 'stopped') : 'stopped';

  for (const src of store.allSources()) {
    states.set(`src:${src.id}`, { checked: cur?.id === src.id });
  }
  const devId = isMeter ? cur.devId : 0;
  const rates = isMeter && cur.desc.rates?.length ? cur.desc.rates : [2, 10, 50, 1000];
  for (const r of rates) {
    const st = { disabled: !isMeter, checked: isMeter && Number(cur.desc.sps) === Number(r) };
    states.set(`rate:${devId}:${r}`, st);
    states.set(`rate:${r}`, st);
  }
  states.set('stream-start', { disabled: !isMeter || streaming });
  states.set('stream-pause', { disabled: !isMeter || !streaming });

  states.set('rec-toggle', {
    disabled: !isMeter,
    label: rs === 'recording' ? 'Pause Recording' : (rs === 'paused' ? 'Resume Recording' : 'Start Recording'),
  });
  states.set('rec-stop', { disabled: !isMeter || rs === 'stopped' });
  states.set('rec-restart', { disabled: !isMeter });
  states.set('reset-wh', { disabled: !isMeter });
}

export async function handleSharedMeterAction(act, {
  store,
  app,
  cur,
  confirm = null,
  onSourceSelected = null,
  onSynced = null,
} = {}) {
  const doConfirm = confirm || ((opts) => (app?.ui?.confirm ? app.ui.confirm(opts) : askConfirm(app, opts)));
  const isMeter = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);

  if (act === 'open-log') {
    store.openLogDialog(cur);
    return true;
  }
  if (act === 'open-export') {
    store.openExportDialog(cur, { isCurrentGraph: true });
    return true;
  }
  if (act.startsWith('src:')) {
    const id = act.slice(4);
    if (id === 'none') return true;
    store.selectSource(id);
    onSourceSelected?.(id);
    return true;
  }
  if (act.startsWith('rate:')) {
    const parsed = parseRateAction(act);
    if (!parsed) return true;
    // Always target the currently selected meter in the UI (falling back to the
    // explicit devId encoded on the menu item if matching); never apply to an
    // unselected meter.
    const activeDevId = isMeter ? cur.devId : 0;
    const targetDevId = (parsed.devId > 0 && activeDevId === parsed.devId)
      ? parsed.devId
      : activeDevId;
    if (!targetDevId) return true;
    const targetMeter = store.meters.get(targetDevId);
    if (!targetMeter || targetMeter.desc.isBootloader) return true;
    try {
      await store.control(targetDevId, 'set_rate', { sps: parsed.sps });
      store.refreshAll();
    } catch {}
    onSynced?.();
    return true;
  }
  if (act === 'stream-start') {
    if (!isMeter) return true;
    try {
      await store.control(cur.devId, 'start', { sps: cur.desc.sps || 10 });
      store.refreshAll();
    } catch {}
    onSynced?.();
    return true;
  }
  if (act === 'stream-pause') {
    if (!isMeter) return true;
    try {
      await store.control(cur.devId, 'stop');
      store.refreshAll();
    } catch {}
    onSynced?.();
    return true;
  }
  if (act === 'rec-toggle') {
    if (!isMeter) return true;
    const rs = cur.desc.recState;
    const cmd = rs === 'recording' ? 'pause' : (rs === 'paused' ? 'resume' : 'start');
    try {
      await store.logControl(cur.devId, cmd);
    } catch (e) {
      toast?.(`Recording ${cmd} failed: ${e?.message || e}`);
    }
    onSynced?.();
    return true;
  }
  if (act === 'rec-stop') {
    if (!isMeter) return true;
    try {
      await store.logControl(cur.devId, 'stop');
    } catch (e) {
      toast?.(`Stop recording failed: ${e?.message || e}`);
    }
    onSynced?.();
    return true;
  }
  if (act === 'rec-restart') {
    if (!isMeter) return true;
    const ok = await doConfirm({
      title: 'Restart Recording',
      message: 'Stop the current SD recording session, reset Wh and graph, and start a brand-new recording session now?',
      ok: 'Restart Recording',
      danger: true,
    });
    if (!ok) return true;
    try {
      await store.logControl(cur.devId, 'restart');
    } catch (e) {
      toast?.(`Restart recording failed: ${e?.message || e}`);
    }
    onSynced?.();
    return true;
  }
  if (act === 'reset-wh') {
    if (!isMeter) return true;
    const ok = await doConfirm({
      title: 'Reset Energy Counter (Wh)',
      message: 'Reset the meter’s accumulated Energy (Wh) and Charge (Ah) counters to zero?',
      ok: 'Reset Wh',
      danger: true,
    });
    if (!ok) return true;
    store.control(cur.devId, 'energy_reset').catch(() => {});
    return true;
  }
  return false;
}
