// Live readout theme registry & host wrapper.

import { km001Theme } from './km001.js';
import { km003cTheme } from './km003c.js';
import { plainTheme } from './plain.js';

export const READOUT_THEMES = [km003cTheme, km001Theme, plainTheme];
export const DEFAULT_THEME = 'km003c';

export class ReadoutHost {
  constructor(bodyEl, themeId = DEFAULT_THEME) {
    this._body = bodyEl;
    this._theme = null;
    this.setTheme(themeId);
  }

  get themeId() {
    return this._theme?.id || DEFAULT_THEME;
  }

  setTheme(id) {
    const t = READOUT_THEMES.find((x) => x.id === id) || READOUT_THEMES[0];
    if (t.id === this._theme?.id) return;
    this._theme = Object.create(t);
    this._body.dataset.theme = t.id;
    this._theme.mount(this._body);
  }

  render(session) {
    this._theme?.render(session);
  }
}
