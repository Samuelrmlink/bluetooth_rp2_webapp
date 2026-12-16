// Settings -> Bluetooth: separate BLE peripheral discoverable and Bluetooth
// Classic discoverable toggles across BLE-only, Classic+BLE, and legacy
// firmware (falling back to classic.nap when bt.discoverable is unknown_op).
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

test('BLE-only firmware: shows BLE peripheral toggle (off by default), hides Classic', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-bluetooth'));
  await expect(page.locator('#sect-bluetooth')).toBeVisible();

  const ble = page.locator('#bt-ble-disc');
  const classic = page.locator('#bt-classic-disc');
  await expect(ble).toBeVisible();
  await expect(ble).not.toBeChecked();
  await expect(classic).toBeHidden();
  await expect(page.locator('.bt-status')).toContainText('BLE peripheral');
  await expect(page.locator('.bt-status')).toContainText('off');
  await expect(page.locator('.bt-ble-disc-note')).toContainText('scanning and outgoing BLE connections still work');

  await ble.check();
  await expect(ble).toBeChecked();
  await expect(page.locator('.bt-ble-disc-note')).toContainText('Advertising as a BLE peripheral');
  await expect(page.locator('.bt-status')).toContainText('advertising');

  await ble.uncheck();
  await expect(ble).not.toBeChecked();
  await expect(page.locator('.bt-status')).toContainText('off');
});

test('BLE-only firmware without peripheral compiled in: hides both toggles', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => {
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p) => (op === 'bt.discoverable'
      ? Promise.resolve({
        ble_supported: false, ble: false, ble_active: false,
        classic_supported: false, classic: false,
      })
      : call(op, p));
  });
  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-bluetooth'));
  await expect(page.locator('#sect-bluetooth')).toBeVisible();
  await expect(page.locator('.bt-status')).toContainText('ready');
  await expect(page.locator('#bt-ble-disc')).toBeHidden();
  await expect(page.locator('#bt-classic-disc')).toBeHidden();
});

test('Classic + BLE firmware: independent BLE and Classic toggles', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => {
    const state = {
      ble_supported: true, ble: false, ble_active: false,
      classic_supported: true, classic: false,
    };
    window.__discCalls = [];
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p = {}) => {
      if (op === 'bt.discoverable') {
        if ('ble' in p) {
          window.__discCalls.push({ ble: p.ble });
          state.ble = !!p.ble;
          state.ble_active = !!p.ble;
        }
        if ('classic' in p) {
          window.__discCalls.push({ classic: p.classic });
          state.classic = !!p.classic;
        }
        return Promise.resolve({ ...state });
      }
      return call(op, p);
    };
    window.__btgwApp.settingsModal.applyCapabilities({
      modules: ['sys', 'bt'],
      transports: ['le', 'classic', 'bnep'],
    });
  });

  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-bluetooth'));
  const ble = page.locator('#bt-ble-disc');
  const classic = page.locator('#bt-classic-disc');
  await expect(ble).toBeVisible();
  await expect(classic).toBeVisible();
  await expect(ble).not.toBeChecked();
  await expect(classic).not.toBeChecked();

  await ble.check();
  await expect(ble).toBeChecked();
  await expect(classic).not.toBeChecked();
  await expect(page.locator('.bt-status')).toContainText('advertising');

  await classic.check();
  await expect(classic).toBeChecked();
  await expect(ble).toBeChecked();
  await expect(page.locator('.bt-classic-disc-note')).toContainText('Synced with Phone network.');
  await expect(page.locator('.bt-status')).toContainText('Classic discoverable');
  await expect(page.locator('.bt-status')).toContainText('on');

  const calls = await page.evaluate(() => window.__discCalls);
  expect(calls).toEqual([{ ble: true }, { classic: true }]);
});

test('Legacy firmware without bt.discoverable: hides BLE, falls back to classic.nap', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => {
    let listen = false;
    window.__napCalls = [];
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p = {}) => {
      if (op === 'bt.discoverable') {
        return Promise.reject(Object.assign(new Error('unknown op'), { code: 'unknown_op' }));
      }
      if (op === 'classic.nap') {
        if ('listen' in p) {
          listen = !!p.listen;
          window.__napCalls.push({ listen });
        }
        return Promise.resolve({ state: 'down', listen, forward: false });
      }
      return call(op, p);
    };
    window.__btgwApp.settingsModal.applyCapabilities({
      modules: ['sys', 'bt'],
      transports: ['le', 'classic', 'bnep'],
    });
  });

  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-bluetooth'));
  await expect(page.locator('#bt-ble-disc')).toBeHidden();
  const classic = page.locator('#bt-classic-disc');
  await expect(classic).toBeVisible();
  await expect(classic).not.toBeChecked();

  await classic.check();
  await expect(classic).toBeChecked();
  await expect.poll(() => page.evaluate(() => window.__napCalls)).toEqual([{ listen: true }]);
});

test('Settings -> Phone network labels Classic discoverable clearly and starts unchecked', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => {
    let listen = false;
    window.__napCalls = [];
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p = {}) => {
      if (op === 'classic.nap') {
        if ('listen' in p) {
          listen = !!p.listen;
          window.__napCalls.push({ listen });
        }
        return Promise.resolve({ state: 'down', listen, forward: false });
      }
      if (op === 'classic.state') return Promise.resolve({ state: 'idle', devices: [] });
      return call(op, p);
    };
    window.__btgwApp.settingsModal.applyCapabilities({
      modules: ['sys', 'bt'],
      transports: ['le', 'classic', 'bnep'],
    });
  });

  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-nap'));
  const nap = page.locator('#sect-nap');
  await expect(nap).toBeVisible();
  await expect(nap).toContainText('Bluetooth Classic discoverable');
  await expect(nap).toContainText('synced with Settings → Bluetooth');
  const listen = page.locator('#nap-listen');
  await expect(listen).not.toBeChecked();
  await listen.check();
  await expect(listen).toBeChecked();
  await expect(nap.locator('.nap-note')).toContainText('Bluetooth Classic discoverable');
  await expect.poll(() => page.evaluate(() => window.__napCalls)).toEqual([{ listen: true }]);
});
