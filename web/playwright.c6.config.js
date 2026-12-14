// An ESP32-C6 without BLE (profiles/esp32c6-noble.json), in both layouts --
// packed, and as separate files -- each served by the mock answering
// sys.info as that board does. Runs only the specs written for it
// (tests/e2e/c6/).
//   npx playwright test -c playwright.c6.config.js
import base from './playwright.config.js';

const browser = process.env.PW_CHROMIUM ? { launchOptions: { executablePath: process.env.PW_CHROMIUM } } : {};
const build = (layout, dir) => `node ../tools/make_pack.mjs --profile esp32c6-noble --layout ${layout} --out ${dir} --quiet`;

export default {
  ...base,
  testDir: 'tests/e2e/c6',
  testIgnore: [],
  projects: [
    { name: 'c6-pack', use: { ...base.use, ...browser, baseURL: 'http://127.0.0.1:8097' } },
    { name: 'c6-files', use: { ...base.use, ...browser, baseURL: 'http://127.0.0.1:8098' } },
  ],
  webServer: [
    {
      command: `${build('pack', '.pack-c6')} && python3 dev/devserver.py --port 8097 --static .pack-c6 --board esp32c6`,
      url: 'http://127.0.0.1:8097/',
      reuseExistingServer: false,
    },
    {
      command: `${build('files', '.pack-c6f')} && python3 dev/devserver.py --port 8098 --static .pack-c6f --board esp32c6`,
      url: 'http://127.0.0.1:8098/',
      reuseExistingServer: false,
    },
  ],
};
