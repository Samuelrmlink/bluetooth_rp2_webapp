// The e2e suite against the PACKED build (tools/make_pack.mjs): the mock
// device serves only web-dist/, as a gateway serves only its LittleFS.
//   node ../tools/make_pack.mjs && npx playwright test -c playwright.pack.config.js
import base from './playwright.config.js';

export default {
  ...base,
  testIgnore: ['**/pexbuild.sim.spec.js', '**/c6/**'],
  use: {
    ...base.use,
    baseURL: 'http://127.0.0.1:8096',
    // PW_CHROMIUM: a browser to use when the one this Playwright expects is not installed.
    ...(process.env.PW_CHROMIUM ? { launchOptions: { executablePath: process.env.PW_CHROMIUM } } : {}),
  },
  webServer: {
    command: 'python3 dev/devserver.py --port 8096 --static ../web-dist',
    url: 'http://127.0.0.1:8096/',
    reuseExistingServer: false,
  },
};
