#!/usr/bin/env python3
"""Serve web/ and answer the WebSocket API, so the app can be built without a board.

Stdlib only -- no npm, no pip. Two modes:

  --mock              synthetic devices; the default, and what the Playwright
                      tests run against
  --device HOST       proxy /ws and /api to a real gateway, so the same page can
                      be driven against hardware with live reload

The mock speaks the real envelope (id/op/params -> id/ok/result, plus evt
frames) because a mock that speaks a dialect of its own tests nothing.
"""
import argparse, base64, hashlib, json, os, re, socket, struct, threading, time
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")

# --- a small synthetic estate -------------------------------------------------
MOCK_DEVICES = [
    {"addr": "7C:E9:13:60:1F:D8", "transport": "le", "addr_type": 0, "rssi": -67,
     "connectable": True, "connected": False, "name": "ASHDJW61F45100348",
     "mfg_data": "ffff027ce913601fd802b405444a573604", "service_uuids": ["ff09"],
     "adv": "020106030209ff12ffffff027ce913601fd802b405444a573604", "rsp": "1209415348444a573631463435313030333438"},
    {"addr": "C4:11:22:33:44:55", "transport": "le", "addr_type": 1, "rssi": -52,
     "connectable": True, "connected": False, "name": "HRM-9000",
     "service_uuids": ["180d", "180f"], "tx_power": -12,
     "adv": "02010605030d180f18020af4040848524d04160f1857", "rsp": "090948524d2d3930303011069ecadc240ee5a9e093f3a3b50100406e"},
    {"addr": "D9:AA:BB:CC:DD:EE", "transport": "le", "addr_type": 1, "rssi": -88,
     "connectable": False, "connected": False, "mfg_data": "4c0012020003",
     "adv": "02010607ff4c0012020003"},
]

MOCK_TREE = {
    "mtu": 255, "ready": True, "truncated": False,
    "services": [
        {"id": "0", "uuid": "1800", "characteristics": [
            {"id": "0.0", "uuid": "2a00", "properties": 2, "flags": ["read"], "descriptors": []}]},
        {"id": "1", "uuid": "180d", "characteristics": [
            {"id": "1.0", "uuid": "2a37", "properties": 16, "flags": ["notify"],
             "descriptors": [{"id": "1.0.0", "uuid": "2902"}]}]},
        {"id": "2", "uuid": "180f", "characteristics": [
            {"id": "2.0", "uuid": "2a19", "properties": 18, "flags": ["read", "notify"],
             "descriptors": [{"id": "2.0.0", "uuid": "2902"}]}]},
        # A vendor service: 128-bit UUIDs, and every kind of write.
        {"id": "3", "uuid": "12345678-1234-5678-9abc-def012345678", "characteristics": [
            {"id": "3.0", "uuid": "12345678-1234-5678-9abc-def012345679", "properties": 14,
             "flags": ["read", "write_no_response", "write"], "descriptors": []},
            {"id": "3.1", "uuid": "12345678-1234-5678-9abc-def01234567a", "properties": 4,
             "flags": ["write_no_response"], "descriptors": []},
            {"id": "3.2", "uuid": "12345678-1234-5678-9abc-def01234567b", "properties": 32,
             "flags": ["indicate"], "descriptors": [{"id": "3.2.0", "uuid": "2902"}]}]},
    ],
}

# What a read returns, per characteristic id; writes to a readable one update it.
MOCK_VALUES_BASE = {"0.0": "6d6f636b", "2.0": "57", "3.0": "0102"}
MOCK_VALUES = dict(MOCK_VALUES_BASE)

def _chr(cid):
    for s in MOCK_TREE["services"]:
        for c in s["characteristics"]:
            if c["id"] == cid:
                return c
    return None

# --- device state shared by every connection, as on a real gateway ----------
#
# A real gateway is one device that every tab talks to, so the filesystem, the
# Lua runtime and the C1000's settings live here, not per connection.
# `test.reset` (mock only) puts all of it back, so each Playwright test starts
# from the same device.
REPO = os.path.join(WEB, "..")

def _png(w, h):
    """A small, valid RGB PNG (green), for the image preview."""
    import zlib
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + b"\x4f\xd0\x7f" * w for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

def _seed_fs():
    fs = {}
    for rel in ["lua/ac_pulse.lua", "lua/pinecil.lua", "lua/profiles/pinecil.lua"]:
        path = os.path.join(REPO, rel)
        if os.path.exists(path):
            fs[rel] = open(path, "rb").read()
    manifest = os.path.join(REPO, "pex/modules/drivers/pinecil.driver.json")
    if os.path.exists(manifest):
        fs["pex/pinecil.driver.json"] = open(manifest, "rb").read()
    # Editor fixture only. Not a file in the repo.
    fs["lua/note.lua"] = b"-- editor fixture\nreturn 1\n"
    fs["cfg/wifi.json"] = b'{"mode":"auto","networks":[{"ssid":"bench"}]}'
    fs["var/wg_epoch.bin"] = b"\x4e\x00\x00\x00"
    # a web app's folder, stored as the device stores web files: compressed,
    # plus pictures (fw 1.95 editor: .gz editing, .bak, image preview)
    import gzip as _gz
    fs["www/demo.js.gz"] = _gz.compress(b"// demo asset\nexport const answer = 42;\n", mtime=0)
    fs["www/logo.svg.gz"] = _gz.compress(b'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">'
                                          b'<rect width="40" height="20" fill="#4fd07f"/></svg>\n', mtime=0)
    fs["www/dot.png"] = _png(3, 2)
    # Placeholder apps so the editor's Run / Stop can be exercised. The bytes
    # are not a real module; pex.load on the mock only checks the file is there.
    fs["pex/anker.m33.pex"] = b"PEX-anker"
    fs["pex/pinecil.m33.pex"] = b"PEX-pinecil"
    return fs

def _mime(path):
    ext = path.rsplit(".", 1)[-1].lower() if "." in path else ""
    return {"js": "text/javascript", "mjs": "text/javascript", "css": "text/css", "html": "text/html",
            "json": "application/json", "svg": "image/svg+xml", "png": "image/png",
            "jpg": "image/jpeg", "jpeg": "image/jpeg", "ico": "image/x-icon", "wasm": "application/wasm",
            "txt": "text/plain", "csv": "text/csv", "log": "text/plain",
            "lua": "text/plain"}.get(ext, "application/octet-stream")

def _sd_request(url):
    """True for /api/sd... and for the public read prefix /sd and /sd/<path>. Not /sdk."""
    p = url.split("?", 1)[0].split("#", 1)[0]
    return p.startswith("/api/sd") or p == "/sd" or p.startswith("/sd/")

def fnv1a(b):
    h = 2166136261
    for x in b: h = ((h ^ x) * 16777619) & 0xFFFFFFFF
    return "%08x" % h

C1000_BASE = {
    "addr": "E8:EE:CC:B6:89:7E", "product_code": "A1761", "product_type": "B105",
    "model_name": "SOLIX C1000(X) Portable Power Station", "serial": "APC5YX0D43200118",
    "battery_pct": 87, "remaining_time_h": 19.5, "total_output_power_w": 24, "total_input_power_w": 0,
    "ac_output_power_w": 24, "ac_input_power_w": 0, "solar_input_power_w": 0, "bms_temp_major_c": 29,
    "ac_output_enabled": 1, "car_output_enabled": 0, "screen_enabled": 1, "ambient_light": 0,
    "ac_frequency_hz": 60, "ac_charge_power_w": 600, "device_timeout_min": 720, "ultra_fast_charging": 0,
    "unknown_b1": 3, "capability_block": "\x02\x01\x01\x01", "fault_major": 0,
    "ac_countdown_s": 0, "car_countdown_s": 0,
}
# The A2687 charger, alongside the C1000. The mock publishes both while the
# flag "anker" is set. That flag stands in for the running PEX module.
# Shape from a real report (2026-10-01); ports are tables, as in the model.
A2687_BASE = {
    "addr": "7C:E9:13:60:1F:D8", "product_type": "B405", "product_code": "A2687", "cipher": "gcm",
    "model_name": "Anker Prime 160W 3-Port GaN Charger (smart display)", "serial": "ASHDJW61F45100348",
    "c1_power": {"mv": 20080, "ma": 2980, "watts": 59.8, "charging": True},
    "c2_power": {"mv": 5096, "ma": 100, "watts": 0.5, "charging": True},
    "c3_power": {"mv": 0, "ma": 0, "watts": 0.0, "charging": False},
    "c1_control": {"on": True, "countdown_s": 300, "countdown_remain_s": 300, "vid": 0, "cable": "100W", "countdown_active": False},
    "c2_control": {"on": True, "countdown_s": 300, "countdown_remain_s": 300, "vid": 0, "cable": "60W", "countdown_active": False},
    "c3_control": {"on": False, "countdown_s": 300, "countdown_remain_s": 300, "vid": 0, "cable": "none", "countdown_active": False},
    "fixed_allocation": "c1_priority", "backlight_pct": 25, "screen_off": "12h", "error_code": 0,
    "charging_protocol": 0, "package_version": 1606, "language": "en", "direction": "up",
    "gyroscope": 1, "custom_mode_number": 1,
    "custom_power": {"mode": 0, "auto_exit": True, "c1_w": 140, "c2_w": 20, "c3_w": 0,
                     "c1_proto": 11, "c2_proto": 11, "c3_proto": 11},
    "connected_device": {"c1": {"brand": 3, "model": 17}, "c2": "none", "c3": "none"},
    "screensaver": {"enabled": True, "flags": 0, "type": 3, "id": 752261, "holiday_id": 0},
}

# The A2687's setters, as the PEX module takes them (a value or its name),
# and what each writes into the state.
A2687_NAMES = {
    "charging_protocol": {"ai": 0, "standard": 1}, "fixed_allocation": {"c1_priority": 0, "laptop_mode": 1},
    "screen_off": {"30s": 0, "1min": 1, "5min": 2, "30min": 3, "12h": 4},
    "direction": {"up": 0, "left": 1, "down": 2, "right": 3}, "language": {"en": 0, "zh": 1, "ja": 2, "de": 3},
}
A2687_SETTERS = {
    **{f"c{i}_on": (0, 1) for i in (1, 2, 3)}, **{f"c{i}_timer_s": range(0, 86401) for i in (1, 2, 3)},
    "charging_protocol": (0, 1), "fixed_allocation": (0, 1), "backlight_pct": range(25, 101),
    "screen_off": range(0, 5), "direction": range(0, 4), "gyroscope": (0, 1), "language": range(0, 4),
    "screensaver_enabled": (0, 1), "custom_mode": None, "protocols": None,
}

def a2687_derive(t):
    # as A2687.lua derive(): the flat fields a write confirms against
    for i in (1, 2, 3):
        c, pw = t[f"c{i}_control"], t[f"c{i}_power"]
        t[f"c{i}_on"] = 1 if c["on"] else 0
        t[f"c{i}_timer_s"] = c["countdown_s"] if c["countdown_active"] else 0
        t[f"c{i}_timer_remain_s"] = c["countdown_remain_s"] if c["countdown_active"] else 0
        t[f"c{i}_w"] = pw["watts"]
    t["screensaver_enabled"] = 1 if t["screensaver"]["enabled"] else 0
    return t

def a2687_set(st, f, v):
    # validate like setter.lua; apply like the charger. Returns None or (error, message).
    if f not in A2687_SETTERS: return ("unknown_field", f"{f} has no captured setter")
    if f == "custom_mode":
        if not isinstance(v, dict): return ("bad_value", "custom_mode takes {mode, auto_exit, c1_w, c2_w, c3_w}")
        ws = [int(v.get(k, -1)) for k in ("c1_w", "c2_w", "c3_w")]
        if any(w != 0 and not 15 <= w <= 140 for w in ws): return ("bad_value", "a port takes 0 or 15..140")
        if sum(ws) > 160: return ("bad_value", f"the ports add up to {sum(ws)} W; the charger has 160")
        cp = st["custom_power"]
        # as the charger reports it: custom_power.mode is the profile in use, 0 outside Custom
        cp.update(mode=int(v.get("mode", 1)), auto_exit=bool(v.get("auto_exit", 1)), c1_w=ws[0], c2_w=ws[1], c3_w=ws[2])
        st["custom_mode_number"] = int(v.get("mode", 1)); st["charging_protocol"] = 2
        return None
    if f == "protocols":
        vals = [v.get(f"c{i}") for i in (1, 2, 3)] if isinstance(v, dict) else v
        if not isinstance(vals, list) or len(vals) != 3 or any(not isinstance(m, int) or not 0 <= m <= 63 for m in vals):
            return ("bad_value", "protocols takes {c1, c2, c3} bit masks (0..63)")
        if any(bin(m & 0x3c).count("1") > 3 for m in vals): return ("bad_value", "at most three of PD 12V and the PPS ranges")
        st["protocols"] = {"c1": vals[0], "c2": vals[1], "c3": vals[2]}
        return None
    if isinstance(v, str) and v in A2687_NAMES.get(f, {}): v = A2687_NAMES[f][v]
    if v not in A2687_SETTERS[f]: return ("bad_value", f"{f} takes {list(A2687_SETTERS[f])[:6]}")
    if f.endswith("_on"):
        st[f"c{f[1]}_control"]["on"] = bool(v)
    elif f.endswith("_timer_s"):
        c = st[f"c{f[1]}_control"]
        if v: c.update(countdown_active=True, countdown_s=v, countdown_remain_s=v)
        else: c["countdown_active"] = False
    elif f == "screensaver_enabled":
        st["screensaver"]["enabled"] = bool(v)
    elif f == "charging_protocol":
        st[f] = v
        st["custom_power"]["mode"] = 0               # leaving Custom, as the charger reports it
    elif f in A2687_NAMES:
        st[f] = {n: k for k, n in A2687_NAMES[f].items()}[v]
    else:
        st[f] = v
    return None

C1000_SETTERS = {"ac_output_enabled": (0, 1), "car_output_enabled": (0, 1),
                 "ambient_light": (0, 1, 2, 3, 4), "screen_enabled": (0, 1),
                 # the countdown timers: seconds, 0 cancels (a range, not a list)
                 "ac_countdown_s": range(0, 86401), "car_countdown_s": range(0, 86401),
                 "ac_charge_power_w": range(100, 1301)}
# A countdown running out switches its output off, as on the C1000.
TIMER_OUTPUT = {"ac_countdown_s": "ac_output_enabled", "car_countdown_s": "car_output_enabled"}

# The W5500 uplink (eth.*), as a board with the module fitted and a DHCP lease.
ETH_BASE = {"present": True, "link": True, "speed": 100, "duplex": "full",
            "mac": "06:e6:61:41:23:45", "mode": "dhcp", "ip": "192.168.50.23",
            "mask": "255.255.255.0", "gw": "192.168.50.1", "dns": "", "dhcp_state": 10,
            "cfg": {"ip": "", "mask": "", "gw": "", "dns": ""},
            "rx_frames": 1520, "tx_frames": 1311, "rx_bytes": 402113, "tx_bytes": 210877,
            "rx_dropped": 0, "rx_nomem": 0, "tx_dropped": 0, "txq_full": 0,
            "resyncs": 0, "tx_timeouts": 0, "bus_busy": 3, "addr_source": "dhcp",
            "link_local_starts": 0, "leases": 1, "dhcp_router": False, "is_default_route": False}

def _ip_ok(s):
    parts = str(s or "").split(".")
    return len(parts) == 4 and all(x.isdigit() and int(x) <= 255 for x in parts)

def _u32(s):
    a = 0
    for x in s.split("."): a = a * 256 + int(x)
    return a

def eth_configure(p):
    """eth.config as the firmware validates it (src/net/eth_w5500.c)."""
    mode = p.get("mode", "dhcp")
    e = STATE["eth"]
    if mode == "dhcp":
        e["mode"] = "dhcp"
        e["cfg"] = {k: p.get(k, "") or "" for k in ("ip", "mask", "gw", "dns")}
        e.update(ip="192.168.50.23", mask="255.255.255.0", gw="192.168.50.1", dns=e["cfg"]["dns"], addr_source="dhcp")
        return {"staged": True}
    if mode == "server":
        ip = p.get("ip") or "192.168.9.1"; mask = p.get("mask") or "255.255.255.0"
        if not _ip_ok(ip) or not _ip_ok(mask): raise ApiError("bad_request", "an address field is not a dotted IPv4 address")
        last = int(ip.split(".")[3])
        if last in (0, 255) or 16 <= last < 24:
            raise ApiError("bad_request", "server address must not be .0, .255 or in the .16-.23 lease range")
        e.update(mode="server", ip=ip, mask=mask, gw="0.0.0.0", addr_source="server",
                 dhcp_router=bool(p.get("dhcp_router")), cfg={"ip": ip, "mask": mask, "gw": "", "dns": ""})
        return {"staged": True}
    if mode != "manual": raise ApiError("bad_request", "mode is dhcp, manual or server")
    ip, mask, gw, dns = (p.get(k, "") or "" for k in ("ip", "mask", "gw", "dns"))
    if not _ip_ok(ip) or _u32(ip) == 0: raise ApiError("bad_request", "manual needs a valid ip")
    if not _ip_ok(mask): raise ApiError("bad_request", "manual needs a valid mask")
    m = _u32(mask); inv = (~m) & 0xFFFFFFFF
    if m == 0 or ((inv + 1) & inv) != 0: raise ApiError("bad_request", "manual needs a valid mask")
    if gw and (not _ip_ok(gw) or (_u32(gw) & m) != (_u32(ip) & m)):
        raise ApiError("bad_request", "gw is not on the ip/mask subnet")
    if dns and not _ip_ok(dns): raise ApiError("bad_request", "dns is not an address")
    e.update(mode="manual", addr_source="manual", ip=ip, mask=mask, gw=gw or "0.0.0.0", dns=dns,
             cfg={"ip": ip, "mask": mask, "gw": gw, "dns": dns})
    return {"staged": True}

# Uplink selection (uplink.*): WiFi active, Ethernet measured and a little worse.
UPLINK_BASE = {"policy": "best", "active": "w0", "probe_ip": "203.0.113.7", "probe_source": "wireguard",
               "switches": 1, "last_switch_ms_ago": 42000,
               "last_switch": {"from": "", "to": "w0", "reason": "initial"},
               "uplinks": [
                   {"name": "w0", "kind": "wifi", "ip": "192.168.1.50", "gw": "192.168.1.1", "state": "ok",
                    "active": True, "rtt_ms": 21, "jitter_ms": 3, "loss_pct": 0, "metric": 27,
                    "samples": 40, "sent": 40, "replies": 40},
                   {"name": "e0", "kind": "ethernet", "ip": "192.168.50.23", "gw": "192.168.50.1", "state": "ok",
                    "active": False, "rtt_ms": 18, "jitter_ms": 1, "loss_pct": 0, "metric": 20,
                    "samples": 40, "sent": 40, "replies": 40}]}

def uplink_policy(p):
    u = STATE["uplink"]
    names = [x["name"] for x in u["uplinks"]]
    if "policy" in p:
        pol = p["policy"]
        if pol not in ("best", "failover") and not (pol.startswith("fixed:") and pol[6:] in names):
            raise ApiError("bad_request", "policy is best, failover or fixed:<iface> (an uplink this build has)")
    if "probe_ip" in p and p["probe_ip"] and not _ip_ok(p["probe_ip"]):
        raise ApiError("bad_request", "probe_ip is not an address")
    if "policy" not in p and "probe_ip" not in p:
        raise ApiError("bad_request", "need \"policy\" and/or \"probe_ip\"")
    if "policy" in p: u["policy"] = p["policy"]
    if "probe_ip" in p:
        u["probe_ip"] = p["probe_ip"] or "203.0.113.7"
        u["probe_source"] = "configured" if p["probe_ip"] else "wireguard"
    if u["policy"].startswith("fixed:"): uplink_switch(u["policy"][6:], "fixed")
    return u

def uplink_switch(name, reason="manual"):
    u = STATE["uplink"]
    target = next((x for x in u["uplinks"] if x["name"] == name), None)
    if not target: raise ApiError("refused", "no such uplink in this build")
    if u["active"] != name:
        u["last_switch"] = {"from": u["active"], "to": name, "reason": reason}
        u["switches"] += 1; u["last_switch_ms_ago"] = 0
        u["active"] = name
        for x in u["uplinks"]: x["active"] = x["name"] == name
    return u

SD_BYTES = 31914983424      # a "32 GB" SDHC card

def _sd_state():
    sd = STATE["sd"]
    if sd["format"]["state"] == "running": return "formatting"
    return sd["state"]

def _sd_tick():
    f = STATE["sd"]["format"]
    if f["state"] == "running":
        el = time.time() - f.get("t0", 0)
        f["done"] = min(f["total"] - 1, int(f["total"] * el / 1.0))
        if el >= 1.0:
            f.update(state="done", phase="done", done=f["total"])
            STATE["sd"].update(files={}, dirs=set(), fs=f["fs"], state="ok")

def _sd_status():
    sd = STATE["sd"]
    _sd_tick()
    st = _sd_state()
    present = st != "none"
    card = None if not present or st == "settling" else {
        "bytes": SD_BYTES, "type": "SDHC",
        "cid": {"mid": 3, "oem": "SD", "name": "SC32G", "rev": "8.0", "serial": "0x1a2b3c4d", "date": "2025-04"}}
    used = sum(len(v) for v in sd["files"].values())
    f = {k: v for k, v in sd["format"].items() if k != "t0"}
    out = {"ok": True, "present": present, "mounted": st == "ok", "state": st, "fs": sd["fs"] if st == "ok" else "-",
           "total": SD_BYTES - 20 * 1024 * 1024 if st == "ok" else 0, "free": SD_BYTES - 20 * 1024 * 1024 - used if st == "ok" else 0,
           "bus": {"type": "sdio", "width": 4, "clock_khz": 18750},
           "format": f, "card": card,
           "options": {"fat32": [4096, 8192, 16384, 32768, 65536],
                       "exfat": [4096, 8192, 16384, 32768, 65536, 131072, 262144, 524288, 1048576]},
           "bench": sd["bench"],
           "worker": {"stack": 4096, "stack_used": 1480, "xfers": 0, "xfer_max": 2}}
    if card: out["defaults"] = {"fs": "fat32", "cluster": {"fat32": 32768, "exfat": 32768}, "align": 4194304}
    return out

STATE = {}
def _seed_pexcc(sd):
    """Copy web/.pex-cc into the mock card as pex-cc/ so Build can fetch it.
    Missing cache is fine (the button then reports a missing file). Format
    still wipes the card; only a reset restores these files."""
    cache = os.path.join(WEB, ".pex-cc")
    if not os.path.isdir(cache):
        return
    for dirpath, _dirs, filenames in os.walk(cache):
        rel = os.path.relpath(dirpath, cache).replace(os.sep, "/")
        if rel == ".":
            rel = ""
        for fn in filenames:
            if fn == "pexcc-host":
                continue
            path = f"{rel}/{fn}" if rel else fn
            card = "pex-cc/" + path
            if len(card) >= 96:
                continue
            with open(os.path.join(dirpath, fn), "rb") as f:
                sd["files"][card] = f.read()
            parts = card.split("/")
            for i in range(1, len(parts)):
                sd["dirs"].add("/".join(parts[:i]))


# The firmware's built-in hostname. cfg/hostname.json replaces it.
DEFAULT_HOSTNAME = "bluetooth-rp2-webapp"

def hostname_label(name):
    if not isinstance(name, str) or not name or len(name) > 63 or name[0] == "-":
        return None
    out = []
    for c in name:
        if "A" <= c <= "Z":
            c = c.lower()
        if not (("a" <= c <= "z") or ("0" <= c <= "9") or c == "-"):
            return None
        out.append(c)
    label = "".join(out)
    if not label or label[0] == "-":
        return None
    return label

def _hostname_state():
    raw = STATE["fs"].get("cfg/hostname.json") if "fs" in STATE else None
    if raw:
        try:
            saved = json.loads(raw.decode()).get("name")
        except (ValueError, AttributeError):
            saved = None
        label = hostname_label(saved) if isinstance(saved, str) else None
        if label:
            return label, "file"
    return DEFAULT_HOSTNAME, "default"

def mdns_hostname(p):
    if "name" not in (p or {}):
        name, source = _hostname_state()
        return {"name": name, "fqdn": name + ".local", "source": source}
    label = hostname_label(p.get("name"))
    if not label:
        raise ApiError("bad_request", "a hostname may contain only letters, digits and hyphens")
    STATE["fs"]["cfg/hostname.json"] = json.dumps({"name": label}).encode()
    return {"name": label, "fqdn": label + ".local", "source": "file", "staged": True}

def reset_state():
    # Built aside and swapped in: a request served while a test resets must
    # see the old state or the new one, never a half-built one (a KeyError
    # and a 500 on /api/fs).
    new = {}
    new["fs"] = _seed_fs()
    # The flag name "anker" stands in for the running PEX module. Telemetry
    # is published while it is set. It is not a Lua file in the tree.
    new["scripts"] = {"anker": {"running": True, "draft": None, "tier": "committed",
                                  "hash": fnv1a(b"pex-anker")}}
    new["modules"] = {}
    new["c1000"] = dict(C1000_BASE)
    new["a2687"] = json.loads(json.dumps(A2687_BASE))
    new["drafts"] = {}
    new["pex"] = {}          # name -> {state}
    new["eth"] = json.loads(json.dumps(ETH_BASE))
    new["wifi"] = {"driver": True, "mode": "sta", "want": "auto", "ssid": "bench", "ip": "192.168.1.50",
                     "ap": False, "ap_ssid": "BTGW-Setup", "ap_psk": "", "error": "", "coex": "window",
                     "last_join_ms": 4200, "last_join_links": 1}
    new["uplink"] = json.loads(json.dumps(UPLINK_BASE))
    new["sd"] = {"state": "ok", "fs": "fat32", "files": {"logs/2026-10-01.csv": b"t,v\n0,1\n", "readme.txt": b"on the card\n"},
                   "dirs": {"logs", "empty"},
                   "format": {"available": True, "state": "idle", "phase": "", "done": 0, "total": 0, "fs": "", "cluster": 0, "error": ""},
                   "bench": {"state": "idle", "mb": 0, "chunk": 4096, "done_kb": 0, "write_kBps": 0, "read_kBps": 0,
                             "card_busy_max_us": 0, "error": ""}}
    _seed_pexcc(new["sd"])
    STATE.update(new)
    for k in [k for k in STATE if k not in new]:
        del STATE[k]
    MOCK_VALUES.clear(); MOCK_VALUES.update(MOCK_VALUES_BASE)
reset_state()

def script_file(name, tier):
    return f"{'staged' if tier == 'staged' else 'lua'}/{name}.lua"

class MockGateway:
    """One instance per connected browser."""
    def __init__(self, send):
        self.send = send
        self.devices = {d["addr"]: dict(d) for d in MOCK_DEVICES}
        self.scanning = False
        self.subscribed = set()     # (addr, id, mode)
        self.policy = "on_demand"
        threading.Thread(target=self._tick, daemon=True).start()

    def _tick(self):
        hr = 62
        while True:
            time.sleep(1.0)
            try:
                if STATE["scripts"].get("anker", {}).get("running"):
                    c = STATE["c1000"]
                    for f, out in TIMER_OUTPUT.items():
                        end = STATE.setdefault("timer_end", {}).get(f)
                        if end:
                            left = max(0, int(end - time.time()))
                            c[f] = left
                            if left == 0:
                                STATE["timer_end"].pop(f, None)
                                c[out] = 0
                    c["ac_output_power_w"] = c["total_output_power_w"] = (22 + int(time.time()) % 5) if c["ac_output_enabled"] else 0
                    self.send({"evt": "profile.anker.telemetry", "data": dict(c)})
                    a = STATE["a2687"]
                    for i in (1, 2, 3):                     # timers count down; at 0 the port goes off
                        cc = a[f"c{i}_control"]
                        if cc["countdown_active"]:
                            cc["countdown_remain_s"] = max(0, cc["countdown_remain_s"] - 1)
                            if cc["countdown_remain_s"] == 0: cc.update(countdown_active=False, on=False)
                        if not cc["on"]: a[f"c{i}_power"].update(mv=0, ma=0, watts=0.0, charging=False)
                    self.send({"evt": "profile.anker.telemetry", "data": a2687_derive(json.loads(json.dumps(a)))})
                if self.scanning:
                    for d in self.devices.values():
                        d["rssi"] = max(-95, min(-40, d["rssi"] + (hash(time.time()) % 5) - 2))
                        self.send({"evt": "scan.device", "data": d})
                for key in list(self.subscribed):
                    addr, cid, mode = key
                    hr = 60 + (hr + 3) % 40
                    c = _chr(cid) or {"uuid": "2a37"}
                    self.send({"evt": "char.value", "data": {
                        "addr": addr, "id": cid, "uuid": c["uuid"], "source": mode,
                        "len": 2, "value": "00%02x" % hr}})
            except Exception:
                return

    def op(self, op, p):
        if op == "sys.info":
            if BOARD:   # --board: another board's sys.info shape (no SD, no Lua, ...)
                return {"firmware": "bluetooth_rp2_webapp (mock)", "uptime_ms": int(time.time() * 1000) % 10**7,
                        "clients": 1, **{k: v for k, v in BOARD.items() if k != "mtu_fixed"}}
            return {"firmware": "bluetooth_rp2_webapp (mock)", "uptime_ms": int(time.time() * 1000) % 10**7,
                    "transports": ["le"], "clients": 1,
                    "modules": ["sys", "bt", "lua", "io", "wifi", "wg", "ota", "eth", "uplink", "mdns", "net", "pex", "fs"]
                    + (["sd"] if STATE["sd"].get("module", True) else [])}
        if op == "bt.state":
            return {"ready": True, "address": "2C:CF:67:C7:DB:56", "max_links": 4}
        if op == "scan.start":
            self.scanning = True
            return {"scanning": True, "active": p.get("active", True),
                    "duration_ms": p.get("duration_ms", 0)}
        if op == "scan.stop":
            self.scanning = False
            self.send({"evt": "scan.done", "data": {"reason": "stopped"}})
            return {"scanning": False}
        if op == "scan.list":
            # Paged like the firmware (1.85+), two per page here so the
            # client's page walk is exercised whatever `limit` it asks for.
            devs = list(self.devices.values())
            off = int(p.get("offset", 0)); lim = min(int(p.get("limit", 1000)), 2)
            page = devs[off:off + lim]
            nxt = off + len(page)
            return {"devices": page, "scanning": self.scanning, "total": len(devs),
                    "next": nxt if nxt < len(devs) else None}
        if op == "dev.list":
            return {"devices": [d for d in self.devices.values() if d["connected"]]}
        if op == "dev.connect":
            d = self.devices.get(p.get("device"))
            if not d: raise ApiError("unknown_device", "not in the scan table")
            d["connected"] = True
            self.send({"evt": "dev.connected", "data": d})
            self.send({"evt": "gatt.discovered", "data": {"addr": d["addr"], "gatt": MOCK_TREE}})
            return {"connecting": True}
        if op == "dev.disconnect":
            d = self.devices.get(p.get("device"))
            if not d or not d["connected"]: raise ApiError("not_connected", "not connected")
            d["connected"] = False
            self.subscribed = {k for k in self.subscribed if k[0] != d["addr"]}
            self.send({"evt": "dev.disconnected", "data": d})
            return {"disconnecting": True}
        if op == "gatt.tree":
            d = self.devices.get(p.get("device"))
            if not d or not d["connected"]: raise ApiError("not_connected", "not connected")
            return MOCK_TREE
        if op == "gatt.read":
            d = self.devices.get(p.get("device"))
            if not d or not d["connected"]: raise ApiError("not_connected", "not connected")
            cid = p.get("id", "0.0")
            c = _chr(cid)
            if not c or "read" not in c["flags"]: raise ApiError("not_permitted", "not readable")
            v = MOCK_VALUES.get(cid, "")
            self.send({"evt": "char.value", "data": {
                "addr": d["addr"], "id": cid, "uuid": c["uuid"],
                "source": "read", "len": len(v) // 2, "value": v}})
            return {"reading": True}
        if op == "gatt.write":
            cid = p.get("id", "")
            c = _chr(cid)
            if not c or not ({"write", "write_no_response"} & set(c["flags"])): raise ApiError("not_permitted", "not writable")
            STATE.setdefault("gatt_writes", []).append({"id": cid, "value": p.get("value", ""), "response": p.get("response", True)})
            if "read" in c["flags"]: MOCK_VALUES[cid] = p.get("value", "")
            return {"written": len(p.get("value", "")) // 2, "response": p.get("response", True)}
        if op == "test.gatt_writes":
            return {"writes": STATE.get("gatt_writes", [])}
        if op == "bt.discoverable":
            transports = (BOARD or {}).get("transports", ["le"])
            ble_sup = "le" in transports
            classic_sup = "classic" in transports or "bnep" in transports
            if "ble" in p:
                if not ble_sup:
                    raise ApiError("unsupported", "BLE peripheral not supported")
                STATE["ble_disc"] = bool(p["ble"])
            if "classic" in p:
                if not classic_sup:
                    raise ApiError("unsupported", "Bluetooth Classic not supported")
                STATE["classic_disc"] = bool(p["classic"])
            ble_on = bool(STATE.get("ble_disc", False)) if ble_sup else False
            classic_on = bool(STATE.get("classic_disc", False)) if classic_sup else False
            return {
                "ble_supported": ble_sup,
                "ble": ble_on,
                "ble_active": ble_on,
                "classic_supported": classic_sup,
                "classic": classic_on,
            }
        if op == "bt.mtu":
            if "max_mtu" in p:
                v = int(p["max_mtu"])
                if v < 23 or v > 255: raise ApiError("bad_request", "max_mtu is 23..255 on this build")
                STATE["max_mtu"] = v
            if (BOARD or {}).get("mtu_fixed"):   # an ESP image: the MTU is a build setting
                if "max_mtu" in p and int(p["max_mtu"]) != BOARD["mtu_fixed"]:
                    raise ApiError("bad_request", f"max_mtu is {BOARD['mtu_fixed']} on this build")
                m = BOARD["mtu_fixed"]
                return {"max_mtu": m, "ceiling": m, "saved": m, "fixed": True, "reboot_needed": False, "links": []}
            m = STATE.get("max_mtu", 255)
            return {"max_mtu": m, "ceiling": 255, "saved": STATE.get("max_mtu", 0), "reboot_needed": False,
                    "links": [{"addr": d["addr"], "mtu": d.get("mtu", MOCK_TREE["mtu"])} for d in self.devices.values() if d["connected"]]}
        if op == "gatt.mtu":
            addr = p.get("device")
            d = self.devices.get(addr)
            if not d or not d["connected"]: raise ApiError("not_connected", "device is not connected")
            want = int(p.get("mtu", 0))
            if want < 23 or want > 255: raise ApiError("bad_request", "mtu must be 23..255 on this build")
            old = d.get("mtu", MOCK_TREE["mtu"])
            peer_cap = d.get("mtu_cap", 247)
            got = min(want, peer_cap)
            d["mtu"] = got
            changed = got != old
            if got == want and changed:
                st, msg = "ok", f"MTU changed: {old} -> {got}"
            elif got == want:
                st, msg = "unchanged", f"MTU confirmed at {got}"
            elif changed:
                st, msg = "capped", f"MTU changed: {old} -> {got} (device capped below {want})"
            else:
                st, msg = "unchanged", f"MTU stayed at {got} (device did not accept {want})"
            def finish_mtu():
                time.sleep(0.05)
                tree = {**MOCK_TREE, "mtu": got}
                self.send({"evt": "gatt.discovered", "data": {"addr": addr, "gatt": tree}})
                self.send({"evt": "gatt.mtu", "data": {
                    "addr": addr, "previous": old, "requested": want, "mtu": got,
                    "changed": changed, "status": st, "message": msg,
                }})
            threading.Thread(target=finish_mtu, daemon=True).start()
            return {"requesting": True, "previous": old, "requested": want, "ceiling": 255}
        if op == "gatt.subscribe":
            d = self.devices.get(p.get("device"))
            if not d or not d["connected"]: raise ApiError("not_connected", "not connected")
            cid = p.get("id", "1.0")
            self.subscribed = {k for k in self.subscribed if not (k[0] == d["addr"] and k[1] == cid)}
            if p.get("mode") != "off": self.subscribed.add((d["addr"], cid, p.get("mode", "notify")))
            return {"mode": p.get("mode", "notify")}
        if op == "bond.policy":
            if "policy" in p:
                if p["policy"] not in ("never", "on_demand", "always"):
                    raise ApiError("bad_request", "policy is never|on_demand|always")
                self.policy = p["policy"]
            return {"policy": self.policy}
        if op == "bond.list":
            return {"policy": self.policy, "bonds": [], "io_capability": STATE.get("io", "no_input_no_output"),
                    "mitm": STATE.get("mitm", False)}
        if op == "bond.io":
            opts = ["no_input_no_output", "display_only", "display_yes_no", "keyboard_only", "keyboard_display"]
            if "io_capability" in p:
                if p["io_capability"] not in opts:
                    raise ApiError("bad_request", "io_capability is " + "|".join(opts))
                STATE["io"] = p["io_capability"]
            if "mitm" in p:
                STATE["mitm"] = bool(p["mitm"])
            return {"io_capability": STATE.get("io", "no_input_no_output"), "mitm": STATE.get("mitm", False), "options": opts}
        if op in ("bond.passkey", "bond.confirm"):
            # As the firmware: any answer is announced so every prompt closes.
            STATE.setdefault("answers", []).append({"op": op, **p})
            self.send({"evt": "security.answered", "data": {"addr": p.get("device"), "by": "api"}})
            if p.get("cancel") or p.get("accept") is False:
                self.send({"evt": "security.failed", "data": {"addr": p.get("device"), "status": 0x13, "reason": 8}})
            else:
                self.send({"evt": "security.bonded", "data": {"addr": p.get("device")}})
            return {"supplied": True}
        if op == "sys.reboot":
            self.send({"evt": "sys.rebooting", "data": {}})
            STATE["rebooted"] = STATE.get("rebooted", 0) + 1
            return {"rebooting": True, "in_ms": 500}
        if op == "script.heap":
            used = 18016 if not STATE["scripts"].get("anker", {}).get("running") else 85424
            return {"arena": {"bytes": 163840, "used": used, "peak": 133768, "blocks": 412, "free_blocks": 9,
                              "free_bytes": 163840 - used, "largest_free": 55120, "alloc_fails": 0,
                              "alloc_fail_last": 0, "header": 16,
                              "free_hist": [{"size": "<64", "n": 3, "bytes": 96}, {"size": ">=16K", "n": 1, "bytes": 55120}]},
                    "objects": {"short_string": {"n": 812, "bytes": 21500}, "table": {"n": 140, "bytes": 30200},
                                "lua_closure": {"n": 320, "bytes": 9100}, "proto": {"n": 290, "bytes": 15800},
                                "thread": {"n": 2, "bytes": 3100}, "total": 79700},
                    "strtab": {"size": 1024, "used": 812},
                    "tables": [{"bytes": 6200, "array": 0, "hash": 256, "name": "registry"},
                               {"bytes": 4100, "array": 0, "hash": 128, "name": "anker"}],
                    "threads": [2600, 500], "unaccounted": used - 79700}
        if op == "script.arena":
            # a tiny but well-formed arena: one 64 B live table block, then one free block
            import struct
            size, base, off = 4096, 0x20010000, int(p.get("offset", 0))
            raw = bytearray(size)
            struct.pack_into("<IIB", raw, 0, 64, base + 80, 0)
            struct.pack_into("<IBB", raw, 16, 0, 0x05, 0)
            struct.pack_into("<IIB", raw, 80, size - 96, 0, 1)
            chunk = bytes(raw[off:off + min(int(p.get("len", 1024)), 1024)])
            return {"base": base, "size": size, "header": 16, "offset": off, "len": len(chunk), "hex": chunk.hex()}
        if op == "script.vm_restart":
            running = [k for k, v in STATE["scripts"].items() if v.get("running")]
            for v in STATE["scripts"].values():
                v["running"] = False
            if p.get("resume"):
                for k in running:
                    STATE["scripts"][k]["running"] = True
            r = {"restarted": True, "stopped": len(running), "resumed": len(running) if p.get("resume") else 0,
                 "before": 85424, "after": 15640, "largest_free_before": 61640, "largest_free": 144000}
            self.send({"evt": "script.vm_restarted", "data": r})
            return r
        if op == "test.pairing":
            # e2e only: the firmware's question, as if a device had asked.
            topic = {"input": "security.passkey_request", "compare": "security.numeric_comparison",
                     "display": "security.passkey_display"}[p.get("action", "input")]
            data = {"addr": p.get("device", "C4:11:22:33:44:55"), "action": p.get("action", "input")}
            if "number" in p:
                data["number"] = p["number"]
            self.send({"evt": topic, "data": data})
            return {"sent": topic}
        if op == "test.emit":                       # mock only: any event, as the firmware would send it
            self.send({"evt": p.get("evt"), "data": p.get("data")})
            return {"ok": True}
        if op == "test.mkdir":
            STATE.setdefault("dirs", set()).add(str(p.get("path", "")).strip("/"))
            return {"ok": True}
        if op == "test.a2687":                      # mock only: the A2687 state and the writes it got
            # set: change the charger behind the page's back (the phone app,
            # Automatic deactivation); lag: seconds before a write shows up
            # in telemetry (default 0.3), to see what the page does meanwhile
            if isinstance(p.get("set"), dict): STATE["a2687"].update(p["set"])
            if "lag" in p: STATE["a2687_lag"] = float(p["lag"])
            return {"state": STATE["a2687"], "writes": STATE.get("a2687_writes", [])}
        if op == "wifi.status":
            return STATE["wifi"]
        if op == "wifi.mode":
            w = STATE["wifi"]
            if "mode" in p:
                if p["mode"] not in ("auto", "sta", "ap", "both", "off"): raise ApiError("bad_request", "mode")
                w["want"] = p["mode"]
            if "coex" in p:
                if p["coex"] not in ("window", "live"): raise ApiError("bad_request", "coex must be window or live")
                w["coex"] = p["coex"]
            return {"mode": w["want"], "coex": w["coex"]}
        if op == "wifi.scan_results":
            return {"aps": []}
        if op == "wifi.networks":
            return {"networks": [{"ssid": "bench"}]}
        if op == "eth.status":
            return STATE["eth"]
        if op == "eth.config":
            return eth_configure(p)
        if op == "uplink.status":
            return STATE["uplink"]
        if op == "uplink.policy":
            return uplink_policy(p)
        if op == "uplink.switch":
            return uplink_switch(p.get("iface", ""))
        if op == "mdns.responder":
            if "enabled" in p:
                STATE["mdns_responder"] = bool(p["enabled"])
            return {"responder": bool(STATE.get("mdns_responder", True))}
        if op == "mdns.peers_config":
            if "enabled" in p:
                STATE["mdns_peers"] = bool(p["enabled"])
            return {"enabled": bool(STATE.get("mdns_peers", True))}
        if op in ("mdns.peers", "mdns.browse"):
            en = bool(STATE.get("mdns_peers", True))
            return {"enabled": en, "peers": [] if not en else list(STATE.get("peers", []))}
        if op == "mdns.hostname":
            return mdns_hostname(p)
        if op == "mdns.status":
            host, _source = _hostname_state()
            return {"hostname": host, "fqdn": host + ".local", "netifs": 2,
                    "responder": bool(STATE.get("mdns_responder", True)),
                    "peers": bool(STATE.get("mdns_peers", True)),
                    "services": [{"instance": host, "type": "_http", "proto": "tcp",
                                  "port": 80, "owner": -1, "txt": ["path=/"]}]}
        if op == "net.forwards":
            return {"rules": STATE.get("forwards", []), "udp_sessions": 0}
        if op == "mdns.groups":
            return {"groups": STATE.get("mdns_groups", [])}
        if op == "sd.status":
            return _sd_status()
        if op == "test.sd":                         # mock only: pull/insert the card, drop the module
            if "state" in p: STATE["sd"]["state"] = p["state"]
            if "module" in p: STATE["sd"]["module"] = bool(p["module"])   # a build without CONFIG_SD
            return {"state": _sd_state()}
        if op == "test.eth":                        # mock only: unplug the cable, pull the module
            if isinstance(p.get("set"), dict): STATE["eth"].update(p["set"])
            return STATE["eth"]
        if op == "test.answers":
            return {"answers": STATE.get("answers", [])}
        if op in ("io.caps", "pins.map", "pins.release", "adc.read", "gpio.get", "gpio.set", "i2c.scan") \
                or (op == "pio.status" and "pio" not in _io_caps()):
            return _io_op(op, p)
        if op == "pio.status":
            return {"blocks": [
                {"pio": 0, "gpio_base": 0, "instr_used": 28, "instr_free": 4,
                 "instr_map": (1 << 28) - 1, "sm_free": 0b1110, "irq_used": 0, "irq_lines": 0,
                 "programs": [{"owner": "sd", "offset": 0, "length": 28, "origin": -1, "sm": 1, "irq": 0, "prot": 1}]},
                {"pio": 1, "gpio_base": -1, "instr_used": 0, "instr_free": 32,
                 "instr_map": 0, "sm_free": 0b1111, "irq_used": 0, "irq_lines": 0, "programs": []},
                {"pio": 2, "gpio_base": 0, "instr_used": 17, "instr_free": 15,
                 "instr_map": (1 << 17) - 1, "sm_free": 0b1010, "irq_used": 0, "irq_lines": 0,
                 "programs": [
                     {"owner": "cyw43", "offset": 0, "length": 6, "origin": -1, "sm": 1, "irq": 0, "prot": 1},
                     {"owner": "sd", "offset": 6, "length": 11, "origin": -1, "sm": 4, "irq": 0, "prot": 1},
                 ]},
            ]}
        if op == "test.static_log":   # mock only: static paths asked for since the last clear
            log = list(STATS["static"])
            if p.get("clear"): STATS["static"].clear()
            return {"paths": log}
        if op.startswith("pex."):
            return self._pex_op(op, p)
        if (op.startswith("script.") and op not in ("script.heap", "script.arena", "script.vm_restart")) \
                or op in ("anker.set", "anker.setters", "anker.history", "anker.screensaver", "test.reset"):
            return self._script_op(op, p)
        raise ApiError("unknown_op", op)

    # --- PEX apps, as far as the editor's Run / Stop buttons see them ------
    def _pex_op(self, op, p):
        name = p.get("name") or ""
        mods = STATE.setdefault("pex", {})
        if op == "pex.list":
            return {"arch": "m33", "policy": "signed-only",
                    "pool": {"size": 73728, "free": 70200, "largest": 69200, "configured_kb": 72, "static": False},
                    "modules": [{"name": n, "state": s["state"], "version": "0.1.0", "model": "reloc",
                                 "xip": bool(s.get("xip", False)), "code": 180, "rw": 4} for n, s in mods.items()]}
        if op == "pex.info":
            s = mods.get(name)
            if not s:
                raise ApiError("not_loaded", name or "not loaded")
            return {"name": name, "state": s["state"]}
        if op == "pex.load":
            path = f"pex/{name}.m33.pex"
            if path not in STATE["fs"]:
                raise ApiError("not_found", "not installed, and no lfs:/pex/<name>.<arch>.pex")
            mods[name] = {"state": "loaded"}
            return {"name": name, "state": "loaded"}
        if op == "pex.start":
            s = mods.get(name)
            if not s:
                raise ApiError("not_loaded", name or "not loaded")
            if s["state"] == "running":
                raise ApiError("wrong state", f"{name} is already running")
            s["state"] = "running"
            return {"started": True}
        if op == "pex.stop":
            s = mods.get(name)
            if not s:
                raise ApiError("not_loaded", name or "not loaded")
            s["state"] = "stopped"
            return {"stopped": True}
        if op == "pex.unload":
            s = mods.get(name)
            if not s:
                raise ApiError("not_loaded", name or "not loaded")
            if s["state"] == "running":
                raise ApiError("busy", f"{name} is running: stop it first")
            del mods[name]
            return {"unloaded": True}
        if op == "pex.install":
            path = f"pex/{name}.m33.pex"
            if path not in STATE["fs"]:
                raise ApiError("not_found", path)
            mods[name] = {"state": "installed", "xip_ready": True}
            return {"name": name, "xip_ready": True, "signed": False, "offset": 8192}
        if op == "pex.installed":
            return {"modules": [{"name": n, "xip_ready": True} for n, s in mods.items() if s.get("state") == "installed"],
                    "free": 0, "size": 262144}
        raise ApiError("unknown_op", op)

    # --- the Lua runtime, as far as the web app sees it ---------------------
    def _script_op(self, op, p):
        fs, scripts = STATE["fs"], STATE["scripts"]
        name = p.get("script") or p.get("name")
        if op == "test.reset":
            reset_state(); return {"reset": True}
        if op == "script.list":
            files = [{"name": k[4:-4], "kind": "script", "tier": "committed", "bytes": len(v)}
                     for k, v in fs.items() if k.startswith("lua/") and k.count("/") == 1 and k.endswith(".lua")]
            files += [{"name": k[7:-4], "kind": "staged", "tier": "staged", "bytes": len(v)}
                      for k, v in fs.items() if k.startswith("staged/") and k.endswith(".lua")]
            return {"scripts": [{"name": n, "running": s["running"], "dead": False, "draft": s["draft"] is not None,
                                 "resumes": 1, "error": ""} for n, s in scripts.items()],
                    "ops": ["anker.set", "anker.screensaver"] if scripts.get("anker", {}).get("running") else [],
                    "files": files,
                    "runtime": {"arena_bytes": 163840, "used": 81920, "peak": 120000, "hook_kills": 0,
                                "budget": 20000, "slice_overruns": 0, "slice_max_ms": 25}}
        if op == "script.loaded":
            units = []
            for n, s in scripts.items():
                if not s["running"]: continue
                f = None if s["tier"] == "draft" else fs.get(script_file(n, s["tier"]))
                units.append({"name": n, "kind": "script", "tier": s["tier"], "hash": s["hash"],
                              "now": fnv1a(f) if f is not None else None})
            if scripts.get("anker", {}).get("running"):
                for m, h in STATE["modules"].items():
                    f = fs.get(f"lua/{m.replace('.', '/')}.lua")
                    units.append({"name": m, "kind": "module", "tier": "committed", "hash": h,
                                  "now": fnv1a(f) if f is not None else None, "users": 1})
            return {"units": units, "truncated": False}
        if op == "script.draft":
            buf = STATE["drafts"].get(name, "") if p.get("offset", 0) else ""
            buf += p.get("source", "")
            STATE["drafts"][name] = buf
            s = scripts.setdefault(name, {"running": False, "draft": None, "tier": "committed", "hash": ""})
            if p.get("final", True):
                s["draft"] = buf
                if p.get("run", True):
                    s.update(running=True, tier="draft", hash=fnv1a(buf.encode()))
            return {"draft": True, "bytes": len(buf), "flash_written": False}
        if op in ("script.start", "script.reload"):
            s = scripts.setdefault(name, {"running": False, "draft": None, "tier": "committed", "hash": ""})
            if s["draft"] is not None:
                s.update(running=True, tier="draft", hash=fnv1a(s["draft"].encode()))
            else:
                for tier in ("staged", "committed"):
                    f = fs.get(script_file(name, tier))
                    if f is not None:
                        s.update(running=True, tier=tier, hash=fnv1a(f)); break
                else:
                    raise ApiError("start_failed", "no draft, staged or committed source for that name")
            return {"started": True} if op == "script.start" else {"reloaded": True}
        if op == "script.stop":
            if name in scripts: scripts[name]["running"] = False
            return {"stopped": True}
        if op == "script.revert":
            s = scripts.get(name)
            if s and s["draft"] is not None: s["draft"] = None
            else: fs.pop(script_file(name, "staged"), None)
            return {"reverted": True}
        if op == "script.stage":
            s = scripts.get(name)
            if not s or s["draft"] is None: raise ApiError("stage_failed", "no draft to stage")
            fs[script_file(name, "staged")] = s["draft"].encode()
            return {"staged": True}
        if op == "script.commit":
            s = scripts.get(name) or {}
            src = s.get("draft").encode() if s.get("draft") is not None else fs.get(script_file(name, "staged"))
            if src is None: raise ApiError("commit_failed", "nothing staged")
            fs[script_file(name, "committed")] = src
            return {"committed": True}
        if op == "script.eval":
            return {"ok": True, "value": f"(mock) {p.get('chunk', '')}"}
        if op == "anker.screensaver":
            # The A2687's upload, as decrypted from the app's own: select says
            # 0x11 (not cached) unless the id was sent before; begin is 0;
            # data acks at window ends with packets received, 0x10 when done.
            if str(p.get("device", "")).upper() != A2687_BASE["addr"]:
                return {"error": "not_this_device", "message": "no screensaver-capable device there"}
            ss = STATE.setdefault("screensaver", {"cached": set(), "got": set(), "count": 0, "id": None})
            step = p.get("step")
            ev = {"addr": A2687_BASE["addr"], "step": step}
            if step == "select":
                ev.update(id=p.get("id"), status=0 if p.get("id") in ss["cached"] else 0x11)
            elif step == "begin":
                ss.update(got=set(), count=int(p.get("count", 0)), id=p.get("id"))
                ev.update(id=p.get("id"), status=0)
            elif step == "data":
                if len(str(p.get("a", ""))) + len(str(p.get("b", ""))) == 0:
                    return {"error": "bad_request", "message": "data needs n and a/b hex"}
                ss["got"].add(int(p.get("n", -1)))
                if not p.get("ack"):
                    return {"queued": True, "step": step}
                have = 0
                while have in ss["got"]:
                    have += 1
                done = have >= ss["count"] > 0
                if done:
                    ss["cached"].add(ss["id"])
                ev.update(n=p.get("n"), status=0x10 if done else 0, received=have)
            else:
                return {"error": "bad_request", "message": "step is select, begin or data"}
            threading.Timer(0.05, lambda: self.send({"evt": "profile.anker.screensaver", "data": ev})).start()
            return {"queued": True, "step": step}
        if op == "anker.history":
            # as the driver: 73 records 5 min apart, oldest first, in packets of
            # 10 (anker.history events), the last packet flagged; a gap on C3
            if str(p.get("device", "")).upper() != A2687_BASE["addr"]: return {"error": "not_this_device"}
            import math
            st = STATE["a2687"]
            def rec(i):
                c2ma = int(400 + 300 * math.sin(i / 7)) if i < 72 else st["c2_power"]["ma"]
                c1ma = 1500 if 24 <= i <= 30 else 0
                c3 = (0xffff, 0xffff) if 20 <= i <= 60 else (5048, 0)
                vals = [(5080 if not c1ma else 15000, c1ma), (5096, c2ma), c3]
                return b"".join(mv.to_bytes(2, "little") + ma.to_bytes(2, "little") for mv, ma in vals)
            recs = [rec(i) for i in range(73)]
            STATE["history_id"] = STATE.get("history_id", 0) + 1
            hid = STATE["history_id"]
            def stream():
                for k in range(0, 73, 10):
                    chunk = recs[k:k + 10]
                    self.send({"evt": "profile.anker.history", "data": {
                        "addr": A2687_BASE["addr"], "id": hid, "seq": k // 10 + 1, "n": len(chunk),
                        "last": k + 10 >= 73, "span_min": 360, "interval_s": 300, "hex": b"".join(chunk).hex()}})
                    time.sleep(0.05)
                self.send({"evt": "profile.anker.history", "data": {"addr": A2687_BASE["addr"], "id": hid, "done": True, "packets": 8, "records": 73}})
            threading.Timer(0.1, stream).start()
            return {"queued": True}
        if op == "anker.setters":
            if str(p.get("device", "")).upper() != A2687_BASE["addr"]: return {"error": "not_this_device"}
            return {"device": A2687_BASE["addr"], "setters": {f: {"verified": True} for f in A2687_SETTERS}}
        if op == "anker.set" and str(p.get("device", "")).upper() == A2687_BASE["addr"]:
            f, v = p.get("field"), p.get("value")
            err = a2687_set(json.loads(json.dumps(STATE["a2687"])), f, v)   # validate on a copy
            if err: return {"error": err[0], "message": err[1]}
            STATE.setdefault("a2687_writes", []).append({"field": f, "value": v})
            threading.Timer(STATE.get("a2687_lag", 0.3), lambda: a2687_set(STATE["a2687"], f, v)).start()
            return {"queued": True, "field": f, "value": v}
        if op == "anker.set":
            # As the driver: only captured setters, only their listed values;
            # a refusal is a result carrying `error`, not a failed call.
            f, v = p.get("field"), p.get("value")
            if f not in C1000_SETTERS: return {"error": "unknown_field", "message": f"{f} has no captured setter"}
            if v not in C1000_SETTERS[f]: return {"error": "bad_value", "message": f"{f} takes {C1000_SETTERS[f]}"}
            if f in TIMER_OUTPUT:
                def start(f=f, v=v):
                    STATE.setdefault("timer_end", {})
                    if v: STATE["timer_end"][f] = time.time() + v
                    else: STATE["timer_end"].pop(f, None)
                    STATE["c1000"][f] = v
                threading.Timer(0.3, start).start()
            else:
                threading.Timer(0.3, lambda: STATE["c1000"].__setitem__(f, v)).start()
            return {"queued": True, "field": f, "value": v}
        raise ApiError("unknown_op", op)

class ApiError(Exception):
    def __init__(self, code, msg): super().__init__(msg); self.code, self.msg = code, msg

def ws_send(sock, text):
    p = text.encode()
    if len(p) < 126:  hdr = struct.pack("!BB", 0x81, len(p))
    elif len(p) < 1 << 16: hdr = struct.pack("!BBH", 0x81, 126, len(p))
    else: hdr = struct.pack("!BBQ", 0x81, 127, len(p))
    sock.sendall(hdr + p)

def ws_recv(sock):
    h = sock.recv(2)
    if len(h) < 2: return None
    ln = h[1] & 0x7F
    if ln == 126: ln = struct.unpack("!H", sock.recv(2))[0]
    elif ln == 127: ln = struct.unpack("!Q", sock.recv(8))[0]
    mask = sock.recv(4) if h[1] & 0x80 else None
    data = b""
    while len(data) < ln:
        c = sock.recv(ln - len(data))
        if not c: return None
        data += c
    if mask: data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
    if (h[0] & 0x0F) == 0x8: return None      # close
    return data.decode(errors="replace")

STATIC = None
STATS = {"static": []}
# --board esp32c6: what that board's sys.info says (as reported on hardware).
BOARDS = {
    "esp32c6": {"board": "esp32c6", "modules": ["fs", "wifi", "pex", "ota", "launch", "io"], "transports": ["wifi"]},
    "esp32-ble": {"board": "esp32c5", "modules": ["fs", "wifi", "pex", "ota", "launch", "bt", "scan"], "transports": ["wifi"], "mtu_fixed": 256},
}
BOARD = None

# io.caps per board (docs/io-caps.md), and the pins each board keeps.
IO_CAPS = {
    None: {"mcu": "rp2350a", "board": "pico2_w",
           "gpio": {"count": 30, "ops": ["get", "set"]},
           "adc": {"bits": 12, "vref": 3.3, "channels": [
               {"ch": 0, "pin": 26, "label": "ADC0"}, {"ch": 1, "pin": 27, "label": "ADC1"},
               {"ch": 2, "pin": 28, "label": "ADC2"}, {"ch": 3, "pin": 29, "label": "ADC3", "reserved": "cyw43"},
               {"ch": 4, "pin": None, "label": "temp", "temp": True}]},
           "pio": {"blocks": 3, "sm": 4, "instr": 32},
           "i2c": {"buses": 2, "default": {"bus": 0, "sda": 4, "scl": 5}},
           "spi": {"buses": 2}, "uart": {"count": 2}, "pwm": {"channels": 24}},
    "esp32c6": {"mcu": "esp32c6", "board": "xiao-c6",
                "gpio": {"count": 31, "ops": ["get", "set"]},
                "adc": {"bits": 12, "vref": 3.3, "channels": [
                    {"ch": c, "pin": c, "label": f"ADC{c}", **({"reserved": "rf-switch"} if c == 3 else {})} for c in range(7)]
                    + [{"ch": 7, "pin": None, "label": "temp", "temp": True}]},
                "i2c": {"buses": 1, "default": {"bus": 0, "sda": 22, "scl": 23}},
                "uart": {"count": 2}, "pwm": {"channels": 6}},
}
IO_KEPT = {
    None: {23: "cyw43", 24: "cyw43", 25: "cyw43", 29: "cyw43"},
    "esp32c6": {3: "rf-switch", 12: "usb", 13: "usb", 24: "flash", 25: "flash", 26: "flash", 27: "flash",
                28: "flash", 29: "flash", 30: "flash", 14: "rf-switch"},
}


def _board_key():
    return BOARD.get("board") if BOARD else None


def _io_caps():
    return IO_CAPS.get(_board_key(), {})


def _io_op(op, p):
    caps = _io_caps()
    if not caps or (op == "pio.status"):
        raise ApiError("unknown_op", op)
    if op == "io.caps":
        return caps
    kept = IO_KEPT.get(_board_key(), {})
    if op == "pins.map":
        return {"pins": [{"pin": i, "state": "reserved", "owner": kept[i]} if i in kept
                         else {"pin": i, "state": "free"} for i in range(caps["gpio"]["count"])]}
    if op == "pins.release":
        return {}
    if op in ("gpio.get", "gpio.set"):
        pin = int(p.get("pin", -1))
        if not 0 <= pin < caps["gpio"]["count"]:
            raise ApiError("bad_request", "no such pin")
        if pin in kept:
            raise ApiError("reserved", kept[pin])
        return {"pin": pin, "value": False} if op == "gpio.get" else {}
    if op == "adc.read":
        ch = next((c for c in caps["adc"]["channels"] if c["ch"] == p.get("channel")), None)
        if not ch:
            raise ApiError("bad_request", "no such channel")
        if ch.get("reserved"):
            raise ApiError("reserved", ch["reserved"])
        if ch.get("temp"):
            return {"channel": ch["ch"], "raw": 876, "volts": 0.706, "celsius": 27.4}
        return {"channel": ch["ch"], "raw": 1234 + ch["ch"], "volts": round((1234 + ch["ch"]) * 3.3 / 4095, 3)}
    if op == "i2c.scan":
        return {"bus": int(p.get("id", 0)), "sda": int(p.get("sda", 0)), "scl": int(p.get("scl", 0)), "found": [0x3C]}
    raise ApiError("unknown_op", op)


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw): super().__init__(*a, directory=WEB, **kw)
    def log_message(self, fmt, *args):
        if "--verbose" in os.environ.get("DEVSERVER_OPTS", ""): super().log_message(fmt, *args)

    def do_GET(self):
        if self.path.split("?")[0] == "/ws":
            return self._ws()
        if _sd_request(self.path):
            return self._sd("GET")
        if self.path.startswith("/api/fs"):
            return self._fs("GET")
        if self.path.startswith("/api/tar"):
            return self._tar()
        if self.path.startswith("/js/ext/"):
            # as the device: static files come from the same filesystem
            # /api/fs writes, so an uploaded extension is servable at once
            from urllib.parse import unquote
            body = STATE["fs"].get(unquote(self.path.split("?")[0]).lstrip("/"))
            if body is None: return self._reply(404, {"ok": False, "error": "not found"})
            ctype = "text/javascript" if self.path.split("?")[0].endswith(".js") else "text/css"
            return self._reply(200, body if isinstance(body, bytes) else body.encode(), ctype)
        if STATIC:
            return self._static()
        return super().do_GET()

    # --static DIR: serve pages the way the device does -- only what is in DIR,
    # <name>.gz first (Content-Encoding: gzip), a folder's index.html, one
    # response per connection. STATS counts what a page load asked for.
    def _static(self):
        from urllib.parse import unquote
        rel = unquote(self.path.split("?")[0].split("#")[0]).lstrip("/") or "index.html"
        STATS["static"].append(rel)
        cands = [rel, rel.rstrip("/") + "/index.html"]
        for c in cands:
            for name, gz in ((c + ".gz", True), (c, False)):
                f = os.path.join(STATIC, name)
                if os.path.isfile(f) and os.path.realpath(f).startswith(os.path.realpath(STATIC)):
                    data = open(f, "rb").read()
                    ctype = self.guess_type(c)
                    self.send_response(200)
                    self.send_header("Content-Type", ctype)
                    if gz: self.send_header("Content-Encoding", "gzip")
                    self.send_header("Content-Length", str(len(data)))
                    self.send_header("Cache-Control", "no-cache")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(data)
                    self.close_connection = True
                    return
        return self._reply(404, {"ok": False, "error": "not found"})

    def do_PUT(self): self._sd("PUT") if _sd_request(self.path) else self._fs("PUT")
    def do_DELETE(self): self._sd("DELETE") if _sd_request(self.path) else self._fs("DELETE")
    def do_POST(self):
        if self.path.split("?")[0] == "/api/pex/install":
            n = int(self.headers.get("Content-Length", 0))
            if n <= 0:
                return self._reply(400, {"ok": False, "error": "empty body"})
            raw = self.rfile.read(n)
            if len(raw) < 4 or raw[:4] != b"PEX!":
                return self._reply(400, {"ok": False, "error": "bad PEX magic"})
            return self._reply(200, {"ok": True, "installed": True, "slot": 0, "already": False, "bytes": len(raw)})
        self._sd("POST") if _sd_request(self.path) else self._fs("POST")

    def do_OPTIONS(self):
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.end_headers()

    def _reply(self, code, body, ctype="application/json", extra=None):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        for k, v in (extra or {}).items(): self.send_header(k, v)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(data)

    # /api/fs, in memory, with the device's shapes: a one-level listing
    # {"dir", "block", "files": [{name, dir:true} | {name, size, alloc}]}, raw
    # file bodies, {"ok":false,"error"} on failure. Folders are implicit,
    # except empty ones (STATE["dirs"], made by test.mkdir); DELETE removes a
    # file or an EMPTY folder, 409 for a folder with anything in it, as fw 1.94.
    def _fs(self, method):
        from urllib.parse import unquote
        fs = STATE["fs"]
        path = unquote(self.path.split("?")[0][len("/api/fs"):]).strip("/")
        # The ESP32 boards refuse cfg/ outright (it holds the Wi-Fi PSK);
        # writes go through sys.secret_put and wifi.* instead.
        if BOARD and BOARD.get("board", "").startswith("esp32") and (path == "cfg" or path.startswith("cfg/")):
            return self._reply(403, {"ok": False, "error": "cfg is not served"})
        if method == "POST" and path == "rename":
            req = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
            src, dst = req.get("from"), req.get("to")
            dirs = STATE.setdefault("dirs", set())
            if dst in fs or dst in dirs or any(k.startswith(dst + "/") for k in fs):
                return self._reply(409, {"ok": False, "error": "exists"})
            if src in fs:
                fs[dst] = fs.pop(src); return self._reply(200, {"ok": True})
            inside = [k for k in list(fs) if k.startswith(src + "/")]
            sub = [d for d in list(dirs) if d == src or d.startswith(src + "/")]
            if not inside and not sub: return self._reply(404, {"ok": False, "error": "not found"})
            for k in inside: fs[dst + k[len(src):]] = fs.pop(k)          # a folder moves whole, as lfs_rename
            for d in sub: dirs.discard(d); dirs.add(dst + d[len(src):])
            return self._reply(200, {"ok": True})
        dirs = STATE.setdefault("dirs", set())
        if method == "PUT" and self.path.split("?")[0].endswith("/"):
            # PUT /api/fs/<folder>/ makes the folder, parents too (fw 1.95)
            if path in fs: return self._reply(409, {"ok": False, "error": "a file has that name"})
            parts = path.split("/")
            for i in range(1, len(parts) + 1): dirs.add("/".join(parts[:i]))
            return self._reply(200, {"ok": True, "dir": True})
        if method == "PUT":
            n = int(self.headers.get("Content-Length", 0))
            if n > 128 * 1024: return self._reply(413, {"ok": False, "error": "too large"})
            fs[path] = self.rfile.read(n); return self._reply(200, {"ok": True, "name": path, "bytes": n})
        if method == "DELETE":
            if path in fs:
                del fs[path]; return self._reply(200, {"ok": True})
            if any(k.startswith(path + "/") for k in list(fs) + list(dirs)):
                return self._reply(409, {"ok": False, "error": "folder is not empty"})
            if path in dirs:
                dirs.discard(path); return self._reply(200, {"ok": True})
            return self._reply(404, {"ok": False, "error": "not found"})
        if path in fs:
            if path.endswith(".gz"):
                # as the device: any .gz goes out Content-Encoding: gzip, typed
                # as what it holds, so a browser fetch gets the contents
                return self._reply(200, fs[path], _mime(path[:-3]), {"Content-Encoding": "gzip"})
            return self._reply(200, fs[path], _mime(path))
        pre = path + "/" if path else ""
        names = {}
        for k in list(fs) + [d + "/" for d in dirs]:
            if k.startswith(pre):
                rest = k[len(pre):]
                if not rest: continue
                if "/" in rest: names[rest.split("/")[0]] = None
                else: names[rest] = len(fs[k])
        if not names and path and path not in dirs: return self._reply(404, {"ok": False, "error": "not found"})
        def alloc(sz):     # as fs.c fs_file_alloc: inline up to 256 B, else CTZ blocks
            if sz <= 256: return 0
            off, b = sz - 1, 4096 - 8
            i = off // b
            if i: i = (off - 4 * (bin(i - 1).count("1") + 2)) // b
            return (i + 1) * 4096
        files = [{"name": n, "dir": True} if sz is None else {"name": n, "size": sz, "alloc": alloc(sz)}
                 for n, sz in sorted(names.items())]
        return self._reply(200, {"dir": path, "block": 4096, "files": files} if path else {"block": 4096, "files": files})

    # /api/sd, as src/sd/sd_api.c + http.c answer it (docs/sd.md): status,
    # format (done ~1 s later), bench, files GET/PUT/DELETE, mkdir (PUT .../),
    # rename. GET /sd serves a page: name.gz first, then a folder's index.html.
    # The card's state is switchable with the mock-only op test.sd.
    def _sd(self, method):
        from urllib.parse import unquote, urlparse
        sd = STATE["sd"]
        u = urlparse(self.path)
        route = u.path
        _sd_tick()
        def err(code, msg, retry=0):
            return self._reply(code, {"ok": False, "error": msg, "card": _sd_state()},
                               extra={"Retry-After": str(retry)} if retry else None)
        body = b""
        if method in ("POST", "PUT"):
            n = int(self.headers.get("Content-Length", 0))
            if n > 64 * 1024 * 1024: return err(507, "card full")
            body = self.rfile.read(n)
        if route == "/api/sd":
            return self._reply(200, _sd_status())
        if route == "/api/sd/format":
            if method != "POST": return err(404, "POST")
            req = json.loads(body or b"{}")
            if sd["format"]["state"] == "running": return err(409, "format already running")
            if sd["state"] == "none": return err(503, "no card", 5)
            if req.get("fs") not in ("fat32", "exfat"): return err(400, 'fs: "fat32" or "exfat"')
            sd["format"] = {"available": True, "state": "running", "phase": "writing", "done": 0, "total": 4000,
                            "fs": req["fs"], "cluster": req.get("cluster") or 32768, "error": "", "t0": time.time()}
            return self._reply(202, {"ok": True})
        if route == "/api/sd/bench":
            if method != "POST": return err(404, "POST")
            if _sd_state() != "ok": return err(503, "no card", 5)
            sd["bench"] = {"state": "done", "mb": 10, "chunk": 4096, "done_kb": 10000, "write_kBps": 2100,
                           "read_kBps": 5400, "card_busy_max_us": 41000, "error": ""}
            return self._reply(202, {"ok": True})
        # Same order as the firmware: a write to /sd is refused before the card gate.
        if (route == "/sd" or route.startswith("/sd/")) and method != "GET":
            return err(404, "GET")
        st = _sd_state()
        if st != "ok":
            return err(503, {"none": "no card", "settling": "card settling", "formatting": "formatting"}.get(st, "card not mounted"),
                       {"none": 5, "settling": 2, "formatting": 5}.get(st, 0))
        files, dirs = sd["files"], sd["dirs"]
        def clean(p):
            p = unquote(p).strip("/")
            if len(p) >= 96: return None
            for seg in p.split("/") if p else []:
                if seg in ("", ".", ".."): return None
            if any(c in p for c in '\\:*?"<>|') or any(ord(c) < 32 for c in p): return None
            return p
        if route == "/api/sd/rename":
            req = json.loads(body or b"{}")
            a, b = clean(req.get("from", "")), clean(req.get("to", ""))
            if not a or not b: return err(400, "bad path")
            if b in files or b in dirs: return err(409, "exists")
            if a in files: files[b] = files.pop(a)
            elif a in dirs or any(k.startswith(a + "/") for k in list(files) + list(dirs)):
                for k in [k for k in list(files) if k.startswith(a + "/")]: files[b + k[len(a):]] = files.pop(k)
                for d in [d for d in list(dirs) if d == a or d.startswith(a + "/")]: dirs.discard(d); dirs.add(b + d[len(a):])
            else: return err(404, "not found")
            parts = b.split("/")
            for i in range(1, len(parts)): dirs.add("/".join(parts[:i]))
            return self._reply(200, {"ok": True})
        public = route == "/sd" or route.startswith("/sd/")
        files_route = route == "/api/sd/files" or route.startswith("/api/sd/files/")
        if not public and not files_route: return err(404, "not found")
        if public and method != "GET": return err(404, "GET")
        if public:
            trailing = False
            path = clean(route[len("/sd"):])
        else:
            trailing = route.endswith("/") and route != "/api/sd/files/"
            path = clean(route[len("/api/sd/files"):])
        if path is None: return err(400, "bad path")
        if method == "PUT":
            if not path: return err(400, "bad path")
            parts = path.split("/")
            if trailing:
                if path in files: return err(409, "exists")
                for i in range(1, len(parts) + 1): dirs.add("/".join(parts[:i]))
                return self._reply(200, {"ok": True, "dir": True})
            if path in dirs: return err(409, "is a directory")
            for i in range(1, len(parts)): dirs.add("/".join(parts[:i]))
            files[path] = body
            return self._reply(200, {"ok": True, "bytes": len(body)})
        if method == "DELETE":
            if not path: return err(400, "bad path")
            if path in files: del files[path]; return self._reply(200, {"ok": True})
            if any(k.startswith(path + "/") for k in list(files) + list(dirs)): return err(409, "directory not empty")
            if path in dirs: dirs.discard(path); return self._reply(200, {"ok": True})
            return err(404, "not found")
        def send_stored(stored, gzip):
            plain = stored[:-3] if stored.endswith(".gz") else stored
            extra = {"Content-Encoding": "gzip"} if gzip else None
            return self._reply(200, files[stored], _mime(plain), extra)
        def site_pick(base):
            if base and not base.endswith(".gz") and (base + ".gz") in files:
                return base + ".gz", True
            if base in files:
                return base, base.endswith(".gz")
            return None, False
        if public:
            chosen, gz = site_pick(path) if path else (None, False)
            if not chosen:
                chosen, gz = site_pick((path + "/index.html") if path else "index.html")
            if not chosen: return err(404, "not found")
            return send_stored(chosen, gz)
        if path in files:
            return send_stored(path, path.endswith(".gz"))
        if path and path not in dirs and not any(k.startswith(path + "/") for k in files): return err(404, "not found")
        pre = path + "/" if path else ""
        names = {}
        for k in list(files) + [d + "/" for d in dirs]:
            if k.startswith(pre):
                rest = k[len(pre):]
                if not rest: continue
                if "/" in rest: names[rest.split("/")[0]] = None
                else: names[rest] = len(files[k])
        out = [{"name": n, "dir": True} if sz is None else {"name": n, "size": sz} for n, sz in names.items()]
        return self._reply(200, {"dir": path, "files": out})

    # GET /api/tar/<folder> (or /api/tar/ for everything), as fw 1.95 streams
    # it: ustar, the folder's own entry first, names relative to its parent,
    # file data exactly as stored, mtime from ?mtime=.
    def _tar(self):
        import io, tarfile
        from urllib.parse import unquote, urlparse, parse_qs
        u = urlparse(self.path)
        folder = unquote(u.path[len("/api/tar"):]).strip("/")
        mtime = int((parse_qs(u.query).get("mtime") or ["0"])[0] or 0)
        fs, dirs = STATE["fs"], STATE.setdefault("dirs", set())
        pre = folder + "/" if folder else ""
        files = sorted(k for k in fs if k.startswith(pre))
        alld = set(d for d in dirs if d == folder or d.startswith(pre))
        for k in files:
            parts = k.split("/")
            for i in range(1, len(parts)): alld.add("/".join(parts[:i]))
        alld = {d for d in alld if d == folder or d.startswith(pre)}
        if folder and folder not in alld:
            return self._reply(404, {"ok": False, "error": "no such folder"})
        base = folder.rsplit("/", 1)[0] + "/" if "/" in folder else ""
        b = io.BytesIO()
        with tarfile.open(fileobj=b, mode="w", format=tarfile.USTAR_FORMAT) as t:
            for name in sorted(alld | set(files)):
                i = tarfile.TarInfo(name[len(base):])
                i.mtime, i.uname, i.gname = mtime, "btgw", "btgw"
                if name in fs:
                    i.size, i.mode = len(fs[name]), 0o644
                    t.addfile(i, io.BytesIO(fs[name]))
                else:
                    i.type, i.mode = tarfile.DIRTYPE, 0o755
                    t.addfile(i)
        name = (folder.rsplit("/", 1)[-1] if folder else "btgw") + ".tar"
        return self._reply(200, b.getvalue(), "application/x-tar",
                           {"Content-Disposition": f'attachment; filename="{name}"'})

    def _ws(self):
        key = self.headers.get("Sec-WebSocket-Key")
        if not key:
            self.send_error(400); return
        acc = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", acc)
        self.end_headers()
        sock = self.connection
        lock = threading.Lock()
        def send(obj):
            with lock: ws_send(sock, json.dumps(obj))
        gw = MockGateway(send)
        try:
            while True:
                txt = ws_recv(sock)
                if txt is None: break
                try: msg = json.loads(txt)
                except Exception: continue
                mid = msg.get("id", 0)
                try:
                    send({"id": mid, "ok": True, "result": gw.op(msg.get("op", ""), msg.get("params") or {})})
                except ApiError as e:
                    send({"id": mid, "ok": False, "error": {"code": e.code, "message": e.msg}})
                except Exception as e:
                    send({"id": mid, "ok": False, "error": {"code": "internal", "message": str(e)}})
        except OSError:
            pass

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--static", help="serve pages from this folder (a built web-dist), as the device would")
    ap.add_argument("--board", choices=sorted(BOARDS), help="answer sys.info as this board does")
    a = ap.parse_args()
    global STATIC, BOARD
    BOARD = BOARDS[a.board] if a.board else None
    STATIC = os.path.abspath(a.static) if a.static else None
    print(f"serving {STATIC or WEB} on http://{a.bind}:{a.port}  (mock gateway on /ws)")
    ThreadingHTTPServer((a.bind, a.port), Handler).serve_forever()

if __name__ == "__main__":
    main()
