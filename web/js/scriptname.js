// Which files are Lua scripts, by path alone. Core, not the lua feature:
// the file menu and the Scanner name scripts on any board.

// The top-level script a path runs as, or null: lua/x.lua and staged/x.lua
// are the script "x" (lua/x.lua.gz too: stored compressed, the same
// script); anything deeper is a module and cannot be started.
export function scriptNameOf(path) {
  const m = /^(?:lua|staged)\/([A-Za-z0-9_-]+)\.lua(?:\.gz)?$/.exec(path);
  return m ? m[1] : null;
}
