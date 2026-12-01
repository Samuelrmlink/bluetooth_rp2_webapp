// Peer table for mdns.peers snapshots and mdns.peer events. No DOM.
// A board is tracked once it has a name and an address and is not this board.
// `down`, or a snapshot that no longer lists it, removes it. The caller puts
// back a board whose tool window is still on screen.

import { peerVisible } from './peercaps.js';

/** Addresses, primary first, duplicates dropped. `ip` is included when it is not already listed. */
export function peerAddrs(p) {
  const out = [];
  const push = (s) => {
    if (typeof s !== 'string' || !s || out.includes(s)) return;
    out.push(s);
  };
  if (Array.isArray(p?.ips)) {
    for (const s of p.ips) push(s);
  }
  push(p?.ip);
  return out;
}

function recordFrom(p, now) {
  if (!p || !p.name) return null;
  const ips = peerAddrs(p);
  const rec = {
    name: p.name,
    ip: ips[0] || '',
    ips,
    port: p.port,
    board: p.board,
    assets: p.assets,
    self: !!p.self,
    seen: now,
  };
  return peerVisible(rec) ? rec : null;
}

function changed(a, b) {
  if (a.port !== b.port || a.board !== b.board || a.assets !== b.assets) return true;
  if (a.ip !== b.ip || a.ips.length !== b.ips.length) return true;
  for (let i = 0; i < a.ips.length; i++) {
    if (a.ips[i] !== b.ips[i]) return true;
  }
  return false;
}

function copyOf(peers) {
  const out = {};
  for (const [name, rec] of Object.entries(peers || {})) {
    out[name] = { ...rec, ips: [...(rec.ips || [])] };
  }
  return out;
}

/**
 * Fold one payload into the peer table.
 * `msg` is `{ peers: [...] }` from mdns.peers, or one mdns.peer event.
 * Returns a new table. The input object is not modified.
 * `added` is a name that was not in the table. `updated` is a name whose
 * address list, port, board, or assets changed. The same values are neither.
 */
export function applyPeerMap(peers, msg, now) {
  const prev = peers && typeof peers === 'object' ? peers : {};
  const dropped = [];
  const added = [];
  const updated = [];

  if (msg && Array.isArray(msg.peers)) {
    const next = {};
    for (const p of msg.peers) {
      const rec = recordFrom(p, now);
      if (!rec || next[rec.name]) continue;
      const old = prev[rec.name];
      if (!old) added.push(rec.name);
      else if (changed(old, rec)) updated.push(rec.name);
      next[rec.name] = rec;
    }
    for (const name of Object.keys(prev)) {
      if (!next[name]) dropped.push(name);
    }
    return { peers: next, dropped, added, updated };
  }

  const next = copyOf(prev);
  const name = msg?.name;
  if (!name) return { peers: next, dropped, added, updated };
  if (msg.event === 'down') {
    if (next[name]) {
      delete next[name];
      dropped.push(name);
    }
    return { peers: next, dropped, added, updated };
  }
  const rec = recordFrom(msg, now);
  if (!rec) return { peers: next, dropped, added, updated };
  const old = prev[name];
  if (!old) added.push(name);
  else if (changed(old, rec)) updated.push(name);
  next[name] = rec;
  return { peers: next, dropped, added, updated };
}
