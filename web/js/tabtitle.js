// The browser tab is named for the board serving this page: sys.info's
// hostname (ESP images), or mdns.hostname (the RP2). The name is kept per
// tab (sessionStorage), so a socket that drops while the tab is in the
// background, or a reload, keeps it rather than falling back to the
// generic title. Only this page's own board names the tab: a peer reached
// through a remote tool or the Settings device picker does not.

const KEY = 'btgw.tabName';

function remembered() {
  try { return sessionStorage.getItem(KEY) || ''; } catch { return ''; }
}

export function showTabName(name) {
  const n = typeof name === 'string' ? name.trim() : '';
  if (!n) return;
  document.title = n;
  try { sessionStorage.setItem(KEY, n); } catch { /* private mode: the title still changes */ }
}

// At load: the name this tab last showed, until the board says.
export function restoreTabName() {
  const n = remembered();
  if (n) document.title = n;
}

// The board's name, from what it says about itself. info: its sys.info.
export async function boardName(ws, info) {
  if (info?.hostname) return info.hostname;
  if (!(info?.modules || []).includes('mdns')) return '';
  try {
    const st = await ws.call('mdns.hostname');
    return st?.name || (st?.fqdn ? String(st.fqdn).replace(/\.local\.?$/, '') : '');
  } catch {
    return '';
  }
}
