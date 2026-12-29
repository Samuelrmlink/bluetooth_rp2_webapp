import { test } from 'node:test';
import assert from 'node:assert/strict';
import { classifyLogSource, CONSOLE_CATEGORIES } from '../../js/windows/console.js';
import { HW_SECTIONS } from '../../js/windows/hardware.js';

test('ConsoleWindow classifyLogSource routes firmware, network, storage, USB, and PEX module logs', () => {
  assert.deepEqual(classifyLogSource('app'), { kind: 'info', mod: '' });
  assert.deepEqual(classifyLogSource('bt'), { kind: 'bt', mod: '' });
  assert.deepEqual(classifyLogSource('lua'), { kind: 'lua', mod: '' });
  assert.deepEqual(classifyLogSource('pex'), { kind: 'pex', mod: '' });
  assert.deepEqual(classifyLogSource('pex:usb_meter'), { kind: 'pex', mod: 'usb_meter' });
  assert.deepEqual(classifyLogSource('pex:swd_rtt'), { kind: 'pex', mod: 'swd_rtt' });
  assert.deepEqual(classifyLogSource('wifi'), { kind: 'net', mod: '' });
  assert.deepEqual(classifyLogSource('wg'), { kind: 'net', mod: '' });
  assert.deepEqual(classifyLogSource('mdns'), { kind: 'net', mod: '' });
  assert.deepEqual(classifyLogSource('sd'), { kind: 'fs', mod: '' });
  assert.deepEqual(classifyLogSource('usbh'), { kind: 'usb', mod: '' });
  assert.deepEqual(CONSOLE_CATEGORIES.map((c) => c.id), ['info', 'bt', 'lua', 'pex', 'net', 'fs', 'usb']);
});

test('HardwareWindow HW_SECTIONS covers all 4 peripheral sections', () => {
  assert.deepEqual(HW_SECTIONS.map((s) => s.id), ['gpio', 'pio', 'adc', 'i2c']);
});
