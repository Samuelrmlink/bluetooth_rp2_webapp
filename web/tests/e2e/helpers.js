// A fresh device and a fresh page for every test.
export async function ready(page) {
  await page.goto('/');
  await page.waitForFunction(() => document.getElementById('conn-status')?.textContent === 'Connected');
  await page.evaluate(async () => { localStorage.clear(); await window.__btgwApp.ws.call('test.reset'); });
  await page.reload();
  await page.waitForFunction(() => document.getElementById('conn-status')?.textContent === 'Connected');
  await settled(page);
}

// Every feature loaded and its windows built (js/features.js).
export async function settled(page) {
  await page.waitForFunction(() => window.__btgwApp?.featuresReady);
  await page.evaluate(() => window.__btgwApp.featuresReady);
}

export const app = (page, fn, arg) => page.evaluate(fn, arg);

// The Editor's menus (js/editor/menus.js): a row, and opening its menu to
// pick it. The rows keep their state while the menu is closed.
export const edItem = (page, menu, act) => page.locator(`.ed-menu[data-for="${menu}"] [data-act="${act}"]`);
export async function edMenu(page, menu, act) {
  await page.click(`.ed-m[data-menu="${menu}"]`);
  if (act) await edItem(page, menu, act).click();
}
