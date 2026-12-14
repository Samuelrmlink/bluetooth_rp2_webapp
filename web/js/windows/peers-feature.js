// Other boards on the network get their own Tools heading (peers.js). Not in
// the embed frame, or each board would open another frame of itself.
import { PeerHost } from './peers.js';

export function install(app) {
  if (!document.documentElement.classList.contains('is-embed')) app.peerHost = new PeerHost(app);
}
