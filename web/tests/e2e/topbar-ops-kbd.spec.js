// Keyboard accessibility for the top bar, Settings (Alt+I / Alt+S), and the
// Operations modal (Alt+A toggle + full keyboard navigation including Minimize).
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

test('Alt+0 / Alt+M focus the top bar; H/L & arrows walk buttons; Space/Enter activates; Esc returns', async ({ page }) => {
  await ready(page);

  // Move to a known window (Console) so vim editor doesn't intercept anything.
  await page.evaluate(() => window.__btgwApp._layout.focus('console', { dom: true }));

  // Alt+0 enters the top bar.
  await page.keyboard.press('Alt+Digit0');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('toolbar');
  await expect.poll(() => page.evaluate(() => document.getElementById('toolbar').contains(document.activeElement))).toBe(true);

  // Walk across visible top bar buttons with l / ArrowRight and back with h / ArrowLeft.
  const firstId = await page.evaluate(() => document.activeElement?.id);
  expect(['swap-splits-btn', 'tabs-btn', 'settings-btn']).toContain(firstId);

  const visited = [firstId];
  for (let i = 0; i < 4; i++) {
    await page.keyboard.press('KeyL');
    const id = await page.evaluate(() => document.activeElement?.id);
    if (id && !visited.includes(id)) visited.push(id);
  }
  expect(visited).toEqual(expect.arrayContaining(['swap-splits-btn', 'tabs-btn', 'settings-btn']));

  // Navigate to #swap-splits-btn and activate with Enter.
  await page.evaluate(() => document.getElementById('swap-splits-btn').focus());
  const dirBefore = await page.evaluate(() => document.querySelector('#tiles .split')?.dataset.dir);
  await page.keyboard.press('Enter');
  const dirAfter = await page.evaluate(() => document.querySelector('#tiles .split')?.dataset.dir);
  expect(dirAfter).not.toBe(dirBefore);

  // Move right to #tabs-btn and toggle tabbed mode with Space, then restore.
  await page.keyboard.press('ArrowRight');
  await expect.poll(() => page.evaluate(() => document.activeElement?.id)).toBe('tabs-btn');
  await page.keyboard.press('Space');
  await expect(page.locator('#tabbar')).toBeVisible();
  await expect(page.locator('#tabs-btn')).toHaveAttribute('aria-pressed', 'true');
  await page.keyboard.press('Space');
  await expect(page.locator('#tabbar')).toBeHidden();

  // Esc leaves the top bar back to the active window.
  await page.keyboard.press('Escape');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).not.toBe('toolbar');
  await expect.poll(() => page.evaluate(() => document.getElementById('toolbar').contains(document.activeElement))).toBe(false);

  // Alt+M also toggles into and back out of the top bar.
  await page.keyboard.press('Alt+KeyM');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('toolbar');
  await page.keyboard.press('Alt+KeyM');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).not.toBe('toolbar');
});

test('Alt+I toggles Settings open and closed (and Alt+S still works)', async ({ page }) => {
  await ready(page);

  await page.keyboard.press('Alt+KeyI');
  await expect(page.locator('#settings-modal')).toBeVisible();
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('settings');

  // Pressing Alt+I again closes Settings.
  await page.keyboard.press('Alt+KeyI');
  await expect(page.locator('#settings-modal')).toBeHidden();

  // Alt+S also still toggles Settings.
  await page.keyboard.press('Alt+KeyS');
  await expect(page.locator('#settings-modal')).toBeVisible();
  await page.keyboard.press('Alt+KeyS');
  await expect(page.locator('#settings-modal')).toBeHidden();

  // Opening Settings from the top bar via keyboard works too.
  await page.keyboard.press('Alt+Digit0');
  await page.evaluate(() => document.getElementById('settings-btn').focus());
  await page.keyboard.press('Enter');
  await expect(page.locator('#settings-modal')).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(page.locator('#settings-modal')).toBeHidden();
});

test('Alt+A toggles Operations modal (show & hide) and keyboard navigates Minimize, Abort, Dismiss, Clear', async ({ page }) => {
  await ready(page);
  await page.waitForFunction(() => !!window.__btgwApp?.jobList);

  const dlg = page.locator('#jobs-dlg');

  // 1. Idle toggle: Alt+A opens and stays open, focusing Minimize; Alt+A hides it.
  await expect(dlg).toBeHidden();
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeVisible();
  await expect(dlg.locator('.jobs-empty')).toHaveText('Nothing running.');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('jobs');
  await expect(dlg.locator('.modal-close')).toBeFocused();

  // Activating Minimize with Enter hides the modal.
  await page.keyboard.press('Enter');
  await expect(dlg).toBeHidden();

  // Alt+A opens again, and pressing Alt+A again hides it.
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeVisible();
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeHidden();

  // 2. With active + finished jobs: navigate Minimize, Abort, Dismiss, Clear; preserve focus across updates.
  await page.evaluate(() => {
    const jl = window.__btgwApp.jobList;
    const jobs = jl.jobs;
    window.__testAborted = false;
    window.__j1 = jobs.start({ title: 'Upload firmware.bin', progress: 0.25, onAbort: () => { window.__testAborted = true; } });
    window.__j2 = jobs.start({ title: 'Download log.txt', progress: 0.5 });
    jobs.finish(window.__j2);
    window.__j3 = jobs.start({ title: 'Compile app.c', progress: 0.5 });
    jobs.finish(window.__j3, { error: 'syntax error' });
  });

  await expect(dlg).toBeVisible();
  await expect(page.locator('#jobs-btn')).toBeVisible();

  // Alt+A hides it even when jobs are running, leaving the top-bar ring visible.
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeHidden();
  await expect(page.locator('#jobs-btn')).toBeVisible();

  // Top bar keyboard navigation can reach #jobs-btn and open Operations.
  await page.keyboard.press('Alt+Digit0');
  const reachedJobsBtn = await page.evaluate(() => document.activeElement?.id === 'jobs-btn');
  if (!reachedJobsBtn) {
    for (let i = 0; i < 6; i++) {
      await page.keyboard.press('KeyL');
      if (await page.evaluate(() => document.activeElement?.id === 'jobs-btn')) break;
    }
  }
  await expect(page.locator('#jobs-btn')).toBeFocused();
  await page.keyboard.press('Enter');
  await expect(dlg).toBeVisible();

  // Opening via toggle focuses the first job's Abort button.
  await expect(dlg.locator('.jobs-abort')).toBeFocused();

  // k / ArrowUp reaches the Minimize (–) button in the modal header!
  await page.keyboard.press('KeyK');
  await expect(dlg.locator('.modal-close')).toBeFocused();

  // Enter on Minimize hides the modal.
  await page.keyboard.press('Enter');
  await expect(dlg).toBeHidden();

  // Reopen with Alt+A, verify hiding with Alt+A works even when focus is in another window.
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeVisible();
  await page.evaluate(() => window.__btgwApp._layout.focus('console', { dom: true }));
  await expect(dlg).toBeVisible();
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg).toBeHidden();

  // Reopen with Alt+A and walk down through Abort -> Dismiss 1 -> Dismiss 2 -> Clear.
  await page.keyboard.press('Alt+KeyA');
  await expect(dlg.locator('.jobs-abort')).toBeFocused();

  // Progress tick must preserve focus on Abort.
  await page.evaluate(() => {
    window.__btgwApp.jobList.jobs.update(window.__j1, { line: 'Upload firmware.bin · 50%', progress: 0.5 });
  });
  await expect(dlg.locator('.jobs-abort')).toBeFocused();

  // Move down to first Dismiss (×), second Dismiss (×), then Clear.
  await page.keyboard.press('KeyJ');
  await expect(dlg.locator('.jobs-x').nth(0)).toBeFocused();
  await page.keyboard.press('KeyJ');
  await expect(dlg.locator('.jobs-x').nth(1)).toBeFocused();
  await page.keyboard.press('KeyJ');
  await expect(dlg.locator('.jobs-clear')).toBeFocused();

  // Move back up to first Dismiss (×) and dismiss it with Space; focus stays inside Operations.
  await page.keyboard.press('KeyK');
  await page.keyboard.press('KeyK');
  await expect(dlg.locator('.jobs-x').nth(0)).toBeFocused();
  await page.keyboard.press('Space');
  await expect(dlg.locator('.jobs-row')).toHaveCount(2);
  await expect.poll(() => page.evaluate(() => document.getElementById('jobs-dlg').contains(document.activeElement))).toBe(true);

  // Move to Abort and trigger it with Enter.
  await page.keyboard.press('KeyK');
  await expect(dlg.locator('.jobs-abort')).toBeFocused();
  await page.keyboard.press('Enter');
  await expect.poll(() => page.evaluate(() => window.__testAborted)).toBe(true);
  await page.evaluate(() => window.__btgwApp.jobList.jobs.finish(window.__j1, { aborted: true }));

  // 'c' clears all finished operations and keeps the modal usable (focus falls back to Minimize).
  await page.keyboard.press('KeyC');
  await expect(dlg.locator('.jobs-empty')).toHaveText('Nothing running.');
  await expect(dlg.locator('.modal-close')).toBeFocused();

  // Esc closes Operations.
  await page.keyboard.press('Escape');
  await expect(dlg).toBeHidden();
});

test('MenuBar keyboard nav: left/right switches top-level menus (honoring custom order & submenus), j/k/Home/End walk items', async ({ page }) => {
  await ready(page);

  const openMenuId = () => page.evaluate(() => window.__btgwApp.windows.get('editor').win.menuBar._openId);
  const focusedAct = () => page.evaluate(() => document.activeElement?.dataset?.act || document.activeElement?.dataset?.subToggle || null);

  // Open Editor's File menu; first visible enabled item is focused and aria-expanded=true.
  await page.click('#pane-editor .ed-m[data-menu="file"]');
  await expect.poll(openMenuId).toBe('file');
  await expect(page.locator('#pane-editor .ed-m[data-menu="file"]')).toHaveAttribute('aria-expanded', 'true');
  await expect.poll(focusedAct).toBe('new');

  // ArrowDown / j / ArrowUp / k / End / Home traverse visible enabled items.
  await page.keyboard.press('ArrowDown');
  await expect.poll(focusedAct).toBe('upload');
  await page.keyboard.press('KeyJ');
  await expect.poll(focusedAct).toBe('restore');
  await page.keyboard.press('KeyK');
  await expect.poll(focusedAct).toBe('upload');
  await page.keyboard.press('End');
  const lastAct = await focusedAct();
  expect(lastAct).toBeTruthy();
  await page.keyboard.press('Home');
  await expect.poll(focusedAct).toBe('new');

  // ArrowRight / l switches top-level menus across File -> PEX -> Lua -> View -> Help -> File.
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('pex');
  await expect(page.locator('#pane-editor .ed-m[data-menu="file"]')).toHaveAttribute('aria-expanded', 'false');
  await expect(page.locator('#pane-editor .ed-m[data-menu="pex"]')).toHaveAttribute('aria-expanded', 'true');
  await expect.poll(focusedAct).toBe('pexpart');

  await page.keyboard.press('KeyL');
  await expect.poll(openMenuId).toBe('lua');
  await page.keyboard.press('KeyL');
  await expect.poll(openMenuId).toBe('view');
  await page.keyboard.press('KeyL');
  await expect.poll(openMenuId).toBe('help');
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('file');

  // ArrowLeft / h goes backwards and wraps File -> Help -> View.
  await page.keyboard.press('ArrowLeft');
  await expect.poll(openMenuId).toBe('help');
  await page.keyboard.press('KeyH');
  await expect.poll(openMenuId).toBe('view');

  // User-customized toolbar order across left/center/right zones (with one menu removed/parked):
  // ArrowRight / ArrowLeft MUST follow the user's configured order and skip parked menus!
  await page.evaluate(() => {
    const bar = window.__btgwApp.windows.get('editor').win.menuBar;
    bar.close();
    bar.saveLayout({ left: ['m:view', 'm:help'], center: ['m:file'], right: ['m:pex'] });
  });
  await page.click('#pane-editor .ed-m[data-menu="view"]');
  await expect.poll(openMenuId).toBe('view');
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('help');
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('file');
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('pex');
  // m:lua was parked/removed, so right wraps straight back to view!
  await page.keyboard.press('ArrowRight');
  await expect.poll(openMenuId).toBe('view');

  // Dynamic menu with an inline collapsible submenu: ArrowRight expands collapsed submenu,
  // ArrowLeft collapses expanded submenu, ArrowLeft again switches to previous top-level menu.
  await page.evaluate(() => {
    const bar = window.__btgwApp.windows.get('editor').win.menuBar;
    bar.close();
    bar.registerMenu({
      id: 'dyn',
      label: 'Tools',
      items: [
        { sub: 'sub1', label: 'Extra', open: false, items: [{ act: 'sub-a', label: 'Item A' }] },
      ],
      onAction: () => {},
    });
  });
  await page.click('#pane-editor .ed-m[data-menu="dyn"]');
  await expect.poll(openMenuId).toBe('dyn');
  await expect.poll(focusedAct).toBe('sub1');
  await page.keyboard.press('ArrowRight');
  await expect(page.locator('#pane-popover [data-sub-toggle="sub1"]')).toHaveAttribute('aria-expanded', 'true');
  await expect.poll(openMenuId).toBe('dyn');
  await page.keyboard.press('ArrowLeft');
  await expect(page.locator('#pane-popover [data-sub-toggle="sub1"]')).toHaveAttribute('aria-expanded', 'false');
  await expect.poll(openMenuId).toBe('dyn');
  // Now collapsed: ArrowLeft switches to the previous top-level menu (help).
  await page.keyboard.press('ArrowLeft');
  await expect.poll(openMenuId).toBe('help');

  // Escape closes menu and returns focus to its top-level menubar button.
  await page.keyboard.press('Escape');
  await expect.poll(openMenuId).toBe(null);
  await expect(page.locator('#pane-editor .ed-m[data-menu="help"]')).toBeFocused();
  await expect(page.locator('#pane-editor .ed-m[data-menu="help"]')).toHaveAttribute('aria-expanded', 'false');
});

test('Editor file tree: unknown files open context menu by default (same as m), known files open directly', async ({ page }) => {
  await ready(page);

  // Seed an unknown-extension firmware file and an extensionless unknown blob alongside a known Lua file.
  await page.evaluate(async () => {
    await fetch('/api/fs/ota/fw_test.mencrypt', { method: 'PUT', body: 'ENCRYPTED_FW' });
    await fetch('/api/fs/ota/mystery_blob', { method: 'PUT', body: 'BLOB' });
    await fetch('/api/fs/lua/known_test.lua', { method: 'PUT', body: 'return 42\n' });
    const ed = window.__btgwApp.windows.get('editor').win;
    await ed.tree.refresh();
    await ed.tree.reveal('ota/fw_test.mencrypt');
    ed.tree.render();
  });

  // 1. Selecting an unknown file via keyboard (Enter / l) opens its context menu (same as pressing m).
  await page.evaluate(() => {
    const ed = window.__btgwApp.windows.get('editor').win;
    ed._files.focus();
    ed._files.setAttribute('data-nav-active', '');
    ed.tree.sel = 'ota/fw_test.mencrypt';
    ed.tree.invalidate();
    ed.tree.render();
  });
  await page.keyboard.press('Enter');
  const fmenu = page.locator('#pane-popover .ed-file-menu');
  await expect(fmenu).toBeVisible();
  await expect(fmenu.locator('.sm-title')).toHaveText('ota/fw_test.mencrypt');
  // Initial focus lands on the first visible menu item ('Open'), not a hidden button!
  await expect(fmenu.getByRole('button', { name: 'Open' })).toBeFocused();
  // File was NOT opened into an editor tab yet.
  await expect(page.locator('#pane-editor .ed-status .ed-name')).toHaveText('No file open');

  // Escape closes menu; clicking an extensionless unknown file also opens its context menu.
  await page.keyboard.press('Escape');
  await expect(fmenu).toBeHidden();
  await page.locator('.ft-row[data-path="ota/mystery_blob"]').click();
  await expect(fmenu).toBeVisible();
  await expect(fmenu.locator('.sm-title')).toHaveText('ota/mystery_blob');

  // Picking 'Open' from the context menu still opens the file explicitly.
  await fmenu.getByRole('button', { name: 'Open' }).click();
  await expect(fmenu).toBeHidden();
  await expect(page.locator('#pane-editor .ed-status .ed-name')).toHaveText('ota/mystery_blob');

  // Known files (e.g., .lua) still open directly on selection without opening the context menu.
  await page.evaluate(async () => {
    const ed = window.__btgwApp.windows.get('editor').win;
    await ed.tree.reveal('lua/known_test.lua');
    ed.tree.render();
  });
  await page.locator('.ft-row[data-path="lua/known_test.lua"]').click();
  await expect(fmenu).toBeHidden();
  await expect(page.locator('#pane-editor .ed-status .ed-name')).toHaveText('lua/known_test.lua');
});

test('PEX partition tab: keyboard navigates buttons + installed/loaded module rows, Spacebar confirms Start/Stop, dynamic hints scoped to tab', async ({ page }) => {
  await ready(page);

  // Stub ws.call for pex.installed, pex.list, pex.load, pex.start, pex.stop, pex.unload
  // so we can drive real partition tables and assert exact start/stop RPCs.
  await page.evaluate(() => {
    const app = window.__btgwApp;
    window.__pexCalls = [];
    const state = {
      installed: {
        mounted: true, size: 131072, free: 65536, largest: 65536, rw_area: 8192, rw_room: 32768, seq: 3, moves: 0,
        modules: [
          { name: 'anker', version: '1.0.0', model: 'm33', offset: 8192, size: 16384, code: 12000, rw: 2048, signed: true, xip_ready: true, loaded: true },
          { name: 'pinecil', version: '1.0.0', model: 'm33', offset: 24576, size: 12288, code: 9000, rw: 1024, signed: true, xip_ready: true, loaded: false },
        ],
      },
      list: {
        pool: { size: 65536, free: 40000, largest: 32000, static: true },
        modules: [
          { name: 'anker', state: 'running', version: '1.0.0', xip: true, code: 12000, rw: 2048 },
          { name: 'ram_only', state: 'stopped', version: '0.1.0', xip: false, code: 4096, rw: 512 },
        ],
      },
    };
    const orig = app.ws.call.bind(app.ws);
    app.ws.call = async (op, params, ...rest) => {
      if (op.startsWith('pex.')) window.__pexCalls.push({ op, params });
      if (op === 'pex.installed') return structuredClone(state.installed);
      if (op === 'pex.list') return structuredClone(state.list);
      if (op === 'pex.load') return { ok: true, name: params?.name };
      if (op === 'pex.start') {
        const name = params?.name;
        const m = state.list.modules.find((x) => x.name === name);
        if (m) m.state = 'running';
        else state.list.modules.push({ name, state: 'running', version: '1.0.0', xip: true, code: 9000, rw: 1024 });
        return { ok: true, name };
      }
      if (op === 'pex.stop') {
        const m = state.list.modules.find((x) => x.name === params?.name);
        if (m) m.state = 'stopped';
        return { ok: true, name: params?.name };
      }
      if (op === 'pex.unload') {
        state.list.modules = state.list.modules.filter((x) => x.name !== params?.name);
        return { ok: true, name: params?.name };
      }
      return orig(op, params, ...rest);
    };
  });

  // Mark keyboard user so #keyhint is visible and open the PEX partition tab.
  await page.keyboard.press('Alt+KeyH');
  await page.evaluate(async () => {
    const ed = window.__btgwApp.windows.get('editor').win;
    await ed._poll();
    await ed.open('pex://partition');
    ed._paintPartition();
  });

  const part = page.locator('#pane-editor .ed-pexpart');
  await expect(part).toBeVisible();
  await expect(part.locator('table.ed-px-table:not(.ed-px-loaded) tr[data-pex]')).toHaveCount(2);
  await expect(part.locator('table.ed-px-loaded tr[data-pex]')).toHaveCount(2);

  // Focus starts on the first module row ('anker'), context is 'editor-pexpart',
  // and bottom hint bar shows dynamic 'stop anker' hint!
  const ankerRow = part.locator('table.ed-px-table:not(.ed-px-loaded) tr[data-pex="anker"]');
  const pinecilRow = part.locator('table.ed-px-table:not(.ed-px-loaded) tr[data-pex="pinecil"]');
  const ramRow = part.locator('table.ed-px-loaded tr[data-pex="ram_only"]');
  await expect(ankerRow).toBeFocused();
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('editor-pexpart');
  await expect(page.locator('#keyhint')).toContainText('stop anker');

  // Pressing j moves down to 'pinecil' row, auto-selects it, keeps focus across re-render,
  // and dynamically updates #keyhint to 'start pinecil'!
  await page.keyboard.press('KeyJ');
  await expect(pinecilRow).toBeFocused();
  await expect(pinecilRow).toHaveClass(/is-sel/);
  await expect(part.locator('.ed-px-detail')).toContainText('pinecil');
  await expect(page.locator('#keyhint')).toContainText('start pinecil');

  // Continuing down reaches the Loaded table rows too; pressing k walks back up to header buttons!
  await page.keyboard.press('KeyJ');
  await expect(part.locator('table.ed-px-loaded tr[data-pex="anker"]')).toBeFocused();
  await page.keyboard.press('KeyJ');
  await expect(ramRow).toBeFocused();
  // Walk back up to pinecil and further up to header buttons.
  await page.keyboard.press('KeyK');
  await page.keyboard.press('KeyK');
  await expect(pinecilRow).toBeFocused();
  await page.keyboard.press('KeyK');
  await expect(ankerRow).toBeFocused();
  await page.keyboard.press('KeyK');
  await expect.poll(() => page.evaluate(() => !!document.activeElement?.closest?.('.ed-px-head'))).toBe(true);

  // Move back down to pinecil (stopped) and press Space -> keyboard-friendly confirm dialog!
  await page.keyboard.press('KeyJ');
  await page.keyboard.press('KeyJ');
  await expect(pinecilRow).toBeFocused();
  await page.keyboard.press('Space');
  const cf = page.locator('#confirm-dlg');
  await expect(cf).toBeVisible();
  await expect(cf.locator('.dlg-title')).toHaveText('Start pinecil?');
  await expect(cf.locator('.cf-cancel')).toBeFocused();
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('confirm');
  await expect(page.locator('#keyhint')).toContainText('Cancel / Confirm');

  // Esc cancels without starting and returns focus cleanly.
  await page.keyboard.press('Escape');
  await expect(cf).toBeHidden();
  expect(await page.evaluate(() => window.__pexCalls.some((c) => c.op === 'pex.start' && c.params?.name === 'pinecil'))).toBe(false);

  // Space again, then l -> Enter confirms Start pinecil!
  await pinecilRow.focus();
  await page.keyboard.press('Space');
  await expect(cf).toBeVisible();
  await page.keyboard.press('KeyL');
  await expect(cf.locator('.cf-ok')).toBeFocused();
  await page.keyboard.press('Enter');
  await expect(cf).toBeHidden();
  await expect.poll(() => page.evaluate(() => window.__pexCalls.some((c) => c.op === 'pex.start' && c.params?.name === 'pinecil'))).toBe(true);

  // Space on running 'anker' opens Stop confirmation; confirming stops & unloads it!
  await ankerRow.focus();
  await page.keyboard.press('Space');
  await expect(cf).toBeVisible();
  await expect(cf.locator('.dlg-title')).toHaveText('Stop anker?');
  await page.keyboard.press('ArrowRight');
  await page.keyboard.press('Enter');
  await expect(cf).toBeHidden();
  await expect.poll(() => page.evaluate(() => window.__pexCalls.some((c) => c.op === 'pex.stop' && c.params?.name === 'anker'))).toBe(true);

  // Hints are strictly scoped: moving to Scanner (Alt+L) or Top bar (Alt+0) clears PEX partition hints.
  await page.keyboard.press('Alt+KeyL');
  await expect(page.locator('#keyhint')).not.toContainText('modules & buttons');
});

test('PEX UI registerHints API displays app-specific hints only when focused in that app and cleans up on removeWindow', async ({ page }) => {
  await ready(page);
  await page.keyboard.press('Alt+KeyH'); // enable keyboard hint bar

  await page.evaluate(() => {
    const app = window.__btgwApp;
    app.addWindow('test_meter_graph', { title: 'Test Graph', short: 'Test Graph', group: 'Test' }, (el) => {
      el.innerHTML = '<div class="pane-body"><button type="button" class="pane-btn tg-btn">Live</button></div>';
      app.ui.registerHints('test_meter_graph', [
        { keys: 'Wheel / Drag', label: 'zoom & pan meter' },
        { keys: 'Space', label: 'toggle live' },
      ]);
      return { dispose() {} };
    });
    app.show('test_meter_graph');
    app._layout.focus('test_meter_graph', { dom: true });
  });

  // Inside test_meter_graph: custom hints are displayed!
  await expect.poll(() => page.evaluate(() => window.__btgwApp.getContext())).toBe('test_meter_graph');
  await expect(page.locator('#keyhint')).toContainText('zoom & pan meter');
  await expect(page.locator('#keyhint')).toContainText('toggle live');

  // Focus top bar (Alt+0): app hints yield immediately to toolbar hints.
  await page.keyboard.press('Alt+Digit0');
  await expect(page.locator('#keyhint')).not.toContainText('zoom & pan meter');
  await expect(page.locator('#keyhint')).toContainText('top bar buttons');
  await page.keyboard.press('Escape');
  await expect(page.locator('#keyhint')).toContainText('zoom & pan meter');

  // Remove the PEX UI window: hints are unregistered automatically.
  await page.evaluate(() => window.__btgwApp.removeWindow('test_meter_graph'));
  expect(await page.evaluate(() => window.__btgwApp.keys.hasHints('test_meter_graph'))).toBe(false);
  await expect(page.locator('#keyhint')).not.toContainText('zoom & pan meter');
});

test('Alt+U / F10 jumps to the active window menu bar, ArrowDown opens menu, ArrowRight switches menus, Alt+U returns', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  await expect(page.locator('#pane-editor .ed-input')).toBeVisible();

  // Focus inside Editor textarea, then leave textarea with Esc so workspace keys apply.
  await page.locator('#pane-editor .ed-input').focus();
  await page.keyboard.press('Alt+KeyU');
  await expect(page.locator('#pane-editor .ed-m[data-menu="file"]')).toBeFocused();

  // ArrowDown opens the focused menu directly; ArrowRight switches to PEX.
  await page.keyboard.press('ArrowDown');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.windows.get('editor').win.menuBar._openId)).toBe('file');
  await page.keyboard.press('ArrowRight');
  await expect.poll(() => page.evaluate(() => window.__btgwApp.windows.get('editor').win.menuBar._openId)).toBe('pex');

  // Escape closes menu back onto PEX button; Alt+U returns focus to the editor textarea.
  await page.keyboard.press('Escape');
  await expect(page.locator('#pane-editor .ed-m[data-menu="pex"]')).toBeFocused();
  await page.keyboard.press('Alt+KeyU');
  await expect(page.locator('#pane-editor .ed-input')).toBeFocused();

  // F10 works from Console too (navigate Editor -> Scanner -> Console via Alt+L, Alt+J).
  await page.keyboard.press('Alt+KeyL');
  await page.keyboard.press('Alt+KeyJ');
  await page.keyboard.press('F10');
  await expect(page.locator('#pane-console .ed-m[data-menu="file"]')).toBeFocused();
  await page.keyboard.press('F10');
  await expect(page.locator('#pane-console .ed-m[data-menu="file"]')).not.toBeFocused();
});
