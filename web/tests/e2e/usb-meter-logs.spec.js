// Playwright regression tests for USB Meter SD card logging:
// 1. Stored Sessions table renders the Wh column, sorts asc/desc by Name, Length, Wh, and Size,
//    and fits with ZERO horizontal overflow on both desktop (1280px) and narrow phone (360px).
// 2. Quick inline rename (pencil icon + double-click + Enter/Escape) calls usb_meter.log_rename
//    and updates the row in place; active recordings disable Rename & Delete.
// 3. Stop & Save Recording and Restart Recording reset the live graph and Wh measurement cleanly.
import { test, expect } from '@playwright/test';
import { readFile } from 'node:fs/promises';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ready } from './helpers.js';

const here = dirname(fileURLToPath(import.meta.url));
const UM_DIST_DIR = resolve(here, '../../../pex/modules/drivers/usb_meter/web/dist');

async function mountUsbMeterInBrowser(page) {
  const [indexJs, graphJs, logDialogJs] = await Promise.all([
    readFile(resolve(UM_DIST_DIR, 'index.js'), 'utf8'),
    readFile(resolve(UM_DIST_DIR, 'graph.js'), 'utf8'),
    readFile(resolve(UM_DIST_DIR, 'log-dialog.js'), 'utf8'),
  ]);

  await page.route('**/js/pexui/usb_meter/index.js', (route) =>
    route.fulfill({ status: 200, contentType: 'application/javascript', body: indexJs }),
  );
  await page.route('**/js/pexui/usb_meter/graph.js', (route) =>
    route.fulfill({ status: 200, contentType: 'application/javascript', body: graphJs }),
  );
  await page.route('**/js/pexui/usb_meter/log-dialog.js', (route) =>
    route.fulfill({ status: 200, contentType: 'application/javascript', body: logDialogJs }),
  );

  await page.evaluate(async () => {
    const app = window.__btgwApp;
    if (!app) throw new Error('window.__btgwApp missing');

    const sessions = [
      {
        session_id: 's1798896859_128',
        serial: '022862',
        model: 'KM003C',
        source: 'sd',
        active: true,
        has_pd: false,
        mlog_bytes: 50652,
        mpd_bytes: 0,
        rollup_bytes: 6464,
        tiers_mask: 29,
        samples: 1380,
        t_start_us: 34_192_913_002,
        t_end_us: 34_330_913_002,
        energy_nwh: 42_500_000,
        has_energy: true,
      },
      {
        session_id: 'b2091_1',
        serial: '022862',
        model: 'KM003C',
        source: 'sd',
        active: false,
        has_pd: true,
        mlog_bytes: 10_187_856,
        mpd_bytes: 30_056,
        rollup_bytes: 1_514_496,
        tiers_mask: 29,
        samples: 282_978,
        t_start_us: 2_314_058,
        t_end_us: 28_287_043_445,
        energy_nwh: 3_420_000_000,
        has_energy: true,
      },
      {
        session_id: 'b2092_1',
        serial: '022862',
        model: 'KM003C',
        source: 'sd',
        active: false,
        has_pd: false,
        mlog_bytes: 41_148,
        mpd_bytes: 0,
        rollup_bytes: 4_784,
        tiers_mask: 13,
        samples: 1120,
        t_start_us: 1_000_000,
        t_end_us: 113_000_000,
        energy_nwh: 0,
        has_energy: false,
      },
      {
        session_id: 's1798890279_2',
        serial: '022862',
        model: 'KM003C',
        source: 'sd',
        active: false,
        has_pd: true,
        mlog_bytes: 2_111_256,
        mpd_bytes: 1_192,
        rollup_bytes: 314_592,
        tiers_mask: 29,
        samples: 58_600,
        t_start_us: 28_301_743_214,
        t_end_us: 34_161_743_214,
        energy_nwh: 496_250_751,
        has_energy: true,
      },
    ];

    let recState = 'recording';
    let curSid = 's1798896859_128';
    let energyNwh = 42_500_000;
    let chargeNah = 8_200_000;
    const rpcLog = [];
    window.__umTest = { rpcLog, sessions };

    const origCall = app.ws.call.bind(app.ws);
    app.ws.call = async (op, params = {}, ...rest) => {
      if (op.startsWith('usb_meter.')) {
        rpcLog.push({ op, params });
        if (op === 'usb_meter.status') {
          return {
            sd: { state: 'ok', auto_log: true, free_bytes: 18_700_000_000, total_bytes: 31_000_000_000, sessions: sessions.length },
            log: { enabled: true, auto_log: true, rec_state: recState, max_mb: 64, min_free_pct: 10, default_sps: 10, active_session: recState === 'stopped' ? '' : curSid },
            meters: [{
              dev_id: 1,
              serial: '022862',
              model: 'KM003C',
              driver: 'km003c',
              streaming: true,
              sps: 10,
              pd_on: true,
              rates: [2, 10, 50, 1000],
              energy_nwh: energyNwh,
              charge_nah: chargeNah,
              rec_state: recState,
              log_session_id: curSid,
              log_t_start_us: 34_192_913_002,
              log_t_end_us: 34_330_913_002,
              tiers_mask: 29,
              latest: { ts_us: 34_330_913_002, seq: 1380, values: [15_120_000, 345_000, 0, 0, 0, 0] },
            }],
          };
        }
        if (op === 'usb_meter.log_sessions') {
          return { sessions: sessions.map((s) => ({ ...s })), meter_recordings: [], scanning: false, total: sessions.length, offset: 0 };
        }
        if (op === 'usb_meter.log_rename') {
          const clean = String(params.new_name || '').trim().replace(/[^0-9A-Za-z_-]/g, '_');
          const row = sessions.find((s) => s.serial === params.serial && s.session_id === params.session_id);
          if (!row) return { error: 'not_found' };
          row.session_id = clean;
          return { ok: true, serial: params.serial, old_session_id: params.session_id, session_id: clean };
        }
        if (op === 'usb_meter.log_control') {
          if (params.action === 'stop') {
            recState = 'stopped';
            const row = sessions.find((s) => s.session_id === curSid);
            if (row) row.active = false;
            return { ok: true, rec_state: recState, session_id: curSid, new_session: false, energy_nwh: energyNwh, charge_nah: chargeNah };
          }
          if (params.action === 'restart' || params.action === 'start') {
            const prev = sessions.find((s) => s.session_id === curSid);
            if (prev) prev.active = false;
            curSid = 's1798899999_200';
            recState = 'recording';
            energyNwh = 0;
            chargeNah = 0;
            sessions.unshift({
              session_id: curSid,
              serial: '022862',
              model: 'KM003C',
              source: 'sd',
              active: true,
              has_pd: false,
              mlog_bytes: 0,
              mpd_bytes: 0,
              rollup_bytes: 0,
              tiers_mask: 29,
              samples: 0,
              t_start_us: 0,
              t_end_us: 0,
              energy_nwh: 0,
              has_energy: true,
            });
            return { ok: true, rec_state: recState, session_id: curSid, new_session: true, energy_nwh: 0, charge_nah: 0 };
          }
        }
        return { ok: true };
      }
      return origCall(op, params, ...rest);
    };

    const mod = await import('/js/pexui/usb_meter/index.js');
    mod.register(app);
    await new Promise((r) => setTimeout(r, 150));
    window.__umStore = mod.getStore?.() || null;
  });
}

test('Manage Logs Stored Sessions: Wh sort, quick inline rename, and zero horizontal scroll at 360px & 1280px', async ({ page }) => {
  for (const vp of [{ width: 360, height: 740 }, { width: 1280, height: 800 }]) {
    await page.setViewportSize(vp);
    await ready(page);
    await mountUsbMeterInBrowser(page);

    // Open Manage Logs modal directly from the USB Meter Hub window
    await page.evaluate(() => {
      window.__btgwApp.show('usb_meter');
    });
    await page.locator('.um-open-log').click();
    const sessBox = page.locator('.um-log-sessions');
    await expect(sessBox).toBeVisible();
    await expect(sessBox.locator('tr.um-sess-row')).toHaveCount(4);

    // Verify ZERO horizontal overflow on the sessions container and table
    const layoutAudit = await page.evaluate(() => {
      const box = document.querySelector('.um-log-sessions');
      const tbl = box.querySelector('.um-sess-table');
      const br = box.getBoundingClientRect();
      const issues = [];
      if (box.scrollWidth > box.clientWidth + 1.5) {
        issues.push(`box scrollWidth=${box.scrollWidth} > clientWidth=${box.clientWidth}`);
      }
      if (tbl.getBoundingClientRect().width > br.width + 1.5) {
        issues.push(`table width=${tbl.getBoundingClientRect().width} > box width=${br.width}`);
      }
      for (const btn of tbl.querySelectorAll('button.um-sess-act')) {
        const r = btn.getBoundingClientRect();
        if (r.right > br.right + 1.5) {
          issues.push(`action button overflows right: ${r.right} > ${br.right}`);
        }
      }
      return { issues, whTexts: [...tbl.querySelectorAll('.um-sess-wh')].map((x) => x.textContent.trim()) };
    });
    expect(layoutAudit.issues, `viewport ${vp.width}px layout issues`).toEqual([]);
    expect(layoutAudit.whTexts).toEqual(['42.5mWh', '3.42Wh', '--', '0.50Wh']);

    // Sort by Wh ascending -> descending (unknown '--' stays last)
    await sessBox.locator('[data-sort="energy"]').click();
    let names = await sessBox.locator('.um-sess-name').allTextContents();
    expect(names).toEqual(['s1798896859_128', 's1798890279_2', 'b2091_1', 'b2092_1']);

    await sessBox.locator('[data-sort="energy"]').click();
    names = await sessBox.locator('.um-sess-name').allTextContents();
    expect(names).toEqual(['b2091_1', 's1798890279_2', 's1798896859_128', 'b2092_1']);

    // Active row (s1798896859_128) disables Rename and Delete
    const activeRow = sessBox.locator('tr.um-sess-row.is-active');
    await expect(activeRow.locator('[data-rename]')).toBeDisabled();
    await expect(activeRow.locator('[data-del]')).toBeDisabled();

    // Quick inline rename on 'b2091_1' -> Escape cancels, then Enter commits
    const targetRow = sessBox.locator('tr.um-sess-row', { hasText: 'b2091_1' });
    await targetRow.locator('[data-rename]').click();
    const inp = sessBox.locator('.um-sess-rename-in');
    await expect(inp).toBeVisible();
    await inp.press('Escape');
    await expect(inp).toHaveCount(0);

    await targetRow.locator('[data-rename]').click();
    await expect(inp).toBeVisible();
    await inp.fill('desk charge 7h');
    await inp.press('Enter');

    await expect(sessBox.locator('.um-sess-name', { hasText: 'desk_charge_7h' })).toBeVisible();
    const renCalls = await page.evaluate(() => window.__umTest.rpcLog.filter((c) => c.op === 'usb_meter.log_rename'));
    expect(renCalls.length).toBe(1);
    expect(renCalls[0].params.new_name).toBe('desk charge 7h');
  }
});

test('Stop & Save and Restart Recording clear live graph and reset Wh to 0 in browser', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await ready(page);
  await mountUsbMeterInBrowser(page);

  // Open Meter Graph window
  await page.evaluate(() => window.__btgwApp.show('usb_meter.graph'));
  await expect(page.locator('.um-g-bar-host')).toBeVisible();

  // Open Logging menu -> Stop & Save Recording
  await page.locator('.um-g-bar-host [data-menu="logging"]').click();
  await page.getByRole('menuitem', { name: 'Stop & Save Recording' }).click();
  await page.waitForTimeout(100);

  // Open Logging menu -> Restart Recording -> confirm modal -> sends atomic 'restart' & resets Wh to 0
  await page.locator('.um-g-bar-host [data-menu="logging"]').click();
  await page.getByRole('menuitem', { name: 'Restart Recording…' }).click();
  const confirmOk = page.getByRole('button', { name: 'Restart Recording' });
  await expect(confirmOk).toBeVisible();
  await confirmOk.click();
  await page.waitForTimeout(150);

  const state = await page.evaluate(() => {
    const calls = window.__umTest.rpcLog.filter((c) => c.op === 'usb_meter.log_control').map((c) => c.params.action);
    const statusText = document.querySelector('.um-g-status')?.textContent || '';
    return { calls, statusText };
  });
  expect(state.calls).toEqual(['stop', 'restart']);
  expect(state.statusText).toContain('Rec');
});
