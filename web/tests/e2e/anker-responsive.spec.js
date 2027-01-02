// Small-screen containment & Anker Prime 160W / C1000 layout regression tests.
// Verifies in a real Chromium browser at mobile/narrow viewports that text and
// controls (including legacy C1000 Ambient light 'SOS', C1000 PEX UI, and
// Prime 160W PEX UI switches + mini timers) never extend outside their bounds.
import { test, expect } from '@playwright/test';
import { readFile } from 'node:fs/promises';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ready } from './helpers.js';

const here = dirname(fileURLToPath(import.meta.url));
const A2687_SRC_PATH = resolve(here, '../../../pex/modules/drivers/anker_web/a2687/index.js');
const A1761_SRC_PATH = resolve(here, '../../../pex/modules/drivers/anker_web/a1761/index.js');
const C1000_CONTROLS = 'anker-pps.controls@E8EECCB6897E';

// Helper injected into the browser to audit every visible element inside `rootSel`:
// 1. Container has no unexpected horizontal overflow (scrollWidth <= clientWidth + 1)
// 2. Every interactive control / label / badge / option stays within its control box
//    and within the root container's horizontal bounds, with no text overflowing its own box.
async function auditNoTextOverflow(page, rootSel) {
  return page.evaluate((sel) => {
    const root = document.querySelector(sel);
    if (!root) return { ok: false, issues: [`root not found: ${sel}`] };
    const issues = [];
    const rr = root.getBoundingClientRect();
    const tol = 1.5;

    if (root.scrollWidth > root.clientWidth + 2) {
      issues.push(`root horizontal overflow: scrollWidth=${root.scrollWidth} > clientWidth=${root.clientWidth}`);
    }

    const checkSelector = [
      '.btgw-seg', '.btgw-seg-opt',
      '.btgw-tmr', '.btgw-tmr-btn', '.btgw-tmr-val',
      '.btgw-step', '.btgw-step-btn', '.btgw-step-val',
      '.btgw-sw',
      '.ctl-label', '.ctl-value',
      '.cd', '.cd .bd', '.cd .w', 'section', 'h4', 'select', 'button',
    ].join(',');

    for (const el of root.querySelectorAll(checkSelector)) {
      if (el.hidden || el.closest('[hidden]')) continue;
      const cs = getComputedStyle(el);
      if (cs.display === 'none' || cs.visibility === 'hidden') continue;
      const r = el.getBoundingClientRect();
      if (r.width === 0 && r.height === 0) continue;

      const label = `${el.tagName.toLowerCase()}.${[...el.classList].join('.')}("${(el.textContent || '').trim().slice(0, 24)}")`;

      // Must stay within root horizontal viewport
      if (r.left < rr.left - tol || r.right > rr.right + tol) {
        issues.push(`${label} extends past root [${rr.left.toFixed(1)}, ${rr.right.toFixed(1)}]: rect=[${r.left.toFixed(1)}, ${r.right.toFixed(1)}]`);
      }

      // Segmented options must stay strictly inside their .btgw-seg container
      if (el.classList.contains('btgw-seg-opt')) {
        const seg = el.closest('.btgw-seg');
        const sr = seg.getBoundingClientRect();
        if (r.left < sr.left - tol || r.right > sr.right + tol || r.top < sr.top - tol || r.bottom > sr.bottom + tol) {
          issues.push(`${label} extends outside .btgw-seg [${sr.left.toFixed(1)},${sr.right.toFixed(1)}] vs [${r.left.toFixed(1)},${r.right.toFixed(1)}]`);
        }
      }

      // Timer children must stay strictly inside their .btgw-tmr container
      if (el.classList.contains('btgw-tmr-btn') || el.classList.contains('btgw-tmr-val')) {
        const tmr = el.closest('.btgw-tmr');
        const tr = tmr.getBoundingClientRect();
        if (r.left < tr.left - tol || r.right > tr.right + tol) {
          issues.push(`${label} extends outside .btgw-tmr [${tr.left.toFixed(1)},${tr.right.toFixed(1)}] vs [${r.left.toFixed(1)},${r.right.toFixed(1)}]`);
        }
      }

      // Text inside buttons / badges / option labels must not overflow horizontally past its own box
      const isTextControl = el.matches('.btgw-seg-opt, .btgw-tmr-btn, .btgw-tmr-val, .btgw-step-btn, .btgw-step-val, .btgw-sw, .bd');
      if (isTextControl && el.scrollWidth > el.clientWidth + 2) {
        issues.push(`${label} text overflows own box: scrollWidth=${el.scrollWidth} > clientWidth=${el.clientWidth}`);
      }
    }
    return { ok: issues.length === 0, issues };
  }, rootSel);
}

async function mountPexUi(page, srcCode, winId) {
  await page.evaluate(async ({ code, id }) => {
    const url = URL.createObjectURL(new Blob([code], { type: 'text/javascript' }));
    try {
      const mod = await import(url);
      mod.register(window.__btgwApp);
      window.__btgwApp.show(id);
    } finally {
      URL.revokeObjectURL(url);
    }
  }, { code: srcCode, id: winId });
}

test('Prime 160W PEX UI layout order, tabless view, switches, mini timers, and small-screen containment', async ({ page }) => {
  const a2687Src = await readFile(A2687_SRC_PATH, 'utf8');
  await page.setViewportSize({ width: 360, height: 740 });
  await ready(page);
  await mountPexUi(page, a2687Src, 'anker_a2687');

  // Wait for live A2687 telemetry from mock devserver
  await expect(page.locator('.p6 [data-k="pillTxt"]')).toHaveText('Prime 160W Live', { timeout: 6000 });

  // 1 & 2. No tabs; USB-C1..3 at top, Display & Settings above Power Mode & Allocation
  await expect(page.locator('.p6 [role="tablist"]')).toHaveCount(0);
  await expect(page.locator('.p6 input[type="checkbox"]')).toHaveCount(0);

  const order = await page.evaluate(() => {
    const c1 = document.querySelector('.p6 [data-k="cd1"]')?.getBoundingClientRect();
    const c2 = document.querySelector('.p6 [data-k="cd2"]')?.getBoundingClientRect();
    const c3 = document.querySelector('.p6 [data-k="cd3"]')?.getBoundingClientRect();
    const heads = [...document.querySelectorAll('.p6 section h4')].map((h) => ({
      text: h.textContent.trim(),
      top: h.getBoundingClientRect().top,
    }));
    return { c1Top: c1.top, c2Top: c2.top, c3Top: c3.top, heads };
  });
  const disp = order.heads.find((h) => h.text === 'Display & Settings');
  const mode = order.heads.find((h) => h.text === 'Power Mode & Allocation');
  expect(disp).toBeTruthy();
  expect(mode).toBeTruthy();
  expect(order.c1Top).toBeLessThan(disp.top);
  expect(order.c3Top).toBeLessThan(disp.top);
  expect(disp.top).toBeLessThan(mode.top);

  // 3. Switches in each USB-C port box
  for (const n of [1, 2, 3]) {
    await expect(page.locator(`.p6 [data-k="cd${n}"] [role="switch"]`)).toHaveCount(1);
    await expect(page.locator(`.p6 [data-k="cd${n}"] .btgw-tmr[data-tmr-variant="mini"]`)).toHaveCount(1);
  }

  // 4. Mini timer works: click +, click hh:mm:ss to open hidden manual input, type 45m, click clear
  const t1 = page.locator('.p6 [data-k="cd1"] .btgw-tmr[data-tmr-variant="mini"]');
  await expect(t1.locator('.btgw-tmr-input')).toBeHidden();
  await t1.locator('.btgw-tmr-inc').click();
  await expect(t1.locator('.btgw-tmr-val')).toHaveText(/^00:1[45]:\d\d$/);
  await t1.locator('.btgw-tmr-val').click();
  await expect(t1.locator('.btgw-tmr-input')).toBeVisible();
  await t1.locator('.btgw-tmr-input').fill('45m');
  await t1.locator('.btgw-tmr-input').press('Enter');
  await expect(t1.locator('.btgw-tmr-input')).toBeHidden();
  await expect(t1.locator('.btgw-tmr-val')).toHaveText(/^00:4[45]:\d\d$/);
  await t1.locator('.btgw-tmr-clear').click();
  await expect(t1.locator('.btgw-tmr-val')).toHaveText('00:00:00');

  // Verify zero text/element overflow at 390px, 360px, 320px, and 260px narrow split widths
  // Also switch to Custom mode so Custom Allocation sliders/inputs/Auto-exit are audited too
  await page.evaluate(() => {
    const sel = document.querySelector('.p6 [data-k="modeSel"]');
    if (sel) { sel.value = '2'; }
    const box = document.querySelector('.p6 [data-k="customBox"]');
    if (box) box.hidden = false;
  });
  for (const w of [390, 360, 320, 260]) {
    await page.setViewportSize({ width: w, height: 740 });
    await page.waitForTimeout(60);
    const res = await auditNoTextOverflow(page, '.p6');
    expect(res.issues, `Prime 160W overflow at width=${w}px`).toEqual([]);
  }
});

test('Coarse-pointer (iPhone touch) sizing keeps Prime 160W, Legacy C1000 SOS, and C1000 PEX UI within bounds', async ({ browser }) => {
  const ctx = await browser.newContext({ viewport: { width: 320, height: 640 }, hasTouch: true, isMobile: true });
  const page = await ctx.newPage();
  try {
    const [a2687Src, a1761Src] = await Promise.all([
      readFile(A2687_SRC_PATH, 'utf8'),
      readFile(A1761_SRC_PATH, 'utf8'),
    ]);
    await ready(page);
    await page.waitForFunction((id) => window.__btgwApp?.windows.has(id), C1000_CONTROLS);
    await page.evaluate((id) => window.__btgwApp.show(id), C1000_CONTROLS);
    await expect(page.locator('.dev-controls .btgw-seg')).toBeVisible();
    for (const w of [390, 320, 260]) {
      await page.setViewportSize({ width: w, height: 640 });
      await page.waitForTimeout(80);
      expect((await auditNoTextOverflow(page, '.dev-controls')).issues, `touch C1000 Controls at ${w}px`).toEqual([]);
    }
    await mountPexUi(page, a2687Src, 'anker_a2687');
    await expect(page.locator('.p6 [data-k="pillTxt"]')).toHaveText('Prime 160W Live', { timeout: 6000 });
    for (const w of [390, 320, 260]) {
      await page.setViewportSize({ width: w, height: 640 });
      await page.waitForTimeout(80);
      expect((await auditNoTextOverflow(page, '.p6')).issues, `touch Prime 160W at ${w}px`).toEqual([]);
    }
    await mountPexUi(page, a1761Src, 'anker_a1761');
    await expect(page.locator('.c1 [data-k="pt"]')).toContainText('Live', { timeout: 6000 });
    for (const w of [390, 320, 260]) {
      await page.setViewportSize({ width: w, height: 640 });
      await page.waitForTimeout(80);
      expect((await auditNoTextOverflow(page, '.c1')).issues, `touch C1000 PEX UI at ${w}px`).toEqual([]);
    }
  } finally {
    await ctx.close();
  }
});

test('Legacy C1000 Controls (including Ambient light SOS) and C1000 PEX UI never overflow text on small screens', async ({ page }) => {
  const a1761Src = await readFile(A1761_SRC_PATH, 'utf8');
  await page.setViewportSize({ width: 320, height: 640 });
  await ready(page);
  await page.waitForFunction((id) => window.__btgwApp?.windows.has(id), C1000_CONTROLS);
  await page.evaluate((id) => window.__btgwApp.show(id), C1000_CONTROLS);
  await expect(page.locator('.dev-controls .btgw-seg')).toBeVisible();

  // Check Legacy C1000 Controls at narrow phone & split-pane widths (including SOS option!)
  for (const w of [390, 360, 320, 260, 210]) {
    await page.setViewportSize({ width: w, height: 640 });
    await page.waitForTimeout(80);
    const res = await auditNoTextOverflow(page, '.dev-controls');
    expect(res.issues, `Legacy C1000 Controls overflow at width=${w}px`).toEqual([]);

    // Explicitly click 'SOS' and verify sliding thumb stays inside .btgw-seg and aligns with SOS
    const sos = page.locator('.dev-controls .btgw-seg .btgw-seg-opt', { hasText: 'SOS' });
    await sos.click();
    await page.waitForTimeout(220);
    const thumbOk = await page.evaluate(() => {
      const seg = document.querySelector('.dev-controls .btgw-seg');
      const opt = [...seg.querySelectorAll('.btgw-seg-opt')].find((b) => b.textContent.trim() === 'SOS');
      const thumb = seg.querySelector('.btgw-seg-thumb');
      const sr = seg.getBoundingClientRect(), or = opt.getBoundingClientRect(), tr = thumb.getBoundingClientRect();
      return {
        optInsideSeg: or.left >= sr.left - 1 && or.right <= sr.right + 1 && or.bottom <= sr.bottom + 1,
        thumbMatchesOpt: Math.abs(tr.left - or.left) <= 2 && Math.abs(tr.top - or.top) <= 2 && Math.abs(tr.width - or.width) <= 2,
      };
    });
    expect(thumbOk, `SOS geometry at width=${w}px`).toEqual({ optInsideSeg: true, thumbMatchesOpt: true });
  }

  // Also check SOLIX C1000 PEX UI at narrow widths
  await mountPexUi(page, a1761Src, 'anker_a1761');
  await expect(page.locator('.c1 [data-k="pt"]')).toContainText('Live', { timeout: 6000 });
  for (const w of [390, 360, 320, 260]) {
    await page.setViewportSize({ width: w, height: 740 });
    await page.waitForTimeout(80);
    const res = await auditNoTextOverflow(page, '.c1');
    expect(res.issues, `SOLIX C1000 PEX UI overflow at width=${w}px`).toEqual([]);
  }
});
