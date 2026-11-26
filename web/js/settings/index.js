// Settings sections, in the order they appear.
import { UiSection } from './ui.js';
import { NameSection } from './name.js';
import { WifiSection } from './wifi.js';
import { NapSection } from './nap.js';
import { EthernetSection } from './ethernet.js';
import { UplinksSection } from './uplinks.js';
import { WireguardSection } from './wireguard.js';
import { BluetoothSection } from './bluetooth.js';
import { FirmwareSection } from './firmware.js';
import { SdCardSection } from './sdcard.js';
import { StartupSection } from './startup.js';
import { SystemSection } from './system.js';
import { AssetsSection } from './assets.js';

export const SETTINGS_SECTIONS = [UiSection, NameSection, WifiSection, NapSection, EthernetSection, UplinksSection, WireguardSection, BluetoothSection, SdCardSection, FirmwareSection, StartupSection, SystemSection, AssetsSection];
