// Settings -> Bluetooth's MTU field: editable on the RP2, shown read-only
// when the firmware says the MTU is a build setting (bt.mtu fixed: true, the
// ESP images). A board left at its default (max_mtu === ceiling) stays editable.
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

async function openBt(page, reply) {
  await page.evaluate((r) => {
    const ws = window.__btgwApp.ws;
    const call = ws.call.bind(ws);
    ws.call = (op, p) => (op === 'bt.mtu' && r ? Promise.resolve(r) : call(op, p));
  }, reply);
  await page.evaluate(() => window.__btgwApp.settingsModal.open('sect-bluetooth'));
  await expect(page.locator('#sect-bluetooth')).toBeVisible();
}

test('MTU at the default: editable', async ({ page }) => {
  await ready(page);
  await openBt(page, { max_mtu: 255, ceiling: 255, saved: 0, reboot_needed: false, links: [] });
  await expect(page.locator('#bt-mtu')).toHaveValue('255');
  await expect(page.locator('#bt-mtu')).not.toHaveAttribute('readonly', '');
  await expect(page.locator('.bt-mtu-save')).toBeVisible();
  await expect(page.locator('.bt-mtu-note')).toContainText('23–255');
});

test('MTU fixed by the build: shown, read-only, no Save', async ({ page }) => {
  await ready(page);
  await openBt(page, { max_mtu: 256, ceiling: 256, saved: 256, fixed: true, reboot_needed: false, links: [] });
  await expect(page.locator('#bt-mtu')).toHaveValue('256');
  await expect(page.locator('#bt-mtu')).toHaveAttribute('readonly', '');
  await expect(page.locator('.bt-mtu-save')).toBeHidden();
  await expect(page.locator('.bt-mtu-note')).toContainText('set when this firmware was built');
});
