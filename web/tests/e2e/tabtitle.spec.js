// The browser tab is named for the board serving the page, and keeps that
// name through a dropped socket and a reload (sessionStorage, per tab).
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

test('the tab shows the board name, follows a rename, and keeps it when the socket drops', async ({ page }) => {
  await ready(page);
  await expect(page).toHaveTitle('bluetooth-rp2-webapp');

  await page.keyboard.press('Alt+KeyS');
  await page.evaluate(() => window.__btgwApp.settingsModal.expand('sect-name'));
  await page.getByLabel('Hostname').fill('bench-c6');
  await page.locator('.name-form').getByRole('button', { name: 'Save' }).click();
  await expect(page).toHaveTitle('bench-c6');

  // dropped: the title stays while it is down, and after it is back
  const during = await page.evaluate(() => new Promise((res) => {
    const ws = window.__btgwApp.ws;
    ws.on('_close', () => res(document.title));
    ws._ws.close();
  }));
  expect(during).toBe('bench-c6');
  await expect(page.locator('#conn-status')).toHaveText('Connected', { timeout: 8000 });
  await expect(page).toHaveTitle('bench-c6');

  // a reload names the tab from sessionStorage
  await page.reload({ waitUntil: 'domcontentloaded' });
  await page.waitForFunction(() => window.__btgwApp);
  expect(await page.evaluate(() => sessionStorage.getItem('btgw.tabName'))).toBe('bench-c6');
  await expect(page).toHaveTitle('bench-c6');
});
