// Anker portable power stations: the SOLIX C1000 family (A1761; A1753,
// A1770 and A1771 share its layout). Field names are the PEX model table's
// (pex/modules/drivers/anker_models.c), read off a decompiled app and
// verified field by field only as far as the notes there say.
//
// Controls that WRITE go through the driver's anker.set op. Each ships
// disabled (verified: false) until it has been changed on the bench C1000
// and the matching telemetry field seen to follow -- the model file's own
// rule for promoting a field.

export const css = 'plugin.css';

// The C1000 always reports bms_temp_major_c in °C on the wire; convert to °F
// when the device's temperature unit setting (temp_unit, tag dd) is imperial (1).
function formatTemp(c, sample) {
  const n = Number(c);
  if (!Number.isFinite(n)) return String(c);
  if (Number(sample?.temp_unit) === 1) return `${Math.round(n * 9 / 5 + 32)} °F`;
  return `${n} °C`;
}

export const controls = [
  { kind: 'readout', field: 'battery_pct', label: 'Battery', unit: '%' },
  { kind: 'readout', field: 'remaining_time_h', label: 'Remaining', unit: 'h', digits: 1 },
  { kind: 'readout', field: 'total_input_power_w', label: 'Input, total', unit: 'W' },
  { kind: 'readout', field: 'total_output_power_w', label: 'Output, total', unit: 'W' },
  { kind: 'readout', field: 'ac_output_power_w', label: 'AC output power', unit: 'W' },
  { kind: 'readout', field: 'ac_input_power_w', label: 'AC input power', unit: 'W' },
  { kind: 'readout', field: 'solar_input_power_w', label: 'DC input power', unit: 'W' },
  { kind: 'readout', field: 'bms_temp_major_c', label: 'Battery temperature', deps: ['temp_unit'], format: formatTemp },

  // Writable: the four setters whose payloads were captured from the app
  // (A1761 rows in anker_models.c). `verified` is set once a
  // change from here has been seen to move the matching telemetry field on
  // the bench C1000.
  { kind: 'switch', field: 'car_output_enabled', label: 'Car output', variant: 'inset', size: 'md', verified: true },
  // Verified 2026-09-30: off from here switched the outlet off (seen by the
  // owner; the network it powers dropped, so no telemetry got out). On was
  // switched by hand afterwards. Asks first: off can cut this gateway's link.
  { kind: 'switch', field: 'ac_output_enabled', label: 'AC output', variant: 'inset', size: 'md', verified: true,
    confirm: { 0: 'Switch the AC outlet OFF?\n\nEverything plugged into it loses power. If the gateway or its network is powered from it, this page loses the connection and the outlet must be switched back on at the C1000.' } },
  { kind: 'switch', field: 'screen_enabled', label: 'Display', variant: 'pill', verified: true },
  { kind: 'segmented', style: 'pill', field: 'ambient_light', label: 'Ambient light', verified: true,
    options: [
      { value: 0, label: 'Off' },
      { value: 1, label: 'Low' },
      { value: 2, label: 'Mid' },
      { value: 3, label: 'High' },
      { value: 4, label: 'SOS', tone: 'danger' },
    ] },
  // Shutoff timers: the output switches off when one runs out. Seconds on
  // the wire (0x0042 / 0x0043, read back on a2 / a3); 0 cancels. A sample
  // lands a second or two after the write, by when the timer has ticked, so
  // it confirms within `tolerance` seconds of what was sent.
  { kind: 'timer', field: 'ac_countdown_s', label: 'AC timer', max: 86400, tolerance: 20, verified: true,
    enabledWhen: (s) => (Number(s?.ac_output_enabled) ? true : 'AC output is off') },
  { kind: 'timer', field: 'car_countdown_s', label: 'DC timer', max: 86400, tolerance: 20, verified: true,
    enabledWhen: (s) => (Number(s?.car_output_enabled) ? true : 'DC output is off') },
  // 0x0044, u16 watts, captured by the owner 2026-10-01 (700 W); read back on d1.
  { kind: 'stepper', field: 'ac_charge_power_w', label: 'AC charge limit', unit: 'W', min: 100, max: 1300, step: 50,
    verified: true },
  // 0x005E, u8 (1 on, 0 off), captured via anker_sim 2026-12-24; read back on e5.
  // Can only be enabled on the C1000 while AC charging is active.
  { kind: 'switch', field: 'ultra_fast_charging', label: 'Ultra-fast charging', variant: 'track', size: 'sm', showLabel: false, verified: true },
  // 0x0045 (u16 min -> d2), 0x0046 (u16 s -> d3), 0x004C (u8 1..3 -> d9), 0x0050 (u8 0/1 -> dd).
  { kind: 'select', field: 'device_timeout_min', label: 'Device auto-off', verified: true,
    options: [[0, 'Never'], [30, '30 min'], [60, '1 h'], [120, '2 h'], [240, '4 h'], [360, '6 h'], [720, '12 h'], [1440, '24 h']] },
  { kind: 'select', field: 'screen_timeout_s', label: 'Screen timeout', verified: true,
    options: [[20, '20 s'], [30, '30 s'], [60, '1 min'], [300, '5 min'], [1800, '30 min']] },
  { kind: 'select', field: 'lcd_brightness', label: 'Screen brightness', verified: true,
    options: [[1, 'Low'], [2, 'Mid'], [3, 'High']] },
  { kind: 'select', field: 'temp_unit', label: 'Temperature unit', verified: true,
    options: [[0, '°C'], [1, '°F']] },
  // 0x0076 (f8[0]: 1 off / 2 on), 0x0077 (f8[1]: 1 off / 2 on), 0x0079 (f7 bit 0: 0/1);
  // verified via anker_sim active MITM 2026-12-25.
  { kind: 'switch', field: 'car_power_saving', label: 'Car power saving', variant: 'track', size: 'sm', showLabel: false, verified: true },
  { kind: 'switch', field: 'smart_ac_output', label: 'Smart AC output', variant: 'track', size: 'sm', showLabel: false, verified: true },
  { kind: 'switch', field: 'output_port_memory', label: 'Output port memory', variant: 'track', size: 'sm', showLabel: false, verified: true },
];

// A script op reports a refusal as a result carrying `error`, not as a
// failed call -- so it is turned into one here, or the control would sit
// pending until it timed out instead of saying why at once.
export async function write(ctx, control, value) {
  const r = await ctx.ws.call('anker.set', { device: ctx.device.addr, field: control.field, value });
  if (r && r.error) throw new Error(r.message || r.error);
  return r;
}
