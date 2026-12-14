// The packed page (tools/make_pack.mjs): how many requests a load makes.
// Only meaningful under playwright.pack.config.js; skipped against the tree.
import { test, expect } from '@playwright/test';
import { settled } from './helpers.js';

const connected = async (page) => {
  await page.waitForFunction(() => document.getElementById('conn-status')?.textContent === 'Connected');
  await settled(page);
};
const staticLog = (page, clear = true) =>
  page.evaluate((c) => window.__btgwApp.ws.call('test.static_log', { clear: c }), clear);

test('a first load is index, core and one request per feature; a reload is one', async ({ page }) => {
  await page.goto('/');
  await connected(page);
  test.skip(!(await page.evaluate(() => !!window.btgwPack)), 'unpacked tree');
  await page.evaluate(() => indexedDB.deleteDatabase('btgw-pack'));
  await staticLog(page);

  await page.reload();
  await connected(page);
  await page.waitForTimeout(300);
  // index.html, core, then one request per feature this build has.
  const shipped = await page.evaluate(() => window.btgwPack.features.shipped);
  const first = (await staticLog(page)).paths;
  expect(first.slice(0, 2)).toEqual(['index.html', 'pack.json']);
  expect(first.slice(2).sort()).toEqual(shipped.map((id) => `p/${id}.json`).sort());

  await page.reload();
  await connected(page);
  await page.waitForTimeout(300);
  expect((await staticLog(page)).paths).toEqual(['index.html']);
});

test('a file outside the pack shares the packed modules', async ({ page }) => {
  await page.goto('/');
  await connected(page);
  test.skip(!(await page.evaluate(() => !!window.btgwPack)), 'unpacked tree');
  // ./js/x.js and @btgw/js/x.js are one module instance.
  const same = await page.evaluate(async () => {
    const a = await import('./js/prefs.js');
    const b = await import('@btgw/js/prefs.js');
    return a === b;
  });
  expect(same).toBe(true);
});

test('the editor, a feature window, arrives after the page and works', async ({ page }) => {
  await page.goto('/');
  await connected(page);
  test.skip(!(await page.evaluate(() => !!window.btgwPack)), 'unpacked tree');
  expect(await page.evaluate(() => window.__btgwApp.windows.get('editor').win.lazy)).toBeFalsy();
  await page.evaluate(() => window.__btgwApp.openFile('cfg/wifi.json'));
  await expect(page.locator('#pane-editor .tk-key').first()).toBeVisible();
});
