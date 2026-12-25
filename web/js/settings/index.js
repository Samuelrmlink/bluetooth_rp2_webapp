// Settings sections. The core ones are built at once; the rest come with
// their feature (web/features.json "sections") and take their place in
// SECTION_ORDER whenever they arrive.
import { UiSection } from './ui.js';
import { FirmwareSection } from './firmware.js';
import { StartupSection } from './startup.js';
import { SystemSection } from './system.js';

export const CORE_SECTIONS = [UiSection, FirmwareSection, StartupSection, SystemSection];

export const SECTION_ORDER = ['sect-ui', 'sect-name', 'sect-peers', 'sect-wifi', 'sect-nap', 'sect-ethernet', 'sect-uplinks',
  'sect-wireguard', 'sect-bluetooth', 'sect-anker', 'sect-sd', 'sect-crashlog', 'sect-firmware', 'sect-startup', 'sect-system', 'sect-assets'];

// Moves a section's element to its place among the ones already there.
export function placeSection(el, order = SECTION_ORDER) {
  const parent = el?.parentElement;
  if (!parent) return;
  const rank = (id) => { const i = order.indexOf(id); return i < 0 ? order.length : i; };
  const mine = rank(el.id);
  const next = [...parent.children].find((c) => c !== el && c.classList.contains('sect') && rank(c.id) > mine);
  if (next) parent.insertBefore(el, next);
  else parent.appendChild(el);
}
