// What the Editor does with Lua, when the lua feature is in this build: the
// arena markers, Run as a draft, Stop, and the staged/committed tiers. The
// Editor holds this as `this.lua`; without it the Editor is a file editor and
// says so when asked to run a script.
//
// Loading this registers the Lua highlighter as well.

import './highlight.js';
import { ScriptIO } from './scriptio.js';
import { arenaMarks, shownArena, shadowedBy } from './status.js';
import { scriptNameOf } from '../scriptname.js';

export const DRAFT_MAX = 32 * 1024;

export function luaEditor(ws) {
  const io = new ScriptIO(ws);
  return {
    io,
    scriptName: scriptNameOf,
    // script.loaded and script.list together: the marks, the tier list, the
    // arena's size. Throws when the board does not answer (no Lua there).
    async poll() {
      const [loaded, list] = await Promise.all([ws.call('script.loaded'), ws.call('script.list')]);
      return { marks: arenaMarks(loaded.units), list, runtime: list.runtime || null };
    },
    arena: (mark, savedHash) => shownArena(mark, savedHash),
    shadowedBy: (path, list) => shadowedBy(path, list),
    draft: (name, text, opts) => io.draft(name, text, opts),
    // LittleFS free space, from a chunk the arena runs (editor/transfer.js).
    evalChunk: (chunk) => ws.call('script.eval', { chunk }),
  };
}
