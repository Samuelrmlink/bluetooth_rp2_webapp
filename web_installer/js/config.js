/**
 * BTGW Device Configuration Builders, Validators & WireGuard `.conf` Parser.
 *
 * Matches the exact on-device LittleFS schemas verified against firmware source:
 *   - cfg/hostname.json   (src/net/gw_lan.c, src/net/mdns.c, esp32c5/main/mdns_adv.c)
 *   - cfg/wifi.json       (src/config/config.c, esp32c5/main/cfg_wifi.c)
 *   - cfg/wireguard.json  (src/net/wg_cfg.c)
 */

import { encodeTar } from './tar.js';

export const WIFI_MODES = ['auto', 'sta', 'ap', 'both', 'off'];
export const WIFI_COEX_MODES = ['window', 'live'];
export const WIFI_MAX_NETS = 8;
export const WIFI_CFG_MAX_BYTES = 1535; // CFG_BUF = 1536 in config.c / cfg_wifi.c
export const TBYB_MODES = ['auto', 'manual', 'hybrid'];

const textEnc = new TextEncoder();

// ---- Hostname (cfg/hostname.json) ----

export function validateHostname(raw) {
  const s = String(raw || '').trim().toLowerCase();
  if (!s) return { ok: false, value: '', error: 'Hostname is empty' };
  if (s.length > 63) return { ok: false, value: s, error: 'Hostname must be at most 63 characters' };
  if (!/^[a-z0-9](?:[a-z0-9-]*[a-z0-9])?$/.test(s)) {
    return { ok: false, value: s, error: 'Use only letters, digits, and hyphens (cannot start or end with a hyphen)' };
  }
  const warning = s.length > 39 ? 'ESP32 firmware truncates hostnames longer than 39 characters.' : null;
  return { ok: true, value: s, error: null, warning };
}

export function buildHostnameJson(raw) {
  const v = validateHostname(raw);
  if (!v.ok) throw new Error(v.error);
  return JSON.stringify({ name: v.value });
}

// ---- Wi-Fi (cfg/wifi.json) ----

function hasJsonUnsafeChars(s) {
  return /["\\\x00-\x1f]/.test(s);
}

export function validateWifiConfig(cfg) {
  const errors = [];
  const mode = WIFI_MODES.includes(cfg?.mode) ? cfg.mode : 'auto';
  const coex = WIFI_COEX_MODES.includes(cfg?.coex) ? cfg.coex : 'window';
  const apSsid = String(cfg?.ap_ssid ?? 'BTGW-Setup').trim();
  const apPsk = String(cfg?.ap_psk ?? 'btgw-setup');

  if (!apSsid || apSsid.length > 32 || hasJsonUnsafeChars(apSsid)) {
    errors.push('Fallback AP SSID must be 1..32 chars without quotes or backslashes');
  }
  if ((apPsk.length > 0 && apPsk.length < 8) || apPsk.length > 63 || hasJsonUnsafeChars(apPsk)) {
    errors.push('Fallback AP password must be empty (open) or 8..63 chars without quotes or backslashes');
  }

  const rawNets = Array.isArray(cfg?.nets) ? cfg.nets : [];
  const nets = [];
  const seen = new Set();
  for (let i = 0; i < rawNets.length; i++) {
    const ssid = String(rawNets[i]?.ssid || '').trim();
    const psk = String(rawNets[i]?.psk ?? '');
    if (!ssid && !psk) continue;
    if (!ssid || ssid.length > 32 || hasJsonUnsafeChars(ssid)) {
      errors.push(`Wi-Fi network #${i + 1}: SSID must be 1..32 chars without quotes or backslashes`);
      continue;
    }
    if ((psk.length > 0 && psk.length < 8) || psk.length > 63 || hasJsonUnsafeChars(psk)) {
      errors.push(`Wi-Fi "${ssid}": password must be empty (open) or 8..63 chars without quotes or backslashes`);
      continue;
    }
    if (seen.has(ssid)) {
      errors.push(`Wi-Fi "${ssid}": duplicate SSID`);
      continue;
    }
    seen.add(ssid);
    nets.push({ ssid, psk });
  }

  if (nets.length > WIFI_MAX_NETS) {
    errors.push(`At most ${WIFI_MAX_NETS} Wi-Fi networks are supported by firmware`);
  }

  // Emit exact positional key order expected by src/config/config.c & esp32c5/main/cfg_wifi.c
  const obj = { mode, coex, ap_ssid: apSsid, ap_psk: apPsk, nets };
  const json = JSON.stringify(obj);
  if (new TextEncoder().encode(json).length > WIFI_CFG_MAX_BYTES) {
    errors.push(`cfg/wifi.json exceeds ${WIFI_CFG_MAX_BYTES} byte firmware buffer limit`);
  }

  return { ok: errors.length === 0, errors, value: obj, json };
}

export function buildWifiJson(cfg) {
  const res = validateWifiConfig(cfg);
  if (!res.ok) throw new Error(res.errors.join('; '));
  return res.json;
}

// ---- WireGuard (cfg/wireguard.json + wg0.conf INI parser) ----

export function isValidIpv4(ip) {
  const s = String(ip || '').trim();
  const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(s);
  if (!m) return false;
  return m.slice(1).every((oct) => Number(oct) >= 0 && Number(oct) <= 255);
}

export function cidrPrefixToMask(prefix) {
  const p = Number(prefix);
  if (!Number.isInteger(p) || p < 0 || p > 32) return null;
  const bits = p === 0 ? 0 : (0xffffffff << (32 - p)) >>> 0;
  return [
    (bits >>> 24) & 0xff,
    (bits >>> 16) & 0xff,
    (bits >>> 8) & 0xff,
    bits & 0xff,
  ].join('.');
}

export function defaultProbeIp(address, netmask) {
  if (!isValidIpv4(address) || !isValidIpv4(netmask)) return '';
  const a = address.split('.').map(Number);
  const m = netmask.split('.').map(Number);
  const p = [
    a[0] & m[0],
    a[1] & m[1],
    a[2] & m[2],
    (a[3] & m[3]) | 1,
  ];
  if (p[0] === a[0] && p[1] === a[1] && p[2] === a[2] && p[3] === a[3]) return '';
  return p.join('.');
}

/**
 * Validate a 32-byte base64 WireGuard key (matches src/net/wg_cfg.c wg_b64_decode32).
 */
export function isValidWgKey(b64) {
  const s = String(b64 || '').trim();
  if (!/^[A-Za-z0-9+/]{42,44}={0,2}$/.test(s)) return false;
  let acc = 0;
  let bits = 0;
  let bytes = 0;
  let i = 0;
  for (; i < s.length && s[i] !== '='; i++) {
    const code = s.charCodeAt(i);
    let v = -1;
    if (code >= 65 && code <= 90) v = code - 65;
    else if (code >= 97 && code <= 122) v = code - 97 + 26;
    else if (code >= 48 && code <= 57) v = code - 48 + 52;
    else if (code === 43) v = 62;
    else if (code === 47) v = 63;
    if (v < 0) return false;
    acc = (acc << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes++;
      if (bytes > 32) return false;
    }
  }
  while (i < s.length && s[i] === '=') i++;
  return bytes === 32 && i === s.length;
}

function splitCidrList(val) {
  return String(val || '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean);
}

function parseIpv4Cidr(token, defaultPrefix = 24) {
  const t = String(token || '').trim();
  if (!t || t.includes(':')) return null; // skip IPv6
  const slash = t.indexOf('/');
  const ip = (slash >= 0 ? t.slice(0, slash) : t).trim();
  if (!isValidIpv4(ip)) return null;
  const prefix = slash >= 0 ? Number(t.slice(slash + 1).trim()) : defaultPrefix;
  const mask = cidrPrefixToMask(prefix);
  if (!mask) return null;
  return { ip, prefix, mask };
}

function parseEndpoint(raw) {
  const s = String(raw || '').trim();
  if (!s) return { host: '', port: 51820, isIpv6: false };
  // [ipv6]:port
  const v6 = /^\[([^\]]+)\]:(\d+)$/.exec(s);
  if (v6) {
    return { host: v6[1], port: Number(v6[2]), isIpv6: true };
  }
  const colon = s.lastIndexOf(':');
  if (colon > 0 && /^\d+$/.test(s.slice(colon + 1))) {
    return {
      host: s.slice(0, colon).trim(),
      port: Number(s.slice(colon + 1)),
      isIpv6: false,
    };
  }
  return { host: s, port: 51820, isIpv6: false };
}

/**
 * Parse a standard WireGuard INI configuration (`wg0.conf` / `wireguard.conf`)
 * into BTGW `cfg/wireguard.json` fields + informational metadata (dns, mtu, warnings).
 */
export function parseWireguardConf(iniText) {
  const lines = String(iniText || '').replace(/\r\n?/g, '\n').split('\n');
  let section = '';
  const iface = {};
  const peer = {};
  let peerCount = 0;

  for (const rawLine of lines) {
    // Strip comments starting with # or ; (note: base64 keys never contain # or ;)
    const line = rawLine.replace(/[;#].*$/, '').trim();
    if (!line) continue;
    const secMatch = /^\[([^\]]+)\]$/.exec(line);
    if (secMatch) {
      section = secMatch[1].trim().toLowerCase();
      if (section === 'peer') peerCount++;
      continue;
    }
    const eq = line.indexOf('=');
    if (eq <= 0) continue;
    const key = line.slice(0, eq).trim().toLowerCase();
    const val = line.slice(eq + 1).trim();

    if (section === 'interface') {
      iface[key] = iface[key] ? `${iface[key]}, ${val}` : val;
    } else if (section === 'peer' && peerCount === 1) {
      peer[key] = peer[key] ? `${peer[key]}, ${val}` : val;
    }
  }

  const warnings = [];
  if (peerCount > 1) {
    warnings.push(`Config contains ${peerCount} [Peer] blocks; BTGW uses the first peer.`);
  }

  const addrList = splitCidrList(iface.address);
  let addrParsed = null;
  for (const tok of addrList) {
    addrParsed = parseIpv4Cidr(tok, 24);
    if (addrParsed) break;
  }
  if (addrList.some((t) => t.includes(':'))) {
    warnings.push('IPv6 tunnel Address ignored (BTGW WireGuard is IPv4-only).');
  }

  const allowedList = splitCidrList(peer.allowedips);
  let allowedParsed = null;
  for (const tok of allowedList) {
    allowedParsed = parseIpv4Cidr(tok, 32);
    if (allowedParsed) break;
  }
  if (allowedList.length > 1 && allowedList.filter((t) => !t.includes(':')).length > 1) {
    warnings.push('Multiple IPv4 AllowedIPs found; using the first subnet.');
  }

  const ep = parseEndpoint(peer.endpoint);
  if (ep.isIpv6) {
    warnings.push('IPv6 Endpoint is not supported by BTGW firmware; provide an IPv4 endpoint.');
  } else if (ep.host && !isValidIpv4(ep.host)) {
    warnings.push(`Endpoint "${ep.host}" is a hostname — BTGW firmware requires a numeric IPv4 address.`);
  }

  const listenPort = iface.listenport != null && /^\d+$/.test(iface.listenport)
    ? Number(iface.listenport) : 51820;
  const keepalive = peer.persistentkeepalive != null && /^\d+$/.test(peer.persistentkeepalive)
    ? Number(peer.persistentkeepalive) : 25;
  const mtu = iface.mtu != null && /^\d+$/.test(iface.mtu) ? Number(iface.mtu) : null;
  const dns = iface.dns ? splitCidrList(iface.dns) : [];

  const address = addrParsed ? addrParsed.ip : '';
  const netmask = addrParsed ? addrParsed.mask : '255.255.255.0';
  const probeIp = defaultProbeIp(address, netmask);

  const fields = {
    private_key: (iface.privatekey || '').trim(),
    peer_public_key: (peer.publickey || '').trim(),
    preshared_key: (peer.presharedkey || '').trim(),
    address,
    netmask,
    allowed_ip: allowedParsed ? allowedParsed.ip : '0.0.0.0',
    allowed_mask: allowedParsed ? allowedParsed.mask : '0.0.0.0',
    endpoint: ep.host,
    endpoint_port: ep.port || 51820,
    listen_port: listenPort,
    keepalive,
    probe_ip: probeIp,
  };

  return { fields, meta: { dns, mtu, peerCount }, warnings };
}

export function validateWireguardConfig(cfg) {
  const errors = [];
  const warnings = [];

  const privateKey = String(cfg?.private_key || '').trim();
  const peerPublicKey = String(cfg?.peer_public_key || '').trim();
  const presharedKey = String(cfg?.preshared_key || '').trim();
  const address = String(cfg?.address || '').trim();
  const netmask = String(cfg?.netmask || '255.255.255.0').trim() || '255.255.255.0';
  const allowedIp = String(cfg?.allowed_ip || '0.0.0.0').trim() || '0.0.0.0';
  const allowedMask = String(cfg?.allowed_mask || '0.0.0.0').trim() || '0.0.0.0';
  const endpoint = String(cfg?.endpoint || '').trim();
  const endpointPort = Number(cfg?.endpoint_port ?? 51820);
  const listenPort = Number(cfg?.listen_port ?? 51820);
  const keepalive = Number(cfg?.keepalive ?? 25);
  const probeIp = String(cfg?.probe_ip || '').trim();

  if (!isValidWgKey(privateKey)) {
    errors.push('Private key must be a valid 32-byte base64 WireGuard key');
  }
  if (!isValidWgKey(peerPublicKey)) {
    errors.push('Peer public key must be a valid 32-byte base64 WireGuard key');
  }
  if (presharedKey && !isValidWgKey(presharedKey)) {
    errors.push('Preshared key must be empty or a valid 32-byte base64 key');
  }
  if (!isValidIpv4(address)) {
    errors.push('Tunnel address must be a valid IPv4 address (e.g. 10.255.255.30)');
  }
  if (!isValidIpv4(netmask)) {
    errors.push('Netmask must be a valid IPv4 mask (e.g. 255.255.255.0)');
  }
  if (!isValidIpv4(allowedIp)) {
    errors.push('Allowed IP must be a valid IPv4 address (e.g. 0.0.0.0)');
  }
  if (!isValidIpv4(allowedMask)) {
    errors.push('Allowed mask must be a valid IPv4 mask (e.g. 0.0.0.0)');
  }
  if (!isValidIpv4(endpoint)) {
    errors.push('Endpoint must be a numeric IPv4 address (firmware wg_cfg_parse_json does not resolve DNS)');
  }
  if (!Number.isInteger(endpointPort) || endpointPort < 1 || endpointPort > 65535) {
    errors.push('Endpoint port must be 1..65535');
  }
  if (!Number.isInteger(listenPort) || listenPort < 0 || listenPort > 65535) {
    errors.push('Listen port must be 0..65535');
  }
  if (!Number.isInteger(keepalive) || keepalive < 0 || keepalive > 65535) {
    errors.push('Keepalive must be 0..65535 seconds');
  }
  if (probeIp && !isValidIpv4(probeIp)) {
    errors.push('Probe IP must be empty or a valid IPv4 address');
  }
  if (keepalive === 0) {
    warnings.push('Keepalive 0 disables handshake confirmation monitoring.');
  }

  const out = {
    private_key: privateKey,
    peer_public_key: peerPublicKey,
    ...(presharedKey ? { preshared_key: presharedKey } : {}),
    address,
    netmask,
    allowed_ip: allowedIp,
    allowed_mask: allowedMask,
    endpoint,
    endpoint_port: endpointPort,
    listen_port: listenPort,
    keepalive,
    ...(probeIp ? { probe_ip: probeIp } : {}),
  };

  return { ok: errors.length === 0, errors, warnings, value: out, json: JSON.stringify(out, null, 2) };
}

export function buildWireguardJson(cfg) {
  const res = validateWireguardConfig(cfg);
  if (!res.ok) throw new Error(res.errors.join('; '));
  return res.json;
}

// ---- Config File Array & TBYB Policy Builders ----

/**
 * Build validated config file payloads `[{ path, bytes, json }]` for in-browser
 * `.ota.tar` composition or LittleFS factory image injection.
 */
export function buildConfigFiles(state) {
  const files = [];
  const errors = [];

  if (state?.hostname?.enabled && String(state.hostname.name || '').trim()) {
    const hv = validateHostname(state.hostname.name);
    if (!hv.ok) errors.push(`Hostname: ${hv.error}`);
    else {
      const json = JSON.stringify({ name: hv.value });
      files.push({ path: 'cfg/hostname.json', bytes: textEnc.encode(json), json });
    }
  }

  if (state?.wifi?.enabled) {
    const wv = validateWifiConfig(state.wifi.config);
    if (!wv.ok) errors.push(...wv.errors.map((e) => `Wi-Fi: ${e}`));
    else {
      files.push({ path: 'cfg/wifi.json', bytes: textEnc.encode(wv.json), json: wv.json });
    }
  }

  if (state?.wireguard?.enabled) {
    const wgv = validateWireguardConfig(state.wireguard.config);
    if (!wgv.ok) errors.push(...wgv.errors.map((e) => `WireGuard: ${e}`));
    else {
      files.push({ path: 'cfg/wireguard.json', bytes: textEnc.encode(wgv.json), json: wgv.json });
    }
  }

  return { ok: errors.length === 0, errors, files };
}

/**
 * Build a BTGW-OTA v1 `tbyb` policy object from installer state.
 *
 * Supports `auto` / `manual` / `hybrid` modes, configurable timeout, and
 * automatically seeds an `icmp_ping` gate from `wireguard.probe_ip` (or its
 * default subnet .1 gateway) whenever WireGuard is configured.
 */
export function buildTbybPolicy(state = {}) {
  const t = state?.tbyb || {};
  const mode = TBYB_MODES.includes(t.mode) ? t.mode : 'auto';
  const rawTimeout = Number(t.timeout_s ?? t.timeoutS ?? 180);
  const timeout_s = Number.isFinite(rawTimeout) && rawTimeout >= 15
    ? Math.min(3600, Math.round(rawTimeout))
    : 180;
  const rawMinUp = Number(t.min_uptime_s ?? t.minUptimeS ?? 10);
  const min_uptime_s = Number.isFinite(rawMinUp) && rawMinUp >= 0
    ? Math.min(timeout_s, Math.round(rawMinUp))
    : 10;
  const revert_configs_on_fail = t.revert_configs_on_fail !== false;

  const gates = [];
  if (Array.isArray(t.gates) && t.gates.length > 0) {
    for (const g of t.gates) gates.push({ ...g });
  } else {
    if (state?.wifi?.enabled && state.wifi.config?.mode !== 'off' && state.wifi.config?.mode !== 'ap') {
      gates.push({ type: 'uplink', interface: 'wifi', timeout_s: Math.min(45, timeout_s) });
    }
    // Auto-seed icmp_ping gate from WireGuard probe_ip if configured
    const wgCfg = state?.wireguard?.config || state?.wireguard;
    const wgOn = state?.wireguard?.enabled !== false && !!(wgCfg?.probe_ip || wgCfg?.address);
    const explicitPing = String(t.pingHost || t.icmp_ping || '').trim();
    const rawProbe = explicitPing || (wgOn
      ? (String(wgCfg?.probe_ip || '').trim() || defaultProbeIp(wgCfg?.address, wgCfg?.netmask || '255.255.255.0'))
      : '');
    if (rawProbe && isValidIpv4(rawProbe)) {
      gates.push({
        type: 'icmp_ping',
        host: rawProbe,
        count: Number(t.pingCount) > 0 ? Number(t.pingCount) : 2,
        timeout_s: Math.min(60, timeout_s),
      });
    }
    if (t.bleReady) {
      gates.push({ type: 'ble_ready', timeout_s: Math.min(30, timeout_s) });
    }
    if (t.c6Ready) {
      gates.push({ type: 'c6_ready', timeout_s: Math.min(30, timeout_s) });
    }
  }

  const manual_channels = Array.isArray(t.manual_channels) && t.manual_channels.length > 0
    ? [...t.manual_channels]
    : ['pipe', 'mcumgr_ble', 'mcumgr_udp'];

  const policy = {
    mode,
    timeout_s,
    min_uptime_s,
    revert_configs_on_fail,
    gates,
    manual_channels,
  };
  if (mode === 'hybrid' && t.require_gates_for_manual !== undefined) {
    policy.require_gates_for_manual = !!t.require_gates_for_manual;
  }
  return policy;
}

// ---- Bundle into in-memory POSIX ustar cfg/*.json archive ----

/**
 * Build an in-memory POSIX ustar archive containing the enabled configuration
 * files (`cfg/hostname.json`, `cfg/wifi.json`, `cfg/wireguard.json`).
 *
 * @param {{
 *   hostname?: { enabled: boolean, name: string },
 *   wifi?: { enabled: boolean, config: object },
 *   wireguard?: { enabled: boolean, config: object },
 * }} state
 */
export function buildConfigTar(state) {
  const built = buildConfigFiles(state);
  const files = {};
  for (const f of built.files) {
    files[f.path] = f.json;
  }
  if (!built.ok) {
    return { ok: false, errors: built.errors, files, tarBytes: null };
  }
  const entries = built.files.map((f) => ({ name: f.path, data: f.bytes }));
  const tarBytes = entries.length > 0 ? encodeTar(entries, Math.floor(Date.now() / 1000)) : null;
  return { ok: true, errors: [], files, tarBytes };
}
