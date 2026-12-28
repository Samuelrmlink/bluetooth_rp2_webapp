#!/usr/bin/env node
/**
 * Headless Playwright E2E verification for BTGW Web Installer (/) and Hosted PC Web App (/app/).
 *
 * Serves a built static site (default /tmp/btgw_installer_site) over a local HTTP server
 * with a mocked /releases/releases.json endpoint, and asserts:
 *   - Zero console errors and zero uncaught page errors on BOTH / and /app/
 *   - Board selection dynamically updates firmware, web UI tar, and flash options
 *   - Pasting a WireGuard wg0.conf auto-populates fields and produces a valid ustar config tar
 *     containing cfg/hostname.json, cfg/wifi.json, and cfg/wireguard.json
 *   - Sequence tickboxes & transport switcher update UI and Hosted App launch URL
 *   - Clicking "Open Hosted BTGW Web App" opens /app/ and boots cleanly in hosted mode
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const { chromium } = require('playwright');

const SITE_DIR = path.resolve(process.argv[2] || '/tmp/btgw_installer_site');

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.mjs': 'application/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.gz': 'application/gzip',
};

const MOCK_RELEASES = [{
  tag_name: 'v2.0.4370',
  name: 'BTGW v2.0.4370',
  published_at: '2026-12-28T00:00:00Z',
  assets: [
    { name: 'btgw-pico2w-v2.0.4370-provision.uf2', size: 1200000, url: './v2.0.4370/pico2w.uf2' },
    { name: 'btgw-xiao-esp32c6-v2.0.4370-merged.bin', size: 1400000, url: './v2.0.4370/xiao-c6.bin' },
    { name: 'btgw-fruit-jam-esp32c6-rf-v2.0.4370-merged.bin', size: 900000, url: './v2.0.4370/fj-c6.bin' },
    { name: 'btgw-web-full-v2.0.4370.tar.gz', size: 280000, url: './v2.0.4370/web-full.tar.gz' },
    { name: 'btgw-web-esp32c6-v2.0.4370.tar.gz', size: 190000, url: './v2.0.4370/web-c6.tar.gz' },
    { name: 'btgw-pex-drivers-v2.0.4370.tar.gz', size: 220000, url: './v2.0.4370/pex.tar.gz' },
  ],
}];

function startServer(rootDir) {
  const server = http.createServer((req, res) => {
    const u = new URL(req.url, 'http://127.0.0.1');
    if (u.pathname === '/releases/releases.json') {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify(MOCK_RELEASES));
      return;
    }
    let rel = decodeURIComponent(u.pathname);
    if (rel.endsWith('/')) rel += 'index.html';
    const full = path.join(rootDir, rel);
    if (!full.startsWith(rootDir) || !fs.existsSync(full) || !fs.statSync(full).isFile()) {
      res.writeHead(404);
      res.end('Not found');
      return;
    }
    const ext = path.extname(full).toLowerCase();
    res.writeHead(200, { 'Content-Type': MIME[ext] || 'application/octet-stream' });
    fs.createReadStream(full).pipe(res);
  });
  return new Promise((resolve) => {
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      resolve({ server, baseUrl: `http://127.0.0.1:${port}` });
    });
  });
}

async function run() {
  assert.ok(fs.existsSync(path.join(SITE_DIR, 'index.html')), `Missing built site at ${SITE_DIR}`);
  assert.ok(fs.existsSync(path.join(SITE_DIR, 'app', 'index.html')), `Missing hosted app at ${SITE_DIR}/app`);

  const { server, baseUrl } = await startServer(SITE_DIR);
  const browser = await chromium.launch({ headless: true });

  try {
    const context = await browser.newContext();
    const page = await context.newPage();

    const errors = [];
    page.on('pageerror', (err) => errors.push(`pageerror: ${err.message}`));
    page.on('console', (msg) => {
      if (msg.type() === 'error') errors.push(`console.error: ${msg.text()}`);
    });

    // 1. Load Installer at /
    await page.goto(`${baseUrl}/`, { waitUntil: 'networkidle' });
    await page.waitForSelector('#board-select option[value="pico2w"]', { state: 'attached' });
    const sourceBadge = await page.textContent('#release-source-badge');
    assert.match(sourceBadge, /Local Mirror/i);

    // 2. Verify board selection updates matched firmware & default web UI tar
    let assetsText = await page.textContent('#asset-summary');
    assert.match(assetsText, /btgw-pico2w-v2\.0\.4370-provision\.uf2/);
    assert.match(assetsText, /btgw-web-full-v2\.0\.4370\.tar\.gz/);

    await page.selectOption('#board-select', 'xiao-esp32c6');
    assetsText = await page.textContent('#asset-summary');
    assert.match(assetsText, /btgw-xiao-esp32c6-v2\.0\.4370-merged\.bin/);
    assert.match(assetsText, /btgw-web-esp32c6-v2\.0\.4370\.tar\.gz/);
    assert.equal(await page.isVisible('#esp-flash-opts'), true);
    assert.equal(await page.isVisible('#rp2-flash-opts'), false);

    await page.selectOption('#board-select', 'fruit-jam-esp32c6-rf');
    assert.equal(await page.isChecked('#chk-step-webtar'), false);

    // Switch back to Pico 2 W for config & transport checks
    await page.selectOption('#board-select', 'pico2w');
    assert.equal(await page.isChecked('#chk-step-webtar'), true);

    // 3. Configure Hostname + Wi-Fi + WireGuard (via wg0.conf paste)
    await page.fill('#cfg-hostname', 'btgw-e2e');
    assert.equal(await page.isChecked('#cfg-hn-enable'), true);

    await page.click('.cfg-tab[data-cfg-tab="wifi"]');
    await page.fill('#wifi-nets-container input[type="text"]', 'LabWiFi');
    await page.fill('#wifi-nets-container input[type="password"]', 'password123');
    assert.equal(await page.isChecked('#cfg-wifi-enable'), true);

    await page.click('.cfg-tab[data-cfg-tab="wireguard"]');
    const sampleWgConf = `[Interface]
PrivateKey = AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=
Address = 10.255.255.30/24
ListenPort = 51820

[Peer]
PublicKey = ICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgICA=
Endpoint = 203.0.113.7:51820
AllowedIPs = 0.0.0.0/0
PersistentKeepalive = 25`;
    await page.fill('#wg-conf-paste', sampleWgConf);
    await page.click('#btn-wg-parse');

    assert.equal(await page.inputValue('#wg-address'), '10.255.255.30');
    assert.equal(await page.inputValue('#wg-netmask'), '255.255.255.0');
    assert.equal(await page.inputValue('#wg-endpoint'), '203.0.113.7');
    assert.equal(await page.inputValue('#wg-probe-ip'), '10.255.255.1');
    assert.equal(await page.isChecked('#cfg-wg-enable'), true);

    // Check Preview tab & verify generated ustar tar parses back cleanly
    await page.click('.cfg-tab[data-cfg-tab="preview"]');
    assert.equal(await page.isDisabled('#btn-download-cfgtar'), false);
    const previewText = await page.textContent('#cfg-preview-code');
    assert.match(previewText, /cfg\/hostname\.json/);
    assert.match(previewText, /cfg\/wifi\.json/);
    assert.match(previewText, /cfg\/wireguard\.json/);

    const tarEntries = await page.evaluate(async () => {
      const { buildConfigTar } = await import('./js/config.js');
      const { parseTar } = await import('./js/tar.js');
      const built = buildConfigTar(window.__btgwInstaller._readConfigState());
      const parsed = parseTar(built.tarBytes);
      return parsed.files.map((f) => ({ path: f.path, text: new TextDecoder().decode(f.data) }));
    });
    assert.equal(tarEntries.length, 3);
    const byPath = Object.fromEntries(tarEntries.map((e) => [e.path, JSON.parse(e.text)]));
    assert.equal(byPath['cfg/hostname.json'].name, 'btgw-e2e');
    assert.equal(byPath['cfg/wifi.json'].nets[0].ssid, 'LabWiFi');
    assert.equal(byPath['cfg/wireguard.json'].endpoint, '203.0.113.7');

    // 4. Verify sequence tickboxes & transport switcher + Hosted Web App link updates
    await page.uncheck('#chk-step-webtar');
    assert.equal(await page.isChecked('#chk-step-webtar'), false);
    await page.uncheck('#chk-auto-reboot');
    assert.equal(await page.isChecked('#chk-auto-reboot'), false);

    assert.equal(await page.getAttribute('#btn-open-hosted-top', 'href'), './app/?transport=serial');
    await page.click('.seg-tab[data-transport="ble"]');
    assert.equal(await page.isVisible('#transport-ble-opts'), true);
    assert.equal(await page.getAttribute('#btn-open-hosted-top', 'href'), './app/?transport=ble');

    await page.click('.seg-tab[data-transport="http"]');
    assert.equal(await page.isVisible('#transport-http-opts'), true);
    await page.click('[data-host-preset="192.168.7.1"]');
    assert.equal(await page.inputValue('#http-host'), '192.168.7.1');
    assert.equal(await page.getAttribute('#btn-open-hosted-top', 'href'), './app/?connect=1&host=192.168.7.1');

    // Switch back to Serial and click "Open Hosted BTGW Web App"
    await page.click('.seg-tab[data-transport="serial"]');
    assert.deepEqual(errors, [], `Installer page errors: ${errors.join('\n')}`);

    // 5. Open Hosted PC Web App via button click (new tab) and verify clean boot!
    const [appPage] = await Promise.all([
      context.waitForEvent('page'),
      page.click('#btn-open-hosted-top'),
    ]);
    const appErrors = [];
    appPage.on('pageerror', (err) => appErrors.push(`pageerror: ${err.message}`));
    appPage.on('console', (msg) => {
      if (msg.type() === 'error') appErrors.push(`console.error: ${msg.text()}`);
    });

    await appPage.waitForLoadState('networkidle');
    await appPage.waitForTimeout(800);
    assert.match(appPage.url(), /\/app\/\?transport=serial$/);
    const hostedMeta = await appPage.evaluate(() => !!document.querySelector('meta[name="btgw-hosted"]'));
    assert.equal(hostedMeta, true, 'Hosted PC Web App has btgw-hosted meta tag');
    const appLoaded = await appPage.evaluate(() => !!window.btgwShellApi || document.body.children.length > 0);
    assert.equal(appLoaded, true, 'Hosted PC Web App mounted cleanly');
    assert.deepEqual(appErrors, [], `Hosted PC Web App errors: ${appErrors.join('\n')}`);

    console.log('PASS: Playwright E2E verified Web Installer (/) and Hosted PC Web App (/app/) with 0 console/page errors!');
  } finally {
    await browser.close();
    server.close();
  }
}

run().catch((e) => {
  console.error('FAIL:', e);
  process.exit(1);
});
