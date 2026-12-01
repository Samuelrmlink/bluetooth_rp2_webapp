// Settings -> Name: the mDNS hostname in cfg/hostname.json.
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

async function name(page) {
  await ready(page);
  await page.keyboard.press('Alt+KeyS');
  await page.evaluate(() => window.__btgwApp.settingsModal.expand('sect-name'));
}

test('the built-in name is shown when cfg/hostname.json is absent', async ({ page }) => {
  await name(page);
  await expect(page.locator('.name-status')).toContainText('bluetooth-rp2-webapp.local');
  await expect(page.locator('.name-status')).toContainText('Built-in default');
  await expect(page.getByLabel('Hostname')).toHaveValue('bluetooth-rp2-webapp');
});

test('an underscore is refused, and a hyphenated name is stored and reloaded', async ({ page }) => {
  await name(page);
  const input = page.getByLabel('Hostname');
  await input.fill('btgw_2');
  await page.locator('.name-form').getByRole('button', { name: 'Save' }).click();
  await expect(page.locator('.name-note')).toHaveText('Use letters, digits, and hyphens.');

  await input.fill('BTGW-2');
  await page.locator('.name-form').getByRole('button', { name: 'Save' }).click();
  await expect(page.locator('.name-note')).toHaveText('Saved. This board is btgw-2.local');
  await expect(page.locator('.name-status')).toContainText('cfg/hostname.json');

  await page.reload();
  await page.waitForFunction(() => document.getElementById('conn-status')?.textContent === 'Connected');
  await page.keyboard.press('Alt+KeyS');
  await page.evaluate(() => window.__btgwApp.settingsModal.expand('sect-name'));
  await expect(page.getByLabel('Hostname')).toHaveValue('btgw-2');
  await expect(page.locator('.name-status')).toContainText('btgw-2.local');
});
