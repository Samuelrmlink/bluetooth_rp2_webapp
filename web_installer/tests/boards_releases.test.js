import test from 'node:test';
import assert from 'node:assert/strict';

import { BOARDS, matchReleaseAssets } from '../js/boards.js';
import { fetchReleases } from '../js/releases.js';
import { buildHostedAppUrl } from '../js/app.js';

const MOCK_RELEASE = {
  tag_name: 'v2.0.4370',
  assets: [
    { name: 'btgw-pico2w-v2.0.4370-provision.uf2', size: 1200000, browser_download_url: 'https://example/pico2w.uf2' },
    { name: 'btgw-pico2w-sd-v2.0.4370-provision.uf2', size: 1210000, browser_download_url: 'https://example/pico2w-sd.uf2' },
    { name: 'btgw-pico2w-sd-spp-v2.0.4370-provision.uf2', size: 1220000, browser_download_url: 'https://example/pico2w-sd-spp.uf2' },
    { name: 'btgw-fruit-jam-v2.0.4370-provision.uf2', size: 1300000, browser_download_url: 'https://example/fruit-jam.uf2' },
    { name: 'btgw-fruit-jam-riscv-v2.0.4370-provision.uf2', size: 1280000, browser_download_url: 'https://example/fruit-jam-riscv.uf2' },
    { name: 'btgw-pico2w-riscv-v2.0.4370-provision.uf2', size: 1180000, browser_download_url: 'https://example/pico2w-riscv.uf2' },
    { name: 'btgw-fruit-jam-esp32c6-rf-v2.0.4370-merged.bin', size: 900000, browser_download_url: 'https://example/fruit-jam-c6.bin' },
    { name: 'btgw-waveshare-rp2350b-plus-w-psram-v2.0.4370-provision.uf2', size: 1250000, browser_download_url: 'https://example/ws-psram.uf2' },
    { name: 'btgw-waveshare-rp2350b-plus-w-nopsram-v2.0.4370-provision.uf2', size: 1240000, browser_download_url: 'https://example/ws-nopsram.uf2' },
    { name: 'btgw-pico2-v2.0.4370-provision.uf2', size: 950000, browser_download_url: 'https://example/pico2.uf2' },
    { name: 'btgw-picow-v2.0.4370-provision.uf2', size: 800000, browser_download_url: 'https://example/picow.uf2' },
    { name: 'btgw-pico-v2.0.4370-provision.uf2', size: 600000, browser_download_url: 'https://example/pico.uf2' },
    { name: 'btgw-feather-rp2040-usbh-v2.0.4370-provision.uf2', size: 700000, browser_download_url: 'https://example/feather.uf2' },
    { name: 'btgw-feather-rp2040-usbh-wifi-v2.0.4370-provision.uf2', size: 850000, browser_download_url: 'https://example/feather-wifi.uf2' },
    { name: 'btgw-xiao-esp32c5-psram-v2.0.4370-merged.bin', size: 1500000, browser_download_url: 'https://example/xiao-c5.bin' },
    { name: 'btgw-generic-esp32c5-psram-v2.0.4370-merged.bin', size: 1500000, browser_download_url: 'https://example/gen-c5-psram.bin' },
    { name: 'btgw-generic-esp32c5-nopsram-v2.0.4370-merged.bin', size: 1450000, browser_download_url: 'https://example/gen-c5-nopsram.bin' },
    { name: 'btgw-waveshare-esp32c5-mini-nopsram-v2.0.4370-merged.bin', size: 1450000, browser_download_url: 'https://example/ws-c5-mini.bin' },
    { name: 'btgw-xiao-esp32c6-v2.0.4370-merged.bin', size: 1400000, browser_download_url: 'https://example/xiao-c6.bin' },
    { name: 'btgw-generic-esp32c6-v2.0.4370-merged.bin', size: 1400000, browser_download_url: 'https://example/gen-c6.bin' },
    { name: 'btgw-web-full-v2.0.4370.tar.gz', size: 280000, browser_download_url: 'https://example/web-full.tar.gz' },
    { name: 'btgw-web-esp32c6-v2.0.4370.tar.gz', size: 190000, browser_download_url: 'https://example/web-c6.tar.gz' },
    { name: 'btgw-pex-drivers-v2.0.4370.tar.gz', size: 220000, browser_download_url: 'https://example/pex.tar.gz' },
  ],
};

test('every board in catalog uniquely matches its exact release firmware and default web UI tar', () => {
  const seenFw = new Set();
  for (const board of BOARDS) {
    const m = matchReleaseAssets(board, MOCK_RELEASE);
    assert.ok(m.firmware, `Board ${board.id} did not match any firmware`);
    assert.ok(!seenFw.has(m.firmware.name), `Duplicate firmware match ${m.firmware.name} for ${board.id}`);
    seenFw.add(m.firmware.name);
    assert.ok(m.pexTar?.name.includes('btgw-pex-drivers'), `Board ${board.id} matched PEX tar`);

    if (board.defaultWebTar === 'esp32c6') {
      assert.equal(m.webTar?.name, 'btgw-web-esp32c6-v2.0.4370.tar.gz', `${board.id} uses compact C6 web tar`);
    } else if (board.defaultWebTar === 'full') {
      assert.equal(m.webTar?.name, 'btgw-web-full-v2.0.4370.tar.gz', `${board.id} uses full web tar`);
    } else {
      assert.equal(m.webTar, null, `${board.id} does not use a web tar`);
    }
  }
  assert.equal(seenFw.size, BOARDS.length);
  assert.equal(matchReleaseAssets('fruit-jam', MOCK_RELEASE).companionFirmware?.name, 'btgw-fruit-jam-esp32c6-rf-v2.0.4370-merged.bin');
});

test('fetchReleases normalizes relative mirror asset URLs', async () => {
  const mockFetch = async (url) => ({
    ok: true,
    status: 200,
    async json() {
      return [{
        tag_name: 'v2.0.4370',
        assets: [{ name: 'btgw-pico2w-v2.0.4370-provision.uf2', size: 1024, url: './v2.0.4370/btgw-pico2w-v2.0.4370-provision.uf2' }],
      }];
    },
  });

  const res = await fetchReleases({ customManifestUrl: 'https://example.github.io/btgw/releases/releases.json', fetchImpl: mockFetch });
  assert.equal(res.releases.length, 1);
  assert.equal(res.releases[0].assets[0].url, 'https://example.github.io/btgw/releases/v2.0.4370/btgw-pico2w-v2.0.4370-provision.uf2');
});

test('buildHostedAppUrl carries selected transport and host cleanly', () => {
  assert.equal(buildHostedAppUrl({ transport: 'serial' }), './app/?transport=serial');
  assert.equal(buildHostedAppUrl({ transport: 'ble' }), './app/?transport=ble');
  assert.equal(buildHostedAppUrl({ transport: 'http', host: '192.168.8.1' }), './app/?connect=1&host=192.168.8.1');
  assert.equal(buildHostedAppUrl({ transport: 'http', host: 'http://btgw-lab.local/' }), './app/?connect=1&host=btgw-lab.local');
});
