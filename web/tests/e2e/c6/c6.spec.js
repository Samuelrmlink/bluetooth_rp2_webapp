// An ESP32-C6 without BLE or Lua (playwright.c6.config.js): only the
// features its profile ships, and nothing in the UI it cannot use.
import { test, expect } from '@playwright/test';
import { ready, settled } from '../helpers.js';

test('the build has the editor, PEX and Wi-Fi, and no Bluetooth, Lua or SD', async ({ page }) => {
  await ready(page);
  const shipped = await page.evaluate(() => window.__btgwApp.features.ids().filter((id) => id !== 'core').sort());
  expect(shipped).toEqual(['files', 'pex', 'wifi']);
  const windows = await page.evaluate(() => [...window.__btgwApp.windows.keys()]);
  expect(windows).toEqual(expect.arrayContaining(['editor', 'console', 'hardware']));
  expect(windows).not.toContain('scanner');
  expect(windows).not.toContain('gatt');
  await page.keyboard.press('Alt+KeyS');
  await expect(page.locator('#sect-wifi')).toBeVisible();
  await expect(page.locator('#sect-bluetooth')).toHaveCount(0);
  await expect(page.locator('#sect-sd')).toHaveCount(0);
  // no Lua VM, no Bluetooth: the Console has no eval line and no filters for them
  await expect(page.locator('#pane-console .console-eval')).toBeHidden();
  await expect(page.locator('#pane-console .c-lua-f')).toBeHidden();
  await expect(page.locator('#pane-console .c-bt-f')).toBeHidden();
  await expect(page.locator('#pane-console .c-info')).toBeVisible();
});

test('a JSON file opens highlighted; cfg/ is shown locked; a .lua file offers no Run or tiers', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => fetch('/api/fs/notes.json', { method: 'PUT', body: '{"a": 1}' }));
  await page.evaluate(() => window.__btgwApp.openFile('notes.json'));
  await expect(page.locator('#pane-editor .tk-key').first()).toBeVisible();
  // the firmware refuses cfg/ (it holds the Wi-Fi password): a locked row, not an error
  await page.locator('.ft-row[data-path="cfg"]').click();
  await expect(page.locator('.ft-row[data-path="cfg"]')).toHaveClass(/is-locked/);
  await expect(page.locator('#pane-editor .ed-notice')).toContainText('kept by the firmware');
  const lua = await page.evaluate(async () => {
    const ed = await window.__btgwApp.windowReady('editor');
    await ed.open('lua/ac_pulse.lua');
    await ed.run();
    const first = ed.notice;
    await ed.open('notes.json');
    await ed.run();
    if (ed.notice !== first) throw new Error('run on a non-script said: ' + ed.notice);
    return { notice: ed.notice, stage: document.querySelector('#pane-editor [data-act="stage"]').hidden, lua: !!ed.lua };
  });
  expect(lua.lua).toBe(false);
  // the toolbar: no Lua menu; PEX with Build (the pex feature ships here)
  await expect(page.locator('.ed-m[data-menu="lua"]')).toBeHidden();
  await page.click('.ed-m[data-menu="pex"]');
  await expect(page.locator('.ed-menu[data-for="pex"] [data-act="build"]')).toBeVisible();
  await expect(page.locator('.ed-menu[data-for="pex"] [data-act="pexpart"]')).toBeEnabled();
  expect(lua.stage).toBe(true);
  expect(lua.notice).toBe('This build of the web app has no Lua support.');
});

// The startup scans for js/ext/ and apps/ take the root listing's word that
// neither folder exists, instead of asking for each (a 404 apiece).
test('one root listing at startup, no listing of folders the root lacks', async ({ page }) => {
  await ready(page);
  const listed = [];
  page.on('request', (r) => { const u = new URL(r.url()); if (u.pathname.startsWith('/api/fs/') && u.pathname.endsWith('/')) listed.push(u.pathname); });
  await page.reload();
  await settled(page);
  await page.waitForTimeout(500);
  const seen = listed.slice();
  const root = await page.evaluate(async () => (await (await fetch('/api/fs/')).json()).files.filter((f) => f.dir).map((f) => f.name));
  const expectExt = root.includes('js'), expectApps = root.includes('apps');
  expect(seen.filter((p) => p === '/api/fs/'), seen.join(' ')).toHaveLength(1);
  expect(seen.includes('/api/fs/js/ext/')).toBe(expectExt);
  expect(seen.includes('/api/fs/apps/')).toBe(expectApps);
});

// An index.html uploaded before its pack: the device still has the old
// pack.json. The page says so, and does not keep the old pack under the new hash.
test('a pack older than the page is refused, not cached', async ({ page }, info) => {
  test.skip(info.project.name !== 'c6-pack', 'packed layout only');
  await page.route(/\/pack\.json\?v=/, async (route) => {
    const r = await route.fetch();
    const text = (await r.text()).replace(/^\{"v":"[0-9a-f]+"/, '{"v":"0000000000000000"');
    await route.fulfill({ response: r, body: text, headers: { ...r.headers(), 'content-encoding': '' } });
  });
  await page.goto('/');
  await expect(page.locator('body')).toContainText('not the one this page was built with');
  const kept = await page.evaluate(() => new Promise((ok) => {
    const r = indexedDB.open('btgw-pack', 2);
    r.onsuccess = () => { const g = r.result.transaction('p').objectStore('p').get('pack.json'); g.onsuccess = () => ok(!!g.result); };
    r.onerror = () => ok(false);
  }));
  expect(kept).toBe(false);
});

// The C6 reports 31 pins, seven ADC inputs (one the RF switch's) and the die
// sensor, one I2C bus, and no PIO: the window shows exactly that.
test('Hardware: the C6 from its io.caps, no PIO', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.show('hardware'));
  const hw = page.locator('#pane-hardware');
  await expect(hw.locator('.hw-pins .pin')).toHaveCount(31);
  await expect(hw.locator('.hw-s-pio')).toBeHidden();
  await expect(hw.locator('.hw-adc .k')).toHaveCount(8);
  await expect(hw.locator('.hw-adc .v').nth(3)).toHaveText('reserved: rf-switch');
  await expect(hw.locator('.h-bus')).toHaveAttribute('max', '0');
  await expect(hw.locator('.h-sda')).toHaveValue('22');
  await expect(hw.locator('.h-scl')).toHaveAttribute('max', '30');
});
