// The core windows: every build has them, so they are built at once. The
// others are listed in web/features.json under their feature and placed as
// LazyWindows until that feature loads (js/features.js, js/lazywin.js).
// Device windows come and go with devices (devices/host.js).
import { ConsoleWindow } from './console.js';
import { HardwareWindow } from './hardware.js';

export const CORE_WINDOWS = [
  { id: 'console', title: 'Console', group: 'Tools', create: ConsoleWindow },
  // needs: offered only while sys.info lists the io module (docs/io-caps.md)
  { id: 'hardware', title: 'Hardware', group: 'Tools', create: HardwareWindow, needs: { modules: ['io'] } },
];

// Where the Tools windows sit in the pickers, whichever feature brings them.
export const WINDOW_ORDER = ['editor', 'scanner', 'gatt', 'gatt-events', 'console', 'hardware'];

// First visit: the editor beside the scanner over the console. A window this
// build lacks leaves its tile empty (tiles.js), so the tree is only kept
// where every window in it exists; otherwise the first window the build has.
export const DEFAULT_TREE = ['row', 0.6, 'editor', ['col', 0.55, 'scanner', 'console']];
