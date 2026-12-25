#!/usr/bin/env python3
"""Optional Anker Account Sign-In & Guest/Local Key Provisioning CLI.

Usage examples:
  # Local Guest / No-Account setup (generates P-256 key + guest UUIDv4):
  python3 tools/anker_account.py --guest --push --host 192.168.8.1

  # Optional Anker cloud sign-in (prints user_id & bound devices):
  python3 tools/anker_account.py --print

  # Optional Anker cloud sign-in and push cfg/anker.json to a board:
  python3 tools/anker_account.py --push --host 192.168.8.1

Security:
  - Password is always read securely via getpass.getpass() (never a CLI arg).
  - Never persists email, password, auth_token, or gtoken to disk or flash.
  - Never bypasses or retries CAPTCHA (100032) or MFA (26052).
"""

import argparse
import base64
import datetime
import getpass
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if _REPO_ROOT not in sys.path:
    sys.path.insert(0, _REPO_ROOT)

from host.anker_cloud import (  # noqa: E402
    generate_guest_user_id,
    generate_local_private_key,
    is_valid_private_key_hex,
    login_and_discover,
    resolve_region,
)
from tools.wsapi import WS  # noqa: E402


def _local_tz_info():
    """Return (posix_tz_string, tz_offset_sec) for the local machine."""
    now = datetime.datetime.now().astimezone()
    off = now.utcoffset()
    sec = int(off.total_seconds()) if off is not None else 0
    if sec == 0:
        return "UTC0", 0
    # POSIX TZ sign is inverted relative to UTC offset (UTC-5 => UTC+5).
    neg = -sec
    sign = "+" if neg >= 0 else "-"
    ah, rem = divmod(abs(neg), 3600)
    am = rem // 60
    tz_str = f"UTC{sign}{ah}:{am:02d}" if am else f"UTC{sign}{ah}"
    return tz_str, sec


def _ws_call(ws, op, params=None, *, node=None, req_id=1, timeout=10.0):
    req = {"id": req_id, "op": op, "params": params if params is not None else {}}
    if node:
        req = {"node": node, **req}
    ws.send(req)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rem = max(0.2, deadline - time.monotonic())
        raw = ws.recv(timeout=rem)
        if raw is None:
            break
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            continue
        if isinstance(msg, dict) and msg.get("id") == req_id and "evt" not in msg:
            return msg
    raise RuntimeError(f"timed out waiting for reply to {op}")


def _fetch_existing_cfg(host, port, ws, node=None):
    """Fetch existing cfg/anker.json if present; returns dict or {}."""
    if node:
        path = f"/api/peer/{urllib.parse.quote(node, safe='')}/api/fs/cfg/anker.json"
    else:
        path = "/api/fs/cfg/anker.json"
    url = f"http://{host}:{port}{path}"
    try:
        with urllib.request.urlopen(url, timeout=4.0) as resp:
            data = json.loads(resp.read(4096).decode("utf-8"))
            if isinstance(data, dict):
                return data
    except (urllib.error.URLError, TimeoutError, OSError, ValueError, json.JSONDecodeError):
        pass

    # Fallback: read via WS fs.read if HTTP /api/fs is unavailable or proxied differently.
    try:
        buf = bytearray()
        offset = 0
        for step in range(16):
            reply = _ws_call(
                ws, "fs.read", {"path": "cfg/anker.json", "offset": offset, "max": 480},
                node=node, req_id=10 + step, timeout=5.0,
            )
            if not reply.get("ok"):
                return {}
            res = reply.get("result") or {}
            b64 = res.get("data") or ""
            if b64:
                buf.extend(base64.b64decode(b64))
            offset += int(res.get("bytes") or 0)
            if res.get("eof") or not b64:
                break
        if buf:
            data = json.loads(buf.decode("utf-8"))
            if isinstance(data, dict):
                return data
    except Exception:
        pass
    return {}


def _merge_cfg(existing, *, user_id, region, tz_str, tz_offset_sec, target=None, target2=None, rotate_key=False):
    cfg = {}
    for k, v in (existing or {}).items():
        if k in ("email", "password", "auth_token", "gtoken"):
            continue
        cfg[k] = v

    if rotate_key or not is_valid_private_key_hex(cfg.get("private_key", "")):
        cfg["private_key"] = generate_local_private_key()
        key_action = "generated"
    else:
        key_action = "preserved"

    if user_id is not None:
        if user_id:
            cfg["user_id"] = user_id
        else:
            cfg.pop("user_id", None)

    cfg["region"] = region
    cfg["tz"] = tz_str
    cfg["tz_offset_sec"] = int(tz_offset_sec)

    if target is not None:
        if target:
            cfg["target"] = target
        else:
            cfg.pop("target", None)
    if target2 is not None:
        if target2:
            cfg["target2"] = target2
        else:
            cfg.pop("target2", None)

    return cfg, key_action


def _restart_anker_pex(ws, node=None):
    try:
        _ws_call(ws, "pex.stop", {"name": "anker"}, node=node, req_id=50, timeout=8.0)
    except Exception:
        pass
    try:
        info = _ws_call(ws, "pex.info", {"name": "anker"}, node=node, req_id=51, timeout=5.0)
        if not info.get("ok"):
            _ws_call(ws, "pex.load", {"name": "anker"}, node=node, req_id=52, timeout=8.0)
    except Exception:
        pass
    reply = _ws_call(ws, "pex.run", {"name": "anker"}, node=node, req_id=53, timeout=8.0)
    if not reply.get("ok"):
        err = (reply.get("error") or {}).get("message") or str(reply)
        raise RuntimeError(f"pex.run anker failed: {err}")


def _print_devices(devices):
    if not devices:
        print("Bound devices: (none returned)")
        return
    print(f"Bound devices ({len(devices)}):")
    for idx, dev in enumerate(devices, 1):
        name = dev.get("name") or "(unnamed)"
        sku = dev.get("sku") or "-"
        sn = dev.get("sn") or "-"
        mac = dev.get("mac") or "-"
        print(f"  {idx}. {name}  sku={sku}  sn={sn}  mac={mac}")


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Optional Anker Account Sign-In or Guest/Local key setup for BTGW (cfg/anker.json).",
    )
    ap.add_argument("--guest", action="store_true",
                    help="Local Guest mode (no Anker cloud login): generate P-256 key + guest UUIDv4")
    ap.add_argument("--no-guest-id", action="store_true",
                    help="With --guest, clear user_id instead of generating a guest UUIDv4")
    ap.add_argument("--email", help="Anker account email (prompted if omitted in cloud sign-in mode)")
    ap.add_argument("--country", default="US", help="2-letter country code (default: US)")
    ap.add_argument("--region", choices=["US", "EU"], default=None,
                    help="Anker cloud region (default: inferred from --country)")
    ap.add_argument("--no-devices", action="store_true",
                    help="Skip fetching bound device list after cloud sign-in")
    ap.add_argument("--print", dest="do_print", action="store_true",
                    help="Print sanitized user_id and discovered bound devices")
    ap.add_argument("--push", action="store_true",
                    help="Write cfg/anker.json to a BTGW board via sys.secret_put")
    ap.add_argument("--host", default=None, help="Board IP or hostname (required with --push)")
    ap.add_argument("--port", type=int, default=80, help="Board HTTP/WS port (default: 80)")
    ap.add_argument("--node", default=None, help="Optional peer mDNS name to forward WS ops to")
    ap.add_argument("--target", default=None, help="Optional primary Anker device serial or BLE MAC")
    ap.add_argument("--target2", default=None, help="Optional secondary Anker device serial or BLE MAC")
    ap.add_argument("--rotate-key", action="store_true",
                    help="Generate a new 32-byte P-256 private_key even if one already exists")
    ap.add_argument("--restart", action="store_true",
                    help="Restart the 'anker' PEX module on the board after pushing")
    args = ap.parse_args(argv)

    if not args.do_print and not args.push:
        args.do_print = True

    if args.push and not args.host:
        ap.error("--push requires --host <ip>")

    tz_str, tz_offset_sec = _local_tz_info()
    resolved_region, _base_url, country_upper = resolve_region(args.country, args.region)

    devices = []
    if args.guest:
        user_id = "" if args.no_guest_id else generate_guest_user_id()
        region = resolved_region
        country = country_upper
    else:
        email = (args.email or "").strip()
        if not email:
            try:
                email = input("Anker account email: ").strip()
            except EOFError:
                email = ""
        if not email:
            sys.stderr.write("error: email is required (or pass --guest for no-account local setup)\n")
            return 2
        try:
            password = getpass.getpass("Anker password: ")
        except EOFError:
            password = ""
        if not password:
            sys.stderr.write("error: password is required\n")
            return 2

        res = login_and_discover(
            email,
            password,
            country=args.country,
            region=args.region,
            tz_offset_sec=tz_offset_sec,
            fetch_devices=not args.no_devices,
        )
        password = ""
        if not res.get("ok"):
            code = res.get("code") or "error"
            anker_code = res.get("anker_code")
            suffix = f" [anker_code={anker_code}]" if anker_code else ""
            sys.stderr.write(f"error ({code}{suffix}): {res.get('message')}\n")
            return 1
        user_id = res["user_id"]
        region = res["region"]
        country = res["country"]
        devices = res.get("devices") or []
        if res.get("warning"):
            sys.stderr.write(f"warning: {res['warning']}\n")

    if args.do_print:
        mode = "guest (local)" if args.guest else "anker cloud"
        print(f"Mode:    {mode}")
        print(f"User ID: {user_id or '(none)'}")
        print(f"Region:  {region} (country={country})")
        if not args.guest:
            _print_devices(devices)

    if args.push:
        ws = WS(args.host, port=args.port, timeout=10)
        try:
            existing = _fetch_existing_cfg(args.host, args.port, ws, node=args.node)
            cfg, key_action = _merge_cfg(
                existing,
                user_id=user_id,
                region=region,
                tz_str=tz_str,
                tz_offset_sec=tz_offset_sec,
                target=args.target,
                target2=args.target2,
                rotate_key=args.rotate_key,
            )
            body = json.dumps(cfg, separators=(",", ":"))
            if len(body.encode("utf-8")) >= 1024:
                sys.stderr.write("error: cfg/anker.json exceeds firmware 1023-byte sys.secret_put limit\n")
                return 1
            reply = _ws_call(
                ws, "sys.secret_put", {"name": "anker", "body": body},
                node=args.node, req_id=1, timeout=10.0,
            )
            if not reply.get("ok"):
                err = (reply.get("error") or {}).get("message") or str(reply)
                sys.stderr.write(f"error: sys.secret_put failed: {err}\n")
                return 1
            stored = (reply.get("result") or {}).get("stored", "cfg/anker.json")
            nbytes = (reply.get("result") or {}).get("bytes", len(body))
            print(
                f"Saved {stored} ({nbytes} B) on {args.host}:{args.port} "
                f"(private_key {key_action}, user_id={'set' if cfg.get('user_id') else 'cleared'}, region={region})."
            )
            if args.restart:
                _restart_anker_pex(ws, node=args.node)
                print("Restarted 'anker' PEX module.")
        finally:
            ws.close()

    return 0


if __name__ == "__main__":
    sys.exit(main())
