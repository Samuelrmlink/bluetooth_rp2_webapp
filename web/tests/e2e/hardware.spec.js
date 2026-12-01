// The Hardware window draws what io.caps reports (docs/io-caps.md), and
// nothing the board does not have. The mock is a Pico 2 W here.
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

test('sections from io.caps: pins, PIO, the ADC rows, the I2C form from the board default', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.show('hardware'));
  const hw = page.locator('#pane-hardware');
  await expect(hw.locator('.hw-pins .pin')).toHaveCount(30);
  await expect(hw.locator('.hw-s-pio')).toBeVisible();
  await expect(hw.locator('.hw-adc .k')).toHaveText(['ADC0 (GPIO 26)', 'ADC1 (GPIO 27)', 'ADC2 (GPIO 28)', 'ADC3 (GPIO 29)', 'temp']);
  await expect(hw.locator('.hw-adc .v').nth(3)).toHaveText('reserved: cyw43');
  await expect(hw.locator('.hw-adc .v').nth(4)).toContainText('°C');
  await expect(hw.locator('.h-sda')).toHaveValue('4');
  await expect(hw.locator('.h-sda')).toHaveAttribute('max', '29');
  await expect(hw.locator('.h-bus')).toHaveAttribute('max', '1');
  await expect(hw.locator('.h-sum')).toContainText('rp2350a');
});

test('a board without io: no Hardware window; an image without io.caps: a note, no sections', async ({ page }) => {
  await ready(page);
  const offered = () => page.evaluate(() => window.__btgwApp._layout.hasPane('hardware'));
  await page.evaluate(() => window.__btgwApp._gateWindows({ modules: ['fs', 'wifi'] }));
  expect(await offered()).toBe(false);
  await page.evaluate(() => window.__btgwApp._gateWindows({ modules: ['fs', 'io'] }));
  expect(await offered()).toBe(true);

  await page.evaluate(() => {
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p) => (op === 'io.caps'
      ? Promise.reject(Object.assign(new Error('io.caps'), { code: 'unknown_op' })) : call(op, p));
    window.__btgwApp.windows.get('hardware').win.caps = undefined;
  });
  await page.evaluate(() => window.__btgwApp.show('hardware'));
  const hw = page.locator('#pane-hardware');
  await expect(hw.locator('.hw-note')).toContainText('does not report its I/O');
  for (const s of ['.hw-s-pins', '.hw-s-pio', '.hw-s-adc', '.hw-s-i2c']) await expect(hw.locator(s)).toBeHidden();
});
