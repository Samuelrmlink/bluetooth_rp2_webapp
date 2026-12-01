// The editor's four states, Save vs Run, vim, and undo -- the walkthrough
// first done by hand on the bench gateway, against the mock device.
import { test, expect } from '@playwright/test';
import { ready } from './helpers.js';

const state = (page) => page.locator('.ed-state');
const row = (page, p) => page.locator(`.ft-row[data-path="${p}"]`);

test('grey -> modified -> saved -> loaded -> changed since -> loaded -> stopped', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.setPref('vim', false));
  page.on('dialog', (d) => d.accept('lua/zz_edit.lua'));
  await page.click('.ed-m[data-menu="file"]');
  await page.click('.ed-menu[data-for="file"] [data-act="new"]');
  await page.click('.ed-input');
  await page.keyboard.type('-- v1\nwhile true do sys.sleep(1000) end\n');
  await expect(state(page)).toContainText('modified');

  await page.keyboard.press('Control+KeyS');
  await expect(state(page)).toHaveText('');
  await expect(row(page, 'lua/zz_edit.lua')).not.toHaveClass(/is-dirty/);

  await page.keyboard.press('F5');                       // draft = the saved text
  await expect(state(page)).toContainText('loaded', { timeout: 8000 });
  await expect(row(page, 'lua/zz_edit.lua').locator('.ft-arena')).toHaveClass(/ft-loaded/);

  await page.keyboard.press('Control+Home');
  await page.keyboard.type('-- v2\n');
  await expect(state(page)).toContainText('modified');
  await page.keyboard.press('Control+KeyS');             // running v1, file now v2
  await expect(state(page)).toContainText('changed since', { timeout: 8000 });
  await expect(row(page, 'lua/zz_edit.lua').locator('.ft-arena')).toHaveClass(/ft-stale/);

  await page.keyboard.press('F5');
  await expect(state(page)).toHaveText(/^\s*loaded$/, { timeout: 8000 });
  await page.keyboard.press('Shift+F5');
  await expect(state(page)).toHaveText('', { timeout: 8000 });
});

test('a script the arena is running shows as loaded when opened', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  await expect(state(page)).toContainText('loaded', { timeout: 8000 });
  await expect(page.locator('.ed-s-arena')).toContainText('arena');
});

test('vim: motions, dd then u restores exactly, and the Esc ladder', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  const ta = page.locator('.ed-input');
  await ta.focus();
  const orig = await ta.inputValue();
  await expect(page.locator('.ed-s-mode')).toHaveText('-- NORMAL --');
  await page.keyboard.press('KeyG'); await page.keyboard.press('KeyG');
  await page.keyboard.press('KeyD'); await page.keyboard.press('KeyD');
  expect((await ta.inputValue()).split('\n').length).toBe(orig.split('\n').length - 1);
  await page.keyboard.press('KeyU');
  expect(await ta.inputValue()).toBe(orig);
  await page.keyboard.press('KeyI');
  await expect(page.locator('.ed-s-mode')).toHaveText('-- INSERT --');
  await page.keyboard.type('XYZ', { delay: 80 });
  await page.keyboard.press('Escape');                   // insert -> normal
  await expect(page.locator('.ed-s-mode')).toHaveText('-- NORMAL --');
  await page.keyboard.press('KeyU');                     // the whole insert is one step
  expect(await ta.inputValue()).toBe(orig);
  await page.keyboard.press('Escape');                   // normal -> leave the text
  expect(await page.evaluate(() => document.activeElement?.classList.contains('ed-input'))).toBe(false);
});

test('undo groups a typed word even with the highlight redrawing between keys', async ({ page }) => {
  await ready(page);
  await page.evaluate(() => window.__btgwApp.setPref('vim', false));
  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  const ta = page.locator('.ed-input');
  const orig = await ta.inputValue();
  await ta.focus();
  await page.keyboard.type('hello', { delay: 120 });
  await page.keyboard.press('Control+KeyZ');
  expect(await ta.inputValue()).toBe(orig);
});

// The toolbar's File / PEX / Lua / View menus: each item for what is open now.
test('menus: File, PEX, Lua and View, their items enabled for the open file', async ({ page }) => {
  await ready(page);
  const menu = (m) => page.locator(`.ed-menu[data-for="${m}"]`);
  const open = (m) => page.click(`.ed-m[data-menu="${m}"]`);
  for (const m of ['file', 'pex', 'lua', 'view', 'help']) await expect(page.locator(`.ed-m[data-menu="${m}"]`)).toBeVisible();

  // nothing open: the file's own actions are off
  await open('file');
  await expect(menu('file')).toBeVisible();
  await expect(menu('file').locator('[data-act="download"]')).toBeDisabled();
  await expect(menu('file').locator('[data-act="new"]')).toBeEnabled();
  await page.keyboard.press('Escape');

  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  await open('lua');
  await expect(menu('lua').locator('[data-act="luarun"]')).toBeEnabled();
  await expect(menu('lua').locator('[data-act="luarun"]')).toContainText('ac_pulse');
  await menu('lua').locator('[data-act="luarun"]').click();
  await expect(page.locator('.ed-state')).toContainText('loaded', { timeout: 8000 });
  await open('lua');
  await menu('lua').locator('[data-act="luastop"]').click();
  await expect(page.locator('.ed-state')).toHaveText('', { timeout: 8000 });

  // PEX: no module selected, Start/Stop say how to get one; the partition opens
  await open('pex');
  await expect(menu('pex').locator('[data-act="pexstart"]')).toBeDisabled();
  await menu('pex').locator('[data-act="pexpart"]').click();
  await expect(page.locator('#pane-editor .ed-name')).toHaveText('PEX partition');

  // View: the file list hides and comes back
  await open('view');
  await menu('view').locator('[data-act="sidebar"]').click();
  await expect(page.locator('#pane-editor .ed-sidebar')).toBeHidden();
  await open('view');
  await expect(menu('view').locator('[data-act="sidebar"]')).toHaveAttribute('aria-checked', 'false');
  await expect(menu('view').locator('[data-act="sidebar"]')).toHaveText(/^File list/);   // the label stays; the tick says
  await menu('view').locator('[data-act="sidebar"]').click();
  await expect(page.locator('#pane-editor .ed-sidebar')).toBeVisible();
});

// Rows highlighted in the file list: a label on the right of the bar says
// how many, and its menu acts on them. None highlighted, no label.
test('the selection label: how many files, and what to do with them', async ({ page }) => {
  await ready(page);
  const sel = page.locator('#pane-editor .ed-sel');
  await expect(sel).toBeHidden();
  await page.evaluate(() => window.__btgwApp.openFile('lua/ac_pulse.lua'));
  await page.locator('.ft-row[data-path="lua/note.lua"]').click({ modifiers: ['Control'] });
  await page.locator('.ft-row[data-path="lua/pinecil.lua"]').click({ modifiers: ['Control'] });
  await expect(sel).toBeVisible();
  await expect(sel).toContainText(/\d+ files selected/);
  await sel.click();
  const menu = page.locator('#pane-popover .ed-file-menu');
  await expect(menu.getByRole('button', { name: /as an archive/ })).toBeVisible();
  await menu.getByRole('button', { name: /Clear the selection/ }).click();
  await expect(sel).toBeHidden();
  // a plain click (here, opening a folder) is not a selection; Ctrl on two
  // files inside it selects those two, not the folder as well
  await page.locator('.ft-row[data-path="lua"]').click();
  await expect(sel).toBeHidden();
  await page.locator('.ft-row[data-path="lua"]').click();         // open it again
  await page.locator('.ft-row[data-path="lua/note.lua"]').click({ modifiers: ['Control'] });
  await page.locator('.ft-row[data-path="lua/pinecil.lua"]').click({ modifiers: ['Control'] });
  await expect(sel).toHaveText(/^2 files selected/);
  // the bar has no title, notice or file buttons any more: those are in the status line and the menus
  await expect(page.locator('#pane-editor .ed-titlebar .ed-name')).toHaveCount(0);
  await expect(page.locator('#pane-editor .ed-status .ed-name')).toHaveText('lua/ac_pulse.lua');
});
