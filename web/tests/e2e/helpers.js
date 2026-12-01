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
