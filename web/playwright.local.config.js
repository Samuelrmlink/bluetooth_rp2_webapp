// The default suite, with PW_CHROMIUM honoured (see playwright.pack.config.js).
import base from './playwright.config.js';
export default {
  ...base,
  use: { ...base.use, ...(process.env.PW_CHROMIUM ? { launchOptions: { executablePath: process.env.PW_CHROMIUM } } : {}) },
};
