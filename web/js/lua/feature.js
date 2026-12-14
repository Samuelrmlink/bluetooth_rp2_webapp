// The lua feature, installed after the Editor exists (lua requires files, so
// the Editor window is built first): hands it the Lua adapter. Part of the
// feature's load, so "lua ready" means the Editor runs scripts.
import { luaEditor } from './editor.js';

export async function install(app) {
  app.luaEditor = luaEditor;
  const ed = await app.windowReady('editor');
  ed?.attachLua?.(luaEditor);
}
